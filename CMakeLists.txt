cmake_minimum_required(VERSION 3.16)
project(y-lib-protobuf CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(WIN32)
    # Windows has no package of protobuf: it is built here, static, with the abseil it needs (the versions that protobuf 37.1 is tested with)
    include(FetchContent)
    set(protobuf_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    set(protobuf_BUILD_PROTOC_BINARIES OFF CACHE BOOL "" FORCE)
    set(protobuf_BUILD_LIBUPB OFF CACHE BOOL "" FORCE)
    set(protobuf_INSTALL OFF CACHE BOOL "" FORCE)
    set(protobuf_MSVC_STATIC_RUNTIME OFF CACHE BOOL "" FORCE) # the DLL uses the shared runtime like ymm
    set(ABSL_MSVC_STATIC_RUNTIME OFF CACHE BOOL "" FORCE)
    set(ABSL_PROPAGATE_CXX_STD ON CACHE BOOL "" FORCE)
    set(ABSL_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(absl
        URL https://github.com/abseil/abseil-cpp/releases/download/20250814.1/abseil-cpp-20250814.1.tar.gz
        URL_HASH SHA256=1692f77d1739bacf3f94337188b78583cf09bab7e420d2dc6c5605a4f86785a1)
    FetchContent_Declare(protobuf
        URL https://github.com/protocolbuffers/protobuf/releases/download/v37.1/protobuf-37.1.tar.gz
        URL_HASH SHA256=860ce50b453364b758cec7edd13d9adbb999e00eca5a535bc5bbe5c0d2e7cb61)
    FetchContent_MakeAvailable(absl protobuf)
    set(PROTOBUF_TARGET protobuf::libprotobuf)
else()
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(PROTOBUF REQUIRED IMPORTED_TARGET protobuf>=4.21)
    set(PROTOBUF_TARGET PkgConfig::PROTOBUF)
endif()
# y-- source tree to compile against; yenv passes its installed toolchain
set(YLANG_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../y---lang" CACHE PATH "y-- source directory")
set(YLIB_KIT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../y-lib-kit" CACHE PATH "folder of ymmlib.hpp")
add_library(y-protobuf SHARED module.cpp)
# symbols come from the ymm process at load time
if(APPLE)
    target_link_options(y-protobuf PRIVATE -undefined dynamic_lookup)
endif()
# headers of others are system includes: only our own code is held to -Wall -Wextra
target_include_directories(y-protobuf SYSTEM PRIVATE ${YLANG_DIR}/include ${YLANG_DIR}/include/ylang ${YLANG_DIR}/src ${YLIB_KIT_DIR})
target_link_libraries(y-protobuf PRIVATE ${PROTOBUF_TARGET})
if(WIN32) # the well-known types (timestamp.proto, ...) register themselves from static initialisers that nothing refers to: a linker would drop them from a static library
    target_link_options(y-protobuf PRIVATE "/WHOLEARCHIVE:$<TARGET_FILE:protobuf::libprotobuf>")
endif()
if(NOT MSVC)
    target_compile_options(y-protobuf PRIVATE -Wall -Wextra)
endif()

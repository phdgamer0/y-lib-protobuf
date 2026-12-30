# Protobuf: Protocol Buffers for y--

Protocol Buffers without generated code, on the system protobuf library (C++, version 4.21 or newer): load `.proto` files, proto text or a serialized `FileDescriptorSet` at run time, then make, read, change and convert messages by type name.

Install: `yenv install protobuf` (needs the protobuf development package with its abseil dependency: `protobuf` on Arch, `libprotobuf-dev` on Debian/Ubuntu, `protobuf-devel` on Fedora, `protobuf` with brew). On Windows nothing is installed first: the build fetches and links protobuf 37.1 and abseil 20250814.1, which takes a few minutes.

- **Pool** `Protobuf.Pool()` is a set of definitions: `load_text(name, proto)`, `load_file(path, include_dirs?)`, `load_descriptor_set(bytes)`; `Protobuf.compile(proto)` makes a pool from one text. Errors raise `ValueError` with file, line and column (`bad.proto:4:1: Expected ";".`); a missing file raises `FileNotFoundError`. The well-known types (`google/protobuf/timestamp.proto`, ...) can be imported. `descriptor_set()`, `file_names()`, `message_names()`, `enum_names()`, `enum_values(name)`, `has_message(name)`, `describe(name)`.
- **Making messages**: `pool.new_message("shop.Order")`, `pool.parse(name, bytes)`, `pool.parse_json(name, text, ignore_unknown?)`, `pool.parse_text(name, text)`, `pool.from_dict(name, dict)`.
- **Fields by path**: `"id"`, `"ship_to.city"`, `"items[2].sku"`, `"items[-1]"`, `"counts[\"apples\"]"` (a map key; a text key is quoted, an int or bool key is not: `by_id[7]`, `flags[true]`). Typed reads `get_int get_float get_bool get_str get_bytes get_enum get_enum_number get_message`, plain-data read `get(path)`, writes `set_int set_float set_bool set_str set_enum set_bytes set_message` and the generic `set(path, value)`, repeated fields `add add_bytes add_message length`, maps `map_keys`, `has(path)` (presence; a plain proto3 scalar counts as set when it differs from its default), `which_oneof(name)`, `clear_field(path)` (also removes an element or a map key), `clear()`. `set` creates the messages on the way. `get_message` returns a **copy**; write it back with `set_message`.
- **Kinds**: enums by name or number (a name or number the enum does not define raises `ValueError`); `uint64` above 9223372036854775807 reads as a `bigint` through `get` and raises `OverflowError` through `get_int`; bytes are `bytes` in the typed methods and base64 text in `get`, `set`, `to_dict`, `from_dict`.
- **Errors**: unknown field `KeyError` (with the field list), wrong kind `TypeError`, number out of range `OverflowError` (an int32 field refuses 3000000000, it never wraps), bad enum `ValueError`.
- **Conversion**: `to_bytes()`, `to_json(indent?, defaults?, proto_names?)`, `to_text()`, `to_dict(defaults?)`, `merge_bytes`, `merge_json`, `merge_from`, `copy()`, `equals(other)`, `byte_size()`, `is_initialized()`; `merge_*` and `parse*` check required fields of proto2 files. A map is a dict with text keys, keys in sorted order.
- **Untrusted input**: `pool.set_limits(max_bytes, max_depth)` (defaults 64 MiB and 100, depth at most 1000) bounds binary, JSON, text, `.proto` and descriptor-set input and the nesting of `from_dict` data and `to_dict` output; `pool.limits()`.
- **Lifetimes**: a Message keeps its Pool alive (the Pool owns the descriptors); `close()` on an object releases only its own handle. Messages of different pools never mix (`equals`, `merge_from`, `set_message` raise `TypeError`).
- Not supported: extensions (proto2), `google.protobuf.Any` unpacking by path (it converts to and from JSON), unknown-field access. A well-known type that no loaded file imports is not in the pool: import it.

Strict programs can import it (`ylib.json` carries every signature) and build natively with `ymm -t`. Tests: `bash ../y-lib-kit/libtest.sh . ../y---lang`; they also pass under valgrind (a module built with `-fsanitize=address` cannot use the system protobuf: the object layouts differ).

```ymm
import Protobuf

define function main(): {
    let pool = Protobuf.compile("syntax = \"proto3\"; package demo; message Point { int32 x = 1; int32 y = 2; repeated string tags = 3; map<string, int32> weights = 4; }")
    let p = pool.new_message("demo.Point")
    p.set_int("x", 3)
    p.add("tags", "a")
    p.set_int("weights[\"w\"]", 9)
    let back = pool.parse("demo.Point", p.to_bytes())
    println(back.to_dict(), back.to_json())
    try: { p.set_int("y", 3000000000) } catch OverflowError as e do: { println(e.message) }
}
```

## Code of other projects

On Windows the DLL contains these projects, linked statically. On Linux and macOS it links the protobuf library of the system and contains none.

- Protocol Buffers 37.1. BSD-3-Clause: [LICENSE](https://github.com/protocolbuffers/protobuf/blob/v37.1/LICENSE).
- utf8_range, which comes with protobuf. MIT licence: [LICENSE](https://github.com/protocolbuffers/protobuf/blob/v37.1/third_party/utf8_range/LICENSE).
- Abseil 20250814.1. Apache License 2.0: [LICENSE](https://github.com/abseil/abseil-cpp/blob/20250814.1/LICENSE).

CMake downloads protobuf and Abseil from their releases and checks their SHA-256.

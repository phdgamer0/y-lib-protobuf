// Protobuf for y--: messages without generated code. A Pool loads .proto files, proto text or a serialized
// FileDescriptorSet at run time; a Message is a DynamicMessage of one of its types, read and written by field path.
// A Message keeps its Pool alive (the Pool owns the descriptors and the message factory).
#include "ymmlib.hpp"
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <google/protobuf/compiler/importer.h>
#include <google/protobuf/descriptor.h>
#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/descriptor_database.h>
#include <google/protobuf/dynamic_message.h>
#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/io/zero_copy_stream_impl_lite.h>
#include <google/protobuf/json/json.h>
#include <google/protobuf/map_field.h>
#include <google/protobuf/message.h>
#include <google/protobuf/text_format.h>
#include <google/protobuf/util/message_differencer.h>
#ifdef _MSC_VER
#include <absl/numeric/int128.h> // cl has no __int128
using int128 = absl::int128;
#else
using int128 = __int128;
#endif
#ifdef _MSC_VER
// the well-known types register themselves from static initialisers in their own object files, which a linker drops from a static library unless something refers to them
#include <google/protobuf/any.pb.h>
#include <google/protobuf/api.pb.h>
#include <google/protobuf/duration.pb.h>
#include <google/protobuf/empty.pb.h>
#include <google/protobuf/field_mask.pb.h>
#include <google/protobuf/source_context.pb.h>
#include <google/protobuf/struct.pb.h>
#include <google/protobuf/timestamp.pb.h>
#include <google/protobuf/type.pb.h>
#include <google/protobuf/wrappers.pb.h>
namespace google::protobuf {
static const void *const keepWellKnownTypes[] = {&Any::default_instance(), &Api::default_instance(), &Duration::default_instance(), &Empty::default_instance(),
	&FieldMask::default_instance(), &SourceContext::default_instance(), &Struct::default_instance(), &Timestamp::default_instance(), &Type::default_instance(), &DoubleValue::default_instance()};
}
#endif
using namespace ymmlib;
namespace gp = ::google::protobuf;

namespace {

const long long DEFAULT_MAX_BYTES = 64ll << 20;
const int DEFAULT_MAX_DEPTH = 100;

// ---------------------------------------------------------------- pool

// the files a Pool knows by name: texts given to load_text, and directories for load_file and for imports
class Tree : public gp::compiler::SourceTree {
  public:
	std::map<std::string, std::string> mem;
	std::vector<std::string> dirs;
	long long maxBytes = DEFAULT_MAX_BYTES;
	std::string lastError;
	gp::io::ZeroCopyInputStream *Open(absl::string_view name) override {
		std::string n(name);
		lastError.clear();
		auto it = mem.find(n);
		if (it != mem.end())
			return new gp::io::ArrayInputStream(it->second.data(), (int)it->second.size());
		if (n.empty() || n[0] == '/' || n.find("..") != std::string::npos) {
			lastError = "the file name must be relative and without '..'";
			return nullptr;
		}
		for (const auto &d : dirs) {
			std::filesystem::path p = std::filesystem::path(d) / n;
			std::error_code ec;
			if (!std::filesystem::is_regular_file(p, ec))
				continue;
			if ((long long)std::filesystem::file_size(p, ec) > maxBytes) {
				lastError = "the file is larger than the limit of " + std::to_string(maxBytes) + " bytes";
				return nullptr;
			}
			std::ifstream in(p, std::ios::binary);
			if (!in) {
				lastError = "cannot read " + p.string();
				return nullptr;
			}
			std::stringstream ss;
			ss << in.rdbuf();
			struct Owning : gp::io::ZeroCopyInputStream {
				std::string data;
				gp::io::ArrayInputStream in;
				explicit Owning(std::string d) : data(std::move(d)), in(data.data(), (int)data.size()) {}
				bool Next(const void **p, int *n) override { return in.Next(p, n); }
				void BackUp(int n) override { in.BackUp(n); }
				bool Skip(int n) override { return in.Skip(n); }
				int64_t ByteCount() const override { return in.ByteCount(); }
			};
			return new Owning(ss.str());
		}
		lastError = "file not found";
		return nullptr;
	}
	std::string GetLastErrorMessage() override { return lastError; }
};

class Errors : public gp::compiler::MultiFileErrorCollector {
  public:
	std::vector<std::string> list;
	void RecordError(absl::string_view file, int line, int col, absl::string_view msg) override {
		std::string s(file);
		if (line >= 0)
			s += ":" + std::to_string(line + 1) + ":" + std::to_string(col + 1);
		list.push_back(s + ": " + std::string(msg));
	}
	std::string text() const {
		std::string o;
		for (size_t i = 0; i < list.size() && i < 8; i++)
			o += (i ? "; " : "") + list[i];
		if (list.size() > 8)
			o += "; and " + std::to_string(list.size() - 8) + " more";
		return o;
	}
};

struct PoolH {
	Tree tree;
	Errors errors;
	gp::SimpleDescriptorDatabase simple;
	gp::DescriptorPoolDatabase generated{*gp::DescriptorPool::generated_pool()};
	gp::MergedDescriptorDatabase fallback{&simple, &generated};
	gp::compiler::SourceTreeDescriptorDatabase db{&tree, &fallback};
	std::unique_ptr<gp::DescriptorPool> pool;
	std::unique_ptr<gp::DynamicMessageFactory> factory;
	std::vector<std::string> files; // loaded by the user, in order
	long long maxBytes = DEFAULT_MAX_BYTES;
	int maxDepth = DEFAULT_MAX_DEPTH;
	PoolH() {
		db.RecordErrorsTo(&errors);
		pool = std::make_unique<gp::DescriptorPool>(&db, db.GetValidationErrorCollector());
		factory = std::make_unique<gp::DynamicMessageFactory>(pool.get());
	}
	bool known(const std::string &n) const { return std::find(files.begin(), files.end(), n) != files.end(); }
};
using PoolP = std::shared_ptr<PoolH>;

// the pool is declared first so it is destroyed last
struct MsgH {
	PoolP pool;
	std::unique_ptr<gp::Message> m;
};
using MsgP = std::shared_ptr<MsgH>;

Class *gMsg;

template <class T> void dropRef(void *p) { delete static_cast<std::shared_ptr<T> *>(p); }
template <class T> void *newRef(std::shared_ptr<T> p) { return new std::shared_ptr<T>(std::move(p)); }
template <class T> T &ref(Args &a) { return **a.handle<std::shared_ptr<T>>(); }
template <class T> T &refArg(Args &a, size_t i, Class &c) { return **a.handle<std::shared_ptr<T>>(i, c); }

Value wrap(const PoolP &p, std::unique_ptr<gp::Message> m) {
	auto h = std::make_shared<MsgH>();
	h->pool = p;
	h->m = std::move(m);
	return gMsg->make(newRef(h));
}
std::unique_ptr<gp::Message> newMessage(PoolH &p, const gp::Descriptor *d) {
	return std::unique_ptr<gp::Message>(p.factory->GetPrototype(d)->New());
}
const gp::Descriptor *findMessage(PoolH &p, const std::string &name, const std::string &fn, int l, int c) {
	const gp::Descriptor *d = p.pool->FindMessageTypeByName(name);
	if (!d) {
		p.errors.list.clear();
		throw KeyError(fn + ": no message type '" + name + "' in this pool (Pool.message_names() lists them)", l, c);
	}
	return d;
}

bool validUtf8(const std::string &s) {
	size_t i = 0, n = s.size();
	while (i < n) {
		unsigned char b = (unsigned char)s[i];
		int len = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 0;
		if (!len || i + len > n)
			return false;
		unsigned cp = len == 1 ? b : b & (0xff >> (len + 1));
		for (int k = 1; k < len; k++) {
			unsigned char cc = (unsigned char)s[i + k];
			if ((cc & 0xC0) != 0x80)
				return false;
			cp = (cp << 6) | (cc & 0x3F);
		}
		if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF))
			return false;
		i += len;
	}
	return true;
}

const char *B64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
std::string b64encode(const std::string &s) {
	std::string o;
	size_t i = 0;
	for (; i + 2 < s.size(); i += 3) {
		unsigned v = ((unsigned char)s[i] << 16) | ((unsigned char)s[i + 1] << 8) | (unsigned char)s[i + 2];
		o += B64[v >> 18];
		o += B64[(v >> 12) & 63];
		o += B64[(v >> 6) & 63];
		o += B64[v & 63];
	}
	if (i + 1 == s.size()) {
		unsigned v = (unsigned char)s[i] << 16;
		o += B64[v >> 18];
		o += B64[(v >> 12) & 63];
		o += "==";
	} else if (i + 2 == s.size()) {
		unsigned v = ((unsigned char)s[i] << 16) | ((unsigned char)s[i + 1] << 8);
		o += B64[v >> 18];
		o += B64[(v >> 12) & 63];
		o += B64[(v >> 6) & 63];
		o += '=';
	}
	return o;
}
bool b64decode(const std::string &s, std::string &out) {
	out.clear();
	unsigned acc = 0;
	int bits = 0;
	size_t end = s.size();
	while (end && s[end - 1] == '=')
		end--;
	for (size_t i = 0; i < end; i++) {
		char ch = s[i];
		int v;
		if (ch >= 'A' && ch <= 'Z') v = ch - 'A';
		else if (ch >= 'a' && ch <= 'z') v = ch - 'a' + 26;
		else if (ch >= '0' && ch <= '9') v = ch - '0' + 52;
		else if (ch == '+' || ch == '-') v = 62;
		else if (ch == '/' || ch == '_') v = 63;
		else return false;
		acc = (acc << 6) | (unsigned)v;
		bits += 6;
		if (bits >= 8) {
			bits -= 8;
			out += (char)((acc >> bits) & 0xff);
		}
	}
	return end % 4 != 1;
}

std::string oneLine(const gp::Message &m) {
	gp::TextFormat::Printer pr;
	pr.SetSingleLineMode(true);
	std::string out;
	(void)pr.PrintToString(m, &out);
	while (!out.empty() && out.back() == ' ')
		out.pop_back();
	return out;
}

// ---------------------------------------------------------------- field paths

struct Step {
	std::string name, idx;
	bool hasIdx = false, quoted = false;
};

[[noreturn]] void badPath(const std::string &fn, const std::string &p, size_t at, const std::string &why, int l, int c) {
	throw ValueError(fn + ": bad field path '" + p + "' at position " + std::to_string(at) + ": " + why, l, c);
}

std::vector<Step> parsePath(const std::string &p, const std::string &fn, int l, int c) {
	std::vector<Step> out;
	size_t i = 0, n = p.size();
	if (n == 0)
		badPath(fn, p, 0, "the path is empty", l, c);
	while (true) {
		Step s;
		size_t st = i;
		while (i < n && (isalnum((unsigned char)p[i]) || p[i] == '_'))
			i++;
		if (i == st)
			badPath(fn, p, i, "a field name is expected", l, c);
		s.name = p.substr(st, i - st);
		if (i < n && p[i] == '[') {
			i++;
			s.hasIdx = true;
			if (i < n && p[i] == '"') {
				s.quoted = true;
				i++;
				bool closed = false;
				while (i < n) {
					if (p[i] == '\\' && i + 1 < n) {
						s.idx += p[i + 1];
						i += 2;
					} else if (p[i] == '"') {
						i++;
						closed = true;
						break;
					} else
						s.idx += p[i++];
				}
				if (!closed)
					badPath(fn, p, i, "unterminated quote in a map key", l, c);
				if (i >= n || p[i] != ']')
					badPath(fn, p, i, "']' is expected after the quoted key", l, c);
				i++;
			} else {
				size_t e = p.find(']', i);
				if (e == std::string::npos)
					badPath(fn, p, i, "missing ']'", l, c);
				s.idx = p.substr(i, e - i);
				i = e + 1;
			}
		}
		out.push_back(s);
		if (i == n)
			break;
		if (p[i] != '.')
			badPath(fn, p, i, "'.' or the end of the path is expected", l, c);
		i++;
	}
	return out;
}

std::string typeText(const gp::FieldDescriptor *f) {
	if (f->is_map()) {
		const gp::FieldDescriptor *k = f->message_type()->map_key(), *v = f->message_type()->map_value();
		return "map<" + typeText(k) + ", " + typeText(v) + ">";
	}
	std::string t = f->type() == gp::FieldDescriptor::TYPE_MESSAGE || f->type() == gp::FieldDescriptor::TYPE_GROUP ? std::string(f->message_type()->full_name()) : f->type() == gp::FieldDescriptor::TYPE_ENUM ? std::string(f->enum_type()->full_name()) : std::string(f->type_name());
	return f->is_repeated() ? "repeated " + t : t;
}

std::string fieldList(const gp::Descriptor *d) {
	std::string o;
	for (int i = 0; i < d->field_count(); i++)
		o += (i ? ", " : "") + std::string(d->field(i)->name());
	return o.empty() ? "none" : o;
}

const gp::FieldDescriptor *findField(const gp::Descriptor *d, const std::string &name, const std::string &fn, int l, int c) {
	const gp::FieldDescriptor *f = d->FindFieldByName(name);
	if (!f)
		f = d->FindFieldByCamelcaseName(name);
	if (!f)
		throw KeyError(fn + ": no field '" + name + "' in " + std::string(d->full_name()) + " (fields: " + fieldList(d) + ")", l, c);
	return f;
}

// ---------------------------------------------------------------- targets

struct Target {
	enum Kind { SINGLE, ELEM, WHOLE_REP, MAP_ELEM, WHOLE_MAP } kind = SINGLE;
	gp::Message *parent = nullptr;
	const gp::FieldDescriptor *f = nullptr;
	int idx = -1;          // ELEM, MAP_ELEM: the index (of the entry); -1 for a map key that is not there
	bool missing = false;  // MAP_ELEM read: the key is absent
	std::string path;
	const gp::FieldDescriptor *vf() const { return f->is_map() ? f->message_type()->map_value() : f; }
};

// a map key as given in a path or a dict, checked against the key type of the field
struct MapKeyV {
	std::string s;
	int128 i = 0;
	bool b = false;
};
MapKeyV mapKeyFrom(const gp::FieldDescriptor *kf, const std::string &text, bool quoted, const std::string &where, int l, int c) {
	MapKeyV k;
	auto intKey = [&](int128 lo, int128 hi, bool neg) {
		errno = 0;
		char *end = nullptr;
		if (text.empty() || quoted || !(isdigit((unsigned char)text[text.size() - 1])))
			throw TypeError(where + ": the map key must be an integer (" + std::string(kf->type_name()) + "), got '" + text + "'", l, c);
		int128 v = text[0] == '-' ? (int128)strtoll(text.c_str(), &end, 10) : (int128)strtoull(text.c_str(), &end, 10);
		if (*end)
			throw TypeError(where + ": the map key must be an integer (" + std::string(kf->type_name()) + "), got '" + text + "'", l, c);
		if (errno == ERANGE || (!neg && v < 0) || v < lo || v > hi)
			throw OverflowError(where + ": the map key '" + text + "' is not a valid " + std::string(kf->type_name()), l, c);
		return v;
	};
	switch (kf->cpp_type()) {
	case gp::FieldDescriptor::CPPTYPE_STRING:
		if (!validUtf8(text))
			throw ValueError(where + ": the map key is not valid UTF-8", l, c);
		k.s = text;
		break;
	case gp::FieldDescriptor::CPPTYPE_INT32: k.i = intKey(INT32_MIN, INT32_MAX, true); break;
	case gp::FieldDescriptor::CPPTYPE_INT64: k.i = intKey(LLONG_MIN, LLONG_MAX, true); break;
	case gp::FieldDescriptor::CPPTYPE_UINT32: k.i = intKey(0, UINT32_MAX, false); break;
	case gp::FieldDescriptor::CPPTYPE_UINT64: k.i = intKey(0, (int128)ULLONG_MAX, false); break;
	case gp::FieldDescriptor::CPPTYPE_BOOL:
		if (text != "true" && text != "false")
			throw TypeError(where + ": a bool map key is written true or false, got '" + text + "'", l, c);
		k.b = text == "true";
		break;
	default: throw TypeError(where + ": unsupported map key type", l, c);
	}
	return k;
}
// a map is read and written as its list of entry messages (key = 1, value = 2): the public reflection API for it
bool entryKeyIs(const gp::Message &e, const gp::FieldDescriptor *kf, const MapKeyV &k) {
	const gp::Reflection *r = e.GetReflection();
	switch (kf->cpp_type()) {
	case gp::FieldDescriptor::CPPTYPE_STRING: return r->GetString(e, kf) == k.s;
	case gp::FieldDescriptor::CPPTYPE_INT32: return r->GetInt32(e, kf) == k.i;
	case gp::FieldDescriptor::CPPTYPE_INT64: return r->GetInt64(e, kf) == k.i;
	case gp::FieldDescriptor::CPPTYPE_UINT32: return r->GetUInt32(e, kf) == k.i;
	case gp::FieldDescriptor::CPPTYPE_UINT64: return r->GetUInt64(e, kf) == k.i;
	default: return r->GetBool(e, kf) == k.b;
	}
}
void setEntryKey(gp::Message *e, const gp::FieldDescriptor *kf, const MapKeyV &k) {
	const gp::Reflection *r = e->GetReflection();
	switch (kf->cpp_type()) {
	case gp::FieldDescriptor::CPPTYPE_STRING: r->SetString(e, kf, k.s); break;
	case gp::FieldDescriptor::CPPTYPE_INT32: r->SetInt32(e, kf, (int32_t)k.i); break;
	case gp::FieldDescriptor::CPPTYPE_INT64: r->SetInt64(e, kf, (int64_t)k.i); break;
	case gp::FieldDescriptor::CPPTYPE_UINT32: r->SetUInt32(e, kf, (uint32_t)k.i); break;
	case gp::FieldDescriptor::CPPTYPE_UINT64: r->SetUInt64(e, kf, (uint64_t)k.i); break;
	default: r->SetBool(e, kf, k.b); break;
	}
}
int findEntry(const gp::Message &m, const gp::FieldDescriptor *f, const MapKeyV &k) {
	const gp::Reflection *r = m.GetReflection();
	const gp::FieldDescriptor *kf = f->message_type()->map_key();
	int n = r->FieldSize(m, f);
	for (int i = 0; i < n; i++)
		if (entryKeyIs(r->GetRepeatedMessage(m, f, i), kf, k))
			return i;
	return -1;
}
int addEntry(gp::Message *m, const gp::FieldDescriptor *f, const MapKeyV &k) {
	const gp::Reflection *r = m->GetReflection();
	gp::Message *e = r->AddMessage(m, f);
	setEntryKey(e, f->message_type()->map_key(), k);
	return r->FieldSize(*m, f) - 1;
}
void removeAt(gp::Message *m, const gp::FieldDescriptor *f, int idx) {
	const gp::Reflection *r = m->GetReflection();
	int n = r->FieldSize(*m, f);
	for (int i = idx; i + 1 < n; i++)
		r->SwapElements(m, f, i, i + 1);
	r->RemoveLast(m, f);
}

std::string showPath(const std::vector<Step> &steps, size_t upto) {
	std::string o;
	for (size_t i = 0; i <= upto && i < steps.size(); i++) {
		o += (i ? "." : "") + steps[i].name;
		if (steps[i].hasIdx)
			o += "[" + (steps[i].quoted ? "\"" + steps[i].idx + "\"" : steps[i].idx) + "]";
	}
	return o;
}

// create: a missing singular message on the way is made; a map key is added. Without it a read never changes the message.
Target locate(gp::Message *root, const std::string &path, bool create, const std::string &fn, int l, int c) {
	std::vector<Step> steps = parsePath(path, fn, l, c);
	gp::Message *cur = root;
	for (size_t i = 0; i < steps.size(); i++) {
		const Step &s = steps[i];
		const gp::Descriptor *d = cur->GetDescriptor();
		const gp::Reflection *r = cur->GetReflection();
		const gp::FieldDescriptor *f = findField(d, s.name, fn + " (path '" + path + "')", l, c);
		bool last = i + 1 == steps.size();
		std::string here = showPath(steps, i), where = fn + ": field '" + here + "'";
		Target t;
		t.parent = cur;
		t.f = f;
		t.path = here;
		auto needMessage = [&](const gp::FieldDescriptor *vf) {
			if (vf->cpp_type() != gp::FieldDescriptor::CPPTYPE_MESSAGE)
				throw TypeError(where + " is of type " + typeText(vf) + ", not a message: the path cannot continue after it", l, c);
		};
		if (f->is_map()) {
			if (!s.hasIdx) {
				if (!last)
					throw TypeError(where + " is a map: index it, e.g. " + s.name + "[key]", l, c);
				t.kind = Target::WHOLE_MAP;
				return t;
			}
			MapKeyV key = mapKeyFrom(f->message_type()->map_key(), s.idx, s.quoted, where, l, c);
			t.kind = Target::MAP_ELEM;
			t.idx = findEntry(*cur, f, key);
			if (t.idx < 0) {
				if (create)
					t.idx = addEntry(cur, f, key);
				else if (last) {
					t.missing = true;
					return t;
				} else
					throw KeyError(where + ": the map has no such key", l, c);
			}
			if (last)
				return t;
			const gp::FieldDescriptor *mvf = f->message_type()->map_value();
			needMessage(mvf);
			gp::Message *e = const_cast<gp::Message *>(&r->GetRepeatedMessage(*cur, f, t.idx));
			cur = create ? e->GetReflection()->MutableMessage(e, mvf) : const_cast<gp::Message *>(&e->GetReflection()->GetMessage(*e, mvf));
		} else if (f->is_repeated()) {
			if (!s.hasIdx) {
				if (!last)
					throw TypeError(where + " is repeated: index it, e.g. " + s.name + "[0]", l, c);
				t.kind = Target::WHOLE_REP;
				return t;
			}
			char *end = nullptr;
			errno = 0;
			long long ix = strtoll(s.idx.c_str(), &end, 10);
			if (s.idx.empty() || *end || errno == ERANGE || s.quoted)
				throw TypeError(where + ": a repeated field is indexed with an integer, got '" + s.idx + "'", l, c);
			long long n = r->FieldSize(*cur, f);
			if (ix < 0)
				ix += n;
			if (ix < 0 || ix >= n)
				throw IndexError(where + ": index " + s.idx + " is outside the " + std::to_string(n) + " element(s)", l, c);
			t.kind = Target::ELEM;
			t.idx = (int)ix;
			if (last)
				return t;
			needMessage(f);
			cur = create ? r->MutableRepeatedMessage(cur, f, t.idx) : const_cast<gp::Message *>(&r->GetRepeatedMessage(*cur, f, t.idx));
		} else {
			if (s.hasIdx)
				throw TypeError(where + " is " + typeText(f) + ", not repeated or a map: it cannot be indexed", l, c);
			t.kind = Target::SINGLE;
			if (last)
				return t;
			needMessage(f);
			cur = create ? r->MutableMessage(cur, f) : const_cast<gp::Message *>(&r->GetMessage(*cur, f));
		}
	}
	throw ValueError(fn + ": empty path", l, c); // not reached
}

// ---------------------------------------------------------------- values

std::string cppKind(const gp::FieldDescriptor *f) { return typeText(f).substr(f->is_repeated() && !f->is_map() ? 9 : 0); }


int128 integerOf(const Value &v, const std::string &what, int l, int c) {
	if (v.type == ValueType::INT)
		return v.asInt();
	if (v.type == ValueType::BIGINT) {
		std::string s = valueToString(v);
		errno = 0;
		char *end = nullptr;
		if (!s.empty() && s[0] == '-') {
			long long x = strtoll(s.c_str(), &end, 10);
			if (errno == ERANGE)
				throw OverflowError(what + ": " + s + " is below every protobuf integer type", l, c);
			return x;
		}
		unsigned long long x = strtoull(s.c_str(), &end, 10);
		if (errno == ERANGE)
			throw OverflowError(what + ": " + s + " is above every protobuf integer type (the largest is uint64: 18446744073709551615)", l, c);
		return x;
	}
	throw TypeError(what + " expects an integer, got " + kindName(v), l, c);
}

struct Acc { // where one scalar or message lives, and how to read and write it
	const gp::Reflection *r;
	gp::Message *m;
	const gp::FieldDescriptor *f, *vf;
	int idx; // -1 singular, >= 0 element, -2 add to the repeated field
};
using CT = gp::FieldDescriptor;

Value readScalar(const Acc &a, bool bytesRaw) {
	const gp::Message &m = *a.m;
	switch (a.vf->cpp_type()) {
	case CT::CPPTYPE_INT32: return Value::Int(a.idx >= 0 ? a.r->GetRepeatedInt32(m, a.f, a.idx) : a.r->GetInt32(m, a.f));
	case CT::CPPTYPE_INT64: return Value::Int(a.idx >= 0 ? a.r->GetRepeatedInt64(m, a.f, a.idx) : a.r->GetInt64(m, a.f));
	case CT::CPPTYPE_UINT32: return Value::Int(a.idx >= 0 ? a.r->GetRepeatedUInt32(m, a.f, a.idx) : a.r->GetUInt32(m, a.f));
	case CT::CPPTYPE_UINT64: {
		unsigned long long u = a.idx >= 0 ? a.r->GetRepeatedUInt64(m, a.f, a.idx) : a.r->GetUInt64(m, a.f);
		return u > (unsigned long long)LLONG_MAX ? Value::BigInt(std::to_string(u)) : Value::Int((long long)u);
	}
	case CT::CPPTYPE_DOUBLE: return Value::Float(a.idx >= 0 ? a.r->GetRepeatedDouble(m, a.f, a.idx) : a.r->GetDouble(m, a.f));
	case CT::CPPTYPE_FLOAT: return Value::Float(a.idx >= 0 ? a.r->GetRepeatedFloat(m, a.f, a.idx) : a.r->GetFloat(m, a.f));
	case CT::CPPTYPE_BOOL: return Value::Bool(a.idx >= 0 ? a.r->GetRepeatedBool(m, a.f, a.idx) : a.r->GetBool(m, a.f));
	case CT::CPPTYPE_ENUM: {
		int n = a.idx >= 0 ? a.r->GetRepeatedEnumValue(m, a.f, a.idx) : a.r->GetEnumValue(m, a.f);
		const gp::EnumValueDescriptor *e = a.vf->enum_type()->FindValueByNumber(n);
		return e ? Value::String(std::string(e->name())) : Value::Int(n);
	}
	case CT::CPPTYPE_STRING: {
		std::string s = a.idx >= 0 ? a.r->GetRepeatedString(m, a.f, a.idx) : a.r->GetString(m, a.f);
		if (a.vf->type() == CT::TYPE_BYTES)
			return bytesRaw ? bytesBuilt(s) : Value::String(b64encode(s));
		return Value::String(s);
	}
	default: return Value::None();
	}
}

Value messageToDict(const gp::Message &m, bool defaults, int depth, int maxDepth, const std::string &fn, int l, int c);

const gp::Message &messageAt(const Acc &a) { return a.idx >= 0 ? a.r->GetRepeatedMessage(*a.m, a.f, a.idx) : a.r->GetMessage(*a.m, a.f); }

std::string entryKeyText(const gp::Message &e, const gp::FieldDescriptor *kf) {
	const gp::Reflection *r = e.GetReflection();
	switch (kf->cpp_type()) {
	case CT::CPPTYPE_STRING: return r->GetString(e, kf);
	case CT::CPPTYPE_INT32: return std::to_string(r->GetInt32(e, kf));
	case CT::CPPTYPE_INT64: return std::to_string(r->GetInt64(e, kf));
	case CT::CPPTYPE_UINT32: return std::to_string(r->GetUInt32(e, kf));
	case CT::CPPTYPE_UINT64: return std::to_string(r->GetUInt64(e, kf));
	default: return r->GetBool(e, kf) ? "true" : "false";
	}
}

// the value of a whole field: a scalar, a message as a dict, a list, a map as a dict (keys as text)
Value fieldValue(const gp::Message &m, const gp::FieldDescriptor *f, bool defaults, int depth, int maxDepth, const std::string &fn, int l, int c) {
	const gp::Reflection *r = m.GetReflection();
	gp::Message *mm = const_cast<gp::Message *>(&m);
	if (depth > maxDepth)
		throw ValueError(fn + ": the message is nested deeper than the limit of " + std::to_string(maxDepth), l, c);
	auto one = [&](const Acc &a) {
		if (a.vf->cpp_type() == CT::CPPTYPE_MESSAGE)
			return messageToDict(messageAt(a), defaults, depth + 1, maxDepth, fn, l, c);
		return readScalar(a, false);
	};
	if (f->is_map()) {
		ValueMap out;
		const gp::FieldDescriptor *kf = f->message_type()->map_key(), *vf = f->message_type()->map_value();
		for (int i = 0; i < r->FieldSize(m, f); i++) {
			const gp::Message &e = r->GetRepeatedMessage(m, f, i);
			Acc a{e.GetReflection(), const_cast<gp::Message *>(&e), vf, vf, -1};
			out[Value::String(entryKeyText(e, kf))] = one(a);
		}
		(void)kf;
		// sorted by key text so that the result does not depend on hash order
		std::vector<std::pair<Value, Value>> items(out.begin(), out.end());
		std::sort(items.begin(), items.end(), [](const auto &x, const auto &y) { return x.first.asString() < y.first.asString(); });
		ValueMap sorted;
		for (auto &kv : items)
			sorted[kv.first] = kv.second;
		return Value::Dict(sorted);
	}
	if (f->is_repeated()) {
		std::vector<Value> out;
		int n = r->FieldSize(m, f);
		for (int i = 0; i < n; i++)
			out.push_back(one(Acc{r, mm, f, f, i}));
		return Value::List(out);
	}
	return one(Acc{r, mm, f, f, -1});
}

Value messageToDict(const gp::Message &m, bool defaults, int depth, int maxDepth, const std::string &fn, int l, int c) {
	const gp::Descriptor *d = m.GetDescriptor();
	const gp::Reflection *r = m.GetReflection();
	ValueMap out;
	if (!defaults) {
		std::vector<const gp::FieldDescriptor *> fs;
		r->ListFields(m, &fs);
		for (auto *f : fs)
			out[Value::String(std::string(f->name()))] = fieldValue(m, f, defaults, depth, maxDepth, fn, l, c);
	} else {
		for (int i = 0; i < d->field_count(); i++) {
			const gp::FieldDescriptor *f = d->field(i);
			if (f->real_containing_oneof() && !r->HasField(m, f))
				continue;
			if (!f->is_repeated() && f->cpp_type() == CT::CPPTYPE_MESSAGE && !r->HasField(m, f))
				out[Value::String(std::string(f->name()))] = Value::None();
			else
				out[Value::String(std::string(f->name()))] = fieldValue(m, f, defaults, depth, maxDepth, fn, l, c);
		}
	}
	return Value::Dict(out);
}

// ---- writing

void assignMessage(gp::Message *dst, const Value &v, const std::string &path, int depth, int maxDepth, const std::string &fn, int l, int c);

void writeScalar(const Acc &a, const Value &v, const std::string &path, int depth, int maxDepth, const std::string &fn, int l, int c) {
	std::string what = fn + ": field '" + path + "' (" + cppKind(a.vf) + ")";
	(void)depth;
	(void)maxDepth;
	switch (a.vf->cpp_type()) {
	case CT::CPPTYPE_INT32: {
		int128 x = integerOf(v, what, l, c);
		if (x < INT32_MIN || x > INT32_MAX)
			throw OverflowError(what + ": " + valueToString(v) + " is out of range -2147483648 to 2147483647", l, c);
		int32_t n = (int32_t)x;
		if (a.idx == -2) a.r->AddInt32(a.m, a.f, n); else if (a.idx >= 0) a.r->SetRepeatedInt32(a.m, a.f, a.idx, n); else a.r->SetInt32(a.m, a.f, n);
		return;
	}
	case CT::CPPTYPE_INT64: {
		int128 x = integerOf(v, what, l, c);
		if (x < LLONG_MIN || x > LLONG_MAX)
			throw OverflowError(what + ": " + valueToString(v) + " is out of range -9223372036854775808 to 9223372036854775807", l, c);
		int64_t n = (int64_t)x;
		if (a.idx == -2) a.r->AddInt64(a.m, a.f, n); else if (a.idx >= 0) a.r->SetRepeatedInt64(a.m, a.f, a.idx, n); else a.r->SetInt64(a.m, a.f, n);
		return;
	}
	case CT::CPPTYPE_UINT32: {
		int128 x = integerOf(v, what, l, c);
		if (x < 0 || x > UINT32_MAX)
			throw OverflowError(what + ": " + valueToString(v) + " is out of range 0 to 4294967295", l, c);
		uint32_t n = (uint32_t)x;
		if (a.idx == -2) a.r->AddUInt32(a.m, a.f, n); else if (a.idx >= 0) a.r->SetRepeatedUInt32(a.m, a.f, a.idx, n); else a.r->SetUInt32(a.m, a.f, n);
		return;
	}
	case CT::CPPTYPE_UINT64: {
		int128 x = integerOf(v, what, l, c);
		if (x < 0 || x > (int128)ULLONG_MAX)
			throw OverflowError(what + ": " + valueToString(v) + " is out of range 0 to 18446744073709551615", l, c);
		uint64_t n = (uint64_t)x;
		if (a.idx == -2) a.r->AddUInt64(a.m, a.f, n); else if (a.idx >= 0) a.r->SetRepeatedUInt64(a.m, a.f, a.idx, n); else a.r->SetUInt64(a.m, a.f, n);
		return;
	}
	case CT::CPPTYPE_DOUBLE:
	case CT::CPPTYPE_FLOAT: {
		if (v.type != ValueType::INT && v.type != ValueType::FLOAT)
			throw TypeError(what + " expects a number, got " + kindName(v), l, c);
		double d = v.type == ValueType::INT ? (double)v.asInt() : v.asFloat();
		if (a.vf->cpp_type() == CT::CPPTYPE_FLOAT) {
			if (std::isfinite(d) && std::fabs(d) > 3.4028234663852886e38)
				throw OverflowError(what + ": " + valueToString(v) + " is too large for a 32-bit float", l, c);
			float n = (float)d;
			if (a.idx == -2) a.r->AddFloat(a.m, a.f, n); else if (a.idx >= 0) a.r->SetRepeatedFloat(a.m, a.f, a.idx, n); else a.r->SetFloat(a.m, a.f, n);
		} else {
			if (a.idx == -2) a.r->AddDouble(a.m, a.f, d); else if (a.idx >= 0) a.r->SetRepeatedDouble(a.m, a.f, a.idx, d); else a.r->SetDouble(a.m, a.f, d);
		}
		return;
	}
	case CT::CPPTYPE_BOOL: {
		if (v.type != ValueType::BOOL)
			throw TypeError(what + " expects a bool, got " + kindName(v), l, c);
		bool n = v.asBool();
		if (a.idx == -2) a.r->AddBool(a.m, a.f, n); else if (a.idx >= 0) a.r->SetRepeatedBool(a.m, a.f, a.idx, n); else a.r->SetBool(a.m, a.f, n);
		return;
	}
	case CT::CPPTYPE_ENUM: {
		const gp::EnumDescriptor *e = a.vf->enum_type();
		int n;
		if (v.type == ValueType::STRING) {
			const gp::EnumValueDescriptor *ev = e->FindValueByName(v.asString());
			if (!ev) {
				std::string names;
				for (int i = 0; i < e->value_count(); i++)
					names += (i ? ", " : "") + std::string(e->value(i)->name());
				throw ValueError(what + ": enum " + std::string(e->full_name()) + " has no value named '" + v.asString() + "' (values: " + names + ")", l, c);
			}
			n = ev->number();
		} else if (v.type == ValueType::INT) {
			if (!e->FindValueByNumber((int)v.asInt()) || v.asInt() < INT32_MIN || v.asInt() > INT32_MAX)
				throw ValueError(what + ": enum " + std::string(e->full_name()) + " has no value with the number " + std::to_string(v.asInt()), l, c);
			n = (int)v.asInt();
		} else
			throw TypeError(what + " expects an enum name (str) or number (int), got " + kindName(v), l, c);
		if (a.idx == -2) a.r->AddEnumValue(a.m, a.f, n); else if (a.idx >= 0) a.r->SetRepeatedEnumValue(a.m, a.f, a.idx, n); else a.r->SetEnumValue(a.m, a.f, n);
		return;
	}
	case CT::CPPTYPE_STRING: {
		std::string s;
		if (a.vf->type() == CT::TYPE_BYTES) {
			if (v.type == ValueType::BYTES)
				s = bytesOf(v, what, l, c);
			else if (v.type == ValueType::STRING) {
				if (!b64decode(v.asString(), s))
					throw ValueError(what + ": the text is not valid base64 (a bytes field is given as bytes, or as base64 text)", l, c);
			} else
				throw TypeError(what + " expects bytes (or base64 text), got " + kindName(v), l, c);
		} else {
			if (v.type != ValueType::STRING)
				throw TypeError(what + " expects a str, got " + kindName(v), l, c);
			s = v.asString();
			if (!validUtf8(s))
				throw ValueError(what + ": the text is not valid UTF-8", l, c);
		}
		if (a.idx == -2) a.r->AddString(a.m, a.f, s); else if (a.idx >= 0) a.r->SetRepeatedString(a.m, a.f, a.idx, s); else a.r->SetString(a.m, a.f, s);
		return;
	}
	default: throw TypeError(what + ": not a scalar field", l, c);
	}
}

gp::Message *messageSlot(const Acc &a) {
	return a.idx == -2 ? a.r->AddMessage(a.m, a.f) : a.idx >= 0 ? a.r->MutableRepeatedMessage(a.m, a.f, a.idx) : a.r->MutableMessage(a.m, a.f);
}

Acc accOf(const Target &t) {
	const gp::Reflection *r = t.parent->GetReflection();
	if (t.kind == Target::MAP_ELEM) {
		gp::Message *e = r->MutableRepeatedMessage(t.parent, t.f, t.idx);
		const gp::FieldDescriptor *vf = t.f->message_type()->map_value();
		return Acc{e->GetReflection(), e, vf, vf, -1};
	}
	return Acc{r, t.parent, t.f, t.f, t.kind == Target::ELEM ? t.idx : -1};
}

void assignOne(const Acc &a, const Value &v, const std::string &path, int depth, int maxDepth, const std::string &fn, int l, int c) {
	if (a.vf->cpp_type() == CT::CPPTYPE_MESSAGE) {
		if (v.type != ValueType::DICT)
			throw TypeError(fn + ": field '" + path + "' (" + cppKind(a.vf) + ") expects a dict, got " + kindName(v), l, c);
		assignMessage(messageSlot(a), v, path, depth + 1, maxDepth, fn, l, c);
	} else
		writeScalar(a, v, path, depth, maxDepth, fn, l, c);
}

void assignField(gp::Message *m, const gp::FieldDescriptor *f, const Value &v, const std::string &path, int depth, int maxDepth, const std::string &fn, int l, int c) {
	const gp::Reflection *r = m->GetReflection();
	if (depth > maxDepth)
		throw ValueError(fn + ": the data is nested deeper than the limit of " + std::to_string(maxDepth), l, c);
	if (v.type == ValueType::NONE) {
		r->ClearField(m, f);
		return;
	}
	if (f->is_map()) {
		if (v.type != ValueType::DICT)
			throw TypeError(fn + ": field '" + path + "' (" + typeText(f) + ") expects a dict, got " + kindName(v), l, c);
		r->ClearField(m, f);
		const gp::FieldDescriptor *kf = f->message_type()->map_key(), *vf = f->message_type()->map_value();
		for (const auto &kv : static_cast<DictObject *>(v.ref.get())->items) {
			if (kv.first.type != ValueType::STRING)
				throw TypeError(fn + ": field '" + path + "': map keys are text in a dict", l, c);
			const std::string keyText = kv.first.asString();
			MapKeyV key = mapKeyFrom(kf, keyText, false, fn + ": field '" + path + "'", l, c);
			gp::Message *e = r->AddMessage(m, f);
			setEntryKey(e, kf, key);
			assignOne(Acc{e->GetReflection(), e, vf, vf, -1}, kv.second, path + "[" + keyText + "]", depth, maxDepth, fn, l, c);
		}
		return;
	}
	if (f->is_repeated()) {
		if (v.type != ValueType::LIST)
			throw TypeError(fn + ": field '" + path + "' (" + typeText(f) + ") expects a list, got " + kindName(v), l, c);
		r->ClearField(m, f);
		int i = 0;
		for (const auto &e : static_cast<ListObject *>(v.ref.get())->elements)
			assignOne(Acc{r, m, f, f, -2}, e, path + "[" + std::to_string(i++) + "]", depth, maxDepth, fn, l, c);
		return;
	}
	assignOne(Acc{r, m, f, f, -1}, v, path, depth, maxDepth, fn, l, c);
}

void assignMessage(gp::Message *dst, const Value &v, const std::string &path, int depth, int maxDepth, const std::string &fn, int l, int c) {
	const gp::Descriptor *d = dst->GetDescriptor();
	std::set<int> oneofs;
	for (const auto &kv : static_cast<DictObject *>(v.ref.get())->items) {
		if (kv.first.type != ValueType::STRING)
			throw TypeError(fn + ": the keys of a message dict are field names (str)", l, c);
		const gp::FieldDescriptor *f = findField(d, kv.first.asString(), fn + (path.empty() ? "" : " (in '" + path + "')"), l, c);
		if (f->real_containing_oneof() && kv.second.type != ValueType::NONE && !oneofs.insert(f->real_containing_oneof()->index()).second)
			throw ValueError(fn + ": two fields of the oneof '" + std::string(f->real_containing_oneof()->name()) + "' are given" + (path.empty() ? "" : " in '" + path + "'"), l, c);
		assignField(dst, f, kv.second, path.empty() ? std::string(f->name()) : path + "." + std::string(f->name()), depth, maxDepth, fn, l, c);
	}
}

// ---------------------------------------------------------------- input and output

int jsonDepth(const std::string &s) {
	int depth = 0, max = 0;
	bool str = false;
	for (size_t i = 0; i < s.size(); i++) {
		char ch = s[i];
		if (str) {
			if (ch == '\\')
				i++;
			else if (ch == '"')
				str = false;
		} else if (ch == '"')
			str = true;
		else if (ch == '{' || ch == '[')
			max = std::max(max, ++depth);
		else if (ch == '}' || ch == ']')
			depth--;
	}
	return max;
}

struct TextErrors : gp::TextFormat::Finder, gp::io::ErrorCollector {
	std::vector<std::string> list;
	void RecordError(int line, gp::io::ColumnNumber col, absl::string_view msg) override { list.push_back(std::to_string(line + 1) + ":" + std::to_string(col + 1) + ": " + std::string(msg)); }
};

// protobuf's JSON errors carry random runs of spaces on purpose (so nobody parses them): one space is enough
std::string calm(std::string_view m) {
	std::string o;
	for (char ch : m) {
		if (ch == ' ' && (o.empty() || o.back() == ' '))
			continue;
		o += ch;
	}
	while (!o.empty() && o.back() == ' ')
		o.pop_back();
	return o;
}

void checkSize(const PoolH &p, size_t n, const std::string &fn, int l, int c) {
	if ((long long)n > p.maxBytes)
		throw ValueError(fn + ": the input has " + std::to_string(n) + " bytes, the limit is " + std::to_string(p.maxBytes) + " (Pool.set_limits)", l, c);
}

void requireComplete(const gp::Message &m, const std::string &fn, int l, int c) {
	if (m.IsInitialized())
		return;
	std::vector<std::string> missing;
	m.FindInitializationErrors(&missing);
	std::string o;
	for (size_t i = 0; i < missing.size() && i < 6; i++)
		o += (i ? ", " : "") + missing[i];
	throw ValueError(fn + ": " + std::string(m.GetDescriptor()->full_name()) + " is missing required fields: " + o, l, c);
}

void mergeBytes(PoolH &p, gp::Message *m, const std::string &data, const std::string &fn, int l, int c) {
	checkSize(p, data.size(), fn, l, c);
	gp::io::CodedInputStream in(reinterpret_cast<const uint8_t *>(data.data()), (int)data.size());
	in.SetRecursionLimit(p.maxDepth);
	if (!m->MergePartialFromCodedStream(&in) || !in.ConsumedEntireMessage())
		throw ValueError(fn + ": the bytes are not a valid " + std::string(m->GetDescriptor()->full_name()) + " (malformed, truncated, or nested deeper than " + std::to_string(p.maxDepth) + ")", l, c);
	requireComplete(*m, fn, l, c);
}

// The message given to set_message, add_message or merge_from. A message can be given to itself: protobuf aborts then (its copy may not lie inside the source), so a copy is the source.
struct Source {
	std::unique_ptr<gp::Message> own;
	const gp::Message *m;
	Source(const gp::Message &given, const gp::Message &target) : m(&given) {
		if (&given != &target) return;
		own.reset(given.New());
		own->CopyFrom(given);
		m = own.get();
	}
};

void mergeJson(PoolH &p, gp::Message *m, const std::string &text, bool ignoreUnknown, const std::string &fn, int l, int c) {
	checkSize(p, text.size(), fn, l, c);
	if (jsonDepth(text) > p.maxDepth)
		throw ValueError(fn + ": the JSON is nested deeper than the limit of " + std::to_string(p.maxDepth) + " (Pool.set_limits)", l, c);
	gp::json::ParseOptions o;
	o.ignore_unknown_fields = ignoreUnknown;
	std::unique_ptr<gp::Message> tmp(m->New());
	absl::Status st = gp::json::JsonStringToMessage(text, tmp.get(), o);
	if (!st.ok())
		throw ValueError(fn + ": cannot read JSON as " + std::string(m->GetDescriptor()->full_name()) + ": " + calm(st.message()), l, c);
	m->MergeFrom(*tmp);
	requireComplete(*m, fn, l, c);
}

void sameType(const gp::Message &a, const gp::Message &b, const std::string &fn, int l, int c) {
	if (a.GetDescriptor() != b.GetDescriptor())
		throw TypeError(fn + ": the messages are of different types (" + std::string(a.GetDescriptor()->full_name()) + " and " + std::string(b.GetDescriptor()->full_name()) + (std::string(a.GetDescriptor()->full_name()) == std::string(b.GetDescriptor()->full_name()) ? ", from different pools" : "") + ")", l, c);
}

// ---------------------------------------------------------------- loading

void forceBuild(PoolH &p, const std::string &name, const std::string &fn, int l, int c) {
	p.errors.list.clear();
	const gp::FileDescriptor *fd = p.pool->FindFileByName(name);
	if (!fd) {
		std::string why = p.errors.text();
		if (why.empty())
			why = name + ": " + (p.tree.lastError.empty() ? "cannot be loaded" : p.tree.lastError);
		throw ValueError(fn + ": " + why, l, c);
	}
}

void collectMessages(const gp::Descriptor *d, std::vector<std::string> &out) {
	if (d->options().map_entry())
		return;
	out.push_back(std::string(d->full_name()));
	for (int i = 0; i < d->nested_type_count(); i++)
		collectMessages(d->nested_type(i), out);
}
void collectEnums(const gp::Descriptor *d, std::vector<std::string> &out) {
	for (int i = 0; i < d->enum_type_count(); i++)
		out.push_back(std::string(d->enum_type(i)->full_name()));
	for (int i = 0; i < d->nested_type_count(); i++)
		collectEnums(d->nested_type(i), out);
}
Value strList(const std::vector<std::string> &v) {
	std::vector<Value> o;
	for (const auto &s : v)
		o.push_back(Value::String(s));
	return Value::List(o);
}

void addDeps(const gp::FileDescriptor *f, std::set<const gp::FileDescriptor *> &seen, std::vector<const gp::FileDescriptor *> &order) {
	if (!seen.insert(f).second)
		return;
	for (int i = 0; i < f->dependency_count(); i++)
		addDeps(f->dependency(i), seen, order);
	order.push_back(f);
}

} // namespace

#define ANY_PATH {"path", "str"}

extern "C" void YlangLoadModule(std::shared_ptr<Env> env, const std::vector<std::string> &symbols) {
	Module m(env, symbols, "Protobuf", "Protocol Buffers without generated code: a Pool of .proto definitions and dynamic Message objects.");
	m.version("0.1.1");

	m.enumeration("FieldKind", "The declared type of a field (Message.field_kind): the numbers of FieldDescriptorProto.Type.", {{"DOUBLE", 1}, {"FLOAT", 2}, {"INT64", 3}, {"UINT64", 4}, {"INT32", 5}, {"FIXED64", 6}, {"FIXED32", 7}, {"BOOL", 8}, {"STRING", 9}, {"GROUP", 10}, {"MESSAGE", 11}, {"BYTES", 12}, {"UINT32", 13}, {"ENUM", 14}, {"SFIXED32", 15}, {"SFIXED64", 16}, {"SINT32", 17}, {"SINT64", 18}});
	m.value("DEFAULT_MAX_BYTES", Value::Int(DEFAULT_MAX_BYTES), "int", "The default size limit of an input (64 MiB); Pool.set_limits changes it.");
	m.value("DEFAULT_MAX_DEPTH", Value::Int(DEFAULT_MAX_DEPTH), "int", "The default nesting limit of an input (100); Pool.set_limits changes it.");

	Class &P = m.cls("Pool", "A set of message and enum definitions loaded at run time. Messages made from it keep it alive. Not shared between pools: a message of one pool does not mix with another's.");
	Class &M = m.cls("Message", "A message of a type from a Pool. Fields are reached by path: 'name', 'inner.value', 'items[2].name', 'labels[\"key\"]' (a map key; quote a text key). It keeps its Pool alive.");
	gMsg = &M;

	// ------------------------------------------------------------ Pool
	P.resource(dropRef<PoolH>);
	P.ctor({}, "An empty pool. The well-known types (google/protobuf/timestamp.proto, ...) can always be imported.", [](Args &) -> void * { return newRef(std::make_shared<PoolH>()); });
	P.method("load_text", {{"name", "str"}, {"proto", "str"}}, "None", "Compile proto text as the file `name` (e.g. 'shop.proto'). Other files of this pool can be imported by their names. Errors raise ValueError with file, line and column.", [](Args &a) {
		PoolH &p = ref<PoolH>(a);
		const std::string fn = "Protobuf.Pool.load_text", name = a.s(0);
		if (name.empty() || name[0] == '/' || name.find("..") != std::string::npos)
			throw ValueError(fn + ": the file name must be relative and without '..'", a.line, a.col);
		if (p.known(name) || p.tree.mem.count(name))
			throw ValueError(fn + ": the file '" + name + "' is already loaded", a.line, a.col);
		checkSize(p, a.s(1).size(), fn, a.line, a.col);
		p.tree.mem[name] = a.s(1);
		try {
			forceBuild(p, name, fn, a.line, a.col);
		} catch (...) {
			p.tree.mem.erase(name);
			throw;
		}
		p.files.push_back(name);
		return Value::None();
	});
	P.method("load_file", {{"path", "str"}, {"include_dirs?", "list[str]"}}, "None", "Compile a .proto file. Its imports are looked up in include_dirs (the file's own folder when none are given). Errors raise ValueError with file, line and column; a missing file raises FileNotFoundError.", [](Args &a) {
		PoolH &p = ref<PoolH>(a);
		const std::string fn = "Protobuf.Pool.load_file";
		namespace fs = std::filesystem;
		fs::path file(a.s(0));
		std::error_code ec;
		if (!fs::is_regular_file(file, ec))
			throw FileNotFoundError(fn + ": no such file '" + a.s(0) + "'", a.line, a.col);
		std::vector<std::string> dirs;
		if (a.has(1))
			for (const auto &e : static_cast<ListObject *>(a.v(1).ref.get())->elements)
				dirs.push_back(e.asString());
		if (dirs.empty())
			dirs.push_back(file.has_parent_path() ? file.parent_path().string() : ".");
		std::string name;
		for (const auto &d : dirs) {
			fs::path rel = fs::weakly_canonical(file, ec).lexically_relative(fs::weakly_canonical(d, ec));
			if (!rel.empty() && *rel.begin() != "..") {
				name = rel.generic_string();
				break;
			}
		}
		if (name.empty())
			throw ValueError(fn + ": '" + a.s(0) + "' is not inside any of the include folders", a.line, a.col);
		for (const auto &d : dirs)
			if (std::find(p.tree.dirs.begin(), p.tree.dirs.end(), d) == p.tree.dirs.end())
				p.tree.dirs.push_back(d);
		if (p.known(name))
			return Value::None();
		forceBuild(p, name, fn, a.line, a.col);
		p.files.push_back(name);
		return Value::None();
	});
	P.method("load_descriptor_set", {{"data", "bytes"}}, "None", "Load a serialized FileDescriptorSet (protoc --descriptor_set_out, or Pool.descriptor_set()).", [](Args &a) {
		PoolH &p = ref<PoolH>(a);
		const std::string fn = "Protobuf.Pool.load_descriptor_set";
		std::string data = bytesOf(a.v(0), fn, a.line, a.col);
		checkSize(p, data.size(), fn, a.line, a.col);
		gp::FileDescriptorSet set;
		gp::io::CodedInputStream in(reinterpret_cast<const uint8_t *>(data.data()), (int)data.size());
		in.SetRecursionLimit(p.maxDepth);
		if (!set.ParseFromCodedStream(&in) || !in.ConsumedEntireMessage())
			throw ValueError(fn + ": the bytes are not a FileDescriptorSet", a.line, a.col);
		auto fromGenerated = [](const std::string &n) { return gp::DescriptorPool::generated_pool()->FindFileByName(n) != nullptr; };
		for (const auto &f : set.file())
			if (!fromGenerated(f.name()) && (p.known(f.name()) || p.tree.mem.count(f.name()) || p.pool->FindFileByName(f.name()) != nullptr))
				throw ValueError(fn + ": the file '" + f.name() + "' is already loaded", a.line, a.col);
		std::vector<std::string> added;
		for (const auto &f : set.file()) {
			if (fromGenerated(f.name()))
				continue; // the well-known types are always available
			if (!p.simple.Add(f))
				throw ValueError(fn + ": cannot add the file '" + f.name() + "' (duplicate symbol names?)", a.line, a.col);
			added.push_back(f.name());
		}
		for (const auto &n : added) {
			forceBuild(p, n, fn, a.line, a.col);
			p.files.push_back(n);
		}
		return Value::None();
	});
	P.method("descriptor_set", {}, "bytes", "The loaded files, with the files they import, as a serialized FileDescriptorSet.", [](Args &a) {
		PoolH &p = ref<PoolH>(a);
		std::set<const gp::FileDescriptor *> seen;
		std::vector<const gp::FileDescriptor *> order;
		for (const auto &n : p.files)
			if (auto *f = p.pool->FindFileByName(n))
				addDeps(f, seen, order);
		gp::FileDescriptorSet set;
		for (auto *f : order)
			f->CopyTo(set.add_file());
		std::string out;
		(void)set.SerializeToString(&out);
		return bytesBuilt(out);
	});
	P.method("set_limits", {{"max_bytes", "int"}, {"max_depth", "int"}}, "None", "Limits for untrusted input: the largest input in bytes (binary, JSON, text, proto files and descriptor sets) and the deepest nesting (binary and JSON input, from_dict data).", [](Args &a) {
		PoolH &p = ref<PoolH>(a);
		if (a.i(0) < 1 || a.i(0) > 0x7fffffffll || a.i(1) < 1 || a.i(1) > 1000)
			throw ValueError("Protobuf.Pool.set_limits: max_bytes must be 1 to 2147483647 and max_depth 1 to 1000", a.line, a.col);
		p.maxBytes = a.i(0);
		p.tree.maxBytes = a.i(0);
		p.maxDepth = (int)a.i(1);
		return Value::None();
	});
	P.method("limits", {}, "tuple[int, int]", "(max_bytes, max_depth).", [](Args &a) {
		PoolH &p = ref<PoolH>(a);
		return Value::Tuple({Value::Int(p.maxBytes), Value::Int(p.maxDepth)});
	});
	P.method("file_names", {}, "list[str]", "The files loaded into this pool, in order.", [](Args &a) { return strList(ref<PoolH>(a).files); });
	P.method("message_names", {}, "list[str]", "The full names of the message types defined by the loaded files (nested ones included), in file order.", [](Args &a) {
		PoolH &p = ref<PoolH>(a);
		std::vector<std::string> out;
		for (const auto &n : p.files)
			if (auto *f = p.pool->FindFileByName(n))
				for (int i = 0; i < f->message_type_count(); i++)
					collectMessages(f->message_type(i), out);
		return strList(out);
	});
	P.method("enum_names", {}, "list[str]", "The full names of the enum types defined by the loaded files.", [](Args &a) {
		PoolH &p = ref<PoolH>(a);
		std::vector<std::string> out;
		for (const auto &n : p.files)
			if (auto *f = p.pool->FindFileByName(n)) {
				for (int i = 0; i < f->enum_type_count(); i++)
					out.push_back(std::string(f->enum_type(i)->full_name()));
				for (int i = 0; i < f->message_type_count(); i++)
					collectEnums(f->message_type(i), out);
			}
		return strList(out);
	});
	P.method("has_message", {{"name", "str"}}, "bool", "True when the pool has this message type (full name, e.g. 'shop.Order').", [](Args &a) {
		PoolH &p = ref<PoolH>(a);
		bool r = p.pool->FindMessageTypeByName(a.s(0)) != nullptr;
		p.errors.list.clear();
		return Value::Bool(r);
	});
	P.method("describe", {{"name", "str"}}, "str", "The definition of a message or enum type as proto text.", [](Args &a) {
		PoolH &p = ref<PoolH>(a);
		if (auto *d = p.pool->FindMessageTypeByName(a.s(0)))
			return Value::String(d->DebugString());
		if (auto *e = p.pool->FindEnumTypeByName(a.s(0)))
			return Value::String(e->DebugString());
		p.errors.list.clear();
		throw KeyError("Protobuf.Pool.describe: no message or enum type '" + a.s(0) + "'", a.line, a.col);
	});
	P.method("enum_values", {{"name", "str"}}, "dict[str, int]", "The names and numbers of an enum type.", [](Args &a) {
		PoolH &p = ref<PoolH>(a);
		auto *e = p.pool->FindEnumTypeByName(a.s(0));
		p.errors.list.clear();
		if (!e)
			throw KeyError("Protobuf.Pool.enum_values: no enum type '" + a.s(0) + "'", a.line, a.col);
		ValueMap out;
		for (int i = 0; i < e->value_count(); i++)
			out[Value::String(std::string(e->value(i)->name()))] = Value::Int(e->value(i)->number());
		return Value::Dict(out);
	});
	P.method("new_message", {{"name", "str"}}, "Message", "An empty message of the type with this full name.", [](Args &a) {
		PoolP pp = *a.handle<PoolP>();
		return wrap(pp, newMessage(*pp, findMessage(*pp, a.s(0), "Protobuf.Pool.new_message", a.line, a.col)));
	});
	P.method("parse", {{"name", "str"}, {"data", "bytes"}}, "Message", "Read serialized bytes as a message of this type. Raises ValueError for bytes that are malformed, too large or too deep (set_limits), or that miss a required field.", [](Args &a) {
		PoolP pp = *a.handle<PoolP>();
		const std::string fn = "Protobuf.Pool.parse";
		auto msg = newMessage(*pp, findMessage(*pp, a.s(0), fn, a.line, a.col));
		mergeBytes(*pp, msg.get(), bytesOf(a.v(1), fn, a.line, a.col), fn, a.line, a.col);
		return wrap(pp, std::move(msg));
	});
	P.method("parse_json", {{"name", "str"}, {"text", "str"}, {"ignore_unknown?", "bool"}}, "Message", "Read protobuf JSON (field names or their lowerCamelCase json names) as a message of this type. An unknown field raises ValueError unless ignore_unknown is true.", [](Args &a) {
		PoolP pp = *a.handle<PoolP>();
		const std::string fn = "Protobuf.Pool.parse_json";
		auto msg = newMessage(*pp, findMessage(*pp, a.s(0), fn, a.line, a.col));
		mergeJson(*pp, msg.get(), a.s(1), a.has(2) && a.b(2), fn, a.line, a.col);
		return wrap(pp, std::move(msg));
	});
	P.method("parse_text", {{"name", "str"}, {"text", "str"}}, "Message", "Read the protobuf text format as a message of this type. Errors raise ValueError with line and column.", [](Args &a) {
		PoolP pp = *a.handle<PoolP>();
		const std::string fn = "Protobuf.Pool.parse_text";
		auto msg = newMessage(*pp, findMessage(*pp, a.s(0), fn, a.line, a.col));
		checkSize(*pp, a.s(1).size(), fn, a.line, a.col);
		TextErrors errs;
		gp::TextFormat::Parser parser;
		parser.RecordErrorsTo(&errs);
		parser.SetRecursionLimit(pp->maxDepth);
		if (!parser.ParseFromString(a.s(1), msg.get()))
			throw ValueError(fn + ": " + (errs.list.empty() ? "the text is not a valid " + std::string(msg->GetDescriptor()->full_name()) : errs.list[0]), a.line, a.col);
		requireComplete(*msg, fn, a.line, a.col);
		return wrap(pp, std::move(msg));
	});
	P.method("from_dict", {{"name", "str"}, {"data", "json"}}, "Message", "Build a message from a dict: keys are field names, values ints, floats, bools, strs (an enum by name or number; bytes as base64 text), lists for repeated fields, dicts for messages and maps (map keys as text). None clears a field. Raises KeyError for an unknown field, TypeError for a wrong kind, OverflowError for a number out of range.", [](Args &a) {
		PoolP pp = *a.handle<PoolP>();
		const std::string fn = "Protobuf.Pool.from_dict";
		auto msg = newMessage(*pp, findMessage(*pp, a.s(0), fn, a.line, a.col));
		if (a.v(1).type != ValueType::DICT)
			throw TypeError(fn + ": data must be a dict, got " + kindName(a.v(1)), a.line, a.col);
		assignMessage(msg.get(), a.v(1), "", 0, pp->maxDepth, fn, a.line, a.col);
		requireComplete(*msg, fn, a.line, a.col);
		return wrap(pp, std::move(msg));
	});
	m.fn("compile", {{"proto", "str"}, {"name?", "str"}}, "Pool", "A new Pool with one file of proto text (named `name`, default 'schema.proto').", [&P](Args &a) {
		auto pp = std::make_shared<PoolH>();
		const std::string fn = "Protobuf.compile", name = a.has(1) ? a.s(1) : "schema.proto";
		if (name.empty() || name[0] == '/' || name.find("..") != std::string::npos)
			throw ValueError(fn + ": the file name must be relative and without '..'", a.line, a.col);
		checkSize(*pp, a.s(0).size(), fn, a.line, a.col);
		pp->tree.mem[name] = a.s(0);
		forceBuild(*pp, name, fn, a.line, a.col);
		pp->files.push_back(name);
		return P.make(newRef(pp));
	});

	// ------------------------------------------------------------ Message
	M.resource(dropRef<MsgH>);
	M.ctor({}, "A Message comes from Pool.new_message(name), Pool.parse(...), Pool.from_dict(...) or Protobuf-typed getters.", [](Args &a) -> void * { throw TypeError("Protobuf.Message: use Pool.new_message(name)", a.line, a.col); });
	auto msgOf = [](Args &a) -> MsgH & { return ref<MsgH>(a); };
	M.method("full_name", {}, "str", "The full name of the message type.", [msgOf](Args &a) { return Value::String(std::string(msgOf(a).m->GetDescriptor()->full_name())); });
	M.method("fields", {}, "list[str]", "The names of the fields of this message type, in declaration order.", [msgOf](Args &a) {
		const gp::Descriptor *d = msgOf(a).m->GetDescriptor();
		std::vector<std::string> out;
		for (int i = 0; i < d->field_count(); i++)
			out.push_back(std::string(d->field(i)->name()));
		return strList(out);
	});
	M.method("set_fields", {}, "list[str]", "The names of the fields that are set (a field with no presence counts when it is not its default), in field-number order.", [msgOf](Args &a) {
		MsgH &h = msgOf(a);
		std::vector<const gp::FieldDescriptor *> fs;
		h.m->GetReflection()->ListFields(*h.m, &fs);
		std::vector<std::string> out;
		for (auto *f : fs)
			out.push_back(std::string(f->name()));
		return strList(out);
	});
	M.method("field_type", {ANY_PATH}, "str", "The declared type of the field at path as text: 'int32', 'repeated string', 'map<string, int32>', 'shop.Item', ... (for an element 'items[0]' the type of the element).", [msgOf](Args &a) {
		Target t = locate(msgOf(a).m.get(), a.s(0), false, "Protobuf.Message.field_type", a.line, a.col);
		bool elem = t.kind == Target::ELEM || t.kind == Target::MAP_ELEM;
		return Value::String(elem ? cppKind(t.vf()) : typeText(t.f));
	});
	M.method("field_kind", {ANY_PATH}, "int", "The FieldKind of the field at path (of the element for 'items[0]' or a map value).", [msgOf](Args &a) {
		Target t = locate(msgOf(a).m.get(), a.s(0), false, "Protobuf.Message.field_kind", a.line, a.col);
		return Value::Int((int)t.vf()->type());
	});
	M.method("is_repeated", {ANY_PATH}, "bool", "True when the path names a whole repeated field (a map counts as repeated).", [msgOf](Args &a) {
		Target t = locate(msgOf(a).m.get(), a.s(0), false, "Protobuf.Message.is_repeated", a.line, a.col);
		return Value::Bool(t.kind == Target::WHOLE_REP || t.kind == Target::WHOLE_MAP);
	});
	M.method("is_map", {ANY_PATH}, "bool", "True when the path names a whole map field.", [msgOf](Args &a) {
		Target t = locate(msgOf(a).m.get(), a.s(0), false, "Protobuf.Message.is_map", a.line, a.col);
		return Value::Bool(t.kind == Target::WHOLE_MAP);
	});
	M.method("has", {ANY_PATH}, "bool", "Whether the value is set. A field with presence (message, optional, oneof member, proto2) is set once written; a plain proto3 scalar when it differs from its default; a repeated field or map when it is not empty; 'items[1]' or 'labels[\"k\"]' when that element exists. A missing message on the way gives false.", [msgOf](Args &a) {
		const std::string fn = "Protobuf.Message.has";
		std::vector<Step> steps = parsePath(a.s(0), fn, a.line, a.col);
		const gp::Message *cur = msgOf(a).m.get();
		for (size_t i = 0; i < steps.size(); i++) {
			const Step &s = steps[i];
			const gp::FieldDescriptor *f = findField(cur->GetDescriptor(), s.name, fn + " (path '" + a.s(0) + "')", a.line, a.col);
			const gp::Reflection *r = cur->GetReflection();
			std::string where = fn + ": field '" + showPath(steps, i) + "'";
			bool last = i + 1 == steps.size();
			if (f->is_map()) {
				if (!s.hasIdx) {
					if (!last)
						throw TypeError(where + " is a map: index it, e.g. " + s.name + "[key]", a.line, a.col);
					return Value::Bool(r->FieldSize(*cur, f) > 0);
				}
				MapKeyV key = mapKeyFrom(f->message_type()->map_key(), s.idx, s.quoted, where, a.line, a.col);
				int at = findEntry(*cur, f, key);
				if (at < 0)
					return Value::Bool(false);
				if (last)
					return Value::Bool(true);
				const gp::FieldDescriptor *mvf = f->message_type()->map_value();
				if (mvf->cpp_type() != CT::CPPTYPE_MESSAGE)
					throw TypeError(where + " holds " + cppKind(mvf) + ", not messages: the path cannot continue", a.line, a.col);
				const gp::Message &e = r->GetRepeatedMessage(*cur, f, at);
				if (!e.GetReflection()->HasField(e, mvf))
					return Value::Bool(false);
				cur = &e.GetReflection()->GetMessage(e, mvf);
			} else if (f->is_repeated()) {
				if (!s.hasIdx) {
					if (!last)
						throw TypeError(where + " is repeated: index it, e.g. " + s.name + "[0]", a.line, a.col);
					return Value::Bool(r->FieldSize(*cur, f) > 0);
				}
				char *end = nullptr;
				long long ix = strtoll(s.idx.c_str(), &end, 10), n = r->FieldSize(*cur, f);
				if (s.idx.empty() || *end || s.quoted)
					throw TypeError(where + ": a repeated field is indexed with an integer, got '" + s.idx + "'", a.line, a.col);
				if (ix < 0)
					ix += n;
				if (ix < 0 || ix >= n)
					return Value::Bool(false);
				if (last)
					return Value::Bool(true);
				if (f->cpp_type() != CT::CPPTYPE_MESSAGE)
					throw TypeError(where + " holds " + cppKind(f) + ", not messages: the path cannot continue", a.line, a.col);
				cur = &r->GetRepeatedMessage(*cur, f, (int)ix);
			} else {
				if (s.hasIdx)
					throw TypeError(where + " is " + typeText(f) + ", not repeated or a map: it cannot be indexed", a.line, a.col);
				if (last)
					return Value::Bool(r->HasField(*cur, f));
				if (f->cpp_type() != CT::CPPTYPE_MESSAGE)
					throw TypeError(where + " is of type " + typeText(f) + ", not a message: the path cannot continue after it", a.line, a.col);
				if (!r->HasField(*cur, f))
					return Value::Bool(false);
				cur = &r->GetMessage(*cur, f);
			}
		}
		return Value::Bool(false);
	});
	M.method("length", {ANY_PATH}, "int", "The number of elements of a repeated field or map.", [msgOf](Args &a) {
		Target t = locate(msgOf(a).m.get(), a.s(0), false, "Protobuf.Message.length", a.line, a.col);
		if (t.kind != Target::WHOLE_REP && t.kind != Target::WHOLE_MAP)
			throw TypeError("Protobuf.Message.length: field '" + t.path + "' is not a repeated field or a map", a.line, a.col);
		return Value::Int(t.parent->GetReflection()->FieldSize(*t.parent, t.f));
	});
	M.method("map_keys", {ANY_PATH}, "list[str]", "The keys of a map field as text, sorted.", [msgOf](Args &a) {
		Target t = locate(msgOf(a).m.get(), a.s(0), false, "Protobuf.Message.map_keys", a.line, a.col);
		if (t.kind != Target::WHOLE_MAP)
			throw TypeError("Protobuf.Message.map_keys: field '" + t.path + "' is not a map", a.line, a.col);
		std::vector<std::string> out;
		const gp::Reflection *r = t.parent->GetReflection();
		for (int i = 0; i < r->FieldSize(*t.parent, t.f); i++)
			out.push_back(entryKeyText(r->GetRepeatedMessage(*t.parent, t.f, i), t.f->message_type()->map_key()));
		std::sort(out.begin(), out.end());
		return strList(out);
	});
	M.method("which_oneof", {{"name", "str"}}, "str | None", "The name of the field that is set in the oneof, or None.", [msgOf](Args &a) {
		const gp::Descriptor *d = msgOf(a).m->GetDescriptor();
		const gp::OneofDescriptor *o = d->FindOneofByName(a.s(0));
		bool real = false;
		for (int i = 0; o && i < d->real_oneof_decl_count(); i++)
			real = real || d->oneof_decl(i) == o;
		if (!real) {
			std::string names;
			for (int i = 0; i < d->real_oneof_decl_count(); i++)
				names += (i ? ", " : "") + std::string(d->oneof_decl(i)->name());
			throw KeyError("Protobuf.Message.which_oneof: " + std::string(d->full_name()) + " has no oneof '" + a.s(0) + "' (oneofs: " + (names.empty() ? "none" : names) + ")", a.line, a.col);
		}
		const gp::FieldDescriptor *f = msgOf(a).m->GetReflection()->GetOneofFieldDescriptor(*msgOf(a).m, o);
		return f ? Value::String(std::string(f->name())) : Value::None();
	});
	M.method("clear_field", {ANY_PATH}, "None", "Clear a field to its default (a repeated field or map to empty). An element 'items[1]' or 'labels[\"k\"]' is removed (a map key that is not there: nothing happens).", [](Args &a) {
		MsgP h = *a.handle<MsgP>();
		Target t = locate(h->m.get(), a.s(0), false, "Protobuf.Message.clear_field", a.line, a.col);
		if (t.parent == h->pool->factory->GetPrototype(t.parent->GetDescriptor()))
			return Value::None(); // an unset message on the way: nothing to clear
		const gp::Reflection *r = t.parent->GetReflection();
		if (t.kind == Target::MAP_ELEM && t.missing)
			return Value::None();
		if (t.kind == Target::MAP_ELEM || t.kind == Target::ELEM)
			removeAt(t.parent, t.f, t.idx);
		else
			r->ClearField(t.parent, t.f);
		return Value::None();
	});
	M.method("clear", {}, "None", "Clear every field.", [msgOf](Args &a) { msgOf(a).m->Clear(); return Value::None(); });

	// reading
	auto scalarAt = [](Args &a, const std::string &fn, Target &t, Acc &acc) {
		if (t.kind == Target::WHOLE_REP || t.kind == Target::WHOLE_MAP)
			throw TypeError(fn + ": field '" + t.path + "' is " + typeText(t.f) + ": read it with get(), or one element with " + std::string(t.f->name()) + (t.kind == Target::WHOLE_MAP ? "[key]" : "[i]"), a.line, a.col);
		if (t.kind == Target::MAP_ELEM && t.missing)
			throw KeyError(fn + ": field '" + t.path + "': the map has no such key", a.line, a.col);
		acc = accOf(t);
	};
	struct G { const char *name, *ret, *doc; };
	auto defGet = [&M, msgOf, scalarAt](const G &g, std::function<bool(const gp::FieldDescriptor *)> ok, std::function<Value(const Acc &, Args &, const std::string &)> read, const char *kindWord) {
		std::string nm = g.name, fn = std::string("Protobuf.Message.") + g.name;
		M.method(nm, {ANY_PATH}, g.ret, g.doc, [=](Args &a) {
			Target t = locate(msgOf(a).m.get(), a.s(0), false, fn, a.line, a.col);
			Acc acc;
			scalarAt(a, fn, t, acc);
			if (!ok(acc.vf))
				throw TypeError(fn + ": field '" + t.path + "' is " + cppKind(acc.vf) + ", not " + kindWord, a.line, a.col);
			return read(acc, a, fn);
		});
	};
	defGet({"get_int", "int", "The value of an integer field (int32, sint32, sfixed32, int64, ..., uint32, uint64, ...). A uint64 above 9223372036854775807 raises OverflowError: use get(), which gives a bigint."},
		   [](const gp::FieldDescriptor *f) { auto c = f->cpp_type(); return c == CT::CPPTYPE_INT32 || c == CT::CPPTYPE_INT64 || c == CT::CPPTYPE_UINT32 || c == CT::CPPTYPE_UINT64; },
		   [](const Acc &acc, Args &a, const std::string &fn) {
			   Value v = readScalar(acc, true);
			   if (v.type != ValueType::INT)
				   throw OverflowError(fn + ": " + valueToString(v) + " does not fit an int (use get() for a bigint)", a.line, a.col);
			   return v;
		   }, "an integer");
	defGet({"get_float", "float", "The value of a float or double field."},
		   [](const gp::FieldDescriptor *f) { return f->cpp_type() == CT::CPPTYPE_DOUBLE || f->cpp_type() == CT::CPPTYPE_FLOAT; },
		   [](const Acc &acc, Args &, const std::string &) { return readScalar(acc, true); }, "a float or double");
	defGet({"get_bool", "bool", "The value of a bool field."}, [](const gp::FieldDescriptor *f) { return f->cpp_type() == CT::CPPTYPE_BOOL; }, [](const Acc &acc, Args &, const std::string &) { return readScalar(acc, true); }, "a bool");
	defGet({"get_str", "str", "The value of a string field."}, [](const gp::FieldDescriptor *f) { return f->type() == CT::TYPE_STRING; }, [](const Acc &acc, Args &, const std::string &) { return readScalar(acc, true); }, "a string");
	defGet({"get_bytes", "bytes", "The value of a bytes field."}, [](const gp::FieldDescriptor *f) { return f->type() == CT::TYPE_BYTES; }, [](const Acc &acc, Args &, const std::string &) { return readScalar(acc, true); }, "bytes");
	defGet({"get_enum", "str", "The name of the value of an enum field (the number as text when it is not a defined value)."}, [](const gp::FieldDescriptor *f) { return f->cpp_type() == CT::CPPTYPE_ENUM; },
		   [](const Acc &acc, Args &, const std::string &) {
			   Value v = readScalar(acc, true);
			   return v.type == ValueType::INT ? Value::String(std::to_string(v.asInt())) : v;
		   }, "an enum");
	defGet({"get_enum_number", "int", "The number of the value of an enum field."}, [](const gp::FieldDescriptor *f) { return f->cpp_type() == CT::CPPTYPE_ENUM; },
		   [](const Acc &acc, Args &, const std::string &) {
			   const gp::Message &m = *acc.m;
			   int n = acc.idx >= 0 ? acc.r->GetRepeatedEnumValue(m, acc.f, acc.idx) : acc.r->GetEnumValue(m, acc.f);
			   return Value::Int(n);
		   }, "an enum");
	M.method("get_message", {ANY_PATH}, "Message", "A copy of a message field (an empty message when it is not set). Changing the copy does not change this message: write it back with set_message.", [](Args &a) {
		const std::string fn = "Protobuf.Message.get_message";
		MsgP h = *a.handle<MsgP>();
		Target t = locate(h->m.get(), a.s(0), false, fn, a.line, a.col);
		if (t.kind == Target::WHOLE_REP || t.kind == Target::WHOLE_MAP || t.vf()->cpp_type() != CT::CPPTYPE_MESSAGE)
			throw TypeError(fn + ": field '" + t.path + "' is " + typeText(t.f) + (t.kind == Target::WHOLE_REP || t.kind == Target::WHOLE_MAP ? ": use an index" : ", not a message"), a.line, a.col);
		if (t.kind == Target::MAP_ELEM && t.missing)
			throw KeyError(fn + ": field '" + t.path + "': the map has no such key", a.line, a.col);
		const gp::Message *src = &messageAt(accOf(t));
		auto copy = std::unique_ptr<gp::Message>(src->New());
		copy->CopyFrom(*src);
		return wrap(h->pool, std::move(copy));
	});
	M.method("get", {ANY_PATH}, "json", "The value at path as plain data: ints (a uint64 above int range as a bigint), floats, bools, str, enums by name, bytes as base64 text, a message as a dict, a repeated field as a list, a map as a dict with text keys.", [msgOf](Args &a) {
		const std::string fn = "Protobuf.Message.get";
		MsgH &h = msgOf(a);
		Target t = locate(h.m.get(), a.s(0), false, fn, a.line, a.col);
		int depth = h.pool->maxDepth;
		if (t.kind == Target::WHOLE_REP || t.kind == Target::WHOLE_MAP || t.kind == Target::SINGLE)
			return fieldValue(*t.parent, t.f, false, 0, depth, fn, a.line, a.col);
		if (t.kind == Target::MAP_ELEM && t.missing)
			throw KeyError(fn + ": field '" + t.path + "': the map has no such key", a.line, a.col);
		Acc acc = accOf(t);
		if (acc.vf->cpp_type() == CT::CPPTYPE_MESSAGE)
			return messageToDict(messageAt(acc), false, 0, depth, fn, a.line, a.col);
		return readScalar(acc, false);
	});

	// writing
	auto writeTarget = [](Args &a, const std::string &fn, bool add, std::function<void(const Acc &, const std::string &, int)> doit) {
		PoolP pool = (*a.handle<MsgP>())->pool;
		gp::Message *root = (*a.handle<MsgP>())->m.get();
		Target t = locate(root, a.s(0), true, fn, a.line, a.col);
		const gp::Reflection *r = t.parent->GetReflection();
		if (add) {
			if (t.kind != Target::WHOLE_REP)
				throw TypeError(fn + ": field '" + t.path + "' is " + typeText(t.f) + (t.kind == Target::WHOLE_MAP ? ": set a map entry with set(\"" + std::string(t.f->name()) + "[key]\", value)" : ", not a repeated field"), a.line, a.col);
			doit(Acc{r, t.parent, t.f, t.f, -2}, t.path + "[" + std::to_string(r->FieldSize(*t.parent, t.f)) + "]", pool->maxDepth);
			return;
		}
		switch (t.kind) {
		case Target::SINGLE: doit(Acc{r, t.parent, t.f, t.f, -1}, t.path, pool->maxDepth); break;
		case Target::ELEM: doit(Acc{r, t.parent, t.f, t.f, t.idx}, t.path, pool->maxDepth); break;
		case Target::MAP_ELEM: doit(accOf(t), t.path, pool->maxDepth); break;
		default:
			throw TypeError(fn + ": field '" + t.path + "' is " + typeText(t.f) + ": give the whole value with set_all-style data via Pool.from_dict, add elements with add(), or write one element", a.line, a.col);
		}
	};
	struct S { const char *name, *type, *doc; };
	M.method("set", {ANY_PATH, {"value", "json"}}, "None", "Set the field at path to plain data (the kinds get() returns; an int is accepted for a float field, an enum by name or number, bytes as base64 text). A whole repeated field or map is set with a list or dict; a missing intermediate message or map entry is created. Raises TypeError for a wrong kind, OverflowError for a number out of range (int32 fields do not wrap), ValueError for a bad enum name.", [msgOf](Args &a) {
		const std::string fn = "Protobuf.Message.set";
		MsgH &h = msgOf(a);
		Target t = locate(h.m.get(), a.s(0), true, fn, a.line, a.col);
		const gp::Reflection *r = t.parent->GetReflection();
		switch (t.kind) {
		case Target::WHOLE_REP:
		case Target::WHOLE_MAP: assignField(t.parent, t.f, a.v(1), t.path, 0, h.pool->maxDepth, fn, a.line, a.col); return Value::None();
		case Target::SINGLE:
			if (a.v(1).type == ValueType::NONE) {
				r->ClearField(t.parent, t.f);
				return Value::None();
			}
			assignOne(Acc{r, t.parent, t.f, t.f, -1}, a.v(1), t.path, 0, h.pool->maxDepth, fn, a.line, a.col);
			return Value::None();
		case Target::ELEM: assignOne(Acc{r, t.parent, t.f, t.f, t.idx}, a.v(1), t.path, 0, h.pool->maxDepth, fn, a.line, a.col); return Value::None();
		default: assignOne(accOf(t), a.v(1), t.path, 0, h.pool->maxDepth, fn, a.line, a.col); return Value::None();
		}
	});
	const S sets[] = {{"set_int", "int | bigint", "Set an integer field (an int or a bigint for a uint64 above int range). OverflowError when the value does not fit the field's type."},
					  {"set_float", "float", "Set a float or double field (an int is accepted)."},
					  {"set_bool", "bool", "Set a bool field."},
					  {"set_str", "str", "Set a string field (UTF-8 is checked)."},
					  {"set_enum", "int | str", "Set an enum field by value name or number; ValueError for a name or number the enum does not have."}};
	for (const S &s : sets) {
		std::string fn = std::string("Protobuf.Message.") + s.name;
		std::string type = s.type;
		M.method(s.name, {ANY_PATH, {"value", type}}, "None", s.doc, [=](Args &a) {
			writeTarget(a, fn, false, [&](const Acc &acc, const std::string &path, int maxDepth) {
				if (acc.vf->cpp_type() == CT::CPPTYPE_MESSAGE)
					throw TypeError(fn + ": field '" + path + "' is a message", a.line, a.col);
				writeScalar(acc, a.v(1), path, 0, maxDepth, fn, a.line, a.col);
			});
			return Value::None();
		});
	}
	M.method("set_bytes", {ANY_PATH, {"value", "bytes"}}, "None", "Set a bytes field.", [writeTarget](Args &a) {
		const std::string fn = "Protobuf.Message.set_bytes";
		writeTarget(a, fn, false, [&](const Acc &acc, const std::string &path, int maxDepth) { writeScalar(acc, a.v(1), path, 0, maxDepth, fn, a.line, a.col); });
		return Value::None();
	});
	M.method("set_message", {ANY_PATH, {"value", "Message"}}, "None", "Set a message field to a copy of another message of the same type (same Pool).", [&M, writeTarget, msgOf](Args &a) {
		const std::string fn = "Protobuf.Message.set_message";
		const Source source(*refArg<MsgH>(a, 1, M).m, *msgOf(a).m);
		const gp::Message &src = *source.m;
		writeTarget(a, fn, false, [&](const Acc &acc, const std::string &path, int) {
			if (acc.vf->cpp_type() != CT::CPPTYPE_MESSAGE)
				throw TypeError(fn + ": field '" + path + "' is " + cppKind(acc.vf) + ", not a message", a.line, a.col);
			if (acc.vf->message_type() != src.GetDescriptor())
				throw TypeError(fn + ": field '" + path + "' holds " + std::string(acc.vf->message_type()->full_name()) + ", the value is " + std::string(src.GetDescriptor()->full_name()) + (std::string(acc.vf->message_type()->full_name()) == std::string(src.GetDescriptor()->full_name()) ? " from another pool" : ""), a.line, a.col);
			messageSlot(acc)->CopyFrom(src);
		});
		return Value::None();
	});
	M.method("add", {ANY_PATH, {"value", "json"}}, "None", "Append plain data to a repeated field (the kinds set() takes; a dict for a message element).", [writeTarget](Args &a) {
		const std::string fn = "Protobuf.Message.add";
		writeTarget(a, fn, true, [&](const Acc &acc, const std::string &path, int maxDepth) { assignOne(acc, a.v(1), path, 0, maxDepth, fn, a.line, a.col); });
		return Value::None();
	});
	M.method("add_bytes", {ANY_PATH, {"value", "bytes"}}, "None", "Append to a repeated bytes field.", [writeTarget](Args &a) {
		const std::string fn = "Protobuf.Message.add_bytes";
		writeTarget(a, fn, true, [&](const Acc &acc, const std::string &path, int maxDepth) { writeScalar(acc, a.v(1), path, 0, maxDepth, fn, a.line, a.col); });
		return Value::None();
	});
	M.method("add_message", {ANY_PATH, {"value", "Message"}}, "None", "Append a copy of a message to a repeated message field.", [&M, writeTarget, msgOf](Args &a) {
		const std::string fn = "Protobuf.Message.add_message";
		const Source source(*refArg<MsgH>(a, 1, M).m, *msgOf(a).m);
		const gp::Message &src = *source.m;
		writeTarget(a, fn, true, [&](const Acc &acc, const std::string &path, int) {
			if (acc.vf->cpp_type() != CT::CPPTYPE_MESSAGE || acc.vf->message_type() != src.GetDescriptor())
				throw TypeError(fn + ": field '" + path + "' does not hold " + std::string(src.GetDescriptor()->full_name()), a.line, a.col);
			messageSlot(acc)->CopyFrom(src);
		});
		return Value::None();
	});

	// whole messages
	M.method("to_bytes", {}, "bytes", "The message in the binary wire format. ValueError when a required field is missing.", [msgOf](Args &a) {
		MsgH &h = msgOf(a);
		requireComplete(*h.m, "Protobuf.Message.to_bytes", a.line, a.col);
		std::string out;
		(void)h.m->SerializePartialToString(&out);
		return bytesBuilt(out);
	});
	M.method("byte_size", {}, "int", "The size of the binary form in bytes.", [msgOf](Args &a) { return Value::Int((long long)msgOf(a).m->ByteSizeLong()); });
	M.method("is_initialized", {}, "bool", "False when a proto2 required field is missing.", [msgOf](Args &a) { return Value::Bool(msgOf(a).m->IsInitialized()); });
	M.method("to_json", {{"indent?", "bool"}, {"defaults?", "bool"}, {"proto_names?", "bool"}}, "str", "The message as protobuf JSON. indent: pretty print; defaults: also print fields that hold their default; proto_names: use the names of the .proto file instead of lowerCamelCase.", [msgOf](Args &a) {
		gp::json::PrintOptions o;
		o.add_whitespace = a.has(0) && a.b(0);
		o.always_print_fields_with_no_presence = a.has(1) && a.b(1);
		o.preserve_proto_field_names = a.has(2) && a.b(2);
		std::string out;
		absl::Status st = gp::json::MessageToJsonString(*msgOf(a).m, &out, o);
		if (!st.ok())
			throw ValueError("Protobuf.Message.to_json: " + calm(st.message()), a.line, a.col);
		return Value::String(out);
	});
	M.method("to_text", {}, "str", "The message in the protobuf text format.", [msgOf](Args &a) {
		std::string out;
		(void)gp::TextFormat::PrintToString(*msgOf(a).m, &out);
		return Value::String(out);
	});
	M.method("__to_string__", {}, "str", "The message on one line in the text format.", [msgOf](Args &a) { return Value::String(std::string(msgOf(a).m->GetDescriptor()->name()) + " {" + oneLine(*msgOf(a).m) + "}"); });
	M.method("to_dict", {{"defaults?", "bool"}}, "dict[str, json]", "The message as plain data (see get()). Only the fields that are set, or every field when defaults is true (an unset message field is then None).", [msgOf](Args &a) {
		MsgH &h = msgOf(a);
		return messageToDict(*h.m, a.has(0) && a.b(0), 0, h.pool->maxDepth, "Protobuf.Message.to_dict", a.line, a.col);
	});
	M.method("merge_bytes", {{"data", "bytes"}}, "None", "Merge serialized bytes into this message (repeated fields append, set fields are replaced).", [msgOf](Args &a) {
		MsgH &h = msgOf(a);
		mergeBytes(*h.pool, h.m.get(), bytesOf(a.v(0), "Protobuf.Message.merge_bytes", a.line, a.col), "Protobuf.Message.merge_bytes", a.line, a.col);
		return Value::None();
	});
	M.method("merge_json", {{"text", "str"}, {"ignore_unknown?", "bool"}}, "None", "Merge protobuf JSON into this message.", [msgOf](Args &a) {
		MsgH &h = msgOf(a);
		mergeJson(*h.pool, h.m.get(), a.s(0), a.has(1) && a.b(1), "Protobuf.Message.merge_json", a.line, a.col);
		return Value::None();
	});
	M.method("copy", {}, "Message", "A deep copy.", [](Args &a) {
		MsgP h = *a.handle<MsgP>();
		auto c = std::unique_ptr<gp::Message>(h->m->New());
		c->CopyFrom(*h->m);
		return wrap(h->pool, std::move(c));
	});
	M.method("equals", {{"other", "Message"}}, "bool", "True when both messages have the same type and the same content. TypeError for messages of different types.", [&M, msgOf](Args &a) {
		const gp::Message &o = *refArg<MsgH>(a, 0, M).m;
		sameType(*msgOf(a).m, o, "Protobuf.Message.equals", a.line, a.col);
		return Value::Bool(gp::util::MessageDifferencer::Equals(*msgOf(a).m, o));
	});
	M.method("merge_from", {{"other", "Message"}}, "None", "Merge another message of the same type into this one.", [&M, msgOf](Args &a) {
		const gp::Message &o = *refArg<MsgH>(a, 0, M).m;
		sameType(*msgOf(a).m, o, "Protobuf.Message.merge_from", a.line, a.col);
		msgOf(a).m->MergeFrom(*Source(o, *msgOf(a).m).m);
		return Value::None();
	});
	m.finish();
}

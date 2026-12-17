// The coverage shard file, `ari-coverage/1` (coverage_file.h): written by one program, read and
// added up by a report.

#include "../../net/json_lite.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cvc/state/state_exec/coverage_file.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>

#if defined(_WIN32)
#include <process.h> // _getpid
#else
#include <unistd.h> // getpid
#endif

namespace cvc::state_exec {

namespace json = cvc::net::json_lite;

namespace {

void quote(std::ostringstream &out, std::string_view s) {
  out << '"';
  for (const char c : s) {
    switch (c) {
    case '"':
      out << "\\\"";
      break;
    case '\\':
      out << "\\\\";
      break;
    case '\n':
      out << "\\n";
      break;
    case '\r':
      out << "\\r";
      break;
    case '\t':
      out << "\\t";
      break;
    default:
      if (static_cast<unsigned char>(c) < 0x20) {
        char buf[8];
        std::snprintf(buf, sizeof buf, "\\u%04x", static_cast<unsigned>(c));
        out << buf;
      } else {
        out << c;
      }
    }
  }
  out << '"';
}

bool fail(std::string *error, std::string why) {
  if (error)
    *error = std::move(why);
  return false;
}

// A whole number at least 0 from a JSON value; false when it is not one.
bool count_of(const json::Value &v, std::uint64_t &out) {
  if (v.kind != json::Value::Kind::number || !v.integral || v.i < 0)
    return false;
  out = static_cast<std::uint64_t>(v.i);
  return true;
}

} // namespace

std::string to_json(const coverage_file &f) {
  std::ostringstream out;
  out << "{\n  \"format\": ";
  quote(out, kCoverageFormat);
  out << ",\n  \"host\": ";
  quote(out, f.host);
  out << ",\n  \"pid\": " << f.pid << ",\n  \"seq\": " << f.seq << ",\n  \"version\": ";
  quote(out, f.version);
  out << ",\n  \"unmapped\": " << f.unmapped << ",\n  \"anonymous\": " << f.anonymous
      << ",\n  \"layers\": {";
  bool first_layer = true;
  for (const auto &[name, records] : f.layers) {
    out << (first_layer ? "\n    " : ",\n    ");
    first_layer = false;
    quote(out, name);
    out << ": [";
    std::vector<const coverage_record *> sorted;
    sorted.reserve(records.size());
    for (const coverage_record &r : records)
      sorted.push_back(&r);
    std::sort(sorted.begin(), sorted.end(),
              [](const coverage_record *a, const coverage_record *b) { return a->key < b->key; });
    bool first = true;
    for (const coverage_record *r : sorted) {
      out << (first ? "\n      {" : ",\n      {");
      first = false;
      out << "\"file\": ";
      quote(out, r->key.file);
      out << ", \"line\": " << r->key.line << ", \"column\": " << r->key.column << ", \"kind\": ";
      quote(out, r->key.kind);
      if (r->key.shared)
        out << ", \"shared\": true";
      out << ", \"counts\": {";
      bool first_count = true;
      for (const auto &[counter, n] : r->counts) {
        out << (first_count ? "" : ", ");
        first_count = false;
        quote(out, counter);
        out << ": " << n;
      }
      out << "}}";
    }
    out << (first ? "]" : "\n    ]");
  }
  out << (first_layer ? "}" : "\n  }") << "\n}\n";
  return out.str();
}

bool from_json(std::string_view text, coverage_file &out, std::string *error) {
  out = coverage_file{};
  std::string why;
  const std::optional<json::Value> doc = json::parse(std::string(text), &why);
  if (!doc)
    return fail(error, "not JSON: " + why);
  if (!doc->is_object())
    return fail(error, "not a JSON object");
  if (doc->string_at("format") != std::string(kCoverageFormat))
    return fail(error, std::string("not an ") + kCoverageFormat + " shard");
  out.host = doc->string_at("host").value_or(std::string());
  out.version = doc->string_at("version").value_or(std::string());
  if (const std::optional<std::int64_t> pid = doc->int_at("pid"))
    out.pid = *pid;
  for (const auto &[name, field] : {std::pair<const char *, std::uint64_t *>{"seq", &out.seq},
                                    {"unmapped", &out.unmapped},
                                    {"anonymous", &out.anonymous}})
    if (const json::Value *v = doc->get(name); v && !count_of(*v, *field))
      return fail(error, std::string("'") + name + "' is not a count");
  const json::Value *layers = doc->get("layers");
  if (!layers || !layers->is_object())
    return fail(error, "no 'layers' object");
  for (const json::Value::Member &layer : layers->members) {
    if (layer.second.kind != json::Value::Kind::array)
      return fail(error, "layer '" + layer.first + "' is not a list");
    std::vector<coverage_record> &records = out.layers[layer.first];
    for (const json::Value &item : layer.second.items) {
      const auto bad = [&](const std::string &what) {
        return fail(error, "layer '" + layer.first + "': a record " + what);
      };
      if (!item.is_object())
        return bad("is not an object");
      coverage_record r;
      std::uint64_t line = 0, column = 0;
      const json::Value *l = item.get("line"), *c = item.get("column");
      if (!l || !c || !count_of(*l, line) || !count_of(*c, column) || line > 0xffffffffu ||
          column > 0xffffffffu)
        return bad("has no line and column");
      r.key.line = static_cast<std::uint32_t>(line);
      r.key.column = static_cast<std::uint32_t>(column);
      const std::optional<std::string> file = item.string_at("file");
      const std::optional<std::string> kind = item.string_at("kind");
      if (!file || !kind)
        return bad("has no file and kind");
      r.key.file = *file;
      r.key.kind = *kind;
      if (const json::Value *s = item.get("shared"))
        r.key.shared = s->kind == json::Value::Kind::boolean && s->b;
      const json::Value *counts = item.get("counts");
      if (!counts || !counts->is_object())
        return bad("has no counts");
      for (const json::Value::Member &m : counts->members) {
        std::uint64_t n = 0;
        if (!count_of(m.second, n))
          return bad("count '" + m.first + "' is not a count");
        r.counts[m.first] += n;
      }
      records.push_back(std::move(r));
    }
  }
  return true;
}

std::int64_t current_pid() {
#if defined(_WIN32)
  return static_cast<std::int64_t>(_getpid());
#else
  return static_cast<std::int64_t>(getpid());
#endif
}

std::string write_shard(const std::string &dir, coverage_file &f, std::string *error) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::create_directories(fs::path(dir), ec);
  if (ec) {
    fail(error, "coverage: cannot make '" + dir + "': " + ec.message());
    return std::string();
  }
  const std::string text_of_host = f.host.empty() ? std::string("cvc") : f.host;
  for (std::uint64_t seq = f.seq; seq < f.seq + 100000; ++seq) {
    const fs::path p = fs::path(dir) / (text_of_host + "-" + std::to_string(f.pid) + "-" +
                                        std::to_string(seq) + ".json");
    // Created exclusively ("x"): an app of this process that took this name first keeps it.
#if defined(_WIN32)
    FILE *out = _wfopen(p.wstring().c_str(), L"wbx");
#else
    FILE *out = std::fopen(p.string().c_str(), "wbx");
#endif
    if (!out) {
      if (errno == EEXIST || fs::exists(p, ec))
        continue;
      fail(error, "coverage: cannot write '" + p.string() + "'");
      return std::string();
    }
    f.seq = seq;
    const std::string text = to_json(f);
    const bool ok = std::fwrite(text.data(), 1, text.size(), out) == text.size();
    const bool closed = std::fclose(out) == 0;
    if (!ok || !closed) {
      fail(error, "coverage: writing '" + p.string() + "' failed");
      return std::string();
    }
    return p.generic_string();
  }
  fail(error, "coverage: no free shard name in '" + dir + "'");
  return std::string();
}

void coverage_sum::add(const coverage_file &f) {
  ++_shards;
  ++_hosts[f.host];
  _unmapped += f.unmapped;
  _anonymous += f.anonymous;
  for (const auto &[name, records] : f.layers) {
    layer &l = _layers[name];
    for (const coverage_record &r : records) {
      counters &c = l[r.key];
      for (const auto &[counter, n] : r.counts)
        c[counter] += n;
    }
  }
}

const coverage_sum::layer &coverage_sum::get(const std::string &name) const {
  const auto it = _layers.find(name);
  return it == _layers.end() ? _none : it->second;
}

std::uint64_t coverage_sum::count(const std::string &layer_name, const coverage_record_key &key,
                                  const std::string &counter) const {
  const layer &l = get(layer_name);
  const auto it = l.find(key);
  if (it == l.end())
    return 0;
  const auto c = it->second.find(counter);
  return c == it->second.end() ? 0 : c->second;
}

coverage_file coverage_sum::as_file() const {
  coverage_file f;
  f.host = "sum";
  f.unmapped = _unmapped;
  f.anonymous = _anonymous;
  for (const auto &[name, l] : _layers) {
    std::vector<coverage_record> &records = f.layers[name];
    for (const auto &[key, counts] : l)
      records.push_back({key, counts});
  }
  return f;
}

std::vector<coverage_file> read_shards(const std::string &dir, std::vector<std::string> *errors) {
  namespace fs = std::filesystem;
  std::vector<fs::path> files;
  std::error_code ec;
  for (fs::directory_iterator it(fs::path(dir), ec), end; !ec && it != end; it.increment(ec))
    if (it->is_regular_file(ec) && it->path().extension() == ".json")
      files.push_back(it->path());
  if (ec && errors)
    errors->push_back("coverage: cannot read '" + dir + "': " + ec.message());
  std::sort(files.begin(), files.end());
  std::vector<coverage_file> out;
  for (const fs::path &p : files) {
    std::ifstream in(p, std::ios::binary);
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
    coverage_file f;
    std::string why;
    if (!from_json(text, f, &why)) {
      if (errors)
        errors->push_back("coverage: '" + p.generic_string() + "' skipped: " + why);
      continue;
    }
    out.push_back(std::move(f));
  }
  return out;
}

} // namespace cvc::state_exec

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <cvc/world/world_family.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <tuple>

#if !defined(_WIN32)
#include <unistd.h> // gethostname
#endif

namespace cvc {
namespace world {

namespace {

namespace fs = std::filesystem;

constexpr const char *kFamilyFormat = "cvc.world_family/1";
constexpr const char *kSplitFormat = "cvc.world_split/1";
constexpr const char *kManifestFormat = "cvc.world_manifest/1";
constexpr const char *kSpecFormat = "cvc.world_spec/1";

std::string sha256_of(const std::string &bytes) {
  return sha256_hex(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size());
}

bool is_sha256(const std::string &s) {
  return s.size() == 64 && std::all_of(s.begin(), s.end(), [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
         });
}

// ── JSON in: a small strict reader that keeps each number's text and each value's span ──
//
// The files here are read with types kept (a string "25" is not the number 25), so a family's
// values are passed on to the spec's reader as they were written.

struct jvalue {
  enum class kind { null, boolean, number, string, array, object };
  kind type = kind::null;
  std::string text; // a number's token, a string's decoded value, "true" or "false"
  std::vector<jvalue> items;
  // An object's members in the order given: keys[i] names values[i]. Two vectors, not one of
  // pairs, so the type is complete where it is used (a pair of an incomplete jvalue is not).
  std::vector<std::string> keys;
  std::vector<jvalue> values;
  std::size_t begin = 0, end = 0; // its bytes in the source
};

class jparser {
public:
  jparser(const std::string &s, std::string what) : _s(s), _what(std::move(what)) {}

  jvalue document() {
    ws();
    jvalue v = value(0);
    ws();
    if (_i != _s.size())
      fail("text after the value");
    return v;
  }

private:
  const std::string &_s;
  std::string _what;
  std::size_t _i = 0;

  [[noreturn]] void fail(const std::string &m) const {
    throw std::invalid_argument(_what + ": not JSON: " + m + " at byte " + std::to_string(_i));
  }
  bool at(char c) const { return _i < _s.size() && _s[_i] == c; }
  bool digit() const { return _i < _s.size() && _s[_i] >= '0' && _s[_i] <= '9'; }
  void ws() {
    while (_i < _s.size() && (_s[_i] == ' ' || _s[_i] == '\t' || _s[_i] == '\n' || _s[_i] == '\r'))
      ++_i;
  }
  void expect(char c) {
    if (!at(c))
      fail(std::string("expected '") + c + "'");
    ++_i;
  }
  bool word(const char *w) {
    const std::size_t n = std::strlen(w);
    if (_s.compare(_i, n, w) != 0)
      return false;
    _i += n;
    return true;
  }

  jvalue value(int depth) {
    if (depth > 256)
      fail("nested too deeply");
    if (_i >= _s.size())
      fail("the text ends");
    jvalue v;
    v.begin = _i;
    const char c = _s[_i];
    if (c == '{') {
      v.type = jvalue::kind::object;
      ++_i;
      ws();
      if (at('}')) {
        ++_i;
      } else {
        for (;;) {
          ws();
          if (!at('"'))
            fail("expected a key");
          std::string k = string();
          ws();
          expect(':');
          ws();
          v.keys.push_back(std::move(k));
          v.values.push_back(value(depth + 1));
          ws();
          if (at(',')) {
            ++_i;
            continue;
          }
          expect('}');
          break;
        }
      }
    } else if (c == '[') {
      v.type = jvalue::kind::array;
      ++_i;
      ws();
      if (at(']')) {
        ++_i;
      } else {
        for (;;) {
          ws();
          v.items.push_back(value(depth + 1));
          ws();
          if (at(',')) {
            ++_i;
            continue;
          }
          expect(']');
          break;
        }
      }
    } else if (c == '"') {
      v.type = jvalue::kind::string;
      v.text = string();
    } else if (word("true") || word("false")) {
      v.type = jvalue::kind::boolean;
      v.text = _s.substr(v.begin, _i - v.begin);
    } else if (word("null")) {
      v.type = jvalue::kind::null;
    } else {
      v.type = jvalue::kind::number;
      v.text = number();
    }
    v.end = _i;
    return v;
  }

  std::string number() {
    const std::size_t b = _i;
    if (at('-'))
      ++_i;
    if (!digit())
      fail("expected a value");
    if (at('0'))
      ++_i;
    else
      while (digit())
        ++_i;
    if (at('.')) {
      ++_i;
      if (!digit())
        fail("a number's fraction has no digits");
      while (digit())
        ++_i;
    }
    if (at('e') || at('E')) {
      ++_i;
      if (at('+') || at('-'))
        ++_i;
      if (!digit())
        fail("a number's exponent has no digits");
      while (digit())
        ++_i;
    }
    return _s.substr(b, _i - b);
  }

  unsigned hex4() {
    unsigned u = 0;
    for (int k = 0; k < 4; ++k, ++_i) {
      if (_i >= _s.size())
        fail("the text ends");
      const char c = _s[_i];
      u <<= 4;
      if (c >= '0' && c <= '9')
        u |= unsigned(c - '0');
      else if (c >= 'a' && c <= 'f')
        u |= unsigned(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        u |= unsigned(c - 'A' + 10);
      else
        fail("a bad \\u escape");
    }
    return u;
  }

  static void utf8(std::string &out, unsigned cp) {
    if (cp < 0x80) {
      out += char(cp);
    } else if (cp < 0x800) {
      out += char(0xc0 | (cp >> 6));
      out += char(0x80 | (cp & 0x3f));
    } else if (cp < 0x10000) {
      out += char(0xe0 | (cp >> 12));
      out += char(0x80 | ((cp >> 6) & 0x3f));
      out += char(0x80 | (cp & 0x3f));
    } else {
      out += char(0xf0 | (cp >> 18));
      out += char(0x80 | ((cp >> 12) & 0x3f));
      out += char(0x80 | ((cp >> 6) & 0x3f));
      out += char(0x80 | (cp & 0x3f));
    }
  }

  std::string string() {
    ++_i; // the opening quote
    std::string out;
    for (;;) {
      if (_i >= _s.size())
        fail("a string is not closed");
      const unsigned char c = static_cast<unsigned char>(_s[_i++]);
      if (c == '"')
        return out;
      if (c < 0x20)
        fail("a control character in a string");
      if (c != '\\') {
        out += char(c);
        continue;
      }
      if (_i >= _s.size())
        fail("a string is not closed");
      const char e = _s[_i++];
      switch (e) {
      case '"':
      case '\\':
      case '/':
        out += e;
        break;
      case 'b':
        out += '\b';
        break;
      case 'f':
        out += '\f';
        break;
      case 'n':
        out += '\n';
        break;
      case 'r':
        out += '\r';
        break;
      case 't':
        out += '\t';
        break;
      case 'u': {
        unsigned cp = hex4();
        if (cp >= 0xd800 && cp <= 0xdbff) {
          if (!word("\\u"))
            fail("a lone surrogate");
          const unsigned lo = hex4();
          if (lo < 0xdc00 || lo > 0xdfff)
            fail("a lone surrogate");
          cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
        } else if (cp >= 0xdc00 && cp <= 0xdfff) {
          fail("a lone surrogate");
        }
        utf8(out, cp);
        break;
      }
      default:
        fail(std::string("a bad escape \\") + e);
      }
    }
  }
};

jvalue parse(const std::string &text, const std::string &what) {
  return jparser(text, what).document();
}

// An object's members by key; a key given twice, or a value that is not an object, throws.
std::map<std::string, const jvalue *> keyed(const jvalue &v, const std::string &where,
                                            const char *what) {
  if (v.type != jvalue::kind::object)
    throw std::invalid_argument(std::string(what) + ": " + where + " is not an object");
  std::map<std::string, const jvalue *> out;
  for (std::size_t i = 0; i < v.keys.size(); ++i)
    if (!out.emplace(v.keys[i], &v.values[i]).second)
      throw std::invalid_argument(std::string(what) + ": " + where + " gives '" + v.keys[i] +
                                  "' twice");
  return out;
}

void only(const std::map<std::string, const jvalue *> &m, const std::set<std::string> &allowed,
          const std::string &where, const char *what) {
  for (const auto &kv : m)
    if (!allowed.count(kv.first))
      throw std::invalid_argument(std::string(what) + ": " + where + " has an unknown key '" +
                                  kv.first + "'");
}

const jvalue &need(const std::map<std::string, const jvalue *> &m, const std::string &key,
                   const std::string &where, const char *what) {
  const auto it = m.find(key);
  if (it == m.end())
    throw std::invalid_argument(std::string(what) + ": " + where + " has no '" + key + "'");
  return *it->second;
}

const std::string &text_of(const jvalue &v, const std::string &where, const char *what) {
  if (v.type != jvalue::kind::string)
    throw std::invalid_argument(std::string(what) + ": " + where + " is not a string");
  return v.text;
}

const std::vector<jvalue> &items_of(const jvalue &v, const std::string &where, const char *what) {
  if (v.type != jvalue::kind::array)
    throw std::invalid_argument(std::string(what) + ": " + where + " is not an array");
  return v.items;
}

// ── numbers: integers and decimals at millionths, by integer arithmetic ──

std::uint64_t as_u64(const jvalue &v, const std::string &where, const char *what) {
  const std::string &t = v.text;
  if (v.type != jvalue::kind::number || t.empty() || t.size() > 20 ||
      t.find_first_not_of("0123456789") != std::string::npos)
    throw std::invalid_argument(std::string(what) + ": " + where + " '" + t +
                                "' is not an unsigned integer");
  std::uint64_t u = 0;
  for (char c : t) {
    const std::uint64_t d = std::uint64_t(c - '0');
    if (u > (UINT64_MAX - d) / 10u)
      throw std::invalid_argument(std::string(what) + ": " + where + " '" + t + "' is past 2^64");
    u = u * 10u + d;
  }
  return u;
}

constexpr std::uint64_t kMaxMagnitude = 9200000000000000000ull;

// An integer (|v| <= 9.2e18; no fraction or exponent).
std::int64_t as_i64(const jvalue &v, const std::string &where, const char *what) {
  if (v.type != jvalue::kind::number)
    throw std::invalid_argument(std::string(what) + ": " + where + " is not an integer");
  const bool neg = !v.text.empty() && v.text[0] == '-';
  jvalue mag = v;
  if (neg)
    mag.text.erase(0, 1);
  if (mag.text.find_first_not_of("0123456789") != std::string::npos)
    throw std::invalid_argument(std::string(what) + ": " + where + " '" + v.text +
                                "' is not an integer");
  const std::uint64_t u = as_u64(mag, where, what);
  if (u > kMaxMagnitude)
    throw std::invalid_argument(std::string(what) + ": " + where + " '" + v.text +
                                "' is out of range");
  return neg ? -std::int64_t(u) : std::int64_t(u);
}

// A decimal (no exponent) of at most six fractional digits past its trailing zeros, in
// millionths.
std::int64_t as_millionths(const jvalue &v, const std::string &where, const char *what) {
  const auto refuse = [&](const char *why) {
    throw std::invalid_argument(std::string(what) + ": " + where + " '" + v.text + "' " + why);
  };
  if (v.type != jvalue::kind::number)
    refuse("is not a number");
  std::string t = v.text;
  const bool neg = !t.empty() && t[0] == '-';
  if (neg)
    t.erase(0, 1);
  if (t.find_first_of("eE") != std::string::npos)
    refuse("has an exponent: write it as a decimal");
  std::string whole = t, frac;
  if (const std::size_t dot = t.find('.'); dot != std::string::npos) {
    whole = t.substr(0, dot);
    frac = t.substr(dot + 1);
  }
  while (frac.size() > 6 && frac.back() == '0')
    frac.pop_back();
  if (frac.size() > 6)
    refuse("is finer than a millionth");
  frac.resize(6, '0');
  std::uint64_t u = 0;
  for (char c : whole + frac) {
    const std::uint64_t d = std::uint64_t(c - '0');
    if (u > (kMaxMagnitude - d) / 10u)
      refuse("is out of range");
    u = u * 10u + d;
  }
  return neg ? -std::int64_t(u) : std::int64_t(u);
}

// Millionths as a decimal: no trailing zeros, no exponent, -0 as 0 (as a spec writes its reals).
std::string decimal(std::int64_t q) {
  const bool neg = q < 0;
  const std::uint64_t u = neg ? std::uint64_t(0) - std::uint64_t(q) : std::uint64_t(q);
  std::string s = (neg ? "-" : "") + std::to_string(u / 1000000u);
  std::uint64_t f = u % 1000000u;
  if (f != 0) {
    char digits[6];
    for (int i = 5; i >= 0; --i) {
      digits[i] = char('0' + f % 10u);
      f /= 10u;
    }
    int n = 6;
    while (n > 0 && digits[n - 1] == '0')
      --n;
    s += '.';
    s.append(digits, digits + n);
  }
  return s;
}

// ── JSON out: one line, keys sorted ──

std::string jstr(const std::string &s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += char(c);
    } else if (c < 0x20) {
      static const char hex[] = "0123456789abcdef";
      out += "\\u00";
      out += hex[c >> 4];
      out += hex[c & 0xf];
    } else {
      out += char(c);
    }
  }
  return out + "\"";
}

std::string jobj(const std::map<std::string, std::string> &kv) {
  std::string out = "{";
  bool first = true;
  for (const auto &[k, v] : kv) {
    if (!first)
      out += ',';
    first = false;
    out += jstr(k) + ":" + v;
  }
  return out + "}";
}

std::string jarr(const std::vector<std::string> &items) {
  std::string out = "[";
  for (std::size_t i = 0; i < items.size(); ++i)
    out += (i ? "," : "") + items[i];
  return out + "]";
}

// A string or number value as JSON text: a number's token as written, a string re-escaped.
std::string token(const jvalue &v, const std::string &where, const char *what) {
  if (v.type == jvalue::kind::number)
    return v.text;
  if (v.type == jvalue::kind::string)
    return jstr(v.text);
  throw std::invalid_argument(std::string(what) + ": " + where + " is not a number or a string");
}

// ── specs through the spec's own reader ──

std::string inputs_json(const std::map<std::string, world_input> &inputs, bool hints) {
  std::map<std::string, std::string> out;
  for (const auto &[name, in] : inputs) {
    std::map<std::string, std::string> f = {{"sha256", jstr(in.sha256)}};
    if (hints && !in.uri.empty())
      f["uri"] = jstr(in.uri);
    out[name] = jobj(f);
  }
  return jobj(out);
}

// The spec of these params (name -> JSON value text), read by world_spec_from_json: every value
// is checked, and the ones left out take the spec's defaults.
world_spec spec_from(const std::string &generator, int version,
                     const std::map<std::string, std::string> &params, std::uint64_t seed,
                     const std::map<std::string, world_input> &inputs) {
  return world_spec_from_json(
      jobj({{"format", jstr(kSpecFormat)},
            {"generator", jobj({{"name", jstr(generator)}, {"version", std::to_string(version)}})},
            {"inputs", inputs_json(inputs, true)},
            {"params", jobj(params)},
            {"seed", std::to_string(seed)}}));
}

// ── the draw ──

std::uint64_t splitmix64(std::uint64_t &state) {
  state += 0x9e3779b97f4a7c15ull;
  std::uint64_t z = state;
  z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
  z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
  return z ^ (z >> 31);
}

unsigned hex_nibble(char c) { return c <= '9' ? unsigned(c - '0') : unsigned(c - 'a' + 10); }

// ── this host ──

std::string user_now() {
  for (const char *var : {"USER", "USERNAME", "LOGNAME"})
    if (const char *v = std::getenv(var); v != nullptr && *v != '\0')
      return v;
  return {};
}

std::string host_now() {
#if defined(_WIN32)
  if (const char *v = std::getenv("COMPUTERNAME"); v != nullptr)
    return v;
  return {};
#elif defined(__EMSCRIPTEN__)
  return {};
#else
  char buf[256] = {};
  if (gethostname(buf, sizeof(buf) - 1) == 0)
    return buf;
  return {};
#endif
}

std::string utc_now() {
  const std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tm{};
#if defined(_WIN32)
  if (gmtime_s(&tm, &t) != 0)
    return {};
#else
  if (!gmtime_r(&t, &tm))
    return {};
#endif
  char buf[32];
  std::strftime(buf, sizeof buf, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return buf;
}

std::string read_file(const fs::path &p, const char *what) {
  std::ifstream f(p, std::ios::binary);
  if (!f)
    throw std::runtime_error(std::string(what) + ": cannot read '" + p.string() + "'");
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

} // namespace

// ── a family ──

std::uint64_t world_param_range::count() const {
  switch (type) {
  case kind::step:
    return (std::uint64_t(hi) - std::uint64_t(lo)) / std::uint64_t(step) + 1u;
  case kind::integer:
    return std::uint64_t(hi) - std::uint64_t(lo) + 1u;
  case kind::choice:
    return choices.size();
  }
  return 0;
}

std::string world_param_range::value(std::uint64_t k) const {
  if (k >= count())
    throw std::out_of_range("world family: a range has no value " + std::to_string(k));
  switch (type) {
  case kind::step:
    return decimal(std::int64_t(std::uint64_t(lo) + std::uint64_t(step) * k));
  case kind::integer:
    return std::to_string(std::int64_t(std::uint64_t(lo) + k));
  case kind::choice:
    return choices[std::size_t(k)];
  }
  return {};
}

world_family world_family::from_json(const std::string &text) {
  constexpr const char *what = "world family";
  const jvalue root = parse(text, what);
  const auto top = keyed(root, "the family", what);
  only(top, {"base", "format", "generator", "inputs", "ranges", "seeds"}, "the family", what);
  if (text_of(need(top, "format", "the family", what), "format", what) != kFamilyFormat)
    throw std::invalid_argument("world family: format is not " + std::string(kFamilyFormat));

  world_family f;
  const auto gen = keyed(need(top, "generator", "the family", what), "generator", what);
  only(gen, {"name", "version"}, "generator", what);
  f._generator = text_of(need(gen, "name", "generator", what), "generator.name", what);
  const std::int64_t version =
      as_i64(need(gen, "version", "generator", what), "generator.version", what);
  if (version < 1 || version > 1000000)
    throw std::invalid_argument("world family: generator.version is out of range");
  f._version = int(version);

  const auto &seeds = items_of(need(top, "seeds", "the family", what), "seeds", what);
  if (seeds.size() != 2)
    throw std::invalid_argument("world family: seeds is [first, last]");
  f._first = as_u64(seeds[0], "seeds[0]", what);
  f._last = as_u64(seeds[1], "seeds[1]", what);
  if (f._first > f._last)
    throw std::invalid_argument("world family: seeds run backwards");

  if (top.count("inputs")) {
    for (const auto &[name, node] : keyed(*top.at("inputs"), "inputs", what)) {
      const std::string where = "input '" + name + "'";
      const auto in = keyed(*node, where, what);
      only(in, {"sha256", "uri"}, where, what);
      world_input w;
      w.sha256 = text_of(need(in, "sha256", where, what), name + ".sha256", what);
      if (in.count("uri"))
        w.uri = text_of(*in.at("uri"), name + ".uri", what);
      if (!is_sha256(w.sha256))
        throw std::invalid_argument("world family: " + where + " has no SHA-256");
      f._inputs[name] = w;
    }
  }

  // The ranges, as written; checked against the spec below.
  std::map<std::string, const jvalue *> ranged;
  if (top.count("ranges"))
    ranged = keyed(*top.at("ranges"), "ranges", what);
  std::map<std::string, std::string> given; // base, as written
  if (top.count("base"))
    for (const auto &[k, v] : keyed(*top.at("base"), "base", what)) {
      if (ranged.count(k))
        throw std::invalid_argument("world family: '" + k + "' is in base and ranged");
      given[k] = token(*v, "base." + k, what);
    }
  if (given.count("seed") || ranged.count("seed"))
    throw std::invalid_argument("world family: 'seed' goes in neither base nor ranges: member "
                                "i's seed is i, within seeds");

  // The base as the spec writes it: every parameter, then the ranged ones taken out.
  const auto probe = [&](const std::map<std::string, std::string> &params,
                         const std::string &where) {
    try {
      return world_spec_params(spec_from(f._generator, f._version, params, f._first, f._inputs));
    } catch (const std::invalid_argument &e) {
      throw std::invalid_argument("world family: " + where + ": " + e.what());
    }
  };
  std::map<std::string, std::string> all = probe(given, "base");
  for (const auto &[k, v] : ranged)
    if (!all.count(k))
      throw std::invalid_argument("world family: ranges: '" + k +
                                  "' is not a parameter of the spec");
  f._base = all;
  for (const auto &kv : ranged)
    f._base.erase(kv.first);

  // Each range: its values, the ones that bound it checked through the spec's reader, which
  // must give each back as itself (so no two members are made the same by a clamp).
  for (const auto &[param, node] : ranged) {
    const std::string where = "ranges." + param;
    const auto r = keyed(*node, where, what);
    if (r.size() != 1)
      throw std::invalid_argument("world family: " + where + " is one of step, int or choice");
    const auto &[kind_name, spec] = *r.begin();
    world_param_range range;
    std::vector<std::string> bounds; // values to check
    if (kind_name == "step") {
      const auto &v = items_of(*spec, where + ".step", what);
      if (v.size() != 3)
        throw std::invalid_argument("world family: " + where + ".step is [lo, hi, step]");
      range.type = world_param_range::kind::step;
      range.lo = as_millionths(v[0], where + ".step lo", what);
      range.hi = as_millionths(v[1], where + ".step hi", what);
      range.step = as_millionths(v[2], where + ".step step", what);
      if (range.step <= 0)
        throw std::invalid_argument("world family: " + where + ": the step is not positive");
      if (range.lo > range.hi)
        throw std::invalid_argument("world family: " + where + ": lo is past hi");
      if ((std::uint64_t(range.hi) - std::uint64_t(range.lo)) % std::uint64_t(range.step) != 0)
        throw std::invalid_argument("world family: " + where +
                                    ": hi - lo is not a whole number of steps");
      bounds = {range.value(0), range.value(range.count() - 1)};
      if (range.count() > 1)
        bounds.push_back(range.value(1));
    } else if (kind_name == "int") {
      const auto &v = items_of(*spec, where + ".int", what);
      if (v.size() != 2)
        throw std::invalid_argument("world family: " + where + ".int is [lo, hi]");
      range.type = world_param_range::kind::integer;
      range.lo = as_i64(v[0], where + ".int lo", what);
      range.hi = as_i64(v[1], where + ".int hi", what);
      if (range.lo > range.hi)
        throw std::invalid_argument("world family: " + where + ": lo is past hi");
      bounds = {range.value(0), range.value(range.count() - 1)};
    } else if (kind_name == "choice") {
      const auto &v = items_of(*spec, where + ".choice", what);
      if (v.empty())
        throw std::invalid_argument("world family: " + where + ".choice is empty");
      range.type = world_param_range::kind::choice;
      for (const jvalue &c : v) {
        // A choice is kept as the spec writes it.
        std::map<std::string, std::string> p = f._base;
        p[param] = token(c, where + ".choice", what);
        const std::string as_written = probe(p, where).at(param);
        if (std::find(range.choices.begin(), range.choices.end(), as_written) !=
            range.choices.end())
          throw std::invalid_argument("world family: " + where + ".choice gives " + as_written +
                                      " twice");
        range.choices.push_back(as_written);
      }
    } else {
      throw std::invalid_argument("world family: " + where +
                                  " is one of step, int or choice, not '" + kind_name + "'");
    }
    for (const std::string &b : bounds) {
      std::map<std::string, std::string> p = f._base;
      p[param] = b;
      const std::string back = probe(p, where).at(param);
      if (back != b)
        throw std::invalid_argument("world family: " + where + ": " + b + " reads back as " + back +
                                    " in a spec");
    }
    f._ranges[param] = std::move(range);
  }

  f._id = sha256_of(f.canonical());
  return f;
}

namespace {
std::string family_json(const world_family &f, bool hints) {
  std::map<std::string, std::string> ranges;
  for (const auto &[param, r] : f.ranges()) {
    switch (r.type) {
    case world_param_range::kind::step:
      ranges[param] = jobj({{"step", jarr({decimal(r.lo), decimal(r.hi), decimal(r.step)})}});
      break;
    case world_param_range::kind::integer:
      ranges[param] = jobj({{"int", jarr({std::to_string(r.lo), std::to_string(r.hi)})}});
      break;
    case world_param_range::kind::choice:
      ranges[param] = jobj({{"choice", jarr(r.choices)}});
      break;
    }
  }
  return jobj({{"base", jobj(f.base())},
               {"format", jstr(kFamilyFormat)},
               {"generator",
                jobj({{"name", jstr(f.generator())}, {"version", std::to_string(f.version())}})},
               {"inputs", inputs_json(f.inputs(), hints)},
               {"ranges", jobj(ranges)},
               {"seeds", jarr({std::to_string(f.first()), std::to_string(f.last())})}});
}
} // namespace

std::string world_family::canonical() const { return family_json(*this, false); }
std::string world_family::json() const { return family_json(*this, true); }

std::uint64_t world_family::draw(std::uint64_t i, const std::string &param) const {
  const auto it = _ranges.find(param);
  if (it == _ranges.end())
    throw std::invalid_argument("world family: '" + param + "' is not ranged");
  const std::string h = sha256_of(_id + "/" + std::to_string(i) + "/" + param);
  std::uint64_t state = 0;
  for (int b = 0; b < 8; ++b)
    state |= std::uint64_t(hex_nibble(h[2 * b]) << 4 | hex_nibble(h[2 * b + 1])) << (8 * b);
  const std::uint64_t n = it->second.count();
  const std::uint64_t threshold = (std::uint64_t(0) - n) % n;
  for (;;) {
    const std::uint64_t r = splitmix64(state);
    if (r >= threshold)
      return r % n;
  }
}

world_spec world_family::member(std::uint64_t i) const {
  if (!contains(i))
    throw std::out_of_range("world family: " + std::to_string(i) + " is not in seeds [" +
                            std::to_string(_first) + ", " + std::to_string(_last) + "]");
  std::map<std::string, std::string> p = _base;
  for (const auto &[param, r] : _ranges)
    p[param] = r.value(draw(i, param));
  return spec_from(_generator, _version, p, i, _inputs);
}

std::string world_family::member_id(std::uint64_t i) const { return world_id(member(i)); }

// ── libcvc's families, by name ──

namespace detail {
// world_families_text.cpp, written from src/cvc/world/families/ by CMake/CvcEmbedFamilies.cmake:
// the i-th family in name order, its name and its file's bytes.
std::size_t shipped_family_count();
bool shipped_family(std::size_t i, const char **name, const char **text, std::size_t *size);
} // namespace detail

namespace {

struct shipped {
  std::string name, text;
};

std::vector<shipped> shipped_families() {
  std::vector<shipped> out;
  for (std::size_t i = 0; i < detail::shipped_family_count(); ++i) {
    const char *name = nullptr, *text = nullptr;
    std::size_t size = 0;
    if (detail::shipped_family(i, &name, &text, &size))
      out.push_back({name, std::string(text, size)});
  }
  return out;
}

std::string bare_name(const std::string &ref) {
  const std::string prefix = world_family_name_prefix();
  return ref.rfind(prefix, 0) == 0 ? ref.substr(prefix.size()) : ref;
}

// A value as a spec writes it, for a person: a string without its quotes, a number as it is.
std::string plain(const std::string &token) {
  if (token.empty() || token[0] != '"')
    return token;
  return parse(token, "world family").text;
}

std::string joined(const std::vector<std::string> &items, const char *sep) {
  std::string out;
  for (std::size_t i = 0; i < items.size(); ++i)
    out += (i ? sep : "") + items[i];
  return out;
}

} // namespace

std::vector<std::string> world_family_names() {
  std::vector<std::string> out;
  for (const shipped &s : shipped_families())
    out.push_back(s.name);
  std::sort(out.begin(), out.end());
  return out;
}

std::optional<std::string> world_family_text(const std::string &name) {
  const std::string n = bare_name(name);
  for (shipped &s : shipped_families())
    if (s.name == n)
      return std::move(s.text);
  return std::nullopt;
}

world_family world_family_named(const std::string &name) {
  const std::optional<std::string> text = world_family_text(name);
  if (!text)
    throw std::invalid_argument("world family: libcvc ships no family named '" + bare_name(name) +
                                "' (it ships " + joined(world_family_names(), ", ") + ")");
  return world_family::from_json(*text);
}

std::string world_family_name_of(const std::string &id) {
  for (const shipped &s : shipped_families())
    if (world_family::from_json(s.text).id() == id)
      return s.name;
  return {};
}

bool is_world_family_name(const std::string &ref) {
  return ref.rfind(world_family_name_prefix(), 0) == 0;
}

world_family world_family_from_ref(const std::string &ref) {
  if (is_world_family_name(ref))
    return world_family_named(ref);
  std::ifstream in(ref, std::ios::binary);
  if (!in)
    throw std::runtime_error("world family: cannot read " + ref);
  return world_family::from_json(
      std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>()));
}

std::string world_param_range_text(const world_param_range &r) {
  switch (r.type) {
  case world_param_range::kind::step:
    return r.value(0) + ".." + r.value(r.count() - 1) + " step " + decimal(r.step);
  case world_param_range::kind::integer:
    return r.value(0) + ".." + r.value(r.count() - 1);
  case world_param_range::kind::choice: {
    std::vector<std::string> values;
    for (const std::string &c : r.choices)
      values.push_back(plain(c));
    return joined(values, "|");
  }
  }
  return {};
}

std::vector<world_family_entry> world_family_entries() {
  const std::map<std::string, std::string> defaults = world_spec_params(world_spec{});
  std::vector<world_family_entry> out;
  for (const std::string &name : world_family_names()) {
    const world_family f = world_family_named(name);
    world_family_entry e;
    e.name = name;
    e.id = f.id();
    e.first = f.first();
    e.last = f.last();
    std::vector<std::string> ranged, base;
    for (const auto &[param, r] : f.ranges())
      ranged.push_back(param + " " + world_param_range_text(r));
    for (const auto &[param, v] : f.base()) {
      const auto d = defaults.find(param);
      if (d == defaults.end() || d->second != v)
        base.push_back(param + " " + plain(v));
    }
    e.ranged = joined(ranged, ", ");
    e.base = joined(base, ", ");
    out.push_back(std::move(e));
  }
  return out;
}

std::string world_families_listing(bool json) {
  std::string out;
  if (json) {
    // The canonical family with its name and id beside it, keys still sorted.
    for (const std::string &name : world_family_names()) {
      const world_family f = world_family_named(name);
      const std::string canonical = f.canonical();
      const jvalue top = parse(canonical, "world family");
      std::map<std::string, std::string> fields;
      for (const auto &[k, v] : keyed(top, "the family", "world family"))
        fields[k] = canonical.substr(v->begin, v->end - v->begin);
      fields["id"] = jstr(f.id());
      fields["name"] = jstr(name);
      out += jobj(fields) + "\n";
    }
    return out;
  }
  std::size_t width = 4;
  const std::vector<world_family_entry> entries = world_family_entries();
  for (const world_family_entry &e : entries)
    width = std::max(width, e.name.size());
  const std::string pad(width + 2, ' ');
  for (const world_family_entry &e : entries) {
    out += e.name + std::string(width + 2 - e.name.size(), ' ') + e.id + "  seeds " +
           std::to_string(e.first) + ".." + std::to_string(e.last) + "\n";
    out += pad + "ranged  " + (e.ranged.empty() ? "nothing" : e.ranged) + "\n";
    out += pad + "base    " + (e.base.empty() ? "the defaults" : e.base) + "\n";
  }
  return out;
}

// ── a split ──

world_split world_split_from_json(const std::string &text) {
  constexpr const char *what = "world split";
  const jvalue root = parse(text, what);
  const auto top = keyed(root, "the split", what);
  only(top, {"family", "format", "roles"}, "the split", what);
  if (text_of(need(top, "format", "the split", what), "format", what) != kSplitFormat)
    throw std::invalid_argument("world split: format is not " + std::string(kSplitFormat));
  world_split s;
  if (top.count("family")) {
    s.family = text_of(*top.at("family"), "family", what);
    if (is_world_family_name(s.family)) {
      try {
        s.family = world_family_named(s.family).id();
      } catch (const std::invalid_argument &e) {
        throw std::invalid_argument(std::string("world split: family: ") + e.what());
      }
    }
    if (!is_sha256(s.family))
      throw std::invalid_argument("world split: family is not a family's id (64 hex) or "
                                  "\"cvc:<name>\"");
  }
  const auto roles = keyed(need(top, "roles", "the split", what), "roles", what);
  if (roles.empty())
    throw std::invalid_argument("world split: roles is empty");

  std::vector<std::tuple<std::uint64_t, std::uint64_t, std::string>> all_ranges;
  std::map<std::string, std::string> id_role;
  for (const auto &[name, node] : roles) {
    if (name.empty() ||
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-") != std::string::npos)
      throw std::invalid_argument("world split: role '" + name +
                                  "' is not lowercase letters, digits, '_' and '-'");
    const std::string where = "roles." + name;
    world_split_role r;
    if (node->type == jvalue::kind::string) {
      const std::string &v = node->text;
      if (v.rfind("sealed:", 0) != 0 || !is_sha256(v.substr(7)))
        throw std::invalid_argument("world split: " + where +
                                    " is a list of worlds or \"sealed:<sha256>\"");
      r.sealed = v.substr(7);
    } else {
      const auto &entries = items_of(*node, where, what);
      if (entries.empty())
        throw std::invalid_argument("world split: " + where + " lists no worlds");
      for (const jvalue &e : entries) {
        if (e.type == jvalue::kind::string) {
          if (!is_sha256(e.text))
            throw std::invalid_argument("world split: " + where + ": '" + e.text +
                                        "' is not a full world id (64 hex)");
          r.ids.push_back(e.text);
        } else {
          const auto &b = items_of(e, where + " entry", what);
          if (b.size() != 2)
            throw std::invalid_argument("world split: " + where +
                                        ": an entry is a world id or [lo, hi]");
          const std::uint64_t lo = as_u64(b[0], where + " lo", what);
          const std::uint64_t hi = as_u64(b[1], where + " hi", what);
          if (lo > hi)
            throw std::invalid_argument("world split: " + where + ": [" + std::to_string(lo) +
                                        ", " + std::to_string(hi) + "] runs backwards");
          if (lo == 0 && hi == UINT64_MAX)
            throw std::invalid_argument("world split: " + where + " names every index");
          r.ranges.emplace_back(lo, hi);
        }
      }
      std::sort(r.ranges.begin(), r.ranges.end());
      std::vector<std::pair<std::uint64_t, std::uint64_t>> joined;
      for (const auto &rg : r.ranges) {
        if (!joined.empty() && rg.first <= joined.back().second)
          throw std::invalid_argument("world split: " + where + " gives index " +
                                      std::to_string(rg.first) + " twice");
        if (!joined.empty() && rg.first == joined.back().second + 1)
          joined.back().second = rg.second;
        else
          joined.push_back(rg);
      }
      r.ranges = std::move(joined);
      std::sort(r.ids.begin(), r.ids.end());
      if (std::adjacent_find(r.ids.begin(), r.ids.end()) != r.ids.end())
        throw std::invalid_argument("world split: " + where + " gives a world id twice");
      for (const auto &rg : r.ranges)
        all_ranges.emplace_back(rg.first, rg.second, name);
      for (const std::string &id : r.ids)
        if (const auto [it, fresh] = id_role.emplace(id, name); !fresh)
          throw std::invalid_argument("world split: world " + id.substr(0, 12) + " is in " +
                                      it->second + " and " + name);
    }
    s.roles[name] = std::move(r);
  }
  std::sort(all_ranges.begin(), all_ranges.end());
  for (std::size_t k = 1; k < all_ranges.size(); ++k)
    if (std::get<0>(all_ranges[k]) <= std::get<1>(all_ranges[k - 1]))
      throw std::invalid_argument(
          "world split: index " + std::to_string(std::get<0>(all_ranges[k])) + " is in " +
          std::get<2>(all_ranges[k - 1]) + " and " + std::get<2>(all_ranges[k]));
  if (!all_ranges.empty() && s.family.empty())
    throw std::invalid_argument("world split: index ranges need a family");
  return s;
}

std::optional<world_family> world_split_family(const world_split &s) {
  if (s.family.empty())
    return std::nullopt;
  const std::string name = world_family_name_of(s.family);
  if (name.empty())
    return std::nullopt;
  return world_family_named(name);
}

std::string world_split_canonical(const world_split &s) {
  std::map<std::string, std::string> roles;
  for (const auto &[name, r] : s.roles) {
    if (!r.sealed.empty()) {
      roles[name] = jstr("sealed:" + r.sealed);
      continue;
    }
    std::vector<std::string> entries;
    for (const auto &[lo, hi] : r.ranges)
      entries.push_back(jarr({std::to_string(lo), std::to_string(hi)}));
    for (const std::string &id : r.ids)
      entries.push_back(jstr(id));
    roles[name] = jarr(entries);
  }
  std::map<std::string, std::string> top = {{"format", jstr(kSplitFormat)}, {"roles", jobj(roles)}};
  if (!s.family.empty())
    top["family"] = jstr(s.family);
  return jobj(top);
}

std::string world_split_id(const world_split &s) { return sha256_of(world_split_canonical(s)); }

namespace {
const world_split_role &role_of(const world_split &s, const std::string &role) {
  const auto it = s.roles.find(role);
  if (it == s.roles.end())
    throw std::invalid_argument("world split: no role '" + role + "'");
  if (!it->second.sealed.empty())
    throw std::invalid_argument("world split: role '" + role + "' is sealed (" + it->second.sealed +
                                "): open it from its sealed store");
  return it->second;
}
} // namespace

std::uint64_t world_split_count(const world_split &s, const std::string &role) {
  const world_split_role &r = role_of(s, role);
  std::uint64_t n = r.ids.size();
  for (const auto &[lo, hi] : r.ranges) {
    const std::uint64_t k = hi - lo + 1u;
    if (n > UINT64_MAX - k)
      throw std::overflow_error("world split: role '" + role + "' lists past 2^64 worlds");
    n += k;
  }
  return n;
}

std::vector<std::string> world_split_members(const world_split &s, const std::string &role,
                                             const world_family *family) {
  const world_split_role &r = role_of(s, role);
  std::vector<std::string> out;
  if (!r.ranges.empty()) {
    if (!family)
      throw std::invalid_argument("world split: role '" + role +
                                  "' lists index ranges: its family is needed");
    if (family->id() != s.family)
      throw std::invalid_argument("world split: the family given is " + family->id().substr(0, 12) +
                                  ", not the split's " + s.family.substr(0, 12));
    for (const auto &[lo, hi] : r.ranges) {
      if (!family->contains(lo) || !family->contains(hi))
        throw std::invalid_argument("world split: role '" + role + "' range [" +
                                    std::to_string(lo) + ", " + std::to_string(hi) +
                                    "] is not inside the family's seeds");
      for (std::uint64_t i = lo;; ++i) {
        out.push_back(family->member_id(i));
        if (i == hi)
          break;
      }
    }
  }
  out.insert(out.end(), r.ids.begin(), r.ids.end());
  return out;
}

void world_split_check(const world_split &s, const world_family &family) {
  if (family.id() != s.family)
    throw std::invalid_argument(
        "world split: the family given is " + family.id().substr(0, 12) + ", not the split's " +
        (s.family.empty() ? std::string("(none)") : s.family.substr(0, 12)));
  std::map<std::string, std::string> listed; // id -> role
  for (const auto &[name, r] : s.roles) {
    for (const auto &[lo, hi] : r.ranges)
      if (!family.contains(lo) || !family.contains(hi))
        throw std::invalid_argument("world split: role '" + name + "' range [" +
                                    std::to_string(lo) + ", " + std::to_string(hi) +
                                    "] is not inside the family's seeds");
    for (const std::string &id : r.ids)
      listed[id] = name;
  }
  if (listed.empty())
    return;
  for (const auto &[name, r] : s.roles)
    for (const auto &[lo, hi] : r.ranges)
      for (std::uint64_t i = lo;; ++i) {
        const auto it = listed.find(family.member_id(i));
        if (it != listed.end())
          throw std::invalid_argument("world split: world " + it->first.substr(0, 12) +
                                      " is member " + std::to_string(i) + " in " + name +
                                      " and listed in " + it->second);
        if (i == hi)
          break;
      }
}

// ── a manifest ──

std::vector<world_manifest_entry> world_manifest_read(const std::string &text) {
  constexpr const char *what = "world manifest";
  const jvalue root = parse(text, what);
  const auto top = keyed(root, "the manifest", what);
  only(top, {"format", "worlds"}, "the manifest", what);
  if (text_of(need(top, "format", "the manifest", what), "format", what) != kManifestFormat)
    throw std::invalid_argument("world manifest: format is not " + std::string(kManifestFormat));
  const auto &worlds = items_of(need(top, "worlds", "the manifest", what), "worlds", what);
  if (worlds.empty())
    throw std::invalid_argument("world manifest: worlds is empty");
  std::vector<world_manifest_entry> out;
  std::set<std::string> seen;
  for (std::size_t k = 0; k < worlds.size(); ++k) {
    const std::string where = "worlds[" + std::to_string(k) + "]";
    const auto w = keyed(worlds[k], where, what);
    only(w, {"id", "payload", "spec"}, where, what);
    world_manifest_entry e;
    e.id = text_of(need(w, "id", where, what), where + ".id", what);
    if (!is_sha256(e.id))
      throw std::invalid_argument("world manifest: " + where + ".id is not a full world id");
    if (!seen.insert(e.id).second)
      throw std::invalid_argument("world manifest: world " + e.id.substr(0, 12) +
                                  " is given twice");
    if (w.count("spec")) {
      const jvalue &sv = *w.at("spec");
      try {
        e.spec = world_spec_from_json(text.substr(sv.begin, sv.end - sv.begin));
      } catch (const std::invalid_argument &x) {
        throw std::invalid_argument("world manifest: " + where + ".spec: " + x.what());
      }
      if (world_id(*e.spec) != e.id)
        throw std::invalid_argument("world manifest: " + where + ".spec is world " +
                                    world_id(*e.spec).substr(0, 12) + ", not " +
                                    e.id.substr(0, 12));
    }
    out.push_back(std::move(e));
  }
  return out;
}

// ── the sealed store ──

namespace {
fs::path sealed_path(const std::string &dir, const std::string &digest) {
  return fs::path(dir) / "sealed" / (digest + ".json");
}
fs::path log_path(const std::string &dir) { return fs::path(dir) / "open.log"; }
} // namespace

std::string sealed_store::seal(const std::string &manifest) {
  world_manifest_read(manifest);
  const std::string digest = sha256_of(manifest);
  const fs::path path = sealed_path(_dir, digest);
  const auto already = [&]() {
    std::error_code ec;
    if (!fs::exists(path, ec))
      return false;
    if (sha256_of(read_file(path, "sealed store")) != digest)
      throw std::runtime_error("sealed store: " + path.string() + " no longer hashes to " + digest);
    return true;
  };
  if (already())
    return digest;
  fs::create_directories(path.parent_path());
  const fs::path part = path.string() + ".part";
  {
    std::ofstream f(part, std::ios::binary | std::ios::trunc);
    if (!f)
      throw std::runtime_error("sealed store: cannot write '" + part.string() + "'");
    f.write(manifest.data(), std::streamsize(manifest.size()));
    if (!f.flush())
      throw std::runtime_error("sealed store: cannot write '" + part.string() + "'");
  }
  std::error_code ec;
  fs::rename(part, path, ec);
  if (ec) { // another seal of the same bytes got there first
    fs::remove(part, ec);
    if (!already())
      throw std::runtime_error("sealed store: cannot write '" + path.string() + "'");
    return digest;
  }
  fs::permissions(path, fs::perms::owner_read | fs::perms::group_read | fs::perms::others_read, ec);
  return digest;
}

bool sealed_store::has(const std::string &digest) const {
  std::error_code ec;
  return is_sha256(digest) && fs::exists(sealed_path(_dir, digest), ec);
}

std::string sealed_store::open(const std::string &digest, const std::string &campaign, bool again) {
  open_request r;
  r.campaign = campaign;
  r.again = again;
  return open(digest, r);
}

std::string sealed_store::open(const std::string &digest, const open_request &req) {
  if (!is_sha256(digest))
    throw std::invalid_argument("sealed store: '" + digest + "' is not a digest (64 hex)");
  if (req.campaign.empty() || std::any_of(req.campaign.begin(), req.campaign.end(), [](char c) {
        return static_cast<unsigned char>(c) < 0x20;
      }))
    throw std::invalid_argument("sealed store: a campaign is a name on one line");
  const fs::path path = sealed_path(_dir, digest);
  std::error_code ec;
  if (!fs::exists(path, ec))
    throw std::invalid_argument("sealed store: " + _dir + " holds no " + digest);
  const std::string manifest = read_file(path, "sealed store");
  if (sha256_of(manifest) != digest)
    throw std::invalid_argument("sealed store: " + path.string() + " no longer hashes to " +
                                digest);

  // A campaign's first open makes its directory; making it is the one atomic test.
  const fs::path mark = fs::path(_dir) / "opens" / digest / sha256_of(req.campaign);
  fs::create_directories(mark.parent_path());
  const bool first = fs::create_directory(mark);

  sealed_open_entry e;
  e.time = req.time.empty() ? utc_now() : req.time;
  e.campaign = req.campaign;
  e.digest = digest;
  e.user = req.user.empty() ? user_now() : req.user;
  e.host = req.host.empty() ? host_now() : req.host;
  e.outcome = first ? "opened" : req.again ? "again" : "refused";
  const std::string line = jobj({{"campaign", jstr(e.campaign)},
                                 {"digest", jstr(e.digest)},
                                 {"host", jstr(e.host)},
                                 {"outcome", jstr(e.outcome)},
                                 {"time", jstr(e.time)},
                                 {"user", jstr(e.user)}}) +
                           "\n";
  {
    std::ofstream f(log_path(_dir), std::ios::binary | std::ios::app);
    if (!f || !f.write(line.data(), std::streamsize(line.size())) || !f.flush()) {
      if (first)
        fs::remove(mark, ec);
      throw std::runtime_error("sealed store: cannot append to " + log_path(_dir).string());
    }
  }
  if (e.outcome == "refused") {
    std::string when; // the first open, if the log still reads
    try {
      for (const sealed_open_entry &o : log())
        if (o.digest == digest && o.campaign == req.campaign && o.outcome == "opened") {
          when = " at " + o.time + " by " + o.user + "@" + o.host;
          break;
        }
    } catch (const std::exception &) {
    }
    throw sealed_open_refused("sealed store: campaign '" + req.campaign + "' opened " +
                              digest.substr(0, 12) + " already" + when +
                              " (this refusal is logged)");
  }
  return manifest;
}

std::vector<sealed_open_entry> sealed_store::log() const {
  std::vector<sealed_open_entry> out;
  std::ifstream f(log_path(_dir), std::ios::binary);
  if (!f)
    return out;
  std::size_t line_no = 0;
  for (std::string line; std::getline(f, line);) {
    ++line_no;
    if (line.find_first_not_of(" \t\r") == std::string::npos)
      continue;
    const std::string where = log_path(_dir).string() + ":" + std::to_string(line_no);
    const jvalue v = parse(line, "sealed store: " + where);
    const auto m = keyed(v, where, "sealed store");
    const auto get = [&](const char *k) {
      return text_of(need(m, k, where, "sealed store"), k, "sealed store");
    };
    sealed_open_entry e;
    e.campaign = get("campaign");
    e.digest = get("digest");
    e.host = get("host");
    e.outcome = get("outcome");
    e.time = get("time");
    e.user = get("user");
    out.push_back(std::move(e));
  }
  return out;
}

} // namespace world
} // namespace cvc

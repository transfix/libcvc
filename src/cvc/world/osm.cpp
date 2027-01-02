/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Reading an Overpass reply (cvc/world/osm.h). A city's is tens of megabytes, so it is read in one
// pass into the features, with no tree of the document in between.

#include "real_place_text.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cvc/core/text.h>
#include <cvc/world/osm.h>
#include <stdexcept>
#include <utility>

namespace cvc {
namespace world {
namespace osm {

namespace {

constexpr int kMaxDepth = 64;

[[noreturn]] void bad(const std::string &what) {
  throw std::runtime_error("osm: not an Overpass JSON reply: " + what);
}

class reader {
public:
  explicit reader(const std::string &s) : _s(s) {}

  // The next character that is not whitespace, not taken.
  char peek() {
    while (_i < _s.size() && (_s[_i] == ' ' || _s[_i] == '\n' || _s[_i] == '\r' || _s[_i] == '\t'))
      ++_i;
    return _i < _s.size() ? _s[_i] : '\0';
  }
  bool take(char c) {
    if (peek() != c)
      return false;
    ++_i;
    return true;
  }
  void expect(char c) {
    if (!take(c))
      bad(std::string("'") + c + "' expected at byte " + std::to_string(_i));
  }
  bool at_end() { return peek() == '\0' && _i >= _s.size(); }

  std::string string() {
    expect('"');
    std::string out;
    while (true) {
      const std::size_t from = _i;
      while (_i < _s.size() && _s[_i] != '"' && _s[_i] != '\\')
        ++_i;
      out.append(_s, from, _i - from);
      if (_i >= _s.size())
        bad("a string does not end");
      if (_s[_i++] == '"')
        return out;
      if (_i >= _s.size())
        bad("a string does not end");
      const char e = _s[_i++];
      switch (e) {
      case '"':
      case '\\':
      case '/':
        out.push_back(e);
        break;
      case 'b':
        out.push_back('\b');
        break;
      case 'f':
        out.push_back('\f');
        break;
      case 'n':
        out.push_back('\n');
        break;
      case 'r':
        out.push_back('\r');
        break;
      case 't':
        out.push_back('\t');
        break;
      case 'u': {
        unsigned c = hex4();
        if (c >= 0xd800 && c < 0xdc00 && _s.compare(_i, 2, "\\u") == 0) {
          _i += 2;
          const unsigned low = hex4();
          if (low < 0xdc00 || low > 0xdfff)
            bad("a surrogate pair is broken");
          c = 0x10000 + ((c - 0xd800) << 10) + (low - 0xdc00);
        }
        put_utf8(out, c);
        break;
      }
      default:
        bad("an unknown escape in a string");
      }
    }
  }

  // A number, or true, false or null, as its text.
  std::string scalar() {
    peek();
    const std::size_t from = _i;
    while (_i < _s.size() && (std::isalnum(static_cast<unsigned char>(_s[_i])) || _s[_i] == '-' ||
                              _s[_i] == '+' || _s[_i] == '.'))
      ++_i;
    if (_i == from)
      bad("a value expected at byte " + std::to_string(_i));
    return _s.substr(from, _i - from);
  }

  std::int64_t integer() {
    const std::string t = scalar();
    const bool neg = t[0] == '-';
    std::int64_t v = 0;
    if (t.size() == std::size_t(neg) || t.size() > 18)
      bad("'" + t + "' is not an id");
    for (std::size_t i = neg; i < t.size(); ++i) {
      if (t[i] < '0' || t[i] > '9')
        bad("'" + t + "' is not an id");
      v = v * 10 + (t[i] - '0');
    }
    return neg ? -v : v;
  }

  // Degrees in ten-millionths, from the decimal's digits.
  std::int64_t degrees_e7() {
    const std::string t = scalar();
    std::size_t i = t[0] == '-' ? 1 : 0;
    std::int64_t v = 0;
    int places = -1; // digits after the point so far, or -1 before it
    bool digits = false, plain = t.size() <= 24;
    for (; plain && i < t.size(); ++i) {
      if (t[i] == '.' && places < 0) {
        places = 0;
      } else if (t[i] >= '0' && t[i] <= '9') {
        digits = true;
        if (places < 0 || places < 7) {
          v = v * 10 + (t[i] - '0');
          places += places >= 0;
        } else if (t[i] != '0') {
          plain = false; // finer than OSM stores: rounded below
        }
        if (v > 3600000000LL)
          plain = false;
      } else {
        plain = false;
      }
    }
    if (plain && digits) {
      for (int k = std::max(places, 0); k < 7; ++k)
        v *= 10;
      if (v <= 1800000000LL)
        return t[0] == '-' ? -v : v;
    }
    double d = 0.0;
    if (!cvc::text::parse_number(t, d) || !(std::fabs(d) <= 180.0))
      bad("'" + t + "' is not degrees");
    return std::llround(d * 1e7);
  }

  // Each key of an object: `f` takes its value.
  template <class F> void object(F f) {
    const nest n(*this);
    expect('{');
    if (take('}'))
      return;
    do {
      const std::string key = string();
      expect(':');
      f(key);
    } while (take(','));
    expect('}');
  }
  // Each item of an array: `f` takes it.
  template <class F> void array(F f) {
    const nest n(*this);
    expect('[');
    if (take(']'))
      return;
    do
      f();
    while (take(','));
    expect(']');
  }
  void skip() {
    const char c = peek();
    if (c == '{')
      object([&](const std::string &) { skip(); });
    else if (c == '[')
      array([&] { skip(); });
    else if (c == '"')
      string();
    else
      scalar();
  }

private:
  struct nest {
    explicit nest(reader &r) : _r(r) {
      if (++_r._depth > kMaxDepth)
        bad("nested too deep");
    }
    ~nest() { --_r._depth; }
    reader &_r;
  };

  unsigned hex4() {
    unsigned v = 0;
    for (int k = 0; k < 4; ++k) {
      const char c = _i < _s.size() ? _s[_i++] : '\0';
      if (c >= '0' && c <= '9')
        v = v * 16 + unsigned(c - '0');
      else if (c >= 'a' && c <= 'f')
        v = v * 16 + unsigned(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F')
        v = v * 16 + unsigned(c - 'A' + 10);
      else
        bad("a \\u escape is not four hex digits");
    }
    return v;
  }
  static void put_utf8(std::string &out, unsigned c) {
    if (c < 0x80) {
      out.push_back(char(c));
    } else if (c < 0x800) {
      out.push_back(char(0xc0 | (c >> 6)));
      out.push_back(char(0x80 | (c & 0x3f)));
    } else if (c < 0x10000) {
      out.push_back(char(0xe0 | (c >> 12)));
      out.push_back(char(0x80 | ((c >> 6) & 0x3f)));
      out.push_back(char(0x80 | (c & 0x3f)));
    } else {
      out.push_back(char(0xf0 | (c >> 18)));
      out.push_back(char(0x80 | ((c >> 12) & 0x3f)));
      out.push_back(char(0x80 | ((c >> 6) & 0x3f)));
      out.push_back(char(0x80 | (c & 0x3f)));
    }
  }

  const std::string &_s;
  std::size_t _i = 0;
  int _depth = 0;
};

// [{"lat": .., "lon": ..}, ...]. False when a position is missing (null).
bool read_line(reader &r, std::vector<position> &out) {
  bool whole = true;
  r.array([&] {
    if (r.peek() != '{') {
      r.skip();
      whole = false;
      return;
    }
    position p;
    int got = 0;
    r.object([&](const std::string &k) {
      if (k == "lat") {
        p.lat_e7 = r.degrees_e7();
        got |= 1;
      } else if (k == "lon") {
        p.lon_e7 = r.degrees_e7();
        got |= 2;
      } else {
        r.skip();
      }
    });
    whole = whole && got == 3;
    out.push_back(p);
  });
  return whole;
}

void read_feature(reader &r, std::vector<feature> &out) {
  feature f;
  std::string type;
  bool whole = true;
  r.object([&](const std::string &k) {
    if (k == "type") {
      type = r.string();
    } else if (k == "id") {
      f.id = r.integer();
    } else if (k == "tags") {
      r.object([&](const std::string &t) { f.tags[t] = r.string(); });
    } else if (k == "nodes") {
      r.array([&] { f.nodes.push_back(r.integer()); });
    } else if (k == "geometry") {
      whole = read_line(r, f.line);
    } else if (k == "members") {
      r.array([&] {
        member m;
        std::string mtype;
        bool mwhole = true;
        r.object([&](const std::string &mk) {
          if (mk == "type")
            mtype = r.string();
          else if (mk == "ref")
            m.ref = r.integer();
          else if (mk == "role")
            m.role = r.string();
          else if (mk == "geometry")
            mwhole = read_line(r, m.line);
          else
            r.skip();
        });
        if (mtype == "way" && mwhole && !m.line.empty())
          f.members.push_back(std::move(m));
      });
    } else {
      r.skip();
    }
  });
  if (type == "way") {
    if (whole && !f.line.empty() && f.line.size() == f.nodes.size()) {
      f.members.clear();
      out.push_back(std::move(f));
    }
  } else if (type == "relation") {
    f.relation = true;
    f.nodes.clear();
    f.line.clear();
    if (!f.members.empty())
      out.push_back(std::move(f));
  }
}

std::string degrees_text(std::int64_t e7) {
  const bool neg = e7 < 0;
  const std::uint64_t a = neg ? std::uint64_t(-e7) : std::uint64_t(e7);
  std::string frac = std::to_string(a % 10000000u);
  frac.insert(0, 7 - frac.size(), '0');
  return (neg ? "-" : "") + std::to_string(a / 10000000u) + "." + frac;
}

void put_line(std::string &s, const std::vector<position> &line) {
  s += "[";
  for (std::size_t i = 0; i < line.size(); ++i)
    s += std::string(i ? "," : "") + "{\"lat\":" + degrees_text(line[i].lat_e7) +
         ",\"lon\":" + degrees_text(line[i].lon_e7) + "}";
  s += "]";
}

} // namespace

std::string feature::tag(const std::string &key) const {
  const auto it = tags.find(key);
  return it == tags.end() ? std::string() : it->second;
}

std::string feature::name() const { return (relation ? "relation/" : "way/") + std::to_string(id); }

extract parse(const std::string &json) {
  reader r(json);
  if (r.peek() != '{')
    bad("it starts \"" + printable_head(json) + "\"");
  extract e;
  std::string remark;
  bool any = false;
  r.object([&](const std::string &k) {
    if (k == "elements") {
      any = true;
      r.array([&] { read_feature(r, e.features); });
    } else if (k == "remark") {
      remark = r.string();
    } else {
      r.skip();
    }
  });
  if (!r.at_end())
    bad("there is more after its end");
  if (remark.find("error") != std::string::npos)
    throw std::runtime_error("osm: the query failed: " + remark);
  if (!any)
    bad("it has no elements");
  const auto key = [](const feature &f) { return std::make_pair(f.relation, f.id); };
  std::stable_sort(e.features.begin(), e.features.end(),
                   [&](const feature &a, const feature &b) { return key(a) < key(b); });
  e.features.erase(
      std::unique(e.features.begin(), e.features.end(),
                  [&](const feature &a, const feature &b) { return key(a) == key(b); }),
      e.features.end());
  return e;
}

std::string to_json(const extract &e) {
  std::string s = "{\"elements\":[";
  for (std::size_t i = 0; i < e.features.size(); ++i) {
    const feature &f = e.features[i];
    s += std::string(i ? ",\n" : "\n") + "{\"type\":\"" + (f.relation ? "relation" : "way") +
         "\",\"id\":" + std::to_string(f.id);
    if (f.relation) {
      s += ",\"members\":[";
      for (std::size_t k = 0; k < f.members.size(); ++k) {
        const member &m = f.members[k];
        s += std::string(k ? "," : "") + "{\"type\":\"way\",\"ref\":" + std::to_string(m.ref) +
             ",\"role\":" + json_string(m.role) + ",\"geometry\":";
        put_line(s, m.line);
        s += "}";
      }
      s += "]";
    } else {
      s += ",\"nodes\":[";
      for (std::size_t k = 0; k < f.nodes.size(); ++k)
        s += (k ? "," : "") + std::to_string(f.nodes[k]);
      s += "],\"geometry\":";
      put_line(s, f.line);
    }
    s += ",\"tags\":{";
    bool first = true;
    for (const auto &[k, v] : f.tags) {
      s += (first ? "" : ",") + json_string(k) + ":" + json_string(v);
      first = false;
    }
    s += "}}";
  }
  return s + "\n]}\n";
}

bool parse_length(const std::string &value, double &metres) {
  // A number and its unit; feet may be followed by inches.
  const auto number = [&](std::size_t &i, double &v) {
    while (i < value.size() && value[i] == ' ')
      ++i;
    const std::size_t from = i;
    while (i < value.size() && ((value[i] >= '0' && value[i] <= '9') || value[i] == '.'))
      ++i;
    return i > from && cvc::text::parse_number(value.substr(from, i - from), v);
  };
  const auto unit = [&](std::size_t i) {
    std::string u = value.substr(i);
    u.erase(0, std::min(u.find_first_not_of(' '), u.size()));
    while (!u.empty() && u.back() == ' ')
      u.pop_back();
    return u;
  };
  std::size_t i = 0;
  double v = 0.0;
  if (!number(i, v))
    return false;
  const std::string u = unit(i);
  if (u.empty() || u == "m" || u == "metres" || u == "meters") {
    metres = v;
  } else if (u == "ft" || u == "feet" || u == "'") {
    metres = v * 0.3048;
  } else if (u[0] == '\'') {
    i = value.find('\'') + 1;
    double inches = 0.0;
    if (!number(i, inches) || unit(i) != "\"")
      return false;
    metres = v * 0.3048 + inches * 0.0254;
  } else {
    return false;
  }
  return std::isfinite(metres) && metres >= 0.0 && metres <= 1e5;
}

} // namespace osm
} // namespace world
} // namespace cvc

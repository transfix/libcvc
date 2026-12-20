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
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/state/state_blob_store.h> // sha256_hex, sha256_hasher
#include <cvc/world/building_archetypes.h>
#include <cvc/world/model_assets.h> // a theme's catalog assets as inputs
#include <cvc/world/world_spec.h>
#include <cvc/world/world_theme.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <locale>
#include <mutex>
#include <set>
#include <sstream>
#include <stdexcept>

namespace cvc {
namespace world {

namespace {

using ptree = boost::property_tree::ptree;

constexpr const char *kFormat = "cvc.world_spec/1";
constexpr double kMaxReal = 9.2e12; // millionths below 2^63

// ── numbers: reals as integer millionths, written and read without floating-point text ──

std::int64_t to_millionths(double x, const char *field) {
  if (!std::isfinite(x) || std::fabs(x) > kMaxReal)
    throw std::invalid_argument(std::string("world spec: ") + field +
                                " is not finite or past +-9.2e12");
  return std::llround(x * 1e6);
}

double from_millionths(std::int64_t q) { return double(q) / 1e6; }

double quantized(double x, const char *field) { return from_millionths(to_millionths(x, field)); }

std::string decimal(std::int64_t q) {
  const bool neg = q < 0;
  const std::uint64_t u = neg ? std::uint64_t(0) - std::uint64_t(q) : std::uint64_t(q);
  std::string s = (neg ? "-" : "") + std::to_string(u / 1000000u);
  std::uint64_t f = u % 1000000u;
  if (f != 0) {
    char digits[7];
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

[[noreturn]] void bad(const std::string &what) {
  throw std::invalid_argument("world spec: " + what);
}

// A JSON number's text as exact millionths: digits, an optional fraction, an optional exponent;
// refused when it is not a whole number of millionths or is out of range.
std::int64_t parse_millionths(const std::string &t, const std::string &field) {
  std::size_t i = 0;
  const bool neg = i < t.size() && t[i] == '-';
  if (neg)
    ++i;
  std::string mant;
  int frac = 0;
  bool point = false;
  for (; i < t.size(); ++i) {
    const char c = t[i];
    if (c >= '0' && c <= '9') {
      mant += c;
      if (point)
        ++frac;
    } else if (c == '.' && !point) {
      point = true;
    } else {
      break;
    }
  }
  long exp10 = 0;
  if (i < t.size() && (t[i] == 'e' || t[i] == 'E')) {
    ++i;
    bool eneg = false;
    if (i < t.size() && (t[i] == '+' || t[i] == '-'))
      eneg = t[i++] == '-';
    if (i >= t.size())
      bad(field + ": '" + t + "' is not a number");
    for (; i < t.size(); ++i) {
      if (t[i] < '0' || t[i] > '9')
        bad(field + ": '" + t + "' is not a number");
      exp10 = exp10 * 10 + (t[i] - '0');
      if (exp10 > 40)
        bad(field + ": '" + t + "' is out of range");
    }
    if (eneg)
      exp10 = -exp10;
  }
  if (i != t.size() || mant.empty())
    bad(field + ": '" + t + "' is not a number");
  long shift = exp10 - frac + 6; // value in millionths = mant * 10^shift
  if (shift < 0) {
    const std::size_t drop = std::size_t(-shift);
    if (drop > mant.size()) {
      if (mant.find_first_not_of('0') != std::string::npos)
        bad(field + ": '" + t + "' is finer than a millionth");
      mant = "0";
    } else {
      if (mant.find_first_not_of('0', mant.size() - drop) != std::string::npos)
        bad(field + ": '" + t + "' is finer than a millionth");
      mant.resize(mant.size() - drop);
      if (mant.empty())
        mant = "0";
    }
    shift = 0;
  }
  std::uint64_t u = 0;
  const std::uint64_t limit = std::uint64_t(9200000000000000000ull);
  for (char c : mant) {
    if (u > (limit - std::uint64_t(c - '0')) / 10u)
      bad(field + ": '" + t + "' is out of range");
    u = u * 10u + std::uint64_t(c - '0');
  }
  for (long k = 0; k < shift; ++k) {
    if (u > limit / 10u)
      bad(field + ": '" + t + "' is out of range");
    u *= 10u;
  }
  return neg ? -std::int64_t(u) : std::int64_t(u);
}

std::int64_t parse_integer(const std::string &t, const std::string &field, std::int64_t lo,
                           std::int64_t hi) {
  std::size_t i = 0;
  const bool neg = !t.empty() && t[0] == '-';
  if (neg)
    i = 1;
  if (i >= t.size())
    bad(field + ": '" + t + "' is not an integer");
  std::uint64_t u = 0;
  for (; i < t.size(); ++i) {
    if (t[i] < '0' || t[i] > '9')
      bad(field + ": '" + t + "' is not an integer");
    if (u > 1000000000000000000ull)
      bad(field + ": '" + t + "' is out of range");
    u = u * 10u + std::uint64_t(t[i] - '0');
  }
  const std::int64_t v = neg ? -std::int64_t(u) : std::int64_t(u);
  if (v < lo || v > hi)
    bad(field + ": " + t + " is out of range");
  return v;
}

std::uint64_t parse_seed(const std::string &t) {
  if (t.empty() || t.size() > 20)
    bad("seed: '" + t + "' is not an unsigned 64-bit integer");
  std::uint64_t u = 0;
  for (char c : t) {
    if (c < '0' || c > '9')
      bad("seed: '" + t + "' is not an unsigned 64-bit integer");
    const std::uint64_t d = std::uint64_t(c - '0');
    if (u > (UINT64_MAX - d) / 10u)
      bad("seed: '" + t + "' is past 2^64");
    u = u * 10u + d;
  }
  return u;
}

bool is_sha256(const std::string &s) {
  return s.size() == 64 && std::all_of(s.begin(), s.end(), [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
         });
}

// ── JSON out: a string, an object of already-written values with sorted keys ──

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

int ontology_index(const std::string &n) {
  for (int i = 0; i < 3; ++i)
    if (n == world_ontology_name(i))
      return i;
  return -1;
}
int preset_index(const std::string &n) {
  for (int i = 0; i < 5; ++i)
    if (n == world_preset_name(i))
      return i;
  return -1;
}

std::map<std::string, std::string> params_map(const generated_world_params &p) {
  return {
      {"amp_m", decimal(to_millionths(p.amp_m, "amp_m"))},
      {"buildings", std::to_string(p.buildings)},
      {"cell_m", decimal(to_millionths(p.cell_m, "cell_m"))},
      {"city", jstr(p.city)},
      {"edge", jstr(world_edge_name(p.edge))},
      {"half_m", decimal(to_millionths(p.half_m, "half_m"))},
      {"max_terrain_n", std::to_string(p.max_terrain_n)},
      {"ontology", jstr(world_ontology_name(p.ontology))},
      {"preset", jstr(world_preset_name(p.preset))},
      {"raster_n", std::to_string(p.raster_n)},
      {"rocks", std::to_string(p.rocks)},
      {"terrain", jstr(p.terrain)},
      {"theme", jstr(p.theme)},
      {"tree_gen", std::to_string(p.tree_gen)},
      {"trees", std::to_string(p.trees)},
      {"water_level_m", decimal(to_millionths(p.water_level_m, "water_level_m"))},
      {"waterline_sliver_m", decimal(to_millionths(p.waterline_sliver_m, "waterline_sliver_m"))}};
}

std::string params_json(const generated_world_params &p) { return jobj(params_map(p)); }

std::string spec_json(const world_spec &s, bool hints) {
  std::map<std::string, std::string> inputs;
  for (const auto &[name, in] : s.inputs) {
    std::map<std::string, std::string> f = {{"sha256", jstr(in.sha256)}};
    if (hints && !in.uri.empty())
      f["uri"] = jstr(in.uri);
    inputs[name] = jobj(f);
  }
  return jobj(
      {{"format", jstr(kFormat)},
       {"generator", jobj({{"name", jstr(s.generator)}, {"version", std::to_string(s.version)}})},
       {"inputs", jobj(inputs)},
       {"params", params_json(s.params)},
       {"seed", std::to_string(s.params.seed)}});
}

void check_enums(const generated_world_params &p) {
  if (p.preset < 0 || p.preset > 4)
    bad("preset " + std::to_string(p.preset) + " is unknown");
  if (p.ontology < 0 || p.ontology > 2)
    bad("ontology " + std::to_string(p.ontology) + " is unknown");
  if (p.edge < 0 || p.edge > 2)
    bad("edge " + std::to_string(p.edge) + " is unknown");
}

// ── JSON in ──

// A node's children by key; a key given twice throws.
std::map<std::string, const ptree *> keyed(const ptree &t, const std::string &where) {
  std::map<std::string, const ptree *> out;
  for (const auto &kv : t) {
    if (kv.first.empty())
      bad(where + " is an array, not an object");
    if (!out.emplace(kv.first, &kv.second).second)
      bad(where + " gives '" + kv.first + "' twice");
  }
  return out;
}

void only(const std::map<std::string, const ptree *> &m, const std::set<std::string> &allowed,
          const std::string &where) {
  for (const auto &kv : m)
    if (!allowed.count(kv.first))
      bad(where + " has an unknown key '" + kv.first + "'");
}

const ptree &need(const std::map<std::string, const ptree *> &m, const std::string &key,
                  const std::string &where) {
  const auto it = m.find(key);
  if (it == m.end())
    bad(where + " has no '" + key + "'");
  return *it->second;
}

std::string leaf(const ptree &t, const std::string &field) {
  if (!t.empty())
    bad(field + " is not a value");
  return t.data();
}

// ── the digest's bytes: fixed little-endian forms ──

struct layer {
  sha256_hasher h;
  void u8(std::uint8_t v) { h.update(&v, 1); }
  void u16(std::uint16_t v) {
    const unsigned char b[2] = {static_cast<unsigned char>(v & 0xffu),
                                static_cast<unsigned char>(v >> 8)};
    h.update(b, 2);
  }
  void u32(std::uint32_t v) {
    unsigned char b[4];
    for (int i = 0; i < 4; ++i)
      b[i] = static_cast<unsigned char>((v >> (8 * i)) & 0xffu);
    h.update(b, 4);
  }
  void u64(std::uint64_t v) {
    unsigned char b[8];
    for (int i = 0; i < 8; ++i)
      b[i] = static_cast<unsigned char>((v >> (8 * i)) & 0xffu);
    h.update(b, 8);
  }
  void i32(std::int32_t v) { u32(static_cast<std::uint32_t>(v)); }
  // A NaN as one bit pattern: its sign and payload are the CPU's (x86 makes a negative one where
  // ARM and wasm make a positive one), not the world's.
  void f32(float v) {
    std::uint32_t bits = 0x7fc00000u;
    if (v == v)
      std::memcpy(&bits, &v, 4);
    u32(bits);
  }
  void f64(double v) {
    std::uint64_t bits = 0x7ff8000000000000ull;
    if (v == v)
      std::memcpy(&bits, &v, 8);
    u64(bits);
  }
  void str(const std::string &s) {
    u64(s.size());
    h.update(s);
  }
  template <class T, class F> void each(const std::vector<T> &v, F f) {
    u64(v.size());
    for (const T &x : v)
      f(x);
  }
  void mesh(const cvc::geometry &g) {
    const auto &pts = g.points();
    u64(pts.size());
    for (const auto &p : pts) {
      f64(p[0]);
      f64(p[1]);
      f64(p[2]);
    }
    const auto &tris = g.tris();
    u64(tris.size());
    for (const auto &t : tris) {
      u64(t[0]);
      u64(t[1]);
      u64(t[2]);
    }
    const auto &lines = g.lines();
    u64(lines.size());
    for (const auto &l : lines) {
      u64(l[0]);
      u64(l[1]);
    }
  }
};

} // namespace

// ── the spec ──

world_spec world_spec_of(const generated_world_params &effective,
                         std::map<std::string, world_input> inputs) {
  world_spec s;
  s.params = effective;
  generated_world_params &p = s.params;
  check_enums(p);
  p.half_m = std::max(50.0, p.half_m);
  p.amp_m = quantized(p.amp_m, "amp_m");
  p.cell_m = quantized(p.cell_m, "cell_m");
  p.half_m = quantized(p.half_m, "half_m");
  p.water_level_m = quantized(p.water_level_m, "water_level_m");
  p.waterline_sliver_m = quantized(p.waterline_sliver_m, "waterline_sliver_m");
  if (!p.terrain_file.empty() && !inputs.count(world_input_terrain_file))
    inputs[world_input_terrain_file] = file_input(p.terrain_file);
  p.terrain_file.clear();
  for (const auto &[name, in] : inputs)
    if (!is_sha256(in.sha256))
      bad("input '" + name + "' has no SHA-256");
  s.inputs = std::move(inputs);
  return s;
}

generated_world_params world_params_of(const world_spec &s) { return s.params; }

std::string world_spec_canonical(const world_spec &s) { return spec_json(s, false); }
std::string world_spec_json(const world_spec &s) { return spec_json(s, true); }

std::map<std::string, std::string> world_spec_params(const world_spec &s) {
  return params_map(s.params);
}

world_spec world_spec_from_json(const std::string &text) {
  ptree root;
  try {
    std::istringstream in(text);
    boost::property_tree::read_json(in, root);
  } catch (const std::exception &e) {
    bad(std::string("not JSON: ") + e.what());
  }
  const auto top = keyed(root, "the spec");
  only(top, {"format", "generator", "inputs", "params", "seed"}, "the spec");
  if (leaf(need(top, "format", "the spec"), "format") != kFormat)
    bad("format is not " + std::string(kFormat));
  world_spec s;
  const auto gen = keyed(need(top, "generator", "the spec"), "generator");
  only(gen, {"name", "version"}, "generator");
  s.generator = leaf(need(gen, "name", "generator"), "generator.name");
  s.version = int(parse_integer(leaf(need(gen, "version", "generator"), "generator.version"),
                                "generator.version", 1, 1000000));
  s.params.seed = parse_seed(leaf(need(top, "seed", "the spec"), "seed"));

  generated_world_params &p = s.params;
  if (top.count("params")) {
    const auto par = keyed(*top.at("params"), "params");
    only(par,
         {"amp_m", "buildings", "cell_m", "city", "edge", "half_m", "max_terrain_n", "ontology",
          "preset", "raster_n", "rocks", "terrain", "theme", "tree_gen", "trees", "water_level_m",
          "waterline_sliver_m"},
         "params");
    const auto real = [&](const char *k, double &out) {
      if (par.count(k))
        out = from_millionths(parse_millionths(leaf(*par.at(k), k), k));
    };
    const auto whole = [&](const char *k, int &out, int lo, int hi) {
      if (par.count(k))
        out = int(parse_integer(leaf(*par.at(k), k), k, lo, hi));
    };
    const auto text_of = [&](const char *k, std::string &out) {
      if (par.count(k))
        out = leaf(*par.at(k), k);
    };
    real("amp_m", p.amp_m);
    real("cell_m", p.cell_m);
    real("half_m", p.half_m);
    real("water_level_m", p.water_level_m);
    real("waterline_sliver_m", p.waterline_sliver_m);
    whole("buildings", p.buildings, 0, 1000000000);
    whole("max_terrain_n", p.max_terrain_n, 2, 1000000);
    whole("raster_n", p.raster_n, 2, 1000000);
    whole("rocks", p.rocks, 0, 1000000000);
    whole("tree_gen", p.tree_gen, 0, 64);
    whole("trees", p.trees, 0, 1000000000);
    text_of("city", p.city);
    text_of("terrain", p.terrain);
    text_of("theme", p.theme);
    if (par.count("edge")) {
      p.edge = world_edge_from_name(leaf(*par.at("edge"), "edge"));
      if (p.edge < 0)
        bad("edge '" + par.at("edge")->data() + "' is unknown");
    }
    if (par.count("ontology")) {
      p.ontology = ontology_index(leaf(*par.at("ontology"), "ontology"));
      if (p.ontology < 0)
        bad("ontology '" + par.at("ontology")->data() + "' is unknown");
    }
    if (par.count("preset")) {
      p.preset = preset_index(leaf(*par.at("preset"), "preset"));
      if (p.preset < 0)
        bad("preset '" + par.at("preset")->data() + "' is unknown");
    }
  }
  p.half_m = std::max(50.0, p.half_m);
  p.terrain_file.clear();
  if (top.count("inputs")) {
    for (const auto &[name, node] : keyed(*top.at("inputs"), "inputs")) {
      const auto f = keyed(*node, "input '" + name + "'");
      only(f, {"sha256", "uri"}, "input '" + name + "'");
      world_input in;
      in.sha256 = leaf(need(f, "sha256", "input '" + name + "'"), name + ".sha256");
      if (f.count("uri"))
        in.uri = leaf(*f.at("uri"), name + ".uri");
      if (!is_sha256(in.sha256))
        bad("input '" + name + "' has no SHA-256");
      s.inputs[name] = in;
    }
  }
  return s;
}

std::string world_id(const world_spec &s) {
  const std::string bytes = world_spec_canonical(s);
  return sha256_hex(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size());
}

std::string world_short_id(const std::string &id) { return id.substr(0, 12); }

world_input file_input(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  if (!f)
    throw std::runtime_error("world spec: cannot read '" + path + "'");
  sha256_hasher h;
  char buf[1 << 16];
  while (f.read(buf, sizeof buf) || f.gcount() > 0)
    h.update(buf, static_cast<std::size_t>(f.gcount()));
  return world_input{h.hex(), path};
}

// ── the registry ──

namespace {
struct registry_slot {
  static constexpr const char *app_slot = "cvc.world.registry";
  std::mutex m;
  world_registry r;
};
} // namespace

std::string world_registry::add(const world_spec &s) {
  std::string id = world_id(s);
  _specs[id] = s;
  return id;
}

std::optional<world_spec> world_registry::find(const std::string &id_or_prefix) const {
  if (id_or_prefix.size() == 64) {
    const auto it = _specs.find(id_or_prefix);
    if (it == _specs.end())
      return std::nullopt;
    return it->second;
  }
  if (id_or_prefix.size() < 8)
    throw std::invalid_argument("world registry: an id prefix needs at least 8 characters");
  std::optional<world_spec> hit;
  for (auto it = _specs.lower_bound(id_or_prefix);
       it != _specs.end() && it->first.compare(0, id_or_prefix.size(), id_or_prefix) == 0; ++it) {
    if (hit)
      throw std::invalid_argument("world registry: '" + id_or_prefix +
                                  "' names more than one world");
    hit = it->second;
  }
  return hit;
}

std::vector<std::string> world_registry::ids() const {
  std::vector<std::string> out;
  for (const auto &kv : _specs)
    out.push_back(kv.first);
  return out;
}

std::size_t world_registry::load_jsonl(const std::string &path) {
  std::ifstream f(path);
  if (!f)
    throw std::runtime_error("world registry: cannot read '" + path + "'");
  std::size_t n = 0, line_no = 0;
  for (std::string line; std::getline(f, line);) {
    ++line_no;
    if (line.find_first_not_of(" \t\r") == std::string::npos)
      continue;
    try {
      add(world_spec_from_json(line));
    } catch (const std::invalid_argument &e) {
      throw std::invalid_argument(path + ":" + std::to_string(line_no) + ": " + e.what());
    }
    ++n;
  }
  return n;
}

void world_registry::save_jsonl(const std::string &path) const {
  std::ofstream f(path, std::ios::binary);
  if (!f)
    throw std::runtime_error("world registry: cannot write '" + path + "'");
  for (const auto &kv : _specs)
    f << world_spec_json(kv.second) << "\n";
}

world_registry &world_registry_of(cvc::app &app) { return app.slot<registry_slot>().r; }

world_spec resolve_world(cvc::app &app, const std::string &id_or_prefix) {
  registry_slot &slot = app.slot<registry_slot>();
  std::lock_guard<std::mutex> lock(slot.m);
  const std::optional<world_spec> s = slot.r.find(id_or_prefix);
  if (!s)
    throw std::invalid_argument("world registry: no world '" + id_or_prefix + "'");
  return *s;
}

// ── the digest ──

world_digest_result world_digest(const generated_world &w) {
  world_digest_result out;
  const auto done = [&](const char *name, layer &l) { out.layers.emplace_back(name, l.h.hex()); };

  {
    layer l;
    if (w.terrain) {
      const cvc::height_field &t = *w.terrain;
      l.i32(t.rows());
      l.i32(t.cols());
      l.f64(t.x0());
      l.f64(t.y0());
      l.f64(t.dx());
      l.f64(t.dy());
      l.each(t.heights(), [&](float h) { l.f32(h); });
      l.each(t.cell_materials(), [&](std::uint16_t m) { l.u16(m); });
    } else {
      l.i32(0);
    }
    done("terrain", l);
  }
  {
    layer l;
    const raster_out &r = w.raster;
    l.i32(r.rows);
    l.i32(r.cols);
    l.f64(w.grid.min_x);
    l.f64(w.grid.min_y);
    l.f64(w.grid.max_x);
    l.f64(w.grid.max_y);
    l.each(r.klass, [&](std::uint16_t v) { l.u16(v); });
    l.each(r.risk_raw, [&](float v) { l.f32(v); });
    l.each(r.hard, [&](std::uint8_t v) { l.u8(v); });
    l.each(r.occupancy, [&](std::uint8_t v) { l.u8(v); });
    l.each(r.height, [&](float v) { l.f32(v); });
    l.each(r.layer_owner, [&](std::uint8_t v) { l.u8(v); });
    done("raster", l);
  }
  {
    layer l;
    l.each(w.streets.nodes, [&](const road_node &n) {
      l.f64(n.x);
      l.f64(n.y);
      l.i32(n.degree);
    });
    l.each(w.streets.segments, [&](const road_segment &s) {
      l.i32(s.a);
      l.i32(s.b);
      l.f64(s.width);
      l.u8(s.arterial ? 1 : 0);
      l.i32(static_cast<std::int32_t>(s.kind));
    });
    done("streets", l);
  }
  {
    layer l;
    l.mesh(w.buildings);
    l.u64(w.building_count);
    l.u8(w.archetypes ? 1 : 0);
    done("buildings", l);
  }
  {
    layer l;
    l.mesh(w.roads);
    done("roads", l);
  }
  {
    layer l;
    l.mesh(w.props);
    l.mesh(w.foliage);
    l.mesh(w.needles);
    done("props", l);
  }
  {
    layer l;
    l.each(w.model_assets, [&](const model_asset &a) { l.str(a.name); });
    l.each(w.models, [&](const generated_world::model_instance &m) {
      l.i32(m.asset);
      l.f64(m.x);
      l.f64(m.y);
      l.f64(m.z);
      l.f64(m.yaw);
      l.f64(m.scale);
    });
    done("models", l);
  }
  {
    layer l;
    l.f64(w.params.water_level_m);
    l.i32(w.params.edge);
    l.u64(w.waterline_slivers);
    done("water", l);
  }

  sha256_hasher all;
  for (const auto &[name, digest] : out.layers) {
    all.update(name);
    all.update("\0", 1);
    all.update(digest);
    all.update("\n", 1);
  }
  out.digest = all.hex();
  return out;
}

// ── a world from its spec ──

std::map<std::string, std::string> world_input_paths(cvc::app &app, const world_spec &s,
                                                     const world_input_resolver &resolve) {
  if (s.generator != "generated_world")
    bad("generator '" + s.generator + "' is not one this build makes");
  if (s.version != generated_world_version)
    bad("generated_world version " + std::to_string(s.version) + "; this build makes version " +
        std::to_string(generated_world_version));
  std::map<std::string, std::string> out;
  // The theme's assets: the spec's, by what the generator reads of each, and no other (F8).
  const std::map<std::string, world_input> themed = theme_asset_inputs(app, s.params.theme);
  for (const auto &[name, in] : themed)
    if (!s.inputs.count(name))
      bad("input '" + name +
          "' is in this host's catalog, and the spec's world was made without it");
  for (const auto &[name, in] : s.inputs) {
    if (name.rfind(world_input_theme_asset, 0) == 0) {
      const auto here = themed.find(name);
      if (here == themed.end())
        bad("input '" + name + "' (" + in.sha256.substr(0, 12) + ") is not in this host's catalog");
      if (here->second.sha256 != in.sha256)
        bad("input '" + name + "' in this host's catalog is " + here->second.sha256.substr(0, 12) +
            ", not the spec's " + in.sha256.substr(0, 12));
      continue;
    }
    if (name != world_input_building_library && name != world_input_terrain_file)
      bad("input '" + name + "' is not one generated_world reads");
    const std::string path = resolve ? resolve(name, in) : in.uri;
    if (path.empty())
      bad("input '" + name + "' (" + in.sha256.substr(0, 12) + ") is not on this host");
    world_input here;
    try {
      here = file_input(app, path);
    } catch (const std::runtime_error &) {
      bad("input '" + name + "' is not at '" + path + "'");
    }
    if (here.sha256 != in.sha256)
      bad("input '" + name + "' at '" + path + "' is " + here.sha256.substr(0, 12) +
          ", not the spec's " + in.sha256.substr(0, 12));
    out[name] = path;
  }
  return out;
}

generated_world generate_world(cvc::app &app, const world_spec &s,
                               const world_input_resolver &resolve) {
  const std::map<std::string, std::string> paths = world_input_paths(app, s, resolve);
  generated_world_params p = world_params_of(s);
  std::shared_ptr<const building_library> library;
  if (const auto it = paths.find(world_input_terrain_file); it != paths.end())
    p.terrain_file = it->second;
  if (const auto it = paths.find(world_input_building_library); it != paths.end()) {
    library = building_library_at(app, it->second).library;
    // A library this build cannot read (no model loader, or no buildings in it) would make the
    // procedural city instead: another world under the same spec.
    if (library->empty())
      bad("input 'building_library' at '" + it->second + "' has no buildings this build can read");
  }
  {
    registry_slot &slot = app.slot<registry_slot>();
    std::lock_guard<std::mutex> lock(slot.m);
    slot.r.add(s);
  }
  return generate_world(app, p, library ? library.get() : nullptr);
}

std::string theme_asset_bytes(const model_asset &a) {
  return jobj({{"base_z", decimal(to_millionths(a.base_z, "base_z"))},
               {"centre_x", decimal(to_millionths(a.centre_x, "centre_x"))},
               {"centre_y", decimal(to_millionths(a.centre_y, "centre_y"))},
               {"half_x", decimal(to_millionths(a.half_x, "half_x"))},
               {"half_y", decimal(to_millionths(a.half_y, "half_y"))},
               {"height", decimal(to_millionths(a.height, "height"))},
               {"kind", jstr(model_kind_name(a.kind))},
               {"name", jstr(a.name)}});
}

std::map<std::string, world_input> theme_asset_inputs(cvc::app &app, const std::string &theme) {
  std::map<std::string, world_input> out;
  world_theme t;
  if (theme.empty() || !find_world_theme(app, theme, t))
    return out;
  const model_catalog &catalog = model_catalog_of(app);
  const auto add = [&](const std::string &asset) {
    model_asset a;
    if (!catalog.find(asset, a))
      return;
    const std::string bytes = theme_asset_bytes(a);
    world_input in;
    in.sha256 = sha256_hex(reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size());
    in.uri = !a.dir.empty() ? a.dir : a.data_node;
    out[std::string(world_input_theme_asset) + asset] = in;
  };
  for (const building_archetype_rule &r : t.buildings)
    add(r.asset);
  for (const tree_archetype_rule &r : t.trees)
    add(r.asset);
  return out;
}

std::uint64_t next_world_seed(std::uint64_t seed) {
  return seed * 6364136223846793005ull + 1442695040888963407ull;
}

// ── what a host gives a spec ──

std::uint64_t world_seed_from_text(const std::string &text) {
  std::size_t a = 0, b = text.size();
  while (a < b && std::isspace(static_cast<unsigned char>(text[a])))
    ++a;
  while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1])))
    --b;
  const std::string t = text.substr(a, b - a);
  if (!t.empty() && std::all_of(t.begin(), t.end(), [](char c) { return c >= '0' && c <= '9'; }))
    return parse_seed(t);
  // A real's text, from before seeds were exact: whole and in range, read without a locale.
  try {
    const std::int64_t q = parse_millionths(t, "seed");
    if (q < 0 || q % 1000000 != 0)
      bad("seed: '" + t + "' is not a whole number from 0");
    return std::uint64_t(q / 1000000);
  } catch (const std::invalid_argument &) {
  }
  // Past 9.2e12 (a double's 17-digit text of a big seed): whole by then, below 2^64.
  double v = 0.0;
  std::istringstream in(t);
  in.imbue(std::locale::classic());
  if (!(in >> v) || !(in >> std::ws).eof() || !std::isfinite(v) || v < 0.0 ||
      v >= 18446744073709551616.0 || v != std::floor(v))
    bad("seed: '" + t + "' is not an unsigned 64-bit integer");
  return static_cast<std::uint64_t>(v);
}

std::string world_seed_text(std::uint64_t seed) { return std::to_string(seed); }

generated_world_params effective_world_params(const std::string &json) {
  ptree j;
  try {
    std::istringstream in(json.empty() ? std::string("{}") : json);
    boost::property_tree::read_json(in, j);
  } catch (const std::exception &e) {
    throw std::runtime_error(std::string("world params are not a JSON object: ") + e.what());
  }
  generated_world_params base;
  if (const auto preset = j.get_optional<int>("preset")) {
    base.preset = *preset;
    apply_world_preset(base);
  }
  return generated_world_params_from_json(json.empty() ? std::string("{}") : json, base);
}

std::vector<std::string> building_library_search(const std::string &given) {
  std::vector<std::string> paths;
  if (!given.empty())
    paths.push_back(given);
  if (const char *env = std::getenv("CVC_NAV_BUNDLE"); env && *env) {
    const std::string e(env);
    paths.insert(paths.end(), {e, e + "/buildings.glb", e + "/austin_south/buildings.glb"});
  }
  paths.push_back("/bundle/buildings.glb");
  return paths;
}

namespace {
// Each app's building libraries and file hashes, once per path (the Austin bundle is thousands of
// meshes, and a big file takes a while to hash).
struct input_files {
  static constexpr const char *app_slot = "cvc.world.input-files";
  std::mutex m;
  std::map<std::string, building_library_file> libraries;
  struct hashed {
    std::uintmax_t size = 0;
    std::filesystem::file_time_type time;
    world_input input;
  };
  std::map<std::string, hashed> hashes;
};
} // namespace

world_input file_input(cvc::app &app, const std::string &path) {
  std::error_code ec;
  const std::uintmax_t size = std::filesystem::file_size(path, ec);
  const std::filesystem::file_time_type time =
      ec ? std::filesystem::file_time_type() : std::filesystem::last_write_time(path, ec);
  if (ec)
    return file_input(path); // not a plain file here: read (and refused) as it is
  input_files &f = app.slot<input_files>();
  {
    std::lock_guard<std::mutex> lock(f.m);
    const auto it = f.hashes.find(path);
    if (it != f.hashes.end() && it->second.size == size && it->second.time == time)
      return it->second.input;
  }
  const world_input in = file_input(path);
  std::lock_guard<std::mutex> lock(f.m);
  f.hashes[path] = {size, time, in};
  return in;
}

building_library_file building_library_at(cvc::app &app, const std::string &path) {
  input_files &f = app.slot<input_files>();
  {
    std::lock_guard<std::mutex> lock(f.m);
    const auto it = f.libraries.find(path);
    if (it != f.libraries.end())
      return it->second;
  }
  building_library_file out;
  out.path = path;
  out.library = std::make_shared<const building_library>(
      path.empty() ? building_library() : load_building_library(app, path));
  if (!out.library->empty()) {
    try {
      out.input = file_input(app, path);
    } catch (const std::runtime_error &) {
      out.library = std::make_shared<const building_library>();
    }
  }
  std::lock_guard<std::mutex> lock(f.m);
  return f.libraries.emplace(path, out).first->second;
}

building_library_file find_building_library(cvc::app &app, const std::string &given,
                                            std::string *why) {
  for (const std::string &p : building_library_search(given)) {
    building_library_file L = building_library_at(app, p);
    if (!L.empty())
      return L;
    if (why && p == given && !given.empty())
      *why = "'" + given + "' holds no buildings";
  }
  return building_library_at(app, "");
}

} // namespace world
} // namespace cvc

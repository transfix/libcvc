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

#include "../core/input_trace_json.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cvc/nav/nav_scrub.h>
#include <cvc/nav/run_collection.h>
#include <cvc/nav/run_log.h>
#include <cvc/world/world_family.h>
#include <cvc/world/world_spec.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace cvc {
namespace nav {

namespace tj = cvc::trace_json;
namespace fs = std::filesystem;

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

std::string read_text(const std::string &path) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    throw std::runtime_error("run_collection: can't read " + path);
  std::ostringstream o;
  o << in.rdbuf();
  return o.str();
}

std::vector<std::string_view> lines_of(const std::string &text) {
  std::vector<std::string_view> out;
  std::size_t at = 0;
  while (at < text.size()) {
    std::size_t nl = text.find('\n', at);
    if (nl == std::string::npos)
      nl = text.size();
    std::string_view l(text.data() + at, nl - at);
    while (!l.empty() && (l.back() == '\r' || l.back() == ' ' || l.back() == '\t'))
      l.remove_suffix(1);
    while (!l.empty() && (l.front() == ' ' || l.front() == '\t'))
      l.remove_prefix(1);
    if (!l.empty())
      out.push_back(l);
    at = nl + 1;
  }
  return out;
}

// A scalar JSON value as a cell (objects and arrays are not cells).
bool cell_of(const tj::value &v, run_value &out) {
  switch (v.t) {
  case tj::value::type::number:
    out = run_value::number(v.number("value"));
    return true;
  case tj::value::type::boolean:
    out = run_value::number(v.b ? 1.0 : 0.0);
    return true;
  case tj::value::type::string:
    out = run_value::string(v.s);
    return true;
  case tj::value::type::null:
    out = run_value::number(kNaN);
    return true;
  default:
    return false;
  }
}

// Every scalar leaf of an object as `prefix<key>`, nested objects joined with dots.
void flatten(const tj::value &obj, const std::string &prefix,
             std::map<std::string, run_value> &out) {
  if (!obj.is_object())
    return;
  for (std::size_t i = 0; i < obj.a.size(); ++i) {
    const std::string name = prefix + obj.keys[i];
    if (obj.a[i].is_object()) {
      flatten(obj.a[i], name + ".", out);
      continue;
    }
    run_value c;
    if (cell_of(obj.a[i], c))
      out[name] = std::move(c);
  }
}

std::string resolve_path(const std::string &base, const std::string &p) {
  if (p.empty() || base.empty() || fs::path(p).is_absolute())
    return p;
  // '/'-separated on every platform, so a path reads the same in a collection made anywhere
  return (fs::path(base) / p).lexically_normal().generic_string();
}

std::string relative_to(const fs::path &p, const fs::path &dir) {
  std::error_code ec;
  fs::path r = fs::relative(p, dir, ec);
  return ec ? p.string() : r.generic_string();
}

bool ends_with(const std::string &s, const std::string &suffix) {
  return s.size() >= suffix.size() &&
         s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool hex64(const std::string &s) {
  if (s.size() != 64)
    return false;
  for (char ch : s)
    if (!std::isxdigit(static_cast<unsigned char>(ch)))
      return false;
  return true;
}

// A spec's effective params as world.<param> cells, with its seed, generator and version.
void spec_cells(const world::world_spec &spec, std::map<std::string, run_value> &cells) {
  const tj::value sj = tj::parse(world::world_spec_json(spec));
  if (const tj::value *params = sj.get("params"))
    flatten(*params, "world.", cells);
  if (const tj::value *seed = sj.get("seed"); seed && seed->is_number())
    cells["world.seed"] = run_value::number(seed->number("seed"));
  cells["world.generator"] = run_value::string(spec.generator);
  cells["world.version"] = run_value::number(spec.version);
}

// ── the expression language ──

struct expr_node {
  enum class op { lit_num, lit_str, column, cmp, in, and_, or_, not_ };
  op kind = op::lit_num;
  double num = kNaN;
  std::string str; // a literal's text, a column's name, or a comparison's operator
  std::vector<std::unique_ptr<expr_node>> kids;
};

class expr_parser {
public:
  explicit expr_parser(const std::string &s) : s_(s) {}

  std::unique_ptr<expr_node> parse() {
    skip();
    if (at_ >= s_.size())
      return nullptr;
    auto e = parse_or();
    skip();
    if (at_ < s_.size())
      fail("unexpected '" + std::string(1, s_[at_]) + "'");
    return e;
  }

private:
  [[noreturn]] void fail(const std::string &why) const {
    throw std::invalid_argument("run_collection::where: " + why + " at offset " +
                                std::to_string(at_) + " of \"" + s_ + "\"");
  }
  void skip() {
    while (at_ < s_.size() && std::isspace(static_cast<unsigned char>(s_[at_])))
      ++at_;
  }
  bool eat(const char *tok) {
    skip();
    const std::size_t n = std::char_traits<char>::length(tok);
    if (s_.compare(at_, n, tok) == 0) {
      at_ += n;
      return true;
    }
    return false;
  }
  static bool name_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '.' || c == ':';
  }

  std::unique_ptr<expr_node> parse_or() {
    auto l = parse_and();
    while (eat("||")) {
      auto n = std::make_unique<expr_node>();
      n->kind = expr_node::op::or_;
      n->kids.push_back(std::move(l));
      n->kids.push_back(parse_and());
      l = std::move(n);
    }
    return l;
  }
  std::unique_ptr<expr_node> parse_and() {
    auto l = parse_not();
    while (eat("&&")) {
      auto n = std::make_unique<expr_node>();
      n->kind = expr_node::op::and_;
      n->kids.push_back(std::move(l));
      n->kids.push_back(parse_not());
      l = std::move(n);
    }
    return l;
  }
  std::unique_ptr<expr_node> parse_not() {
    skip();
    if (at_ < s_.size() && s_[at_] == '!' && (at_ + 1 >= s_.size() || s_[at_ + 1] != '=')) {
      ++at_;
      auto n = std::make_unique<expr_node>();
      n->kind = expr_node::op::not_;
      n->kids.push_back(parse_not());
      return n;
    }
    return parse_cmp();
  }
  std::unique_ptr<expr_node> parse_cmp() {
    skip();
    if (eat("(")) {
      auto e = parse_or();
      if (!eat(")"))
        fail("expected ')'");
      return e;
    }
    auto l = parse_term();
    static const char *const ops[] = {"==", "!=", "<=", ">=", "<", ">"};
    for (const char *op : ops) {
      if (eat(op)) {
        auto n = std::make_unique<expr_node>();
        n->kind = expr_node::op::cmp;
        n->str = op;
        n->kids.push_back(std::move(l));
        n->kids.push_back(parse_term());
        return n;
      }
    }
    skip();
    if (s_.compare(at_, 2, "in") == 0 && (at_ + 2 >= s_.size() || !name_char(s_[at_ + 2]))) {
      at_ += 2;
      if (!eat("["))
        fail("expected '[' after in");
      auto n = std::make_unique<expr_node>();
      n->kind = expr_node::op::in;
      n->kids.push_back(std::move(l));
      if (!eat("]")) {
        do
          n->kids.push_back(parse_term());
        while (eat(","));
        if (!eat("]"))
          fail("expected ']'");
      }
      return n;
    }
    if (l->kind == expr_node::op::column) // a bare column: true when it is a nonzero number
      return l;
    fail("expected a comparison");
  }
  std::unique_ptr<expr_node> parse_term() {
    skip();
    if (at_ >= s_.size())
      fail("expected a value");
    auto n = std::make_unique<expr_node>();
    const char c = s_[at_];
    if (c == '\'' || c == '"') {
      const char q = c;
      std::size_t end = s_.find(q, at_ + 1);
      if (end == std::string::npos)
        fail("unterminated text");
      n->kind = expr_node::op::lit_str;
      n->str = s_.substr(at_ + 1, end - at_ - 1);
      at_ = end + 1;
      return n;
    }
    if (c == '`') {
      std::size_t end = s_.find('`', at_ + 1);
      if (end == std::string::npos)
        fail("unterminated `column`");
      n->kind = expr_node::op::column;
      n->str = s_.substr(at_ + 1, end - at_ - 1);
      at_ = end + 1;
      return n;
    }
    if (std::isdigit(static_cast<unsigned char>(c)) || c == '-' || c == '+' || c == '.') {
      std::size_t used = 0;
      try {
        n->num = std::stod(s_.substr(at_), &used);
      } catch (const std::exception &) {
        fail("malformed number");
      }
      n->kind = expr_node::op::lit_num;
      at_ += used;
      return n;
    }
    if (name_char(c)) {
      std::size_t end = at_;
      while (end < s_.size() && name_char(s_[end]))
        ++end;
      n->kind = expr_node::op::column;
      n->str = s_.substr(at_, end - at_);
      at_ = end;
      if (n->str == "true" || n->str == "false") {
        n->kind = expr_node::op::lit_num;
        n->num = n->str == "true" ? 1.0 : 0.0;
      }
      return n;
    }
    fail("unexpected '" + std::string(1, c) + "'");
  }

  const std::string &s_;
  std::size_t at_ = 0;
};

// A term's value on a row: true when it has one.
bool term_value(const expr_node &n, const run_row &r, run_value &out) {
  switch (n.kind) {
  case expr_node::op::lit_num:
    out = run_value::number(n.num);
    return true;
  case expr_node::op::lit_str:
    out = run_value::string(n.str);
    return true;
  case expr_node::op::column: {
    const run_value *v = r.get(n.str);
    if (!v || (!v->text && std::isnan(v->num)))
      return false;
    out = *v;
    return true;
  }
  default:
    return false;
  }
}

bool compare(const run_value &l, const run_value &r, const std::string &op) {
  if (l.text != r.text)
    return false;
  int c = 0;
  if (l.text)
    c = l.str < r.str ? -1 : (l.str > r.str ? 1 : 0);
  else
    c = l.num < r.num ? -1 : (l.num > r.num ? 1 : 0);
  if (op == "==")
    return c == 0;
  if (op == "!=")
    return c != 0;
  if (op == "<")
    return c < 0;
  if (op == "<=")
    return c <= 0;
  if (op == ">")
    return c > 0;
  return c >= 0;
}

bool eval(const expr_node &n, const run_row &r) {
  switch (n.kind) {
  case expr_node::op::and_:
    return eval(*n.kids[0], r) && eval(*n.kids[1], r);
  case expr_node::op::or_:
    return eval(*n.kids[0], r) || eval(*n.kids[1], r);
  case expr_node::op::not_:
    return !eval(*n.kids[0], r);
  case expr_node::op::column: {
    const run_value *v = r.get(n.str);
    return v && !v->text && !std::isnan(v->num) && v->num != 0.0;
  }
  case expr_node::op::cmp: {
    run_value l, rv;
    if (!term_value(*n.kids[0], r, l) || !term_value(*n.kids[1], r, rv))
      return false;
    return compare(l, rv, n.str);
  }
  case expr_node::op::in: {
    run_value l;
    if (!term_value(*n.kids[0], r, l))
      return false;
    for (std::size_t i = 1; i < n.kids.size(); ++i) {
      run_value v;
      if (term_value(*n.kids[i], r, v) && compare(l, v, "=="))
        return true;
    }
    return false;
  }
  default:
    return false;
  }
}

// ── the bootstrap's draws: integer work only ──

struct splitmix64 {
  std::uint64_t s;
  std::uint64_t next() {
    std::uint64_t z = (s += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
  }
  // Uniform in [0, n), unbiased (rejection below the largest multiple of n).
  std::uint64_t below(std::uint64_t n) {
    const std::uint64_t threshold = (0 - n) % n;
    for (;;) {
      const std::uint64_t r = next();
      if (r >= threshold)
        return r % n;
    }
  }
};

std::uint64_t stream_seed(std::uint64_t seed, std::uint64_t cell) {
  splitmix64 g{seed ^ (cell * 0xD1B54A32D192ED03ull)};
  return g.next();
}

// The q-quantile of sorted values, interpolated linearly between order statistics.
double quantile(const std::vector<double> &sorted, double q) {
  if (sorted.empty())
    return kNaN;
  const double h = (static_cast<double>(sorted.size()) - 1.0) * q;
  const auto lo = static_cast<std::size_t>(std::floor(h));
  const std::size_t hi = std::min(lo + 1, sorted.size() - 1);
  return sorted[lo] + (h - static_cast<double>(lo)) * (sorted[hi] - sorted[lo]);
}

// One cell's data: per cluster, its values (aggregate) or its (x, d) pairs (contrast, trend).
struct cluster_data {
  std::vector<double> y;
  std::vector<double> x;
};

struct boot_out {
  double mean = kNaN;
  std::vector<double> draws; // sorted
};

// The mean over every value, and its two-level bootstrap (clusters, then values within each).
boot_out boot_mean(const std::vector<cluster_data> &clusters, const run_ci &ci,
                   std::uint64_t cell) {
  boot_out o;
  double sum = 0.0;
  std::size_t n = 0;
  for (const auto &c : clusters)
    for (double v : c.y) {
      sum += v;
      ++n;
    }
  if (n == 0)
    return o;
  o.mean = sum / static_cast<double>(n);
  splitmix64 g{stream_seed(ci.seed, cell)};
  const std::uint64_t k = clusters.size();
  o.draws.reserve(static_cast<std::size_t>(std::max(0, ci.resamples)));
  for (int r = 0; r < ci.resamples; ++r) {
    double s = 0.0;
    std::size_t m = 0;
    for (std::uint64_t j = 0; j < k; ++j) {
      const cluster_data &c = clusters[static_cast<std::size_t>(g.below(k))];
      const std::uint64_t nc = c.y.size();
      for (std::uint64_t e = 0; e < nc; ++e)
        s += c.y[static_cast<std::size_t>(g.below(nc))];
      m += c.y.size();
    }
    o.draws.push_back(m ? s / static_cast<double>(m) : kNaN);
  }
  std::sort(o.draws.begin(), o.draws.end());
  return o;
}

struct slope_sums {
  double n = 0, sx = 0, sy = 0, sxx = 0, sxy = 0;
  void add(double x, double y) {
    n += 1;
    sx += x;
    sy += y;
    sxx += x * x;
    sxy += x * y;
  }
  double slope() const {
    const double var = n * sxx - sx * sx;
    return (n < 2 || var <= 0.0) ? kNaN : (n * sxy - sx * sy) / var;
  }
};

boot_out boot_slope(const std::vector<cluster_data> &clusters, const run_ci &ci,
                    std::uint64_t cell) {
  boot_out o;
  slope_sums all;
  for (const auto &c : clusters)
    for (std::size_t i = 0; i < c.y.size(); ++i)
      all.add(c.x[i], c.y[i]);
  o.mean = all.slope();
  if (std::isnan(o.mean))
    return o;
  splitmix64 g{stream_seed(ci.seed, cell)};
  const std::uint64_t k = clusters.size();
  for (int r = 0; r < ci.resamples; ++r) {
    slope_sums s;
    for (std::uint64_t j = 0; j < k; ++j) {
      const cluster_data &c = clusters[static_cast<std::size_t>(g.below(k))];
      const std::uint64_t nc = c.y.size();
      for (std::uint64_t e = 0; e < nc; ++e) {
        const auto i = static_cast<std::size_t>(g.below(nc));
        s.add(c.x[i], c.y[i]);
      }
    }
    const double v = s.slope();
    if (!std::isnan(v))
      o.draws.push_back(v);
  }
  std::sort(o.draws.begin(), o.draws.end());
  return o;
}

// Two-sided bootstrap p for "the mean is 0": twice the smaller tail, (k + 1) / (R + 1).
double boot_p(const std::vector<double> &draws) {
  if (draws.empty())
    return kNaN;
  std::size_t le = 0, ge = 0;
  for (double d : draws) {
    le += d <= 0.0;
    ge += d >= 0.0;
  }
  const double r = static_cast<double>(draws.size());
  const double tail = (static_cast<double>(std::min(le, ge)) + 1.0) / (r + 1.0);
  return std::min(1.0, 2.0 * tail);
}

void holm(std::vector<run_cell> &cells) {
  std::vector<std::size_t> idx;
  for (std::size_t i = 0; i < cells.size(); ++i)
    if (!std::isnan(cells[i].p))
      idx.push_back(i);
  std::sort(idx.begin(), idx.end(),
            [&](std::size_t a, std::size_t b) { return cells[a].p < cells[b].p; });
  const double m = static_cast<double>(idx.size());
  double running = 0.0;
  for (std::size_t j = 0; j < idx.size(); ++j) {
    const double adj = std::min(1.0, (m - static_cast<double>(j)) * cells[idx[j]].p);
    running = std::max(running, adj);
    cells[idx[j]].p_holm = running;
  }
}

// ── bins ──

// An edge for a bin's label: six significant digits (the edge itself keeps every digit).
std::string short_text(double d) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.6g", d);
  return buf;
}

struct bin_key {
  std::string label;
  double lo = kNaN, hi = kNaN;
  double order = kNaN; // a number to sort by, NaN for text
};

class binner {
public:
  binner(const run_collection &c, const std::vector<std::size_t> &rows, const run_bins &b,
         const std::string &cluster)
      : b_(b) {
    if (b_.column.empty() || b_.each)
      return;
    edges_ = b_.edges;
    if (b_.quantiles > 1) {
      std::map<std::string, double> per_cluster; // one value per world
      for (std::size_t i : rows) {
        const run_row &r = c.episodes()[i];
        const double v = r.num(b_.column);
        if (!std::isnan(v))
          per_cluster.emplace(r.text(cluster), v);
      }
      std::vector<double> vals;
      for (const auto &kv : per_cluster)
        vals.push_back(kv.second);
      std::sort(vals.begin(), vals.end());
      edges_.clear();
      for (int q = 0; q <= b_.quantiles; ++q) {
        const double e = quantile(vals, static_cast<double>(q) / b_.quantiles);
        if (!std::isnan(e) && (edges_.empty() || e > edges_.back()))
          edges_.push_back(e);
      }
    }
  }

  // The row's bin, or false when it falls in none.
  bool of(const run_row &r, bin_key &k) const {
    if (b_.column.empty()) {
      k = {};
      return true;
    }
    const run_value *v = r.get(b_.column);
    if (!v)
      return false;
    if (b_.each) {
      if (!v->text && std::isnan(v->num))
        return false;
      k.label = v->as_text();
      k.order = v->text ? kNaN : v->num;
      k.lo = k.hi = k.order;
      return true;
    }
    if (v->text || std::isnan(v->num) || edges_.size() < 2)
      return false;
    for (std::size_t i = 0; i + 1 < edges_.size(); ++i) {
      const bool last = i + 2 == edges_.size();
      if (v->num >= edges_[i] && (v->num < edges_[i + 1] || (last && v->num <= edges_[i + 1]))) {
        k.lo = edges_[i];
        k.hi = edges_[i + 1];
        k.order = k.lo;
        k.label = "[" + short_text(k.lo) + ", " + short_text(k.hi) + (last ? "]" : ")");
        return true;
      }
    }
    return false;
  }

  const std::vector<double> &edges() const { return edges_; }

private:
  run_bins b_;
  std::vector<double> edges_;
};

// Cells in a stable order: by group text, then the bin's number (text bins by label).
struct cell_order {
  bool operator()(const std::pair<std::vector<std::string>, bin_key> &a,
                  const std::pair<std::vector<std::string>, bin_key> &b) const {
    if (a.first != b.first)
      return a.first < b.first;
    const bool an = !std::isnan(a.second.order), bn = !std::isnan(b.second.order);
    if (an && bn && a.second.order != b.second.order)
      return a.second.order < b.second.order;
    if (an != bn)
      return an;
    return a.second.label < b.second.label;
  }
};

using cell_map = std::map<std::pair<std::vector<std::string>, bin_key>,
                          std::map<std::string, cluster_data>, cell_order>;

void interval(run_cell &cell, const boot_out &bo, const run_ci &ci) {
  cell.mean = bo.mean;
  const double a = (1.0 - ci.level) / 2.0;
  cell.lo = quantile(bo.draws, a);
  cell.hi = quantile(bo.draws, 1.0 - a);
}

std::vector<cluster_data> clusters_of(const std::map<std::string, cluster_data> &m) {
  std::vector<cluster_data> out;
  out.reserve(m.size());
  for (const auto &kv : m)
    out.push_back(kv.second);
  return out;
}

void json_num(std::string &out, double d) { out += tj::number(d); }

void json_bins(std::string &out, const run_bins &b) {
  out += "{\"column\":";
  tj::append_string(out, b.column);
  out += ",\"each\":";
  out += b.each ? "true" : "false";
  out += ",\"quantiles\":" + std::to_string(b.quantiles) + ",\"edges\":[";
  for (std::size_t i = 0; i < b.edges.size(); ++i) {
    if (i)
      out += ',';
    json_num(out, b.edges[i]);
  }
  out += "]}";
}

void json_ci(std::string &out, const run_ci &ci) {
  out += "{\"resamples\":" + std::to_string(ci.resamples) + ",\"seed\":" + tj::number(ci.seed) +
         ",\"level\":" + tj::number(ci.level) + ",\"cluster\":";
  tj::append_string(out, ci.cluster);
  out += "}";
}

void json_cells(std::string &out, const std::vector<run_cell> &cells, bool contrast) {
  out += "[";
  for (std::size_t i = 0; i < cells.size(); ++i) {
    const run_cell &c = cells[i];
    if (i)
      out += ',';
    out += "{\"group\":[";
    for (std::size_t g = 0; g < c.group.size(); ++g) {
      if (g)
        out += ',';
      tj::append_string(out, c.group[g]);
    }
    out += "],\"bin\":";
    tj::append_string(out, c.bin);
    out += ",\"bin_lo\":" + tj::number(c.bin_lo) + ",\"bin_hi\":" + tj::number(c.bin_hi) +
           ",\"clusters\":" + std::to_string(c.clusters) + ",\"n\":" + std::to_string(c.n) +
           ",\"mean\":" + tj::number(c.mean) + ",\"lo\":" + tj::number(c.lo) +
           ",\"hi\":" + tj::number(c.hi);
    if (contrast)
      out += ",\"p\":" + tj::number(c.p) + ",\"p_holm\":" + tj::number(c.p_holm) +
             ",\"lo_all\":" + tj::number(c.lo_all) + ",\"hi_all\":" + tj::number(c.hi_all);
    out += "}";
  }
  out += "]";
}

} // namespace

// ── cells and rows ──

std::string run_value::as_text() const {
  if (text)
    return str;
  if (std::isnan(num))
    return "";
  std::string s = tj::number(num);
  return s == "null" ? "" : s;
}

const run_value *run_row::get(const std::string &column) const {
  auto it = cells.find(column);
  if (it != cells.end())
    return &it->second;
  if (world) {
    auto w = world->find(column);
    if (w != world->end())
      return &w->second;
  }
  return nullptr;
}

std::map<std::string, run_value> run_row::all_cells() const {
  std::map<std::string, run_value> out = cells;
  if (world)
    for (const auto &[k, v] : *world)
      out.emplace(k, v);
  return out;
}

double run_row::num(const std::string &column) const {
  const run_value *v = get(column);
  return (v && !v->text) ? v->num : kNaN;
}

std::string run_row::text(const std::string &column) const {
  const run_value *v = get(column);
  return v ? v->as_text() : std::string();
}

// ── the collection ──

run_collection run_collection::open(const std::vector<std::string> &paths) {
  run_collection c;
  for (const std::string &p : paths) {
    const fs::path path(p);
    if (!fs::exists(path))
      throw std::runtime_error("run_collection: no such file or directory: " + p);
    if (fs::is_directory(path)) {
      const fs::path idx = path / "index.jsonl";
      if (fs::exists(idx)) {
        c.add_index(read_text(idx.string()), path.string(), idx.string());
        continue;
      }
      // No index of its own: every index beneath it (a campaign's cells, each indexed in its own
      // directory), each read relative to its own directory; with none, its run logs and
      // histories indexed here.
      std::vector<fs::path> found;
      for (auto it = fs::recursive_directory_iterator(
               path, fs::directory_options::skip_permission_denied);
           it != fs::recursive_directory_iterator(); ++it) {
        const std::string name = it->path().filename().string();
        if (it->is_regular_file() && (name == "index.jsonl" || ends_with(name, ".runs.jsonl")))
          found.push_back(it->path());
      }
      std::sort(found.begin(), found.end());
      if (found.empty())
        c.add_index(index_directory(path.string()), path.string(), path.string());
      for (const fs::path &f : found)
        c.add_index(read_text(f.string()), f.parent_path().string(), f.string());
      continue;
    }
    const std::string name = path.filename().string();
    if (ends_with(name, ".cvcrun") || ends_with(name, "history.jsonl")) {
      // one file: index its directory's view of it
      const fs::path dir = path.parent_path().empty() ? fs::path(".") : path.parent_path();
      std::string text = index_directory(dir.string());
      run_collection one;
      one.add_index(text, dir.string(), p);
      const std::string want = fs::weakly_canonical(path).string();
      for (auto rows : {&one.episodes_, &one.trainings_})
        for (run_row &r : *rows) {
          const std::string f = r.text(r.get("log") ? "log" : "history");
          if (!f.empty() && fs::weakly_canonical(fs::path(f)).string() == want)
            (rows == &one.episodes_ ? c.episodes_ : c.trainings_).push_back(r);
        }
      continue;
    }
    c.add_index(read_text(p), path.parent_path().string(), p);
  }
  if (!c.keys_set_)
    c.keys_ = {"world", "seed", "pair"};
  return c;
}

void run_collection::add_family(const std::string &family_json) {
  world::world_family f = world::world_family::from_json(family_json);
  const std::string id = f.id();
  families_.emplace(id, std::move(f));
  resolve_all();
}

void run_collection::add_specs(const std::string &registry_jsonl) {
  for (std::string_view line : lines_of(registry_jsonl)) {
    const tj::value v = tj::parse(line);
    std::string spec_text(line);
    if (const tj::value *s = v.get("spec"); s && s->is_object())
      spec_text = s->dump();
    else if (!v.get("params"))
      continue; // a line without a spec (a digest ledger's {"key", "id", "digest"})
    const world::world_spec spec = world::world_spec_from_json(spec_text);
    const std::string id = world::world_id(spec);
    auto &cells = worlds_[id];
    if (!cells) {
      cells = std::make_shared<std::map<std::string, run_value>>();
      spec_cells(spec, *cells);
    }
  }
  resolve_all();
}

void run_collection::add_index(const std::string &text, const std::string &base,
                               const std::string &source) {
  add_index(text, base, source, [](const std::string &path) { return read_text(path); });
}

void run_collection::add_index(const std::string &text, const std::string &base,
                               const std::string &source,
                               const std::function<std::string(const std::string &)> &read) {
  const auto lines = lines_of(text);
  if (lines.empty())
    return;
  const tj::value head = tj::parse(lines[0]);
  const tj::value *schema = head.get("schema");
  if (!schema || !schema->is_string() || schema->s != kRunsSchema)
    throw std::runtime_error("run_collection: " + source + " is not " + kRunsSchema);
  if (const tj::value *m = head.get("metrics"); m && m->is_object()) {
    for (std::size_t i = 0; i < m->a.size(); ++i) {
      if (std::any_of(metrics_.begin(), metrics_.end(),
                      [&](const run_metric &x) { return x.name == m->keys[i]; }))
        continue;
      run_metric rm;
      rm.name = m->keys[i];
      if (const tj::value *u = m->a[i].get("unit"); u && u->is_string())
        rm.unit = u->s;
      if (const tj::value *b = m->a[i].get("better"); b && b->is_string())
        rm.better = b->s == "higher" ? 1 : (b->s == "lower" ? -1 : 0);
      metrics_.push_back(rm);
    }
  }
  if (const tj::value *k = head.get("keys"); k && k->is_array() && !keys_set_) {
    keys_.clear();
    for (const tj::value &s : k->a)
      if (s.is_string())
        keys_.push_back(s.s);
    keys_set_ = true;
  }
  if (const tj::value *w = head.get("worlds"); w && w->is_object()) {
    if (const tj::value *fams = w->get("families"); fams && fams->is_array())
      for (const tj::value &f : fams->a) {
        if (!f.is_string())
          continue;
        if (f.s.rfind("cvc:", 0) == 0) {
          notes_.push_back(source + ": family " + f.s +
                           " named, but this build has no named families");
          continue;
        }
        const std::string path = resolve_path(base, f.s);
        try {
          world::world_family fam = world::world_family::from_json(read(path));
          const std::string id = fam.id();
          families_.emplace(id, std::move(fam));
        } catch (const std::exception &e) {
          notes_.push_back(source + ": family " + f.s + ": " + e.what());
        }
      }
    if (const tj::value *specs = w->get("specs"); specs && specs->is_string()) {
      try {
        add_specs(read(resolve_path(base, specs->s)));
      } catch (const std::exception &e) {
        notes_.push_back(source + ": specs " + specs->s + ": " + e.what());
      }
    }
  }
  for (std::size_t l = 1; l < lines.size(); ++l) {
    tj::value v;
    try {
      v = tj::parse(lines[l]);
    } catch (const std::exception &e) {
      notes_.push_back(source + ": line " + std::to_string(l + 1) + ": " + e.what());
      continue;
    }
    const bool episode = v.get("episode") != nullptr;
    const tj::value *body = episode ? v.get("episode") : v.get("training");
    if (!body || !body->is_object()) {
      notes_.push_back(source + ": line " + std::to_string(l + 1) +
                       ": neither an episode nor a training");
      continue;
    }
    run_row r;
    for (std::size_t i = 0; i < body->a.size(); ++i) {
      const std::string &key = body->keys[i];
      if (key == "metrics") {
        flatten(body->a[i], "metrics.", r.cells);
        continue;
      }
      if (body->a[i].is_object()) {
        flatten(body->a[i], key + ".", r.cells);
        continue;
      }
      run_value c;
      if (!cell_of(body->a[i], c))
        continue;
      if ((key == "log" || key == "trace" || key == "history") && c.text)
        c.str = resolve_path(base, c.str);
      r.cells[key] = std::move(c);
    }
    r.cells["source"] = run_value::string(source);
    r.cells["kind"] = run_value::string(episode ? "episode" : "training");
    (episode ? episodes_ : trainings_).push_back(std::move(r));
  }
  resolve_all();
}

void run_collection::finish_row(run_row &r) {
  const run_value *resolved = r.get("world.resolved");
  if (resolved && resolved->num == 1.0)
    return;
  std::string id = r.text("world");
  // A family and a member: the member's spec.
  const std::string fam = r.text("family");
  const double member = r.num("member");
  if (!fam.empty() && !std::isnan(member) && member >= 0) {
    const world::world_family *found = nullptr;
    for (const auto &[fid, f] : families_)
      if (fid == fam || (fam.size() >= 8 && fid.compare(0, fam.size(), fam) == 0))
        found = &f;
    if (found) {
      try {
        const world::world_family &f = *found;
        const auto i = static_cast<std::uint64_t>(member);
        // a member's id and cells are worked out once: a collection has many episodes a world
        auto known = member_ids_.find({f.id(), i});
        if (known == member_ids_.end()) {
          const world::world_spec spec = f.member(i);
          const std::string sid = world::world_id(spec);
          auto &cells = worlds_[sid];
          if (!cells) {
            cells = std::make_shared<std::map<std::string, run_value>>();
            spec_cells(spec, *cells);
          }
          known = member_ids_.emplace(std::make_pair(f.id(), i), sid).first;
        }
        const std::string &mid = known->second;
        if (!id.empty() && id != mid) {
          notes_.push_back("episode world " + world::world_short_id(id) + " is not family " +
                           world::world_short_id(f.id()) + " member " + std::to_string(i) + " (" +
                           world::world_short_id(mid) + ")");
        } else {
          id = mid;
          r.cells["world"] = run_value::string(id);
        }
      } catch (const std::exception &e) {
        notes_.push_back("family " + world::world_short_id(fam) + " member " +
                         run_value::number(member).as_text() + ": " + e.what());
      }
    }
  }
  if (!id.empty())
    r.cells["world.short"] = run_value::string(world::world_short_id(id));
  // the episode's place in its family and split, beside the world's parameters
  for (const char *k : {"family", "member", "split", "role"})
    if (const run_value *v = r.get(k))
      r.cells[std::string("world.") + k] = *v;
  auto it = worlds_.find(id);
  if (it == worlds_.end()) {
    r.cells["world.resolved"] = run_value::number(0.0);
    return;
  }
  r.world = it->second;
  r.cells["world.resolved"] = run_value::number(1.0);
}

void run_collection::resolve_all() {
  for (run_row &r : episodes_)
    finish_row(r);
}

std::vector<std::string> run_collection::columns() const {
  std::set<std::string> s;
  std::set<const void *> worlds;
  for (const run_row &r : episodes_) {
    for (const auto &kv : r.cells)
      s.insert(kv.first);
    if (r.world && worlds.insert(r.world.get()).second)
      for (const auto &kv : *r.world)
        s.insert(kv.first);
  }
  return {s.begin(), s.end()};
}

std::vector<std::size_t> run_collection::all() const {
  std::vector<std::size_t> out(episodes_.size());
  for (std::size_t i = 0; i < out.size(); ++i)
    out[i] = i;
  return out;
}

std::vector<std::size_t> run_collection::where(const std::string &expr) const {
  expr_parser p(expr);
  const auto tree = p.parse();
  if (!tree)
    return all();
  std::vector<std::size_t> out;
  for (std::size_t i = 0; i < episodes_.size(); ++i)
    if (eval(*tree, episodes_[i]))
      out.push_back(i);
  return out;
}

std::map<std::string, run_value> run_collection::world_columns(const std::string &world_id) const {
  auto it = worlds_.find(world_id);
  return it == worlds_.end() || !it->second ? std::map<std::string, run_value>{} : *it->second;
}

// ── indexing a directory ──

namespace {

// A world id a run log's header names: "id" or "world.id" in its world object (or in a nested
// "world" object), or a 64-hex "world_id" in its meta.
std::string header_world_id(const run_log_header &h, std::string &family, double &member) {
  std::string id;
  auto look = [&](const tj::value &o) {
    for (const char *k : {"id", "world.id"})
      if (const tj::value *v = o.get(k); v && v->is_string() && hex64(v->s))
        id = v->s;
    for (const char *k : {"family", "world.family"})
      if (const tj::value *v = o.get(k); v && v->is_string())
        family = v->s;
    for (const char *k : {"member", "world.member"})
      if (const tj::value *v = o.get(k); v && v->is_number())
        member = v->number("member");
  };
  try {
    const tj::value w = tj::parse(h.world);
    look(w);
    if (const tj::value *inner = w.get("world"); inner && inner->is_object())
      look(*inner);
    const tj::value m = tj::parse(h.meta);
    if (const tj::value *v = m.get("world_id"); v && v->is_string() && hex64(v->s) && id.empty())
      id = v->s;
  } catch (const std::exception &) {
  }
  return id;
}

void append_field(std::string &out, const char *key, const std::string &s, bool &first) {
  if (!first)
    out += ',';
  first = false;
  tj::append_string(out, key);
  out += ':';
  tj::append_string(out, s);
}

} // namespace

std::string index_directory(const std::string &dir) {
  const fs::path root(dir);
  std::vector<fs::path> logs, histories;
  for (auto it =
           fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied);
       it != fs::recursive_directory_iterator(); ++it) {
    if (!it->is_regular_file())
      continue;
    const std::string name = it->path().filename().string();
    if (ends_with(name, ".cvcrun"))
      logs.push_back(it->path());
    else if (ends_with(name, "history.jsonl"))
      histories.push_back(it->path());
  }
  std::sort(logs.begin(), logs.end());
  std::sort(histories.begin(), histories.end());

  std::string out = "{\"schema\":\"";
  out += kRunsSchema;
  out += "\",\"name\":";
  tj::append_string(out, root.filename().string());
  out +=
      ",\"producer\":{\"tool\":\"cvc nav runs index\"},\"keys\":[\"world\",\"seed\",\"scene\"]}\n";

  for (const fs::path &p : histories) {
    training_history h;
    std::string head = "{}";
    try {
      h = read_training_history(p.string());
      head = h.header;
    } catch (const std::exception &) {
      continue;
    }
    std::string line = "{\"training\":{";
    bool first = true;
    append_field(line, "id", relative_to(p, root), first);
    append_field(line, "history", relative_to(p, root), first);
    if (!h.family.empty())
      append_field(line, "family", h.family, first);
    if (!h.split.empty())
      append_field(line, "split", h.split, first);
    if (!h.role.empty())
      append_field(line, "role", h.role, first);
    line += ",\"checkpoints\":" + std::to_string(h.checkpoints.size()) +
            ",\"worlds\":" + std::to_string(h.worlds.size()) + "}}\n";
    out += line;
  }

  for (const fs::path &p : logs) {
    run_log log;
    try {
      log = run_log::read(p.string());
    } catch (const std::exception &) {
      continue;
    }
    const run_log_header &h = log.header();
    std::string family;
    double member = kNaN;
    const std::string world = header_world_id(h, family, member);
    const std::vector<std::string> &stats =
        log.finished()
            ? log.end_nav_stats()
            : (log.legs().empty() ? std::vector<std::string>{} : log.legs().back().nav_stats);
    for (int a = 0; a < log.arms(); ++a) {
      std::string line = "{\"episode\":{";
      bool first = true;
      if (!world.empty())
        append_field(line, "world", world, first);
      if (!family.empty())
        append_field(line, "family", family, first);
      if (!std::isnan(member)) {
        line += std::string(first ? "" : ",") + "\"member\":" + tj::number(member);
        first = false;
      }
      append_field(line, "policy", h.arms[static_cast<std::size_t>(a)].name, first);
      append_field(line, "scene", h.scene, first);
      append_field(line, "plant", h.plant, first);
      line += ",\"seed\":" + tj::number(h.seed) + ",\"arm\":" + std::to_string(a) +
              ",\"agents\":" + std::to_string(h.agents) +
              ",\"ticks\":" + std::to_string(log.ticks());
      append_field(line, "log", relative_to(p, root), first);
      line += ",\"metrics\":{";
      bool mfirst = true;
      if (static_cast<std::size_t>(a) < stats.size()) {
        try {
          const tj::value s = tj::parse(stats[static_cast<std::size_t>(a)]);
          double arrived = kNaN, vehicles = kNaN;
          for (std::size_t i = 0; i < s.a.size(); ++i) {
            const tj::value &v = s.a[i];
            double d = kNaN;
            if (v.is_number())
              d = v.number("metric");
            else if (v.t == tj::value::type::boolean)
              d = v.b ? 1.0 : 0.0;
            else
              continue;
            if (s.keys[i] == "seed" || s.keys[i] == "ticks" || s.keys[i] == "dt_s")
              continue;
            if (s.keys[i] == "arrived")
              arrived = d;
            if (s.keys[i] == "n_vehicles")
              vehicles = d;
            if (!mfirst)
              line += ',';
            mfirst = false;
            tj::append_string(line, s.keys[i]);
            line += ':' + tj::number(d);
          }
          if (!std::isnan(arrived) && vehicles > 0) {
            if (!mfirst)
              line += ',';
            mfirst = false;
            line += "\"reach\":" + tj::number(arrived / vehicles);
          }
        } catch (const std::exception &) {
        }
      }
      line += "}}}\n";
      out += line;
    }
  }
  return out;
}

// ── statistics ──

std::vector<double> run_bin_edges(const run_collection &c, const std::vector<std::size_t> &rows,
                                  const run_bins &bins, const std::string &cluster) {
  if (bins.column.empty() || bins.each)
    return {};
  return binner(c, rows, bins, cluster).edges();
}

run_aggregate aggregate(const run_collection &c, const std::vector<std::size_t> &rows,
                        const std::string &metric, const std::vector<std::string> &group_by,
                        const run_bins &bins, const run_ci &ci) {
  run_aggregate out;
  out.metric = metric;
  out.group_by = group_by;
  out.bins = bins;
  out.ci = ci;
  const binner bn(c, rows, bins, ci.cluster);
  cell_map cells;
  for (std::size_t i : rows) {
    const run_row &r = c.episodes()[i];
    const double y = r.num(metric);
    if (std::isnan(y)) {
      ++out.missing;
      continue;
    }
    bin_key k;
    if (!bn.of(r, k))
      continue;
    std::vector<std::string> g;
    for (const std::string &col : group_by)
      g.push_back(r.text(col));
    cells[{g, k}][r.text(ci.cluster)].y.push_back(y);
  }
  std::uint64_t n = 0;
  for (const auto &[key, clusters] : cells) {
    run_cell cell;
    cell.group = key.first;
    cell.bin = key.second.label;
    cell.bin_lo = key.second.lo;
    cell.bin_hi = key.second.hi;
    cell.clusters = clusters.size();
    for (const auto &kv : clusters)
      cell.n += kv.second.y.size();
    interval(cell, boot_mean(clusters_of(clusters), ci, n++), ci);
    out.cells.push_back(std::move(cell));
  }
  return out;
}

run_contrast contrast(const run_collection &c, const std::vector<std::size_t> &rows,
                      const std::string &metric, const std::string &a, const std::string &b,
                      const run_bins &bins, const run_ci &ci, const std::string &trend_column,
                      const std::string &by) {
  run_contrast out;
  out.metric = metric;
  out.by = by;
  out.a = a;
  out.b = b;
  out.keys = c.keys();
  out.bins = bins;
  out.ci = ci;
  out.trend.column = trend_column;

  // key -> the row index of each side
  std::map<std::string, std::pair<long, long>> pairs;
  for (std::size_t i : rows) {
    const run_row &r = c.episodes()[i];
    const std::string side = r.text(by);
    if (side != a && side != b)
      continue;
    std::string key;
    for (const std::string &k : out.keys) {
      key += r.text(k);
      key += '\x1f';
    }
    auto &p = pairs.emplace(key, std::make_pair(-1L, -1L)).first->second;
    long &slot = side == a ? p.first : p.second;
    if (slot >= 0) {
      ++out.duplicate;
      continue;
    }
    slot = static_cast<long>(i);
  }

  const binner bn(c, rows, bins, ci.cluster);
  cell_map cells;
  std::map<std::string, cluster_data> trend;
  for (const auto &[key, p] : pairs) {
    if (p.first < 0 || p.second < 0) {
      (p.first < 0 ? out.unpaired_b : out.unpaired_a) += 1;
      continue;
    }
    const run_row &ra = c.episodes()[static_cast<std::size_t>(p.first)];
    const run_row &rb = c.episodes()[static_cast<std::size_t>(p.second)];
    const double ya = ra.num(metric), yb = rb.num(metric);
    if (std::isnan(ya) || std::isnan(yb))
      continue;
    const double d = yb - ya;
    const std::string cl = ra.text(ci.cluster);
    bin_key k;
    if (bn.of(ra, k))
      cells[{{}, k}][cl].y.push_back(d);
    if (!trend_column.empty()) {
      const double x = ra.num(trend_column);
      if (!std::isnan(x)) {
        trend[cl].x.push_back(x);
        trend[cl].y.push_back(d);
      }
    }
  }

  std::uint64_t n = 0;
  for (const auto &[key, clusters] : cells) {
    run_cell cell;
    cell.bin = key.second.label;
    cell.bin_lo = key.second.lo;
    cell.bin_hi = key.second.hi;
    cell.clusters = clusters.size();
    for (const auto &kv : clusters)
      cell.n += kv.second.y.size();
    const boot_out bo = boot_mean(clusters_of(clusters), ci, n++);
    interval(cell, bo, ci);
    cell.p = boot_p(bo.draws);
    const double m = static_cast<double>(cells.size());
    const double a2 = (1.0 - ci.level) / (2.0 * m);
    cell.lo_all = quantile(bo.draws, a2);
    cell.hi_all = quantile(bo.draws, 1.0 - a2);
    out.cells.push_back(std::move(cell));
  }
  holm(out.cells);

  if (!trend_column.empty() && !trend.empty()) {
    const auto clusters = clusters_of(trend);
    const boot_out bo = boot_slope(clusters, ci, 0xFFFFFFFFull);
    out.trend.slope = bo.mean;
    const double a2 = (1.0 - ci.level) / 2.0;
    out.trend.lo = quantile(bo.draws, a2);
    out.trend.hi = quantile(bo.draws, 1.0 - a2);
    out.trend.clusters = clusters.size();
    for (const auto &cd : clusters)
      out.trend.n += cd.y.size();
  }
  return out;
}

std::string run_aggregate::to_json() const {
  std::string out = "{\"schema\":\"cvc.nav.runs.aggregate/1\",\"metric\":";
  tj::append_string(out, metric);
  out += ",\"group_by\":[";
  for (std::size_t i = 0; i < group_by.size(); ++i) {
    if (i)
      out += ',';
    tj::append_string(out, group_by[i]);
  }
  out += "],\"bins\":";
  json_bins(out, bins);
  out += ",\"ci\":";
  json_ci(out, ci);
  out += ",\"missing\":" + std::to_string(missing) + ",\"cells\":";
  json_cells(out, cells, false);
  out += "}";
  return out;
}

std::string run_contrast::to_json() const {
  std::string out = "{\"schema\":\"cvc.nav.runs.contrast/1\",\"metric\":";
  tj::append_string(out, metric);
  out += ",\"by\":";
  tj::append_string(out, by);
  out += ",\"a\":";
  tj::append_string(out, a);
  out += ",\"b\":";
  tj::append_string(out, b);
  out += ",\"keys\":[";
  for (std::size_t i = 0; i < keys.size(); ++i) {
    if (i)
      out += ',';
    tj::append_string(out, keys[i]);
  }
  out += "],\"bins\":";
  json_bins(out, bins);
  out += ",\"ci\":";
  json_ci(out, ci);
  out += ",\"unpaired_a\":" + std::to_string(unpaired_a) +
         ",\"unpaired_b\":" + std::to_string(unpaired_b) +
         ",\"duplicate\":" + std::to_string(duplicate) + ",\"cells\":";
  json_cells(out, cells, true);
  out += ",\"trend\":{\"column\":";
  tj::append_string(out, trend.column);
  out += ",\"slope\":" + tj::number(trend.slope) + ",\"lo\":" + tj::number(trend.lo) +
         ",\"hi\":" + tj::number(trend.hi) + ",\"clusters\":" + std::to_string(trend.clusters) +
         ",\"n\":" + std::to_string(trend.n) + "}}";
  return out;
}

} // namespace nav
} // namespace cvc

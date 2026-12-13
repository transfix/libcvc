/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include "../core/input_trace_json.h"

#include <algorithm>
#include <cmath>
#include <cvc/nav/run_log.h>
#include <fstream>
#include <istream>
#include <limits>
#include <ostream>
#include <sstream>
#include <stdexcept>

namespace cvc {
namespace nav {
namespace {

namespace tj = cvc::trace_json;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr const char *kWho = "cvc::nav::run_log: ";

std::string json_str(std::string_view s) {
  std::string out;
  tj::append_string(out, s);
  return out;
}

// A JSON object's text, checked: "{}" for an empty one.
std::string object_text(const std::string &text, const char *what) {
  if (text.empty())
    return "{}";
  tj::value v;
  try {
    v = tj::parse(text);
  } catch (const std::exception &e) {
    throw std::invalid_argument(std::string(kWho) + what + " is not JSON: " + e.what());
  }
  if (!v.is_object())
    throw std::invalid_argument(std::string(kWho) + what + " is not a JSON object");
  return v.dump();
}

std::string numbers(const double *v, std::size_t n) {
  std::string out = "[";
  for (std::size_t i = 0; i < n; ++i) {
    if (i)
      out += ',';
    out += tj::number(v[i]);
  }
  out += ']';
  return out;
}

// [[x,y],...] or [[x,y,h],...]: `per` numbers each.
std::string tuples(const std::vector<double> &v, std::size_t per) {
  std::string out = "[";
  for (std::size_t i = 0; i + per <= v.size(); i += per) {
    if (i)
      out += ',';
    out += numbers(v.data() + i, per);
  }
  out += ']';
  return out;
}

std::string strings(const std::vector<std::string> &v) {
  std::string out = "[";
  for (std::size_t i = 0; i < v.size(); ++i) {
    if (i)
      out += ',';
    tj::append_string(out, v[i]);
  }
  out += ']';
  return out;
}

// A list of JSON objects' texts as a JSON array ("{}" for an empty text).
std::string objects(const std::vector<std::string> &v) {
  std::string out = "[";
  for (std::size_t i = 0; i < v.size(); ++i) {
    if (i)
      out += ',';
    out += v[i].empty() ? "{}" : v[i];
  }
  out += ']';
  return out;
}

double num_or_nan(const tj::value &v) {
  if (v.t == tj::value::type::null)
    return kNaN;
  return v.number("a run log value");
}

std::string str_of(const tj::value &o, const char *key) {
  const tj::value *v = o.get(key);
  return v && v->is_string() ? v->s : std::string();
}

double num_of(const tj::value &o, const char *key, double dflt) {
  const tj::value *v = o.get(key);
  return v && v->is_number() ? v->number(key) : dflt;
}

std::string obj_of(const tj::value &o, const char *key) {
  const tj::value *v = o.get(key);
  return v && v->is_object() ? v->dump() : std::string("{}");
}

std::vector<double> flat(const tj::value *v, std::size_t per, const char *what) {
  std::vector<double> out;
  if (!v)
    return out;
  if (!v->is_array())
    throw std::runtime_error(std::string(kWho) + what + " is not a list");
  for (const tj::value &row : v->a) {
    if (!row.is_array() || row.a.size() != per)
      throw std::runtime_error(std::string(kWho) + what + ": each needs " + std::to_string(per) +
                               " numbers");
    for (const tj::value &x : row.a)
      out.push_back(num_or_nan(x));
  }
  return out;
}

std::vector<std::string> string_list(const tj::value *v) {
  std::vector<std::string> out;
  if (v && v->is_array())
    for (const tj::value &s : v->a)
      out.push_back(s.is_string() ? s.s : std::string());
  return out;
}

std::vector<std::string> object_list(const tj::value *v) {
  std::vector<std::string> out;
  if (v && v->is_array())
    for (const tj::value &o : v->a)
      out.push_back(o.dump());
  return out;
}

bool is_null(const tj::value *v) { return !v || v->t == tj::value::type::null; }

// A whole number, from an integer literal or a double that is one (a Python writer's 3.0).
bool whole(const tj::value &v, long long &out) {
  if (!v.is_number())
    return false;
  try {
    out = v.i64("a whole number");
    return true;
  } catch (const std::exception &) {
  }
  const double d = v.number("a whole number");
  if (!std::isfinite(d) || d != std::floor(d) || std::abs(d) > 9.2e18)
    return false;
  out = static_cast<long long>(d);
  return true;
}

// The seed: an exact unsigned integer, or a double that is a whole one.
std::uint64_t seed_of(const tj::value &v) {
  try {
    return v.u64("seed");
  } catch (const std::exception &) {
  }
  const double d = v.number("seed");
  return std::isfinite(d) && d >= 0.0 && d == std::floor(d) && d < 18446744073709551616.0
             ? static_cast<std::uint64_t>(d)
             : 0;
}

// Text that is JSON (`object`: a JSON object), as compact JSON; throws std::invalid_argument.
std::string json_text(const std::string &text, const char *what, bool object) {
  tj::value v;
  try {
    v = tj::parse(text);
  } catch (const std::exception &e) {
    throw std::invalid_argument(std::string(kWho) + what + " is not JSON: " + e.what());
  }
  if (object && !v.is_object())
    throw std::invalid_argument(std::string(kWho) + what + " is not a JSON object");
  return v.dump();
}

void check_event(const run_log_event &e) {
  if (e.tick < 0)
    throw std::invalid_argument(std::string(kWho) + "an event's tick is negative");
  if (e.end >= 0 && e.end < e.tick)
    throw std::invalid_argument(std::string(kWho) + "an event ends before its tick");
  if (!e.at.empty() && e.at.size() != 2 && e.at.size() != 3)
    throw std::invalid_argument(std::string(kWho) + "an event's at is [x, y] or [x, y, radius]");
}

// A tick's "pair", [arm][i][j][column] (null for a whole arm, row or pair: NaN), into `out`
// (na*nn*nn*np). False when it does not match.
bool pair_from(const tj::value &v, std::size_t na, std::size_t nn, std::size_t np,
               std::vector<double> &out) {
  out.assign(na * nn * nn * np, kNaN);
  if (!v.is_array() || v.a.size() != na)
    return false;
  for (std::size_t a = 0; a < na; ++a) {
    const tj::value &arm = v.a[a];
    if (is_null(&arm))
      continue;
    if (!arm.is_array() || arm.a.size() != nn)
      return false;
    for (std::size_t i = 0; i < nn; ++i) {
      const tj::value &row = arm.a[i];
      if (is_null(&row))
        continue;
      if (!row.is_array() || row.a.size() != nn)
        return false;
      for (std::size_t j = 0; j < nn; ++j) {
        const tj::value &cell = row.a[j];
        double *dst = out.data() + ((a * nn + i) * nn + j) * np;
        if (is_null(&cell))
          continue;
        if (cell.is_number() && np == 1) { // one pair column: a bare value
          dst[0] = cell.number("a pair value");
          continue;
        }
        if (!cell.is_array() || cell.a.size() != np)
          return false;
        for (std::size_t c = 0; c < np; ++c) {
          if (!is_null(&cell.a[c]) && !cell.a[c].is_number())
            return false;
          dst[c] = num_or_nan(cell.a[c]);
        }
      }
    }
  }
  return true;
}

constexpr const char *kEventKeys[] = {"tick", "end", "kind", "arm", "agent", "at", "label", "data"};

bool event_key(std::string_view k) {
  for (const char *n : kEventKeys)
    if (k == n)
      return true;
  return false;
}

} // namespace

bool is_world_id(std::string_view s) {
  return s.size() == 64 && std::all_of(s.begin(), s.end(), [](char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
         });
}

// ── the header ──────────────────────────────────────────────────────────────────────────────────

std::string run_log_header::to_json() const {
  std::string out = "{\"schema\":" + json_str(schema) + ",\"libcvc\":" + json_str(libcvc) +
                    ",\"dt\":" + tj::number(dt) + ",\"scale\":" + tj::number(scale) +
                    ",\"center\":[" + tj::number(cx) + "," + tj::number(cy) +
                    "],\"seed\":" + tj::number(static_cast<std::uint64_t>(seed)) +
                    ",\"scene\":" + json_str(scene) + ",\"plant\":" + json_str(plant) +
                    ",\"agents\":" + std::to_string(agents) + ",\"arms\":[";
  for (std::size_t j = 0; j < arms.size(); ++j) {
    const run_log_arm &a = arms[j];
    out += std::string(j ? "," : "") + "{\"name\":" + json_str(a.name) +
           ",\"slot\":" + std::to_string(a.slot) + ",\"key\":" + json_str(a.key) +
           ",\"policy\":{\"uri\":" + json_str(a.uri) + ",\"sha256\":" + json_str(a.sha256) +
           "},\"meta\":" + object_text(a.meta, "an arm's meta") + "}";
  }
  out += "],\"start\":" + tuples(start, 3) + ",\"world\":" + object_text(world, "world") +
         ",\"settings\":" + object_text(settings, "settings") +
         ",\"meta\":" + object_text(meta, "meta") +
         ",\"columns\":{\"agent\":" + strings(agent_columns) + ",\"arm\":" + strings(arm_columns);
  if (!pair_columns.empty())
    out += ",\"pair\":" + strings(pair_columns);
  out += "}}";
  return out;
}

run_log_header run_log_header::from_json(const std::string &json) {
  const tj::value v = tj::parse(json);
  if (!v.is_object())
    throw std::runtime_error(std::string(kWho) + "the header is not a JSON object");
  run_log_header h;
  h.schema = str_of(v, "schema");
  if (h.schema != kRunLogSchema)
    throw std::runtime_error(std::string(kWho) + "not a run log (" + kRunLogSchema + "): schema '" +
                             h.schema + "'");
  h.libcvc = str_of(v, "libcvc");
  h.dt = num_of(v, "dt", 0.0);
  h.scale = num_of(v, "scale", 1.0);
  if (const tj::value *c = v.get("center"); c && c->is_array() && c->a.size() == 2) {
    h.cx = num_or_nan(c->a[0]);
    h.cy = num_or_nan(c->a[1]);
  }
  if (const tj::value *s = v.get("seed"); s && s->is_number())
    h.seed = seed_of(*s);
  h.scene = str_of(v, "scene");
  h.plant = str_of(v, "plant");
  h.agents = static_cast<int>(num_of(v, "agents", 0.0));
  if (h.agents < 0)
    throw std::runtime_error(std::string(kWho) + "a negative agent count");
  if (const tj::value *arms = v.get("arms"); arms && arms->is_array()) {
    for (const tj::value &a : arms->a) {
      run_log_arm arm;
      arm.name = str_of(a, "name");
      arm.slot = static_cast<int>(num_of(a, "slot", static_cast<double>(h.arms.size())));
      arm.key = str_of(a, "key");
      if (const tj::value *p = a.get("policy"); p && p->is_object()) {
        arm.uri = str_of(*p, "uri");
        arm.sha256 = str_of(*p, "sha256");
      }
      arm.meta = obj_of(a, "meta");
      h.arms.push_back(std::move(arm));
    }
  }
  h.start = flat(v.get("start"), 3, "start");
  h.world = obj_of(v, "world");
  h.settings = obj_of(v, "settings");
  h.meta = obj_of(v, "meta");
  if (const tj::value *c = v.get("columns"); c && c->is_object()) {
    h.agent_columns = string_list(c->get("agent"));
    h.arm_columns = string_list(c->get("arm"));
    h.pair_columns = string_list(c->get("pair"));
  }
  return h;
}

// ── an event ────────────────────────────────────────────────────────────────────────────────────

std::string run_log_event::to_json() const {
  std::string out = "{\"event\":{\"tick\":" + std::to_string(tick);
  if (end >= 0)
    out += ",\"end\":" + std::to_string(end);
  out += ",\"kind\":" + json_str(kind) + ",\"arm\":" + std::to_string(arm) +
         ",\"agent\":" + std::to_string(agent);
  if (!at.empty())
    out += ",\"at\":" + numbers(at.data(), at.size());
  if (!label.empty())
    out += ",\"label\":" + json_str(label);
  if (!data.empty() && data != "{}")
    out += ",\"data\":" + json_text(data, "an event's data", false);
  if (!extra.empty() && extra != "{}") {
    const tj::value x = tj::parse(json_text(extra, "an event's extra", true));
    for (std::size_t m = 0; m < x.keys.size(); ++m)
      if (!event_key(x.keys[m])) {
        out += ',';
        tj::append_string(out, x.keys[m]);
        out += ':' + x.a[m].dump();
      }
  }
  out += "}}";
  return out;
}

run_log_event run_log_event::from_json(const std::string &json) {
  const tj::value v = tj::parse(json);
  const tj::value *o = &v;
  if (const tj::value *in = v.get("event"); in && in->is_object())
    o = in;
  if (!o->is_object())
    throw std::runtime_error(std::string(kWho) + "an event is a JSON object");
  run_log_event e;
  long long n = 0;
  const tj::value *t = o->get("tick");
  if (!t || !whole(*t, n))
    throw std::runtime_error(std::string(kWho) + "an event needs a whole tick");
  e.tick = static_cast<long>(n);
  if (const tj::value *x = o->get("end"); !is_null(x)) {
    if (!whole(*x, n))
      throw std::runtime_error(std::string(kWho) + "an event's end is a whole tick or null");
    e.end = static_cast<long>(n);
  }
  e.kind = str_of(*o, "kind");
  for (const auto &[key, field] : {std::pair{"arm", &e.arm}, std::pair{"agent", &e.agent}})
    if (const tj::value *x = o->get(key); !is_null(x)) {
      if (!whole(*x, n))
        throw std::runtime_error(std::string(kWho) + "an event's " + key + " is a whole number");
      *field = static_cast<int>(n);
    }
  if (const tj::value *x = o->get("at"); !is_null(x)) {
    if (!x->is_array())
      throw std::runtime_error(std::string(kWho) + "an event's at is a list");
    for (const tj::value &c : x->a)
      e.at.push_back(num_or_nan(c));
  }
  e.label = str_of(*o, "label");
  if (const tj::value *x = o->get("data"))
    e.data = x->dump();
  std::string extra = "{";
  for (std::size_t m = 0; m < o->keys.size(); ++m)
    if (!event_key(o->keys[m])) {
      if (extra.size() > 1)
        extra += ',';
      tj::append_string(extra, o->keys[m]);
      extra += ':' + o->a[m].dump();
    }
  e.extra = extra + "}";
  try {
    check_event(e);
  } catch (const std::invalid_argument &err) {
    throw std::runtime_error(err.what());
  }
  return e;
}

// ── the log ─────────────────────────────────────────────────────────────────────────────────────

run_log::run_log(run_log_header h) : h_(std::move(h)) {}

int run_log::agent_column(std::string_view name) const {
  for (std::size_t c = 0; c < h_.agent_columns.size(); ++c)
    if (h_.agent_columns[c] == name)
      return static_cast<int>(c);
  return -1;
}

int run_log::arm_column(std::string_view name) const {
  for (std::size_t c = 0; c < h_.arm_columns.size(); ++c)
    if (h_.arm_columns[c] == name)
      return static_cast<int>(c);
  return -1;
}

double run_log::at(long k, int a, int i, int c) const {
  if (k < 0 || k >= ticks() || a < 0 || a >= arms() || i < 0 || i >= agents() || c < 0 ||
      c >= static_cast<int>(agent_stride()))
    return kNaN;
  const std::size_t idx =
      ((static_cast<std::size_t>(k) * arms() + a) * agents() + i) * agent_stride() + c;
  return agent_[idx];
}

double run_log::arm_at(long k, int a, int c) const {
  if (k < 0 || k >= ticks() || a < 0 || a >= arms() || c < 0 || c >= static_cast<int>(arm_stride()))
    return kNaN;
  return arm_[(static_cast<std::size_t>(k) * arms() + a) * arm_stride() + c];
}

double run_log::at(long k, int a, int i, std::string_view column) const {
  return at(k, a, i, agent_column(column));
}

double run_log::arm_at(long k, int a, std::string_view column) const {
  return arm_at(k, a, arm_column(column));
}

std::vector<double> run_log::series(int a, int i, std::string_view column) const {
  const int c = agent_column(column);
  std::vector<double> out(static_cast<std::size_t>(ticks()));
  for (long k = 0; k < ticks(); ++k)
    out[static_cast<std::size_t>(k)] = at(k, a, i, c);
  return out;
}

std::vector<double> run_log::arm_series(int a, std::string_view column) const {
  const int c = arm_column(column);
  std::vector<double> out(static_cast<std::size_t>(ticks()));
  for (long k = 0; k < ticks(); ++k)
    out[static_cast<std::size_t>(k)] = arm_at(k, a, c);
  return out;
}

std::vector<double> run_log::cumulative(int a, int i, std::string_view column) const {
  std::vector<double> out = series(a, i, column);
  double s = 0.0;
  for (double &v : out) {
    s += v;
    v = s;
  }
  return out;
}

double run_log::sum_to(long k, int a, int i, std::string_view column) const {
  const int c = agent_column(column);
  double s = 0.0;
  for (long j = 0; j <= k && j < ticks(); ++j)
    s += at(j, a, i, c);
  return s;
}

int run_log::pair_column(std::string_view name) const {
  for (std::size_t c = 0; c < h_.pair_columns.size(); ++c)
    if (h_.pair_columns[c] == name)
      return static_cast<int>(c);
  return -1;
}

bool run_log::has_pair(long k) const {
  return k >= 0 && k < ticks() && pair_of_[static_cast<std::size_t>(k)] >= 0;
}

double run_log::pair_at(long k, int a, int i, int j, int c) const {
  if (!has_pair(k) || a < 0 || a >= arms() || i < 0 || i >= agents() || j < 0 || j >= agents() ||
      c < 0 || c >= static_cast<int>(h_.pair_columns.size()))
    return kNaN;
  const std::size_t n = static_cast<std::size_t>(agents());
  const std::size_t idx =
      static_cast<std::size_t>(pair_of_[static_cast<std::size_t>(k)]) * pair_block() +
      ((a * n + i) * n + j) * h_.pair_columns.size() + c;
  return pair_[idx];
}

double run_log::pair_at(long k, int a, int i, int j, std::string_view column) const {
  return pair_at(k, a, i, j, pair_column(column));
}

std::vector<double> run_log::pair_series(int a, int i, int j, std::string_view column) const {
  const int c = pair_column(column);
  std::vector<double> out(static_cast<std::size_t>(ticks()));
  for (long k = 0; k < ticks(); ++k)
    out[static_cast<std::size_t>(k)] = pair_at(k, a, i, j, c);
  return out;
}

std::vector<std::size_t> run_log::events_at(long k, int arm) const {
  std::vector<std::size_t> out;
  for (std::size_t e = 0; e < events_.size(); ++e)
    if (events_[e].covers(k) && (arm < 0 || events_[e].arm < 0 || events_[e].arm == arm))
      out.push_back(e);
  return out;
}

std::vector<std::string> run_log::event_kinds() const {
  std::vector<std::string> out;
  for (const run_log_event &e : events_)
    if (std::find(out.begin(), out.end(), e.kind) == out.end())
      out.push_back(e.kind);
  return out;
}

long run_log::index(double t) const {
  if (t_.empty())
    return 0;
  // a microsecond's slack: a tick's end is ticks x a float dt, a hair past the decimal time
  const auto it = std::upper_bound(t_.begin(), t_.end(), t + 1e-6);
  const long k = static_cast<long>(it - t_.begin()) - 1;
  return std::clamp(k, 0L, ticks() - 1);
}

int run_log::leg_of(long k) const {
  int leg = 0;
  for (std::size_t j = 0; j < legs_.size(); ++j)
    if (legs_[j].tick <= k)
      leg = static_cast<int>(j);
  return leg;
}

void run_log::begin_leg(long tick, std::vector<double> goals) {
  if (goals.size() != static_cast<std::size_t>(agents()) * 2)
    throw std::invalid_argument(std::string(kWho) + "a leg needs a goal per agent");
  run_log_leg leg;
  leg.tick = tick;
  leg.goals = std::move(goals);
  legs_.push_back(std::move(leg));
}

void run_log::end_leg(std::vector<std::string> nav_stats) {
  if (legs_.empty())
    throw std::logic_error(std::string(kWho) + "no leg to end");
  legs_.back().nav_stats = std::move(nav_stats);
}

void run_log::add_tick(double t, const std::vector<double> &agent_values,
                       const std::vector<double> &arm_values) {
  const std::size_t na = static_cast<std::size_t>(arms());
  if (agent_values.size() != na * agents() * agent_stride() ||
      arm_values.size() != na * arm_stride())
    throw std::invalid_argument(std::string(kWho) + "a tick has the wrong number of values");
  t_.push_back(t);
  agent_.insert(agent_.end(), agent_values.begin(), agent_values.end());
  arm_.insert(arm_.end(), arm_values.begin(), arm_values.end());
  pair_of_.push_back(-1);
}

void run_log::add_tick(double t, const std::vector<double> &agent_values,
                       const std::vector<double> &arm_values,
                       const std::vector<double> &pair_values) {
  if (!pair_values.empty() && (pair_values.size() != pair_block() || pair_block() == 0))
    throw std::invalid_argument(std::string(kWho) + "a tick has the wrong number of pair values");
  add_tick(t, agent_values, arm_values);
  if (std::none_of(pair_values.begin(), pair_values.end(),
                   [](double x) { return std::isfinite(x); }))
    return; // none (or every one NaN): a tick without them
  pair_of_.back() = static_cast<long>(pair_.size() / pair_block());
  pair_.insert(pair_.end(), pair_values.begin(), pair_values.end());
}

void run_log::add_event(run_log_event e) {
  check_event(e);
  e.data = e.data.empty() ? std::string("{}") : json_text(e.data, "an event's data", false);
  e.extra = e.extra.empty() ? std::string("{}") : json_text(e.extra, "an event's extra", true);
  events_.push_back(std::move(e));
  event_pos_.push_back(ticks());
}

void run_log::finish(std::vector<std::string> nav_stats) {
  end_stats_ = std::move(nav_stats);
  finished_ = true;
}

std::string run_log::leg_json(std::size_t leg) const {
  const run_log_leg &l = legs_.at(leg);
  return "{\"leg\":{\"index\":" + std::to_string(leg) + ",\"tick\":" + std::to_string(l.tick) +
         ",\"goals\":" + tuples(l.goals, 2) + "}}";
}

std::string run_log::leg_end_json(std::size_t leg) const {
  const run_log_leg &l = legs_.at(leg);
  const long end = leg + 1 < legs_.size() ? legs_[leg + 1].tick : ticks();
  return "{\"leg_end\":{\"index\":" + std::to_string(leg) + ",\"tick\":" + std::to_string(end) +
         ",\"nav_stats\":" + objects(l.nav_stats) + "}}";
}

std::string run_log::tick_json(long k) const {
  if (k < 0 || k >= ticks())
    throw std::out_of_range(std::string(kWho) + "no tick " + std::to_string(k));
  std::string out =
      "{\"tick\":" + std::to_string(k + 1) + ",\"t\":" + tj::number(t_[k]) + ",\"agent\":[";
  for (int a = 0; a < arms(); ++a) {
    out += a ? ",[" : "[";
    for (int i = 0; i < agents(); ++i) {
      if (i)
        out += ',';
      const std::size_t idx =
          ((static_cast<std::size_t>(k) * arms() + a) * agents() + i) * agent_stride();
      out += numbers(agent_.data() + idx, agent_stride());
    }
    out += ']';
  }
  out += "],\"arm\":[";
  for (int a = 0; a < arms(); ++a) {
    if (a)
      out += ',';
    out += numbers(arm_.data() + (static_cast<std::size_t>(k) * arms() + a) * arm_stride(),
                   arm_stride());
  }
  out += ']';
  if (has_pair(k)) {
    const std::size_t n = static_cast<std::size_t>(agents()), np = h_.pair_columns.size();
    const double *p = pair_.data() + static_cast<std::size_t>(pair_of_[k]) * pair_block();
    out += ",\"pair\":[";
    for (int a = 0; a < arms(); ++a) {
      out += a ? ",[" : "[";
      for (std::size_t i = 0; i < n; ++i) {
        out += i ? ",[" : "[";
        for (std::size_t j = 0; j < n; ++j) {
          if (j)
            out += ',';
          const double *cell = p + ((a * n + i) * n + j) * np;
          // a pair with no value at all is null, as the diagonal is
          if (std::none_of(cell, cell + np, [](double x) { return std::isfinite(x); }))
            out += "null";
          else
            out += numbers(cell, np);
        }
        out += ']';
      }
      out += ']';
    }
    out += ']';
  }
  out += '}';
  return out;
}

std::string run_log::event_json(std::size_t i) const { return events_.at(i).to_json(); }

std::string run_log::end_json() const {
  return "{\"end\":{\"ticks\":" + std::to_string(ticks()) +
         ",\"nav_stats\":" + objects(end_stats_) + "}}";
}

void run_log::write(std::ostream &out) const {
  out << h_.to_json() << '\n';
  std::size_t leg = 0, ev = 0;
  for (long k = 0; k <= ticks(); ++k) {
    // a leg's lines go before its first tick (a leg begun after the last tick, at its end)
    while (leg < legs_.size() && legs_[leg].tick == k) {
      if (leg > 0 && !legs_[leg - 1].nav_stats.empty())
        out << leg_end_json(leg - 1) << '\n';
      out << leg_json(leg) << '\n';
      ++leg;
    }
    // an event where it was added: after the ticks recorded before it
    while (ev < events_.size() && (event_pos_[ev] <= k || k == ticks()))
      out << event_json(ev++) << '\n';
    if (k < ticks())
      out << tick_json(k) << '\n';
  }
  if (finished_)
    out << end_json() << '\n';
}

void run_log::write(const std::string &path) const {
  std::ofstream f(path, std::ios::binary);
  if (!f)
    throw std::runtime_error(std::string(kWho) + "cannot write " + path);
  write(f);
  if (!f.flush())
    throw std::runtime_error(std::string(kWho) + "cannot write " + path);
}

run_log run_log::read(std::istream &in) {
  std::vector<std::string> lines;
  for (std::string line; std::getline(in, line);)
    if (line.find_first_not_of(" \t\r") != std::string::npos)
      lines.push_back(std::move(line));
  if (lines.empty())
    throw std::runtime_error(std::string(kWho) + "an empty file is not a run log");
  run_log log(run_log_header::from_json(lines[0]));
  const std::size_t na = static_cast<std::size_t>(log.arms());
  const std::size_t nn = static_cast<std::size_t>(log.agents());
  const std::size_t sa = log.agent_stride(), sm = log.arm_stride();
  const std::size_t np = log.h_.pair_columns.size();
  std::vector<double> agent_values, arm_values, pair_values;
  for (std::size_t li = 1; li < lines.size(); ++li) {
    tj::value v;
    try {
      v = tj::parse(lines[li]);
    } catch (const std::exception &e) {
      if (li + 1 == lines.size()) { // the writer stopped mid-line: keep what came before
        log.notes_.push_back("line " + std::to_string(li + 1) + " is cut short, skipped");
        break;
      }
      throw std::runtime_error(std::string(kWho) + "line " + std::to_string(li + 1) + ": " +
                               e.what());
    }
    if (!v.is_object())
      throw std::runtime_error(std::string(kWho) + "line " + std::to_string(li + 1) +
                               " is not a JSON object");
    if (const tj::value *leg = v.get("leg")) {
      log.begin_leg(static_cast<long>(num_of(*leg, "tick", static_cast<double>(log.ticks()))),
                    flat(leg->get("goals"), 2, "a leg's goals"));
    } else if (const tj::value *le = v.get("leg_end")) {
      if (!log.legs_.empty())
        log.legs_.back().nav_stats = object_list(le->get("nav_stats"));
    } else if (const tj::value *end = v.get("end")) {
      log.finish(object_list(end->get("nav_stats")));
    } else if (const tj::value *ev = v.get("event"); ev && ev->is_object()) {
      try {
        log.events_.push_back(run_log_event::from_json(lines[li]));
        log.event_pos_.push_back(log.ticks());
      } catch (const std::exception &e) {
        log.notes_.push_back("line " + std::to_string(li + 1) + ": " + e.what() + ", skipped");
      }
    } else if (v.get("tick")) {
      const tj::value *ag = v.get("agent"), *am = v.get("arm");
      if (!ag || !ag->is_array() || ag->a.size() != na || !am || !am->is_array() ||
          am->a.size() != na)
        throw std::runtime_error(std::string(kWho) + "line " + std::to_string(li + 1) +
                                 ": a tick needs a value list per arm");
      agent_values.assign(na * nn * sa, kNaN);
      arm_values.assign(na * sm, kNaN);
      for (std::size_t a = 0; a < na; ++a) {
        const tj::value &arm_agents = ag->a[a];
        if (!arm_agents.is_array() || arm_agents.a.size() != nn)
          throw std::runtime_error(std::string(kWho) + "line " + std::to_string(li + 1) +
                                   ": a tick needs a value list per agent");
        for (std::size_t i = 0; i < nn; ++i) {
          const tj::value &row = arm_agents.a[i];
          if (!row.is_array() || row.a.size() != sa)
            throw std::runtime_error(std::string(kWho) + "line " + std::to_string(li + 1) +
                                     ": an agent's values do not match the columns");
          for (std::size_t c = 0; c < sa; ++c)
            agent_values[(a * nn + i) * sa + c] = num_or_nan(row.a[c]);
        }
        const tj::value &row = am->a[a];
        if (!row.is_array() || row.a.size() != sm)
          throw std::runtime_error(std::string(kWho) + "line " + std::to_string(li + 1) +
                                   ": an arm's values do not match the columns");
        for (std::size_t c = 0; c < sm; ++c)
          arm_values[a * sm + c] = num_or_nan(row.a[c]);
      }
      pair_values.clear();
      if (const tj::value *pv = v.get("pair"); np && !is_null(pv)) {
        if (pair_from(*pv, na, nn, np, pair_values)) {
          if (std::none_of(pair_values.begin(), pair_values.end(),
                           [](double x) { return std::isfinite(x); }))
            pair_values.clear(); // every pair null: as a tick without them
        } else {
          pair_values.clear();
          log.notes_.push_back("line " + std::to_string(li + 1) +
                               ": its pair values do not match the agents and pair columns, "
                               "left out");
        }
      }
      log.add_tick(num_of(v, "t", static_cast<double>(log.ticks() + 1) * log.dt()), agent_values,
                   arm_values, pair_values);
    } // a line of another kind: a later writer's, skipped
  }
  return log;
}

run_log run_log::read(const std::string &path) {
  std::ifstream f(path, std::ios::binary);
  if (!f)
    throw std::runtime_error(std::string(kWho) + "cannot read " + path);
  try {
    return read(f);
  } catch (const std::runtime_error &e) {
    throw std::runtime_error(path + ": " + e.what());
  }
}

run_log run_log::stack(const std::vector<const run_log *> &logs, const std::vector<int> &arms,
                       const std::vector<std::string> &names) {
  if (logs.empty() || logs.size() != arms.size() || logs.size() != names.size())
    throw std::invalid_argument(std::string(kWho) + "stack: a log, an arm and a name each");
  if (!logs[0])
    throw std::invalid_argument(std::string(kWho) + "stack: no such arm");
  const run_log &first = *logs[0];
  for (std::size_t j = 0; j < logs.size(); ++j) {
    if (!logs[j] || arms[j] < 0 || arms[j] >= logs[j]->arms())
      throw std::invalid_argument(std::string(kWho) + "stack: no such arm");
    const run_log &l = *logs[j];
    if (l.agents() != first.agents() || l.ticks() != first.ticks() ||
        l.h_.agent_columns != first.h_.agent_columns || l.h_.arm_columns != first.h_.arm_columns)
      throw std::invalid_argument(std::string(kWho) +
                                  "stack: the logs differ in agents, columns or ticks");
  }
  run_log_header h = first.h_;
  h.arms.clear();
  bool pairs = !first.h_.pair_columns.empty();
  for (const run_log *l : logs)
    pairs = pairs && l->h_.pair_columns == first.h_.pair_columns;
  if (!pairs)
    h.pair_columns.clear();
  for (std::size_t j = 0; j < logs.size(); ++j) {
    run_log_arm a = logs[j]->h_.arms[static_cast<std::size_t>(arms[j])];
    a.name = names[j];
    a.slot = static_cast<int>(j);
    h.arms.push_back(std::move(a));
  }
  run_log out(std::move(h));
  // each arm's own nav_stats records, where its log kept them
  const auto pick = [&](auto get) {
    std::vector<std::string> v;
    for (std::size_t j = 0; j < logs.size(); ++j) {
      const std::vector<std::string> &s = get(*logs[j]);
      if (static_cast<std::size_t>(arms[j]) >= s.size())
        return std::vector<std::string>();
      v.push_back(s[static_cast<std::size_t>(arms[j])]);
    }
    return v;
  };
  const std::vector<std::string> none;
  out.legs_ = first.legs_;
  for (std::size_t L = 0; L < out.legs_.size(); ++L)
    out.legs_[L].nav_stats = pick([&](const run_log &l) -> const std::vector<std::string> & {
      return L < l.legs_.size() ? l.legs_[L].nav_stats : none;
    });
  if (first.finished_)
    out.finish(
        pick([](const run_log &l) -> const std::vector<std::string> & { return l.end_stats_; }));
  // each log's events for its arm, as arm j's, and the first log's for every arm as they are; in
  // the order of where their lines go, each log's in its own order
  std::vector<std::pair<long, run_log_event>> evs;
  for (std::size_t j = 0; j < logs.size(); ++j)
    for (std::size_t e = 0; e < logs[j]->events_.size(); ++e) {
      run_log_event ev = logs[j]->events_[e];
      if (ev.arm < 0 ? j != 0 : ev.arm != arms[j])
        continue;
      if (ev.arm >= 0)
        ev.arm = static_cast<int>(j);
      evs.emplace_back(logs[j]->event_pos_[e], std::move(ev));
    }
  std::stable_sort(evs.begin(), evs.end(),
                   [](const auto &x, const auto &y) { return x.first < y.first; });
  for (auto &[pos, ev] : evs) {
    out.events_.push_back(std::move(ev));
    out.event_pos_.push_back(pos);
  }
  const std::size_t sa = first.agent_stride() * first.agents(), sm = first.arm_stride();
  const std::size_t nn = static_cast<std::size_t>(first.agents());
  const std::size_t np = out.h_.pair_columns.size(), sp = nn * nn * np;
  std::vector<double> av, mv, pv;
  for (long k = 0; k < first.ticks(); ++k) {
    av.clear();
    mv.clear();
    pv.clear();
    bool any = false;
    for (std::size_t j = 0; j < logs.size() && np; ++j)
      any = any || logs[j]->has_pair(k);
    if (any)
      pv.assign(logs.size() * sp, kNaN);
    for (std::size_t j = 0; j < logs.size(); ++j) {
      const run_log &l = *logs[j];
      const std::size_t a = static_cast<std::size_t>(arms[j]);
      const std::size_t ai = (static_cast<std::size_t>(k) * l.arms() + a) * sa;
      av.insert(av.end(), l.agent_.begin() + ai, l.agent_.begin() + ai + sa);
      const std::size_t mi = (static_cast<std::size_t>(k) * l.arms() + a) * sm;
      mv.insert(mv.end(), l.arm_.begin() + mi, l.arm_.begin() + mi + sm);
      if (any && l.has_pair(k)) {
        const std::size_t pi = static_cast<std::size_t>(l.pair_of_[k]) * l.pair_block() + a * sp;
        std::copy(l.pair_.begin() + pi, l.pair_.begin() + pi + sp, pv.begin() + j * sp);
      }
    }
    out.add_tick(first.t_[k], av, mv, pv);
  }
  return out;
}

// ── streaming ───────────────────────────────────────────────────────────────────────────────────

run_log_writer::run_log_writer(const std::string &path)
    : path_(path), out_(std::make_unique<std::ofstream>(path, std::ios::binary)) {
  if (!*out_)
    throw std::runtime_error(std::string(kWho) + "cannot write " + path);
}

run_log_writer::~run_log_writer() = default;

void run_log_writer::line(const std::string &json) {
  *out_ << json << '\n';
  out_->flush();
  if (!*out_)
    throw std::runtime_error(std::string(kWho) + "cannot write " + path_);
}

} // namespace nav
} // namespace cvc

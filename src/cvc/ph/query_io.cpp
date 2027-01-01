/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph query files ("cvc-ph-query/1"), their runner and its reports (query_io.h).

#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <cmath>
#include <cvc/ph/query_io.h>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <stdexcept>

namespace cvc {
namespace ph {

namespace {

namespace pt = boost::property_tree;

constexpr const char *kQueryFormat = "cvc-ph-query/1";

[[noreturn]] void bad(const std::string &what) {
  throw std::runtime_error("cvc::ph query: " + what);
}

// read_json gives an array as children with empty keys, an object as named children, and a
// number, string, true/false or an empty [] / {} as a leaf.
bool is_leaf(const pt::ptree &t) { return t.empty(); }
bool is_array(const pt::ptree &t) {
  if (t.empty())
    return t.data().empty(); // [] (or {}) reads as an empty leaf
  for (const auto &kv : t)
    if (!kv.first.empty())
      return false;
  return true;
}
bool is_object(const pt::ptree &t) {
  if (t.empty())
    return t.data().empty();
  for (const auto &kv : t)
    if (kv.first.empty())
      return false;
  return true;
}

void object_keys(const pt::ptree &t, const std::set<std::string> &allowed,
                 const std::string &what) {
  if (!is_object(t))
    bad(what + ": not an object");
  // read_json keeps every copy of a repeated key and the readers below take the first, so a
  // repeat would drop the later value without a word.
  std::set<std::string> seen;
  for (const auto &kv : t) {
    if (!allowed.count(kv.first))
      bad(what + ": unknown key '" + kv.first + "'");
    if (!seen.insert(kv.first).second)
      bad(what + ": duplicate key '" + kv.first + "'");
  }
}

const pt::ptree &child(const pt::ptree &t, const std::string &key, const std::string &what) {
  auto c = t.get_child_optional(key);
  if (!c)
    bad(what + ": missing '" + key + "'");
  return *c;
}

double number(const pt::ptree &t, const std::string &what) {
  if (!is_leaf(t) || t.data().empty())
    bad(what + ": not a number");
  double v = 0;
  try {
    size_t used = 0;
    v = std::stod(t.data(), &used);
    if (used != t.data().size())
      throw std::invalid_argument(t.data());
  } catch (const std::exception &) {
    bad(what + ": '" + t.data() + "' is not a finite number");
  }
  if (!std::isfinite(v))
    bad(what + ": '" + t.data() + "' is not a finite number");
  return v;
}

long long integer(const pt::ptree &t, const std::string &what) {
  const double v = number(t, what);
  if (v != std::floor(v) || std::fabs(v) > 1e15)
    bad(what + ": '" + t.data() + "' is not an integer");
  return static_cast<long long>(v);
}

// An integer in lo .. hi, checked before it is narrowed to int.
int integer_in(const pt::ptree &t, long long lo, long long hi, const std::string &what) {
  const long long v = integer(t, what);
  if (v < lo || v > hi)
    bad(what + ": must be in " + std::to_string(lo) + " .. " + std::to_string(hi));
  return static_cast<int>(v);
}

bool boolean(const pt::ptree &t, const std::string &what) {
  if (is_leaf(t) && t.data() == "true")
    return true;
  if (is_leaf(t) && t.data() == "false")
    return false;
  bad(what + ": not true or false");
}

std::string text(const pt::ptree &t, const std::string &what) {
  if (!is_leaf(t) || t.data().empty())
    bad(what + ": not a non-empty string");
  return t.data();
}

vecd numbers(const pt::ptree &t, const std::string &what) {
  if (!is_array(t))
    bad(what + ": not a list of numbers");
  vecd out;
  int i = 0;
  for (const auto &kv : t)
    out.push_back(number(kv.second, what + "[" + std::to_string(i++) + "]"));
  return out;
}

std::vector<int> indices(const pt::ptree &t, const std::string &what) {
  if (!is_array(t))
    bad(what + ": not a list of integers");
  std::vector<int> out;
  int i = 0;
  for (const auto &kv : t) {
    const long long v = integer(kv.second, what + "[" + std::to_string(i++) + "]");
    if (v < 0 || v > 1 << 30)
      bad(what + "[" + std::to_string(i - 1) + "]: " + std::to_string(v) + " is out of range");
    out.push_back(static_cast<int>(v));
  }
  return out;
}

std::vector<vecd> rows(const pt::ptree &t, const std::string &what) {
  if (!is_array(t))
    bad(what + ": not a list of rows");
  std::vector<vecd> out;
  int i = 0;
  for (const auto &kv : t)
    out.push_back(numbers(kv.second, what + "[" + std::to_string(i++) + "]"));
  return out;
}

// A row (one input held) or rows (one per step), flattened.
vecd row_or_rows(const pt::ptree &t, const std::string &what) {
  if (!is_array(t))
    bad(what + ": not a list");
  if (!t.empty() && !is_leaf(t.begin()->second)) {
    vecd out;
    for (const vecd &r : rows(t, what))
      out.insert(out.end(), r.begin(), r.end());
    return out;
  }
  return numbers(t, what);
}

composite system_of(const pt::ptree &t, const std::string &base_dir, const std::string &what) {
  try {
    if (is_leaf(t)) {
      const std::string path = text(t, what);
      return load_system(base_dir.empty() || path.front() == '/' ? path : base_dir + "/" + path);
    }
    std::ostringstream o;
    pt::write_json(o, t, false);
    return parse_system(o.str());
  } catch (const std::runtime_error &e) {
    bad(what + ": " + e.what());
  }
}

summary summary_of(const std::string &s, const std::string &what) {
  if (s == "max_abs")
    return summary::max_abs;
  if (s == "min")
    return summary::min;
  if (s == "max")
    return summary::max;
  if (s == "final_value")
    return summary::final_value;
  if (s == "total_loss")
    return summary::total_loss;
  if (s == "total_work")
    return summary::total_work;
  if (s == "max_residual")
    return summary::max_residual;
  bad(what + ": unknown kind '" + s +
      "' (max_abs, min, max, final_value, total_loss, total_work, max_residual)");
}

const char *summary_name(summary s) {
  switch (s) {
  case summary::max_abs:
    return "max_abs";
  case summary::min:
    return "min";
  case summary::max:
    return "max";
  case summary::final_value:
    return "final_value";
  case summary::total_loss:
    return "total_loss";
  case summary::total_work:
    return "total_work";
  case summary::max_residual:
    return "max_residual";
  }
  return "max_abs";
}

void check_length(const vecd &v, size_t n, const std::string &what) {
  if (v.size() != n)
    bad(what + ": " + std::to_string(v.size()) + " values, not " + std::to_string(n));
}

} // namespace

query_spec parse_query(const std::string &json, const std::string &base_dir) {
  pt::ptree root;
  try {
    std::istringstream in(json);
    pt::read_json(in, root);
  } catch (const pt::json_parser_error &e) {
    bad(std::string("not JSON: ") + e.what());
  }
  object_keys(root,
              {"format", "system", "step", "history", "fit", "candidates", "steps", "card",
               "limits", "objective", "bounds"},
              "query");
  if (text(child(root, "format", "query"), "format") != kQueryFormat)
    bad("format: '" + root.get<std::string>("format") + "', not " + kQueryFormat);
  query_spec q;
  q.system = system_of(child(root, "system", "query"), base_dir, "system");
  const int nx = q.system.state_dim(), nu = q.system.input_dim();

  if (auto s = root.get_child_optional("step")) {
    object_keys(*s, {"dt", "substeps", "scheme"}, "step");
    if (auto v = s->get_child_optional("dt"))
      q.fit.step.dt = number(*v, "step.dt");
    if (auto v = s->get_child_optional("substeps"))
      q.fit.step.substeps = integer_in(*v, 1, 1000000, "step.substeps");
    if (auto v = s->get_child_optional("scheme")) {
      try {
        q.fit.step.scheme = step_scheme_of(text(*v, "step.scheme"));
      } catch (const std::exception &e) {
        bad(std::string("step.scheme: ") + e.what());
      }
    }
    if (q.fit.step.dt <= 0 || q.fit.step.substeps < 1)
      bad("step: dt must be > 0 and substeps >= 1");
  }

  {
    const pt::ptree &h = child(root, "history", "query");
    object_keys(h, {"inputs", "input", "steps", "sample_steps", "channels", "samples"}, "history");
    if (h.get_child_optional("inputs")) {
      if (h.get_child_optional("input") || h.get_child_optional("steps"))
        bad("history: give 'inputs' or 'input' with 'steps', not both");
      q.h.inputs = rows(child(h, "inputs", "history"), "history.inputs");
    } else {
      const vecd u = numbers(child(h, "input", "history"), "history.input");
      const int n = integer_in(child(h, "steps", "history"), 1, 10000000, "history.steps");
      q.h.inputs.assign(static_cast<size_t>(n), u);
    }
    for (size_t k = 0; k < q.h.inputs.size(); ++k)
      check_length(q.h.inputs[k], nu, "history.inputs[" + std::to_string(k) + "]");
    q.h.sample_steps = indices(child(h, "sample_steps", "history"), "history.sample_steps");
    q.h.channels = indices(child(h, "channels", "history"), "history.channels");
    q.h.samples = rows(child(h, "samples", "history"), "history.samples");
    if (q.h.samples.size() != q.h.sample_steps.size())
      bad("history.samples: " + std::to_string(q.h.samples.size()) + " rows, not one per " +
          "sample step (" + std::to_string(q.h.sample_steps.size()) + ")");
    for (size_t k = 0; k < q.h.samples.size(); ++k)
      check_length(q.h.samples[k], q.h.channels.size(),
                   "history.samples[" + std::to_string(k) + "]");
  }

  {
    const pt::ptree &f = child(root, "fit", "query");
    object_keys(f,
                {"space", "prior_mean", "prior_scale", "noise", "channel_noise", "noise_floor",
                 "max_evals", "max_optimality"},
                "fit");
    if (auto v = f.get_child_optional("space")) {
      const std::string s = text(*v, "fit.space");
      if (s == "efforts")
        q.fit.space = fit_space::efforts;
      else if (s == "state")
        q.fit.space = fit_space::state;
      else
        bad("fit.space: unknown '" + s + "' (efforts, state)");
    }
    q.fit.prior_mean = numbers(child(f, "prior_mean", "fit"), "fit.prior_mean");
    q.fit.prior_scale = numbers(child(f, "prior_scale", "fit"), "fit.prior_scale");
    check_length(q.fit.prior_mean, nx, "fit.prior_mean");
    check_length(q.fit.prior_scale, nx, "fit.prior_scale");
    if (auto v = f.get_child_optional("noise"))
      q.fit.noise = number(*v, "fit.noise");
    if (auto v = f.get_child_optional("channel_noise")) {
      q.fit.channel_noise = numbers(*v, "fit.channel_noise");
      check_length(q.fit.channel_noise, q.h.channels.size(), "fit.channel_noise");
    }
    if (auto v = f.get_child_optional("noise_floor"))
      q.fit.noise_floor = number(*v, "fit.noise_floor");
    if (auto v = f.get_child_optional("max_evals"))
      q.fit.max_evals = integer_in(*v, 1, 100000000, "fit.max_evals");
    if (auto v = f.get_child_optional("max_optimality"))
      q.max_optimality = number(*v, "fit.max_optimality");
  }

  if (auto v = root.get_child_optional("steps")) {
    const long long n = integer(*v, "steps");
    if (n < 1 || n > 10000000)
      bad("steps: must be in 1 .. 10000000");
    q.steps = static_cast<int>(n);
  }

  {
    const pt::ptree &cs = child(root, "candidates", "query");
    if (!is_array(cs) || cs.empty())
      bad("candidates: not a non-empty list");
    int i = 0;
    for (const auto &kv : cs) {
      const std::string w = "candidates[" + std::to_string(i++) + "]";
      object_keys(kv.second, {"name", "system", "added", "inputs"}, w);
      query_candidate c;
      c.name = text(child(kv.second, "name", w), w + ".name");
      if (auto s = kv.second.get_child_optional("system")) {
        c.own_system = true;
        c.system = system_of(*s, base_dir, w + ".system");
      }
      if (auto a = kv.second.get_child_optional("added")) {
        if (!is_object(*a))
          bad(w + ".added: not an object of block states");
        for (const auto &b : *a)
          if (!c.added.emplace(b.first, numbers(b.second, w + ".added." + b.first)).second)
            bad(w + ".added: duplicate key '" + b.first + "'");
      }
      c.inputs = row_or_rows(child(kv.second, "inputs", w), w + ".inputs");
      const size_t m = static_cast<size_t>((c.own_system ? c.system : q.system).input_dim());
      if (c.inputs.size() != m && c.inputs.size() != m * static_cast<size_t>(q.steps))
        bad(w + ".inputs: " + std::to_string(c.inputs.size()) + " values, not one row (" +
            std::to_string(m) + ") or one per step (" + std::to_string(m * q.steps) + ")");
      q.candidates.push_back(std::move(c));
    }
  }

  {
    const pt::ptree &cd = child(root, "card", "query");
    if (!is_array(cd) || cd.empty())
      bad("card: not a non-empty list");
    int i = 0;
    for (const auto &kv : cd) {
      const std::string w = "card[" + std::to_string(i++) + "]";
      object_keys(kv.second, {"name", "kind", "channels"}, w);
      card_entry e;
      e.name = text(child(kv.second, "name", w), w + ".name");
      e.kind = summary_of(text(child(kv.second, "kind", w), w + ".kind"), w + ".kind");
      if (auto c = kv.second.get_child_optional("channels"))
        e.channels = indices(*c, w + ".channels");
      q.card.push_back(std::move(e));
    }
  }
  auto entry_known = [&](const std::string &name, const std::string &w) {
    for (const card_entry &e : q.card)
      if (e.name == name)
        return;
    bad(w + ": '" + name + "' is not a card entry");
  };

  if (auto l = root.get_child_optional("limits")) {
    if (!is_array(*l))
      bad("limits: not a list");
    int i = 0;
    for (const auto &kv : *l) {
      const std::string w = "limits[" + std::to_string(i++) + "]";
      object_keys(kv.second, {"entry", "bound", "upper"}, w);
      card_limit c;
      c.entry = text(child(kv.second, "entry", w), w + ".entry");
      entry_known(c.entry, w + ".entry");
      c.bound = number(child(kv.second, "bound", w), w + ".bound");
      if (auto u = kv.second.get_child_optional("upper"))
        c.upper = boolean(*u, w + ".upper");
      q.limits.push_back(std::move(c));
    }
  }

  {
    const pt::ptree &o = child(root, "objective", "query");
    object_keys(o, {"entries", "weights", "scales"}, "objective");
    const pt::ptree &es = child(o, "entries", "objective");
    if (!is_array(es) || es.empty())
      bad("objective.entries: not a non-empty list");
    int i = 0;
    for (const auto &kv : es) {
      const std::string w = "objective.entries[" + std::to_string(i++) + "]";
      q.objective.entries.push_back(text(kv.second, w));
      entry_known(q.objective.entries.back(), w);
    }
    if (auto w = o.get_child_optional("weights"))
      q.objective.weights = numbers(*w, "objective.weights");
    else
      q.objective.weights.assign(q.objective.entries.size(), 1.0);
    check_length(q.objective.weights, q.objective.entries.size(), "objective.weights");
    if (auto s = o.get_child_optional("scales")) {
      q.objective.scales = numbers(*s, "objective.scales");
      check_length(q.objective.scales, q.objective.entries.size(), "objective.scales");
    }
  }

  if (auto b = root.get_child_optional("bounds")) {
    object_keys(*b, {"kind", "draws", "seed", "sigmas", "refine"}, "bounds");
    if (auto k = b->get_child_optional("kind")) {
      const std::string s = text(*k, "bounds.kind");
      if (s == "sampled")
        q.bounds.sampled = true;
      else if (s == "none")
        q.bounds.sampled = false;
      else
        bad("bounds.kind: unknown '" + s + "' (sampled, none)");
    }
    if (auto v = b->get_child_optional("draws"))
      q.bounds.draws = integer_in(*v, 0, 1000000, "bounds.draws");
    if (auto v = b->get_child_optional("seed")) {
      const long long s = integer(*v, "bounds.seed");
      if (s < 0)
        bad("bounds.seed: must be >= 0");
      q.bounds.seed = static_cast<std::uint64_t>(s);
    }
    if (auto v = b->get_child_optional("sigmas"))
      q.bounds.sigmas = number(*v, "bounds.sigmas");
    if (auto v = b->get_child_optional("refine"))
      q.bounds.refine = integer_in(*v, 1, 1000000, "bounds.refine");
    if (q.bounds.sigmas <= 0)
      bad("bounds.sigmas: must be > 0");
    // Sampled bounds without draws hold only the numerical error and leave out the state
    // estimate's, so they would certify on too little.
    if (q.bounds.sampled && q.bounds.draws == 0)
      bad("bounds.draws: sampled bounds need at least one draw");
  }
  return q;
}

query_spec load_query(const std::string &path) {
  std::ifstream in(path);
  if (!in)
    bad("cannot read " + path);
  std::stringstream s;
  s << in.rdbuf();
  const size_t slash = path.find_last_of('/');
  return parse_query(s.str(), slash == std::string::npos ? "" : path.substr(0, slash));
}

namespace {

void write_numbers(std::ostream &o, const vecd &v) {
  o << "[";
  for (size_t i = 0; i < v.size(); ++i)
    o << (i ? ", " : "") << v[i];
  o << "]";
}

void write_ints(std::ostream &o, const std::vector<int> &v) {
  o << "[";
  for (size_t i = 0; i < v.size(); ++i)
    o << (i ? ", " : "") << v[i];
  o << "]";
}

// A JSON string: the names here are block and entry names, so only quotes and backslashes are
// escaped.
std::string quoted(const std::string &s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\')
      out += '\\';
    out += c;
  }
  return out + "\"";
}

std::string trimmed(std::string s) {
  while (!s.empty() && (s.back() == '\n' || s.back() == ' '))
    s.pop_back();
  return s;
}

} // namespace

std::string query_json(const query_spec &q) {
  std::ostringstream o;
  o << std::setprecision(17);
  o << "{\"format\": \"" << kQueryFormat << "\",\n \"system\": " << trimmed(system_json(q.system))
    << ",\n \"step\": {\"dt\": " << q.fit.step.dt << ", \"substeps\": " << q.fit.step.substeps
    << ", \"scheme\": \"" << to_string(q.fit.step.scheme) << "\"},\n \"history\": {\"inputs\": [";
  for (size_t k = 0; k < q.h.inputs.size(); ++k) {
    o << (k ? ", " : "");
    write_numbers(o, q.h.inputs[k]);
  }
  o << "],\n  \"sample_steps\": ";
  write_ints(o, q.h.sample_steps);
  o << ", \"channels\": ";
  write_ints(o, q.h.channels);
  o << ",\n  \"samples\": [";
  for (size_t k = 0; k < q.h.samples.size(); ++k) {
    o << (k ? ", " : "");
    write_numbers(o, q.h.samples[k]);
  }
  o << "]},\n \"fit\": {\"space\": \"" << (q.fit.space == fit_space::state ? "state" : "efforts")
    << "\", \"prior_mean\": ";
  write_numbers(o, q.fit.prior_mean);
  o << ", \"prior_scale\": ";
  write_numbers(o, q.fit.prior_scale);
  o << ", \"noise\": " << q.fit.noise;
  if (!q.fit.channel_noise.empty()) {
    o << ", \"channel_noise\": ";
    write_numbers(o, q.fit.channel_noise);
  }
  o << ", \"noise_floor\": " << q.fit.noise_floor
    << ", \"max_evals\": " << q.fit.max_evals << ", \"max_optimality\": " << q.max_optimality
    << "},\n \"candidates\": [";
  for (size_t i = 0; i < q.candidates.size(); ++i) {
    const query_candidate &c = q.candidates[i];
    o << (i ? ",\n  " : "\n  ") << "{\"name\": " << quoted(c.name);
    if (c.own_system)
      o << ", \"system\": " << trimmed(system_json(c.system));
    if (!c.added.empty()) {
      o << ", \"added\": {";
      bool first = true;
      for (const auto &kv : c.added) {
        o << (first ? "" : ", ") << quoted(kv.first) << ": ";
        write_numbers(o, kv.second);
        first = false;
      }
      o << "}";
    }
    o << ", \"inputs\": ";
    write_numbers(o, c.inputs);
    o << "}";
  }
  o << "],\n \"steps\": " << q.steps << ",\n \"card\": [";
  for (size_t i = 0; i < q.card.size(); ++i) {
    o << (i ? ", " : "") << "{\"name\": " << quoted(q.card[i].name) << ", \"kind\": \""
      << summary_name(q.card[i].kind) << "\", \"channels\": ";
    write_ints(o, q.card[i].channels);
    o << "}";
  }
  o << "],\n \"limits\": [";
  for (size_t i = 0; i < q.limits.size(); ++i)
    o << (i ? ", " : "") << "{\"entry\": " << quoted(q.limits[i].entry)
      << ", \"bound\": " << q.limits[i].bound
      << ", \"upper\": " << (q.limits[i].upper ? "true" : "false") << "}";
  o << "],\n \"objective\": {\"entries\": [";
  for (size_t i = 0; i < q.objective.entries.size(); ++i)
    o << (i ? ", " : "") << quoted(q.objective.entries[i]);
  o << "], \"weights\": ";
  write_numbers(o, q.objective.weights);
  if (!q.objective.scales.empty()) {
    o << ", \"scales\": ";
    write_numbers(o, q.objective.scales);
  }
  o << "},\n \"bounds\": {\"kind\": \"" << (q.bounds.sampled ? "sampled" : "none")
    << "\", \"draws\": " << q.bounds.draws << ", \"seed\": " << q.bounds.seed
    << ", \"sigmas\": " << q.bounds.sigmas << ", \"refine\": " << q.bounds.refine << "}}\n";
  return o.str();
}

query_result run_query(const query_spec &q) {
  query_result r;
  r.fit = fit_history(q.system, q.h, q.fit);
  r.admitted = r.fit.admitted(q.system.state_dim(), q.max_optimality);
  std::vector<vecd> draws;
  if (q.bounds.sampled && q.bounds.draws > 0 && !r.fit.xi_covariance.empty())
    draws = posterior_states(q.system, q.h, q.fit, r.fit, q.bounds.draws, q.bounds.seed,
                             q.bounds.sigmas);
  r.draws = static_cast<int>(draws.size());
  for (const query_candidate &c : q.candidates) {
    const composite &s = c.own_system ? c.system : q.system;
    const size_t m = static_cast<size_t>(s.input_dim());
    if (c.inputs.size() != m && c.inputs.size() != m * static_cast<size_t>(q.steps))
      throw std::invalid_argument("cvc::ph query: candidate '" + c.name +
                                  "': inputs of the wrong length");
    const vecd x0 = assign_state(q.system, r.fit.x_now, s, c.added);
    r.cards.push_back(make_card(
        c.name, consequences(s, rollout(s, q.fit.step, x0, c.inputs, q.steps), c.inputs), q.card));
    if (q.bounds.sampled) {
      std::vector<vecd> starts;
      for (const vecd &d : draws)
        starts.push_back(assign_state(q.system, d, s, c.added));
      r.bounds.push_back(sampled_bounds(s, q.fit.step, x0, c.inputs, q.steps, q.card, starts, {},
                                        q.bounds.refine));
    } else {
      r.bounds.push_back({vecd(q.card.size(), 0.0)});
    }
  }
  r.rank = rank_candidates(r.cards, r.bounds, q.limits, q.objective);
  // No decision rests on an estimate the fit does not admit, nor on sampled bounds that hold no
  // draw (an empty covariance, i.e. a singular J^T J): the cards and scores stay, the verdicts go.
  if (!r.admitted)
    r.abstained = "the state estimate is not admitted";
  else if (q.bounds.sampled && r.draws == 0)
    r.abstained = "no posterior draws, so the bounds leave out the state estimate's error";
  if (!r.abstained.empty()) {
    r.rank.outcome = verdict::abstain;
    r.rank.best = -1;
    r.rank.suboptimality = 0;
    for (feasibility &f : r.rank.feasible)
      f = feasibility::unresolved;
    for (std::vector<int> &row : r.rank.order)
      for (int &v : row)
        v = 0;
  }
  return r;
}

std::string query_report(const query_spec &q, const query_result &r) {
  std::ostringstream o;
  o << std::setprecision(6);
  o << "fit: " << (r.fit.success ? "converged" : "stopped on the budget") << ", optimality "
    << r.fit.optimality << ", rank " << r.fit.rank << " of " << q.system.state_dim() << ", cost "
    << r.fit.cost << ", " << r.fit.evals << " evaluations; estimate "
    << (r.admitted ? "admitted" : "NOT admitted") << "\n";
  o << "bounds: "
    << (q.bounds.sampled
            ? std::to_string(r.draws) + " posterior draws at " + std::to_string(q.bounds.sigmas) +
                  " sigma, reference dt / " + std::to_string(q.bounds.refine)
            : std::string("none (every bound zero)"))
    << "\n";
  for (size_t i = 0; i < r.cards.size(); ++i) {
    const action_card &c = r.cards[i];
    o << "candidate " << c.candidate << ": " << to_string(r.rank.feasible[i]) << ", score "
      << r.rank.score[i] << " +- " << r.rank.score_bound[i] << "\n";
    for (size_t k = 0; k < c.names.size(); ++k)
      o << "  " << std::left << std::setw(24) << c.names[k] << std::right << c.values[k] << " +- "
        << r.bounds[i].delta[k] << "\n";
  }
  o << "ranking: " << to_string(r.rank.outcome);
  if (!r.abstained.empty())
    o << " (" << r.abstained << ")";
  else if (!q.bounds.sampled)
    o << " (on nominal values: no bounds)";
  if (r.rank.best >= 0)
    o << ", best " << r.cards[r.rank.best].candidate << " (within " << r.rank.suboptimality
      << " of the admitted set's best)";
  o << "\n";
  // With every bound zero an order is between nominal values, not certified.
  const std::string verdict_word = q.bounds.sampled ? "certified" : "nominal";
  for (size_t a = 0; a < r.cards.size(); ++a)
    for (size_t b = a + 1; b < r.cards.size(); ++b) {
      const int v = r.rank.order[a][b];
      o << "  " << r.cards[a].candidate << " vs " << r.cards[b].candidate << ": "
        << (v > 0   ? verdict_word + ", " + r.cards[a].candidate + " better"
            : v < 0 ? verdict_word + ", " + r.cards[b].candidate + " better"
                    : std::string("inconclusive"))
        << "\n";
    }
  return o.str();
}

std::string query_report_json(const query_spec &q, const query_result &r) {
  std::ostringstream o;
  o << std::setprecision(17);
  o << "{\"fit\": {\"success\": " << (r.fit.success ? "true" : "false")
    << ", \"optimality\": " << r.fit.optimality << ", \"rank\": " << r.fit.rank
    << ", \"full_rank\": " << q.system.state_dim() << ", \"cost\": " << r.fit.cost
    << ", \"evals\": " << r.fit.evals << ", \"admitted\": " << (r.admitted ? "true" : "false")
    << ", \"x_now\": ";
  write_numbers(o, r.fit.x_now);
  o << "},\n \"draws\": " << r.draws << ",\n \"cards\": [";
  for (size_t i = 0; i < r.cards.size(); ++i) {
    const action_card &c = r.cards[i];
    o << (i ? ",\n  " : "\n  ") << "{\"candidate\": " << quoted(c.candidate)
      << ", \"feasibility\": \"" << to_string(r.rank.feasible[i])
      << "\", \"score\": " << r.rank.score[i] << ", \"score_bound\": " << r.rank.score_bound[i]
      << ", \"entries\": {";
    for (size_t k = 0; k < c.names.size(); ++k)
      o << (k ? ", " : "") << quoted(c.names[k]) << ": {\"value\": " << c.values[k]
        << ", \"bound\": " << r.bounds[i].delta[k] << "}";
    o << "}}";
  }
  o << "],\n \"ranking\": {\"outcome\": \"" << to_string(r.rank.outcome)
    << "\", \"abstained\": " << (r.abstained.empty() ? std::string("null") : quoted(r.abstained))
    << ", \"best\": "
    << (r.rank.best >= 0 ? quoted(r.cards[r.rank.best].candidate) : std::string("null"))
    << ", \"suboptimality\": " << r.rank.suboptimality << ", \"pairs\": [";
  bool first = true;
  for (size_t a = 0; a < r.cards.size(); ++a)
    for (size_t b = a + 1; b < r.cards.size(); ++b) {
      const int v = r.rank.order[a][b];
      o << (first ? "" : ", ") << "{\"a\": " << quoted(r.cards[a].candidate)
        << ", \"b\": " << quoted(r.cards[b].candidate) << ", \"verdict\": \""
        << (!v                 ? "inconclusive"
            : q.bounds.sampled ? "certified"
                               : "nominal")
        << "\", \"better\": "
        << (v > 0   ? quoted(r.cards[a].candidate)
            : v < 0 ? quoted(r.cards[b].candidate)
                    : std::string("null"))
        << "}";
      first = false;
    }
  o << "]}}\n";
  return o.str();
}

} // namespace ph
} // namespace cvc

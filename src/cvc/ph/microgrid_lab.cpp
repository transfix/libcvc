/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph's microgrid lab (inc/cvc/ph/microgrid_lab.h): estimate, predict, rank, execute in the
// truth, and score the prediction against what happened.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cvc/ph/microgrid_lab.h>
#include <cvc/ph/rng.h>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string>

namespace cvc {
namespace ph {

namespace {

// The four-DGU chain's lines, built on each call: a namespace-scope vector would be process-wide
// state.
std::vector<line_spec> chain_lines() {
  return {{0, 1, 0.3, 0.8}, {1, 2, 0.4, 0.8}, {2, 3, 0.5, 0.8}};
}

double uniform(rng &g, double lo, double hi) { return lo + (hi - lo) * g.uniform(); }

// The electrical studies' ranges: bus voltages 0.5 .. 1.3 V, DGU currents -0.25 .. 0.35 A, line
// currents -0.1 .. 0.1 A; loads 0.05 .. 0.2 A and sources 0.9 .. 1.2 V per DGU.
vecd sample_physical(rng &g, int buses, int lines) {
  vecd e;
  for (int i = 0; i < buses; ++i) {
    e.push_back(uniform(g, 0.5, 1.3));
    e.push_back(uniform(g, -0.25, 0.35));
  }
  for (int k = 0; k < lines; ++k)
    e.push_back(uniform(g, -0.1, 0.1));
  return e;
}

vecd sample_inputs(rng &g, int buses) {
  vecd u;
  for (int i = 0; i < buses; ++i) {
    u.push_back(-uniform(g, 0.05, 0.2));
    u.push_back(uniform(g, 0.9, 1.2));
  }
  return u;
}

transition_opts truth_opts(const microgrid_lab_scenario &s) {
  transition_opts o;
  o.scheme = step_scheme::rk4;
  o.dt = s.dt / s.truth_refine;
  return o;
}

// The truth over `steps` model steps: RK4 at dt / refine, kept at every model step, with its books
// summed over each model step's substeps.
rollout_result truth_rollout(const composite &c, const microgrid_lab_scenario &s, const vecd &x0,
                             const vecd &u, int steps) {
  const int refine = s.truth_refine;
  const rollout_result fine = rollout(c, truth_opts(s), x0, u, steps * refine);
  rollout_result r;
  for (size_t k = 0; k < fine.x.size(); k += refine)
    r.x.push_back(fine.x[k]);
  for (int k = 0; k < steps; ++k) {
    books b{};
    for (int j = 0; j < refine; ++j) {
      const books &f = fine.ledger[size_t(k) * refine + j];
      b.dH += f.dH;
      b.supplied += f.supplied;
      b.dissipated += f.dissipated;
      b.residual += f.residual;
    }
    r.ledger.push_back(b);
  }
  return r;
}

lab_channel_error channel_error(const microgrid &m, const std::string &name,
                                const std::vector<int> &channels, const std::vector<vecd> &a,
                                const std::vector<vecd> &b) {
  lab_channel_error e;
  e.channels = name;
  vecd ea(m.system.state_dim()), eb(ea.size());
  double sum = 0;
  size_t n = 0;
  for (size_t k = 1; k < a.size() && k < b.size(); ++k) {
    m.system.readout(a[k].data(), ea.data());
    m.system.readout(b[k].data(), eb.data());
    for (int c : channels) {
      const double d = ea[c] - eb[c];
      sum += d * d;
      ++n;
      e.peak_error = std::max(e.peak_error, std::fabs(d));
    }
  }
  e.rmse = n ? std::sqrt(sum / double(n)) : 0.0;
  return e;
}

// Every readout channel at each state of a path.
std::vector<vecd> readouts(const composite &c, const std::vector<vecd> &xs) {
  std::vector<vecd> out;
  vecd e(c.state_dim());
  for (const vecd &x : xs) {
    c.readout(x.data(), e.data());
    out.push_back(e);
  }
  return out;
}

std::string num(double v, const char *fmt = "%.6g") {
  char b[48];
  std::snprintf(b, sizeof b, fmt, v);
  return b;
}

std::string json_num(double v) { return std::isfinite(v) ? num(v, "%.9g") : "null"; }

void json_rows(std::ostringstream &o, const std::vector<vecd> &rows) {
  o << "[";
  for (size_t k = 0; k < rows.size(); ++k) {
    o << (k ? ",[" : "[");
    for (size_t j = 0; j < rows[k].size(); ++j)
      o << (j ? "," : "") << json_num(rows[k][j]);
    o << "]";
  }
  o << "]";
}

} // namespace

const char *to_string(lab_measure m) {
  switch (m) {
  case lab_measure::dgu_currents:
    return "dgu_currents";
  case lab_measure::all_currents:
    return "all_currents";
  default:
    return "voltages";
  }
}

lab_measure lab_measure_from_string(const std::string &s) {
  for (lab_measure m :
       {lab_measure::voltages, lab_measure::dgu_currents, lab_measure::all_currents})
    if (s == to_string(m))
      return m;
  throw std::invalid_argument("cvc::ph: unknown measurement '" + s +
                              "' (voltages, dgu_currents, all_currents)");
}

std::vector<std::string> microgrid_lab_presets() { return {"honest", "certifying"}; }

microgrid_lab_scenario microgrid_lab_preset(const std::string &name, std::uint64_t seed) {
  microgrid_lab_scenario s;
  s.seed = seed;
  if (name == "honest")
    return s;
  if (name == "certifying") {
    s.measure = lab_measure::all_currents;
    return s;
  }
  throw std::invalid_argument("cvc::ph: unknown microgrid lab preset '" + name +
                              "' (honest, certifying)");
}

std::vector<std::string> microgrid_channel_names(int buses, int lines) {
  std::vector<std::string> n;
  for (int k = 0; k < buses; ++k) {
    n.push_back("v" + std::to_string(k));
    n.push_back("i" + std::to_string(k));
  }
  for (int j = 0; j < lines; ++j)
    n.push_back("line" + std::to_string(j));
  return n;
}

microgrid_lab_result run_microgrid_lab(const microgrid_lab_scenario &sc) {
  if (sc.history_steps < 1 || sc.sample_every < 1 || sc.horizon < 1 || sc.truth_refine < 1 ||
      sc.bound_refine < 1 || !(sc.dt > 0) || !std::isfinite(sc.dt) || sc.buses.empty() ||
      sc.posterior_draws < 0 || !(sc.posterior_sigmas >= 0) ||
      !std::isfinite(sc.posterior_sigmas) || !(sc.noise >= 0) || !std::isfinite(sc.noise) ||
      !(sc.current_noise >= 0) || !std::isfinite(sc.current_noise) || !(sc.noise_floor > 0) ||
      !std::isfinite(sc.noise_floor) || !std::isfinite(sc.peak_limit))
    throw std::invalid_argument(
        "cvc::ph: a microgrid lab needs positive steps, dt and refinements, "
        "finite non-negative noises, a positive noise floor, posterior draws and sigmas, a "
        "finite peak limit and at least one candidate bus");
  microgrid_lab_result r;
  r.scenario = sc;
  const law_ptr dgu = reference_dgu();
  const std::vector<line_spec> base_lines = chain_lines();
  const microgrid now = make_microgrid(dgu, 4, base_lines);
  const microgrid lone = make_microgrid(dgu, 1, {});
  rng g(sc.seed);

  r.buses = 4;
  r.lines = base_lines;

  // The truth's start, its inputs, and its measured history (the bus voltages, and the currents
  // the scenario measures, noisy). The currents' noise has a stream of its own (gi), so the
  // voltages' noise and everything drawn after it are the same for a seed whatever is measured.
  const vecd x_true = storage_from_efforts(now.system, sample_physical(g, 4, 3)).x;
  const vecd u_now = sample_inputs(g, 4);
  history h;
  h.inputs.assign(sc.history_steps, u_now);
  h.channels = voltage_channels(now);
  const size_t voltages = h.channels.size();
  if (sc.measure != lab_measure::voltages)
    for (int c : dgu_current_channels(now))
      h.channels.push_back(c);
  if (sc.measure == lab_measure::all_currents)
    for (int c : line_current_channels(now))
      h.channels.push_back(c);
  rng gi(sc.seed * 104729 + 7);
  const rollout_result past = truth_rollout(now.system, sc, x_true, u_now, sc.history_steps);
  vecd e(now.system.state_dim());
  for (int k = 0; k <= sc.history_steps; k += sc.sample_every) {
    now.system.readout(past.x[k].data(), e.data());
    vecd row;
    for (size_t j = 0; j < h.channels.size(); ++j)
      row.push_back(e[h.channels[j]] +
                    (j < voltages ? sc.noise * g.normal() : sc.current_noise * gi.normal()));
    h.sample_steps.push_back(k);
    h.samples.push_back(row);
  }
  const vecd &x_now_true = past.x.back();
  r.history_channels = h.channels;
  for (int k : h.sample_steps)
    r.history_t.push_back((k - sc.history_steps) * sc.dt);
  r.history_samples = h.samples;
  r.past_truth = readouts(now.system, past.x);

  // 1. The estimate.
  transition_opts model;
  model.dt = sc.dt;
  history_fit_options fo;
  microgrid_prior(now, fo.prior_mean, fo.prior_scale);
  fo.step = model;
  fo.noise = sc.noise;
  fo.noise_floor = sc.noise_floor;
  if (h.channels.size() > voltages) {
    fo.channel_noise.assign(h.channels.size(), sc.current_noise);
    std::fill(fo.channel_noise.begin(), fo.channel_noise.begin() + voltages, sc.noise);
  }
  r.fit = fit_history(now.system, h, fo);
  r.fit_admitted = r.fit.admitted(now.system.state_dim());
  if (!r.fit.x_start.empty()) {
    const rollout_result fitted =
        rollout(now.system, model, r.fit.x_start, u_now, sc.history_steps);
    r.past_fit = readouts(now.system, fitted.x);
  }
  {
    vecd a(now.system.state_dim()), b(a.size());
    now.system.readout(r.fit.x_now.data(), a.data());
    now.system.readout(x_now_true.data(), b.data());
    for (int c : voltage_channels(now))
      r.estimate_voltage_error = std::max(r.estimate_voltage_error, std::fabs(a[c] - b[c]));
    for (int c : dgu_current_channels(now))
      r.estimate_current_error = std::max(r.estimate_current_error, std::fabs(a[c] - b[c]));
    for (int c : line_current_channels(now))
      r.estimate_current_error = std::max(r.estimate_current_error, std::fabs(a[c] - b[c]));
  }
  std::vector<vecd> draws;
  if (!r.fit.xi_covariance.empty())
    draws = posterior_states(now.system, h, fo, r.fit, sc.posterior_draws, sc.seed * 7919 + 11,
                             sc.posterior_sigmas);

  // The added DGU: its start and its inputs, the same for every candidate.
  const vecd added =
      storage_from_efforts(lone.system, {uniform(g, 0.9, 1.1), uniform(g, 0.0, 0.2)}).x;
  vecd u = u_now;
  const vecd u_add = sample_inputs(g, 1);
  u.insert(u.end(), u_add.begin(), u_add.end());

  r.limits = {{"peak_line_current", sc.peak_limit, true}};
  r.objective = card_objective{{"loss"}, {1.0}, {}};
  std::vector<action_card> cards, true_cards;
  std::vector<card_bounds> bounds, zero;
  for (int bus : sc.buses) {
    if (bus < 0 || bus >= 4)
      throw std::invalid_argument("cvc::ph: a microgrid lab candidate joins bus " +
                                  std::to_string(bus) + " of four");
    std::vector<line_spec> lines = base_lines;
    lines.push_back({bus, 4, sc.added_line_r, sc.added_line_l});
    const microgrid m = make_microgrid(dgu, 5, lines);
    const std::vector<card_entry> spec = {
        {"peak_line_current", summary::max_abs, line_current_channels(m)},
        {"min_voltage", summary::min, voltage_channels(m)},
        {"max_voltage", summary::max, voltage_channels(m)},
        {"loss", summary::total_loss, {}},
        {"work", summary::total_work, {}}};
    r.spec = spec;
    const std::map<std::string, vecd> supplied = {
        {"dgu4", added}, {"line" + std::to_string(base_lines.size()), {0.0}}};
    lab_candidate c;
    c.name = "bus" + std::to_string(bus);
    c.bus = bus;

    // 2. The prediction, from the estimate, with its sampled bounds.
    const vecd x0 = assign_state(now.system, r.fit.x_now, m.system, supplied);
    const rollout_result pred = rollout(m.system, model, x0, u, sc.horizon);
    c.predicted = make_card(c.name, consequences(m.system, pred, u), spec);
    std::vector<vecd> starts;
    for (const vecd &d : draws)
      starts.push_back(assign_state(now.system, d, m.system, supplied));
    c.bounds =
        sampled_bounds(m.system, model, x0, u, sc.horizon, spec, starts, {}, sc.bound_refine);
    c.predicted_path = readouts(m.system, pred.x);
    c.path_lo = c.path_hi = c.predicted_path;
    for (const vecd &x : starts) {
      const std::vector<vecd> y = readouts(m.system, rollout(m.system, model, x, u, sc.horizon).x);
      for (size_t k = 0; k < y.size() && k < c.path_lo.size(); ++k)
        for (size_t j = 0; j < y[k].size(); ++j) {
          c.path_lo[k][j] = std::min(c.path_lo[k][j], y[k][j]);
          c.path_hi[k][j] = std::max(c.path_hi[k][j], y[k][j]);
        }
    }

    // 3. The truth, from the true state (every candidate, for evaluation; the chosen one is the
    // one executed).
    const vecd x0_true = assign_state(now.system, x_now_true, m.system, supplied);
    const rollout_result act = truth_rollout(m.system, sc, x0_true, u, sc.horizon);
    c.actual = make_card(c.name, consequences(m.system, act, u), spec);
    c.actual_path = readouts(m.system, act.x);

    // 4. Predicted against actual.
    c.errors = {channel_error(m, "voltage", voltage_channels(m), pred.x, act.x),
                channel_error(m, "dgu_current", dgu_current_channels(m), pred.x, act.x),
                channel_error(m, "line_current", line_current_channels(m), pred.x, act.x)};
    for (int k = 0; k < sc.horizon; ++k) {
      c.loss_step_error = std::max(c.loss_step_error,
                                   std::fabs(pred.ledger[k].dissipated - act.ledger[k].dissipated));
      c.work_step_error =
          std::max(c.work_step_error, std::fabs(pred.ledger[k].supplied - act.ledger[k].supplied));
      c.model_residual = std::max(c.model_residual, std::fabs(pred.ledger[k].residual));
      c.truth_residual = std::max(c.truth_residual, std::fabs(act.ledger[k].residual));
    }
    for (size_t j = 0; j < spec.size(); ++j)
      if (std::fabs(c.predicted.values[j] - c.actual.values[j]) > c.bounds.delta[j])
        c.covered = false;
    cards.push_back(c.predicted);
    true_cards.push_back(c.actual);
    bounds.push_back(c.bounds);
    zero.push_back({vecd(spec.size(), 0.0)});
    r.candidates.push_back(std::move(c));
  }

  r.predicted = rank_candidates(cards, bounds, r.limits, r.objective);
  r.actual = rank_candidates(true_cards, zero, r.limits, r.objective);
  // As run_query: no verdict rests on an estimate the fit does not admit, nor on sampled bounds
  // that hold no posterior draw; the cards and scores stay, the verdicts go.
  if (!r.fit_admitted)
    r.abstained = "the state estimate is not admitted";
  else if (draws.empty())
    r.abstained = "no posterior draws, so the bounds leave out the state estimate's error";
  if (!r.abstained.empty()) {
    r.predicted.outcome = verdict::abstain;
    r.predicted.best = -1;
    r.predicted.suboptimality = 0;
    for (feasibility &f : r.predicted.feasible)
      f = feasibility::unresolved;
    for (std::vector<int> &row : r.predicted.order)
      for (int &v : row)
        v = 0;
  }
  r.chosen = r.predicted.best;
  // Regret only means something when the choice keeps every limit in the truth and the truth has
  // an admitted best; a choice the truth rejects is reported as such, never as a (possibly
  // negative) regret.
  if (r.chosen >= 0) {
    r.chosen_breaks_limit = r.actual.feasible[r.chosen] == feasibility::rejected;
    if (!r.chosen_breaks_limit && r.actual.best >= 0)
      r.regret = r.actual.score[r.chosen] - r.actual.score[r.actual.best];
  }

  // Every certified statement against the truth. A certified order a before b is wrong when the
  // truth's score of a is not below b's; a certified admission is wrong when the truth breaks a
  // limit, a certified rejection when the truth keeps every one.
  const int n = static_cast<int>(cards.size());
  for (int a = 0; a < n; ++a) {
    if (r.predicted.feasible[a] != feasibility::unresolved) {
      ++r.certified_feasibility;
      if (r.predicted.feasible[a] != r.actual.feasible[a])
        ++r.wrong_feasibility;
    }
    for (int b = 0; b < n; ++b)
      if (a != b && r.predicted.order[a][b] == 1) {
        ++r.certified_orders;
        if (!(r.actual.score[a] < r.actual.score[b]))
          ++r.wrong_orders;
      }
  }
  return r;
}

std::string lab_report(const microgrid_lab_result &r) {
  std::ostringstream o;
  const microgrid_lab_scenario &s = r.scenario;
  o << "ph lab microgrid: seed " << s.seed << ", the four-DGU chain, " << s.history_steps * s.dt
    << " s of bus voltages (noise " << num(1e3 * s.noise) << " mV)";
  if (s.measure != lab_measure::voltages)
    o << " and "
      << (s.measure == lab_measure::all_currents ? "every current" : "the DGUs' currents")
      << " (noise " << num(1e3 * s.current_noise) << " mA)";
  o << ", horizon " << s.horizon * s.dt << " s\n";
  o << "  estimate: " << (r.fit_admitted ? "admitted" : "NOT admitted") << " (rank " << r.fit.rank
    << ", " << r.fit.evals << " evaluations); at the decision max |error| "
    << num(1e3 * r.estimate_voltage_error, "%.3f") << " mV, "
    << num(1e3 * r.estimate_current_error, "%.3f") << " mA\n";
  o << "  cards (predicted +- bound | actual):\n";
  for (const lab_candidate &c : r.candidates) {
    o << "    " << c.name << (c.covered ? "" : "  (a bound missed the truth)") << "\n";
    for (size_t j = 0; j < c.predicted.names.size(); ++j)
      o << "      " << c.predicted.names[j]
        << std::string(20 - std::min<size_t>(19, c.predicted.names[j].size()), ' ')
        << num(c.predicted.values[j], "%10.5f") << " +- " << num(c.bounds.delta[j], "%.2e") << " | "
        << num(c.actual.values[j], "%10.5f") << "\n";
  }
  o << "  ranking (peak line current <= " << s.peak_limit
    << " A, then the lowest loss): " << to_string(r.predicted.outcome);
  for (size_t a = 0; a < r.candidates.size(); ++a)
    o << "; " << r.candidates[a].name << " " << to_string(r.predicted.feasible[a]) << " J "
      << num(r.predicted.score[a], "%.5f") << " +- " << num(r.predicted.score_bound[a], "%.2e");
  o << "\n";
  if (!r.abstained.empty())
    o << "  abstained: " << r.abstained << "\n";
  o << "  chosen: " << (r.chosen >= 0 ? r.candidates[r.chosen].name : std::string("none (abstain)"))
    << "; the truth's best: "
    << (r.actual.best >= 0 ? r.candidates[r.actual.best].name : std::string("none"));
  if (r.chosen_breaks_limit)
    o << "; the choice BREAKS a limit in the truth";
  else if (std::isfinite(r.regret))
    o << "; regret " << num(r.regret, "%.3e");
  o << "\n";
  o << "  certificates against the truth: " << r.certified_orders - r.wrong_orders << "/"
    << r.certified_orders << " orders, " << r.certified_feasibility - r.wrong_feasibility << "/"
    << r.certified_feasibility << " feasibility verdicts hold\n";
  o << "  predicted vs actual (RMSE / peak error):\n";
  for (const lab_candidate &c : r.candidates) {
    o << "    " << c.name
      << (r.chosen >= 0 && c.name == r.candidates[r.chosen].name ? " (executed)" : "");
    for (const lab_channel_error &e : c.errors) {
      const double k = 1e3;
      o << "  " << e.channels << " " << num(k * e.rmse, "%.3f") << " / "
        << num(k * e.peak_error, "%.3f") << (e.channels == "voltage" ? " mV" : " mA");
    }
    o << "\n      books per step: |loss error| " << num(c.loss_step_error, "%.2e")
      << " J, |work error| " << num(c.work_step_error, "%.2e") << " J; |residual| model "
      << num(c.model_residual, "%.2e") << ", truth " << num(c.truth_residual, "%.2e") << "\n";
  }
  return o.str();
}

std::string lab_json(const microgrid_lab_result &r, bool paths) {
  std::ostringstream o;
  const microgrid_lab_scenario &s = r.scenario;
  o << "{\"seed\":" << s.seed << ",\"noise\":" << json_num(s.noise) << ",\"measure\":\""
    << to_string(s.measure) << "\",\"current_noise\":" << json_num(s.current_noise)
    << ",\"noise_floor\":" << json_num(s.noise_floor)
    << ",\"peak_limit\":" << json_num(s.peak_limit)
    << ",\"history_s\":" << json_num(s.history_steps * s.dt)
    << ",\"horizon_s\":" << json_num(s.horizon * s.dt)
    << ",\"fit\":{\"admitted\":" << (r.fit_admitted ? "true" : "false")
    << ",\"rank\":" << r.fit.rank << ",\"evals\":" << r.fit.evals
    << ",\"voltage_error\":" << json_num(r.estimate_voltage_error)
    << ",\"current_error\":" << json_num(r.estimate_current_error) << "},\"candidates\":[";
  for (size_t a = 0; a < r.candidates.size(); ++a) {
    const lab_candidate &c = r.candidates[a];
    o << (a ? "," : "") << "{\"name\":\"" << c.name << "\",\"feasible\":\""
      << to_string(r.predicted.feasible[a]) << "\",\"score\":" << json_num(r.predicted.score[a])
      << ",\"score_bound\":" << json_num(r.predicted.score_bound[a])
      << ",\"true_score\":" << json_num(r.actual.score[a])
      << ",\"covered\":" << (c.covered ? "true" : "false") << ",\"card\":{";
    for (size_t j = 0; j < c.predicted.names.size(); ++j)
      o << (j ? "," : "") << "\"" << c.predicted.names[j]
        << "\":{\"predicted\":" << json_num(c.predicted.values[j])
        << ",\"bound\":" << json_num(c.bounds.delta[j])
        << ",\"actual\":" << json_num(c.actual.values[j]) << "}";
    o << "},\"errors\":{";
    for (size_t j = 0; j < c.errors.size(); ++j)
      o << (j ? "," : "") << "\"" << c.errors[j].channels
        << "\":{\"rmse\":" << json_num(c.errors[j].rmse)
        << ",\"peak_error\":" << json_num(c.errors[j].peak_error) << "}";
    o << "},\"books\":{\"loss_step_error\":" << json_num(c.loss_step_error)
      << ",\"work_step_error\":" << json_num(c.work_step_error)
      << ",\"model_residual\":" << json_num(c.model_residual)
      << ",\"truth_residual\":" << json_num(c.truth_residual) << "},\"bus\":" << c.bus
      << ",\"order\":[";
    for (size_t b = 0; b < r.predicted.order[a].size(); ++b)
      o << (b ? "," : "") << r.predicted.order[a][b];
    o << "],\"true_feasible\":\"" << to_string(r.actual.feasible[a]) << "\"";
    if (paths) {
      o << ",\"predicted_path\":";
      json_rows(o, c.predicted_path);
      o << ",\"path_lo\":";
      json_rows(o, c.path_lo);
      o << ",\"path_hi\":";
      json_rows(o, c.path_hi);
      o << ",\"actual_path\":";
      json_rows(o, c.actual_path);
    }
    o << "}";
  }
  o << "],\"outcome\":\"" << to_string(r.predicted.outcome) << "\",\"chosen\":"
    << (r.chosen >= 0 ? "\"" + r.candidates[r.chosen].name + "\"" : std::string("null"))
    << ",\"true_best\":"
    << (r.actual.best >= 0 ? "\"" + r.candidates[r.actual.best].name + "\"" : std::string("null"))
    << ",\"regret\":" << json_num(r.regret)
    << ",\"chosen_breaks_limit\":" << (r.chosen_breaks_limit ? "true" : "false")
    << ",\"certified_orders\":" << r.certified_orders << ",\"wrong_orders\":" << r.wrong_orders
    << ",\"certified_feasibility\":" << r.certified_feasibility
    << ",\"wrong_feasibility\":" << r.wrong_feasibility
    << ",\"abstained\":" << (r.abstained.empty() ? std::string("null") : "\"" + r.abstained + "\"")
    << ",\"suboptimality\":" << json_num(r.predicted.suboptimality);
  if (paths) {
    o << ",\"dt\":" << json_num(s.dt) << ",\"buses\":" << r.buses << ",\"lines\":[";
    for (size_t j = 0; j < r.lines.size(); ++j)
      o << (j ? "," : "") << "{\"from\":" << r.lines[j].from << ",\"to\":" << r.lines[j].to
        << ",\"r\":" << json_num(r.lines[j].R) << ",\"l\":" << json_num(r.lines[j].L) << "}";
    o << "],\"added_line\":{\"r\":" << json_num(s.added_line_r)
      << ",\"l\":" << json_num(s.added_line_l) << "},\"history\":{\"channels\":[";
    const std::vector<std::string> names =
        microgrid_channel_names(r.buses, static_cast<int>(r.lines.size()));
    for (size_t j = 0; j < r.history_channels.size(); ++j)
      o << (j ? "," : "") << "\"" << names[r.history_channels[j]] << "\"";
    o << "],\"t\":[";
    for (size_t k = 0; k < r.history_t.size(); ++k)
      o << (k ? "," : "") << json_num(r.history_t[k]);
    o << "],\"samples\":";
    json_rows(o, r.history_samples);
    o << ",\"truth\":";
    json_rows(o, r.past_truth);
    o << ",\"fit\":";
    json_rows(o, r.past_fit);
    o << "}";
  }
  o << "}";
  return o.str();
}

} // namespace ph
} // namespace cvc

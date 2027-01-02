/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The C-PHAST lab's runs in the DSL (cvc/ph/lab_intrinsics.h): each lab behind the generic job
// forms, and its result laid out for a document's binds, canvas and charts.

#include "lab_view.h"

#include <algorithm>
#include <boost/describe/enum.hpp>
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/ariadne.h>
#include <cvc/core/param_table.h>
#include <cvc/ph/lab_intrinsics.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/types.h>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace ph {

enum class lab_preset { honest, certifying };
BOOST_DESCRIBE_ENUM(lab_preset, honest, certifying)

struct ph_lab_microgrid_params {
  lab_preset preset = lab_preset::honest;
  int seed = 1;
};

} // namespace ph

template <>
struct param_table<ph::ph_lab_microgrid_params> : param_fields<ph::ph_lab_microgrid_params> {
  using P = ph::ph_lab_microgrid_params;
  static constexpr auto fields = std::tuple{
      field("preset", &P::preset,
            doc("honest: noisy bus voltages only, as the lab's defaults; certifying: every current "
                "measured too, with the same noise (microgrid_lab_preset)")),
      field("seed", &P::seed, range(1, 1000000),
            doc("the scenario: the true start, the inputs, the added DGU and the noise")),
  };
};

namespace ph {

namespace se = state_exec;
using namespace lab_view;

namespace {

const char *preset_name(lab_preset p) {
  return p == lab_preset::certifying ? "certifying" : "honest";
}

// Channel j of every row.
std::vector<double> column(const std::vector<vecd> &rows, size_t j) {
  std::vector<double> c;
  for (const vecd &r : rows)
    c.push_back(j < r.size() ? r[j] : std::nan(""));
  return c;
}

struct entry_info {
  const char *label, *unit;
};

entry_info entry(const std::string &name) {
  if (name == "peak_line_current")
    return {"peak line current", "A"};
  if (name == "min_voltage")
    return {"lowest bus voltage", "V"};
  if (name == "max_voltage")
    return {"highest bus voltage", "V"};
  if (name == "loss")
    return {"energy lost", "J"};
  if (name == "work")
    return {"work supplied", "J"};
  return {"", ""};
}

// The microgrid's canvas: buses in a row (shapes b<k>), the chain's lines between them (l<j>), and
// each candidate's added DGU below its bus on a line of its own (c_<name>: dashed while it is
// only proposed, solid once chosen). In the canvas's own units, y down: view [0, 0, 10, 5].
se::value_t microgrid_graph(const microgrid_lab_result &r) {
  std::vector<std::pair<std::string, se::value_t>> shapes;
  const auto bus_x = [](int k) { return 1.4 + 2.4 * k; };
  const double bus_y = 1.7, add_y = 3.9;
  // The estimate's readouts at the decision (the fit's last row) label the buses and lines.
  const vecd *est = r.past_fit.empty() ? nullptr : &r.past_fit.back();
  const auto add = [&](const std::string &name,
                       std::vector<std::pair<std::string, se::value_t>> f) {
    shapes.push_back({name, se::make_dict(std::move(f))});
  };
  add("frame", {{"kind", text("rect")},
                {"x", text("0")},
                {"y", text("0")},
                {"w", text("10")},
                {"h", text("5")},
                {"fill", text("#11151c")},
                {"hit", text("none")},
                {"z", text("-10")}});
  for (size_t j = 0; j < r.lines.size(); ++j) {
    const line_spec &l = r.lines[j];
    const double x1 = bus_x(l.from), x2 = bus_x(l.to);
    std::string tip = "line " + std::to_string(j) + ": R " + fmt(l.R, "%.2g") + " ohm, L " +
                      fmt(l.L, "%.2g") + " H";
    std::string label = fmt(l.R, "%.2g") + " ohm";
    if (est && 2 * r.buses + j < est->size())
      label += ", " + fmt(1e3 * (*est)[2 * r.buses + j], "%.0f") + " mA";
    add("l" + std::to_string(j), {{"kind", text("line")},
                                  {"x1", text(fmt(x1))},
                                  {"y1", text(fmt(bus_y))},
                                  {"x2", text(fmt(x2))},
                                  {"y2", text(fmt(bus_y))},
                                  {"stroke", text("#8a96ad")},
                                  {"width", text("0.06")},
                                  {"tip", text(tip)},
                                  {"z", text("-5")}});
    add("l" + std::to_string(j) + "_label", {{"kind", text("text")},
                                             {"x", text(fmt((x1 + x2) / 2 - 0.85))},
                                             {"y", text(fmt(bus_y - 0.7))},
                                             {"text", text(label)},
                                             {"size", text("11")},
                                             {"fill", text("#8a96ad")},
                                             {"hit", text("none")}});
  }
  for (int k = 0; k < r.buses; ++k) {
    const std::string n = "b" + std::to_string(k);
    std::string tip = "bus " + std::to_string(k) + ": a DGU (buck converter, source and load)";
    std::string v;
    if (est && 2 * k + 1 < static_cast<int>(est->size())) {
      v = fmt((*est)[2 * k], "%.3f") + " V";
      tip += "; estimated " + v + ", " + fmt(1e3 * (*est)[2 * k + 1], "%.0f") + " mA";
    }
    add(n, {{"kind", text("circle")},
            {"cx", text(fmt(bus_x(k)))},
            {"cy", text(fmt(bus_y))},
            {"r", text("0.42")},
            {"fill", text("#4f7cac")},
            {"stroke", text("#c8d0dc")},
            {"width", text("0.05")},
            {"tip", text(tip)}});
    add(n + "_name", {{"kind", text("text")},
                      {"x", text(fmt(bus_x(k) - 0.24))},
                      {"y", text(fmt(bus_y - 0.12))},
                      {"text", text("B" + std::to_string(k))},
                      {"size", text("13")},
                      {"fill", text("#f0f3f7")},
                      {"hit", text("none")}});
    if (!v.empty())
      add(n + "_v", {{"kind", text("text")},
                     {"x", text(fmt(bus_x(k) - 0.5))},
                     {"y", text(fmt(bus_y + 0.62))},
                     {"text", text(v)},
                     {"size", text("11")},
                     {"fill", text("#c8d0dc")},
                     {"hit", text("none")}});
  }
  for (size_t a = 0; a < r.candidates.size(); ++a) {
    const lab_candidate &c = r.candidates[a];
    const bool chosen = static_cast<int>(a) == r.chosen;
    const feasibility f = r.predicted.feasible[a];
    const char *colour = chosen                       ? "#e0b050"
                         : f == feasibility::rejected ? "#c0504d"
                         : f == feasibility::admitted ? "#6aa86a"
                                                      : "#8a96ad";
    const double x = bus_x(c.bus);
    const std::string n = "c_" + c.name;
    const std::string tip = "candidate " + c.name + ": add a DGU on a line (R " +
                            fmt(r.scenario.added_line_r, "%.2g") + " ohm) to bus " +
                            std::to_string(c.bus) + "; " + feasibility_text(f) +
                            (chosen ? "; chosen and executed" : "");
    add(n + "_line", {{"kind", text("line")},
                      {"x1", text(fmt(x))},
                      {"y1", text(fmt(bus_y + 0.42))},
                      {"x2", text(fmt(x))},
                      {"y2", text(fmt(add_y - 0.36))},
                      {"stroke", text(colour)},
                      {"width", text(chosen ? "0.07" : "0.05")},
                      {"dash", text(chosen ? "" : "0.18, 0.12")},
                      {"tip", text(tip)},
                      {"z", text("-5")}});
    add(n, {{"kind", text("circle")},
            {"cx", text(fmt(x))},
            {"cy", text(fmt(add_y))},
            {"r", text("0.36")},
            {"fill", text(chosen ? "#5a4a20" : "#1d2430")},
            {"stroke", text(colour)},
            {"width", text("0.06")},
            {"dash", text(chosen ? "" : "0.15, 0.1")},
            {"tip", text(tip)}});
    add(n + "_name", {{"kind", text("text")},
                      {"x", text(fmt(x - 0.24))},
                      {"y", text(fmt(add_y - 0.12))},
                      {"text", text("B4")},
                      {"size", text("12")},
                      {"fill", text(colour)},
                      {"hit", text("none")}});
    add(n + "_label", {{"kind", text("text")},
                       {"x", text(fmt(x + 0.5))},
                       {"y", text(fmt(add_y - 0.15))},
                       {"text", text(c.name + (chosen ? " (chosen)" : ""))},
                       {"size", text("11")},
                       {"fill", text(colour)},
                       {"hit", text("none")}});
  }
  return se::make_dict({{"shapes", se::make_dict(std::move(shapes))}});
}

// Bus voltages, DGU currents or line currents: the readout indices of a network of `buses` DGUs
// and `lines` lines, and their names.
std::vector<std::pair<int, std::string>> group_channels(const std::string &group, int buses,
                                                        int lines) {
  std::vector<std::pair<int, std::string>> out;
  if (group == "voltage" || group == "dgu_current")
    for (int k = 0; k < buses; ++k)
      out.push_back({2 * k + (group == "voltage" ? 0 : 1),
                     (group == "voltage" ? "v" : "i") + std::to_string(k)});
  else
    for (int j = 0; j < lines; ++j)
      out.push_back({2 * buses + j, "line" + std::to_string(j)});
  return out;
}

// The readout index in the actual network of a candidate network's channel (-1 for the added
// DGU and its line, which the actual network has not).
int actual_channel(int c, int buses, int lines) {
  if (c < 2 * buses)
    return c;
  const int j = c - 2 * (buses + 1);
  return j >= 0 && j < lines ? 2 * buses + j : -1;
}

// One candidate's future for one group: the truth's past (from the window's start), its future
// solid, the model's future dashed in its band, and the measured samples of the channel as
// points; the decision a marker at 0.
se::value_t future_chart(const microgrid_lab_result &r, const lab_candidate &c,
                         const std::string &group, double scale, bool truth) {
  const microgrid_lab_scenario &s = r.scenario;
  const int lines = static_cast<int>(r.lines.size());
  std::vector<double> tpast, tfut;
  for (size_t k = 0; k < r.past_truth.size(); ++k)
    tpast.push_back((static_cast<int>(k) - s.history_steps) * s.dt);
  for (size_t k = 0; k < c.predicted_path.size(); ++k)
    tfut.push_back(static_cast<double>(k) * s.dt);
  std::vector<se::value_t> out;
  int slot = 0;
  for (const auto &[ch, name] : group_channels(group, r.buses + 1, lines + 1)) {
    const std::string colour = "c" + std::to_string(slot++ % 8);
    const auto scaled = [scale](std::vector<double> v) {
      for (double &x : v)
        x *= scale;
      return v;
    };
    // The truth up to the decision (none for the added DGU and its line, which start there),
    // then, once executed, its future.
    std::vector<double> x = tpast, y;
    const int past = actual_channel(ch, r.buses, lines);
    for (size_t k = 0; k < r.past_truth.size(); ++k)
      y.push_back(past >= 0 ? r.past_truth[k][past] : std::nan(""));
    if (truth) {
      for (size_t k = 1; k < c.actual_path.size(); ++k) {
        x.push_back(tfut[k]);
        y.push_back(c.actual_path[k][ch]);
      }
      if (past < 0 && !c.actual_path.empty()) {
        x.insert(x.begin() + static_cast<long>(tpast.size()), 0.0);
        y.insert(y.begin() + static_cast<long>(tpast.size()), c.actual_path[0][ch]);
      }
    }
    out.push_back(series(name + (truth ? " actual" : " truth so far"), x, scaled(y), colour));
    const std::vector<double> lo = scaled(column(c.path_lo, ch)),
                              hi = scaled(column(c.path_hi, ch));
    out.push_back(series(name + " predicted", tfut, scaled(column(c.predicted_path, ch)),
                         "dashed " + colour, &lo, &hi));
    for (size_t j = 0; j < r.history_channels.size(); ++j)
      if (past >= 0 && r.history_channels[j] == past) {
        out.push_back(series(name + " measured", r.history_t, scaled(column(r.history_samples, j)),
                             "points " + colour));
        break;
      }
  }
  return chart(std::move(out), {marker(0.0, "decision")});
}

// The window: each measured channel's samples, the truth and the fit (from its start).
se::value_t history_chart(const microgrid_lab_result &r, bool voltages) {
  const microgrid_lab_scenario &s = r.scenario;
  std::vector<double> t;
  for (size_t k = 0; k < r.past_truth.size(); ++k)
    t.push_back((static_cast<int>(k) - s.history_steps) * s.dt);
  const std::vector<std::string> names =
      microgrid_channel_names(r.buses, static_cast<int>(r.lines.size()));
  std::vector<se::value_t> out;
  int slot = 0;
  for (size_t j = 0; j < r.history_channels.size(); ++j) {
    const int ch = r.history_channels[j];
    const bool is_v = ch < 2 * r.buses && ch % 2 == 0;
    if (is_v != voltages)
      continue;
    const double k = voltages ? 1.0 : 1e3;
    const auto scaled = [k](std::vector<double> v) {
      for (double &x : v)
        x *= k;
      return v;
    };
    const std::string colour = "c" + std::to_string(slot++ % 8);
    out.push_back(series(names[ch] + " measured", r.history_t, scaled(column(r.history_samples, j)),
                         "points " + colour));
    out.push_back(series(names[ch] + " truth", t, scaled(column(r.past_truth, ch)), colour));
    if (!r.past_fit.empty())
      out.push_back(
          series(names[ch] + " fit", t, scaled(column(r.past_fit, ch)), "dashed " + colour));
  }
  return chart(std::move(out));
}

std::string outcome_text(const microgrid_lab_result &r) {
  const auto name = [&](int a) { return a >= 0 ? r.candidates[a].name : std::string("none"); };
  if (!r.abstained.empty())
    return "Abstain: " + r.abstained + ".";
  switch (r.predicted.outcome) {
  case verdict::certified:
    return "Certified: " + name(r.predicted.best) +
           " is certified better than every candidate not rejected, bounds included.";
  case verdict::inconclusive:
    return "Inconclusive: " + name(r.predicted.best) +
           " is admitted and scores best, but its bounds overlap another's; it is executed "
           "without a certified order.";
  default:
    return "Abstain: no candidate is admitted (every one has a bound across the limit, or "
           "breaks it), so nothing is executed.";
  }
}

} // namespace

se::value_t microgrid_lab_view(const microgrid_lab_result &r, const std::string &preset) {
  const microgrid_lab_scenario &s = r.scenario;
  const int n = static_cast<int>(r.candidates.size());

  std::string measured = "bus voltages (" + fmt(1e3 * s.noise, "%.3g") + " mV noise)";
  if (s.measure != lab_measure::voltages)
    measured +=
        (s.measure == lab_measure::all_currents ? ", every current" : ", the DGUs' currents") +
        std::string(" (") + fmt(1e3 * s.current_noise, "%.3g") + " mA noise)";
  const se::value_t scenario = se::make_dict({
      {"preset", text(preset)},
      {"seed", integer(static_cast<long long>(s.seed))},
      {"measure", text(to_string(s.measure))},
      {"measured", text(measured)},
      {"text", text((preset.empty() ? std::string() : preset + ", ") + "seed " +
                    std::to_string(s.seed) + ": " + fmt(s.history_steps * s.dt, "%.3g") + " s of " +
                    measured + ", sampled every " + fmt(1e3 * s.sample_every * s.dt, "%.3g") +
                    " ms; horizon " + fmt(s.horizon * s.dt, "%.3g") + " s")},
      {"limit", text("peak line current <= " + fmt(s.peak_limit, "%.3g") +
                     " A, then the least energy lost")},
  });
  const se::value_t fit = se::make_dict({
      {"admitted", se::value_t(r.fit_admitted)},
      {"text", text(std::string(r.fit_admitted ? "admitted" : "NOT admitted") + " (rank " +
                    std::to_string(r.fit.rank) + ", " + std::to_string(r.fit.evals) +
                    " evaluations); at the decision the estimate is within " +
                    fmt(1e3 * r.estimate_voltage_error, "%.3g") + " mV and " +
                    fmt(1e3 * r.estimate_current_error, "%.3g") + " mA of the truth")},
  });

  std::vector<se::value_t> candidates;
  for (int a = 0; a < n; ++a) {
    const lab_candidate &c = r.candidates[a];
    std::vector<se::value_t> card, rows;
    for (size_t j = 0; j < c.predicted.names.size(); ++j) {
      const entry_info e = entry(c.predicted.names[j]);
      const double p = c.predicted.values[j], d = c.bounds.delta[j], t = c.actual.values[j];
      std::string limit = "", held = "";
      for (const card_limit &l : r.limits)
        if (l.entry == c.predicted.names[j]) {
          limit = std::string(l.upper ? "<= " : ">= ") + fmt(l.bound, "%.3g");
          const double worst = l.upper ? p + d : p - d, best = l.upper ? p - d : p + d;
          const bool ok_worst = l.upper ? worst <= l.bound : worst >= l.bound;
          const bool ok_best = l.upper ? best <= l.bound : best >= l.bound;
          held = ok_worst ? "holds" : ok_best ? "unresolved" : "breaks";
          held += std::string("; truth ") +
                  ((l.upper ? t <= l.bound : t >= l.bound) ? "holds" : "breaks");
        }
      const std::string label = std::string(e.label[0] ? e.label : c.predicted.names[j].c_str()) +
                                (e.unit[0] ? std::string(" (") + e.unit + ")" : "");
      rows.push_back(se::make_list({text(label), text(fmt(p, "%.4f")), text("+- " + fmt(d, "%.3g")),
                                    text(fmt(t, "%.4f")), text(limit), text(held)}));
      card.push_back(se::make_dict({
          {"entry", text(e.label[0] ? e.label : c.predicted.names[j])},
          {"unit", text(e.unit)},
          {"predicted", text(fmt(p, "%.4f"))},
          {"bound", text("+- " + fmt(d, "%.3g"))},
          {"range", text(fmt(p - d, "%.4f") + " .. " + fmt(p + d, "%.4f"))},
          {"actual", text(fmt(t, "%.4f"))},
          {"inside", text(std::fabs(p - t) <= d ? "yes" : "NO")},
          {"limit", text(limit)},
          {"held", text(held)},
      }));
    }
    std::string errors;
    for (const lab_channel_error &e : c.errors)
      errors += (errors.empty() ? "" : "; ") + e.channels + " " + fmt(1e3 * e.rmse, "%.3g") +
                (e.channels == "voltage" ? " mV" : " mA") + " RMSE";
    candidates.push_back(se::make_dict({
        {"name", text(c.name)},
        {"bus", integer(c.bus)},
        {"title", text("add a DGU at bus " + std::to_string(c.bus))},
        {"feasible", text(to_string(r.predicted.feasible[a]))},
        {"feasible_text", text(feasibility_text(r.predicted.feasible[a]))},
        {"true_feasible", text(to_string(r.actual.feasible[a]))},
        {"score", text(fmt(r.predicted.score[a], "%.4f") + " +- " +
                       fmt(r.predicted.score_bound[a], "%.3g") + " J")},
        {"true_score", text(fmt(r.actual.score[a], "%.4f") + " J")},
        {"chosen", se::value_t(a == r.chosen)},
        {"true_best", se::value_t(a == r.actual.best)},
        {"covered",
         text(c.covered ? "every entry's truth within its bound" : "a bound missed the truth")},
        {"errors", text(errors)},
        {"books",
         text("per step |loss error| " + fmt(c.loss_step_error, "%.2g") + " J, |work error| " +
              fmt(c.work_step_error, "%.2g") + " J; residual model " +
              fmt(c.model_residual, "%.2g") + ", truth " + fmt(c.truth_residual, "%.2g"))},
        {"card", se::make_list(std::move(card))},
        {"rows", se::make_list(std::move(rows))},
    }));
  }

  std::vector<se::value_t> pairs;
  for (int a = 0; a < n; ++a)
    for (int b = a + 1; b < n; ++b) {
      const int o = r.predicted.order[a][b];
      const std::string &na = r.candidates[a].name, &nb = r.candidates[b].name;
      const bool truth_a = r.actual.score[a] < r.actual.score[b];
      std::string verdict = o ? "certified" : "inconclusive", what, truth;
      if (o) {
        what = (o > 0 ? na : nb) + " certified better than " + (o > 0 ? nb : na);
        truth = ((o > 0) == truth_a) ? "the truth agrees" : "the truth DISAGREES";
      } else {
        what = na + " vs " + nb + ": the score bounds overlap";
        truth = "the truth: " + (truth_a ? na : nb) + " lower by " +
                fmt(std::fabs(r.actual.score[a] - r.actual.score[b]), "%.3g") + " J";
      }
      pairs.push_back(se::make_dict({{"a", text(na)},
                                     {"b", text(nb)},
                                     {"verdict", text(verdict)},
                                     {"text", text(what)},
                                     {"truth", text(truth)}}));
    }

  // Each candidate's futures, predicted only (before the execution) and with the truth's.
  std::vector<se::value_t> future, predicted;
  for (const lab_candidate &c : r.candidates)
    for (bool truth : {false, true})
      (truth ? future : predicted)
          .push_back(se::make_dict({
              {"voltage", future_chart(r, c, "voltage", 1.0, truth)},
              {"dgu_current", future_chart(r, c, "dgu_current", 1e3, truth)},
              {"line_current", future_chart(r, c, "line_current", 1e3, truth)},
          }));
  bool currents = false;
  for (int ch : r.history_channels)
    currents = currents || !(ch < 2 * r.buses && ch % 2 == 0);

  std::string regret = "—";
  if (r.chosen_breaks_limit)
    regret = "the choice breaks a limit in the truth";
  else if (std::isfinite(r.regret))
    regret = fmt(r.regret, "%.3g") + " J";
  const auto name = [&](int a) { return a >= 0 ? r.candidates[a].name : std::string(""); };

  return se::make_dict({
      {"scenario", scenario},
      {"fit", fit},
      {"outcome", text(to_string(r.predicted.outcome))},
      {"outcome_text", text(outcome_text(r))},
      {"abstained", text(r.abstained)},
      {"chosen", text(name(r.chosen))},
      {"chosen_index", integer(r.chosen)},
      {"true_best",
       text(r.actual.best >= 0 ? name(r.actual.best) : "none (the truth admits none)")},
      {"regret", text(regret)},
      {"certificates", text(std::to_string(r.certified_orders - r.wrong_orders) + "/" +
                            std::to_string(r.certified_orders) + " certified orders and " +
                            std::to_string(r.certified_feasibility - r.wrong_feasibility) + "/" +
                            std::to_string(r.certified_feasibility) +
                            " certified feasibility verdicts hold in the truth")},
      {"wrong", integer(r.wrong_orders + r.wrong_feasibility)},
      {"candidates", se::make_list(std::move(candidates))},
      {"card_columns", columns({"entry", "predicted", "bound", "actual", "limit", "limit holds?"})},
      {"pairs", se::make_list(std::move(pairs))},
      {"graph", microgrid_graph(r)},
      {"charts", se::make_dict({{"history", history_chart(r, true)},
                                {"history_currents", history_chart(r, false)},
                                {"currents_measured", se::value_t(currents)},
                                {"predicted", se::make_list(std::move(predicted))},
                                {"future", se::make_list(std::move(future))}})},
  });
}

namespace {

struct microgrid_run {
  microgrid_lab_result r;
  std::string preset;
};

// The run as a one-step stepper (the lab has no stopping point inside it).
struct microgrid_stepper {
  microgrid_lab_scenario sc;
  std::string preset;
  std::optional<microgrid_run> out;
  bool step(std::size_t) {
    out = microgrid_run{run_microgrid_lab(sc), preset};
    return true;
  }
  double progress() const { return out ? 1.0 : 0.0; }
  const char *phase() const { return out ? "done" : "estimating, predicting, executing"; }
  microgrid_run take() { return std::move(*out); }
};

} // namespace

job_op ph_lab_microgrid_op(sliced_threading threading) {
  job_op op = make_job_op<ph_lab_microgrid_params, microgrid_run>(
      "ph.lab-microgrid", 0,
      [](const job_call &, const ph_lab_microgrid_params &p) {
        microgrid_stepper s;
        s.preset = preset_name(p.preset);
        s.sc = microgrid_lab_preset(s.preset, static_cast<std::uint64_t>(p.seed));
        return make_result_job(std::move(s));
      },
      [](microgrid_run &&m) { return microgrid_lab_view(m.r, m.preset); },
      [](const job_call &, const ph_lab_microgrid_params &p) {
        return std::string(preset_name(p.preset)) + " seed " + std::to_string(p.seed);
      });
  op.threading = threading;
  return op;
}

void register_ph_lab_intrinsics(se::environment_ptr env, se::intrinsics_context &ictx,
                                cvc::app &app) {
  register_job_op(env, ictx, app, ph_lab_microgrid_op());
  register_ph_lab_go2_intrinsics(env, ictx, app);
  register_job_intrinsics(env, app);
}

void install_ph_lab_intrinsics(cvc::app &app) {
  cvc::app *const a = &app;
  ariadne::register_action_intrinsics(
      app, "cvc.ph-lab", [a](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        register_ph_lab_intrinsics(std::move(env), ictx, *a);
      });
}

} // namespace ph
} // namespace cvc

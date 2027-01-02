/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The Go2 push lab in the DSL (cvc/ph/lab_intrinsics.h): ph.lab-go2 behind the job forms, its
// view, and ph.lab-go2-pose.

#include "lab_view.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/holon.h> // find_mujoco_menagerie
#include <cvc/core/app.h>
#include <cvc/core/param_table.h>
#include <cvc/ph/go2_lab.h>
#include <cvc/ph/lab_intrinsics.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/types.h>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace ph {

struct ph_lab_go2_params {
  std::string preset = "lateral";
  int seed = 1;
  bool fast = true;
  std::string model; // the Menagerie's unitree_go2/scene.xml; empty: found in the deps prefix
};

} // namespace ph

template <> struct param_table<ph::ph_lab_go2_params> : param_fields<ph::ph_lab_go2_params> {
  using P = ph::ph_lab_go2_params;
  static constexpr auto fields = std::tuple{
      field("preset", &P::preset, doc("the scenario (go2_lab_presets): lateral, ...")),
      field("seed", &P::seed, range(1, 1000000),
            doc("the sensor noise of the estimate and its draws")),
      field("fast", &P::fast,
            doc("feet-only contacts and fewer draws in the forecasts (5 to 10 times quicker); off: "
                "the full model, the 42 body points too")),
      field("model", &P::model,
            doc("the Go2's scene.xml; empty: the MuJoCo Menagerie's unitree_go2 where libcvc finds "
                "it")),
  };
};

namespace ph {

namespace se = state_exec;
using namespace lab_view;

// ── the Go2 push lab ────────────────────────────────────────────────────────────────────────────

namespace {

const char *go2_entry_label(const std::string &n) {
  if (n == "min_height")
    return "lowest base height (m)";
  if (n == "max_tilt")
    return "largest roll or pitch (rad)";
  if (n == "energy_growth")
    return "largest energy growth (J)";
  if (n == "end_speed")
    return "sideways speed at the end (m/s)";
  if (n == "actuator_work")
    return "actuators' work (J)";
  if (n == "dissipation")
    return "energy dissipated (J)";
  if (n == "ledger_residual")
    return "books' largest residual (J)";
  return "";
}

// (vx m/s, vy m/s, wz rad/s), or the stand pose.
std::string command_text(const go2_lab_command &c) {
  if (c.stance)
    return "stand pose";
  return "(" + fmt(c.vx, "%.2g") + ", " + fmt(c.vy, "%.2g") + ", " + fmt(c.wz, "%.2g") + ")";
}

std::string survival_text(int survival, int episode, int failure) {
  if (failure < 0)
    return "recovers (" + std::to_string(episode) + "/" + std::to_string(episode) + " steps)";
  return "falls at step " + std::to_string(failure) + " (" + std::to_string(survival) + "/" +
         std::to_string(episode) + " steps)";
}

// A frame's step: the run-up's up to the decision, then the branch's.
const go2_lab_frame &truth_at(const go2_lab_result &r, const go2_lab_branch &b, int step) {
  const int d = r.scenario.decision_step;
  if (step <= d || b.frames.empty())
    return r.runup[static_cast<size_t>(std::clamp(step, 0, static_cast<int>(r.runup.size()) - 1))];
  return b.frames[static_cast<size_t>(std::min(step - d, static_cast<int>(b.frames.size()) - 1))];
}

// 16 numbers, row-major: the unit cube (or sphere) at the origin taken to `at`, its axes to the
// columns of `m` (scaled).
std::string matrix(const std::array<double, 9> &m, const std::array<double, 3> &at) {
  char b[512];
  std::snprintf(b, sizeof b, "%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,%.6g,0,0,0,1",
                m[0], m[1], m[2], at[0], m[3], m[4], m[5], at[1], m[6], m[7], m[8], at[2]);
  return b;
}

// The base's box: the rotation (w, x, y, z) times the box's full extents.
std::string base_matrix(const go2_lab_frame &f, const std::array<double, 3> &half) {
  const double w = f.base_rotation[0], x = f.base_rotation[1], y = f.base_rotation[2],
               z = f.base_rotation[3];
  const std::array<double, 9> R = {
      1 - 2 * (y * y + z * z), 2 * (x * y - w * z),     2 * (x * z + w * y),
      2 * (x * y + w * z),     1 - 2 * (x * x + z * z), 2 * (y * z - w * x),
      2 * (x * z - w * y),     2 * (y * z + w * x),     1 - 2 * (x * x + y * y)};
  std::array<double, 9> m{};
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
      m[3 * i + j] = R[3 * i + j] * 2 * half[j];
  return matrix(m, f.base_position);
}

// A rod of width w from a to b: the unit cube stretched along b - a.
std::string rod_matrix(const std::array<double, 3> &a, const std::array<double, 3> &b, double w) {
  double d[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
  const double L = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
  if (L < 1e-9)
    return matrix({0, 0, 0, 0, 0, 0, 0, 0, 0}, a);
  for (double &c : d)
    c /= L;
  // Two unit vectors across d.
  double u[3] = {0, 0, 0};
  u[std::fabs(d[0]) < 0.9 ? 0 : 1] = 1;
  double e1[3] = {u[1] * d[2] - u[2] * d[1], u[2] * d[0] - u[0] * d[2], u[0] * d[1] - u[1] * d[0]};
  const double n1 = std::sqrt(e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2]);
  for (double &c : e1)
    c /= n1;
  const double e2[3] = {d[1] * e1[2] - d[2] * e1[1], d[2] * e1[0] - d[0] * e1[2],
                        d[0] * e1[1] - d[1] * e1[0]};
  const std::array<double, 9> m = {e1[0] * w, e2[0] * w, d[0] * L,  e1[1] * w, e2[1] * w,
                                   d[1] * L,  e1[2] * w, e2[2] * w, d[2] * L};
  return matrix(m, {(a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2});
}

// The Go2 drawn at a frame: the base, 12 rods (each leg's hip link, thigh and calf) and 4 feet.
se::value_t robot_parts(const go2_lab_frame &f, const std::array<double, 3> &half) {
  std::vector<se::value_t> rods, feet;
  const double widths[3] = {0.045, 0.034, 0.024};
  for (int l = 0; l < 4; ++l) {
    for (int s = 0; s < 3; ++s)
      rods.push_back(text(rod_matrix(f.legs[4 * l + s], f.legs[4 * l + s + 1], widths[s])));
    const std::array<double, 3> &p = f.legs[4 * l + 3];
    feet.push_back(text(matrix({0.022, 0, 0, 0, 0.022, 0, 0, 0, 0.022}, p)));
  }
  return se::make_dict({{"base", text(base_matrix(f, half))},
                        {"rods", se::make_list(std::move(rods))},
                        {"feet", se::make_list(std::move(feet))}});
}

// A series tagged with whose it is ("mujoco" or "model"), so a document can leave MuJoCo's out
// until the choice is executed.
se::value_t tagged(se::value_t v, const char *who) {
  se::set_field(v, "who", text(who));
  return v;
}

std::vector<double> frame_times(const std::vector<go2_lab_frame> &fs, double t0) {
  std::vector<double> t;
  for (const go2_lab_frame &f : fs)
    t.push_back(f.time - t0);
  return t;
}

// The truth from `lead` control steps before the decision to the branch's end, as one path.
std::vector<const go2_lab_frame *> truth_path(const go2_lab_result &r, const go2_lab_branch &b,
                                              int lead) {
  std::vector<const go2_lab_frame *> out;
  const int d = r.scenario.decision_step;
  for (int k = std::max(0, d - lead); k < d && k < static_cast<int>(r.runup.size()); ++k)
    out.push_back(&r.runup[static_cast<size_t>(k)]);
  for (const go2_lab_frame &f : b.frames)
    out.push_back(&f);
  return out;
}

template <class F> std::vector<double> pick(const std::vector<const go2_lab_frame *> &fs, F f) {
  std::vector<double> v;
  for (const go2_lab_frame *p : fs)
    v.push_back(f(*p));
  return v;
}
template <class F> std::vector<double> pick(const std::vector<go2_lab_frame> &fs, F f) {
  std::vector<double> v;
  for (const go2_lab_frame &p : fs)
    v.push_back(f(p));
  return v;
}

// One candidate's charts: the joints of each leg (the forecast dashed over MuJoCo's), the base's
// height and tilt, and the energy books per control step and summed over the hold.
se::value_t go2_charts(const go2_lab_result &r, const go2_lab_candidate &c) {
  const go2_lab_scenario &s = r.scenario;
  const double t0 = s.decision_step * s.control_dt;
  const std::vector<const go2_lab_frame *> truth = truth_path(r, c.branch, 15);
  const std::vector<double> tt = pick(truth, [&](const go2_lab_frame &f) { return f.time - t0; });
  const std::vector<go2_lab_frame> &fc = c.forecast.frames;
  const std::vector<double> tf = frame_times(fc, t0);
  const std::vector<se::value_t> hold = {marker(0.0, "decision"),
                                         marker(s.hold_steps * s.control_dt, "nominal resumes")};
  const char *legs[4] = {"FL", "FR", "RL", "RR"}, *joints[3] = {"hip", "thigh", "calf"};
  std::vector<std::pair<std::string, se::value_t>> out;
  for (int l = 0; l < 4; ++l) {
    std::vector<se::value_t> ss;
    for (int j = 0; j < 3; ++j) {
      const int q = 3 * l + j;
      const std::string colour = "c" + std::to_string(j);
      ss.push_back(
          tagged(series(std::string(joints[j]) + " MuJoCo", tt,
                        pick(truth, [q](const go2_lab_frame &f) { return f.joints[q]; }), colour),
                 "mujoco"));
      ss.push_back(tagged(series(std::string(joints[j]) + " C-PHAST", tf,
                                 pick(fc, [q](const go2_lab_frame &f) { return f.joints[q]; }),
                                 "dashed " + colour),
                          "model"));
    }
    out.push_back({std::string("joints_") + legs[l], chart(std::move(ss), hold)});
  }
  const auto tilt = [](const go2_lab_frame &f) {
    return std::max(std::fabs(f.roll), std::fabs(f.pitch));
  };
  const auto height = [](const go2_lab_frame &f) { return f.base_position[2]; };
  std::vector<double> limit_t = {tt.empty() ? 0.0 : tt.front(), tt.empty() ? 1.0 : tt.back()};
  out.push_back(
      {"base",
       chart({tagged(series("height MuJoCo (m)", tt, pick(truth, height), "c0"), "mujoco"),
              tagged(series("height C-PHAST (m)", tf, pick(fc, height), "dashed c0"), "model"),
              tagged(series("tilt MuJoCo (rad)", tt, pick(truth, tilt), "c1"), "mujoco"),
              tagged(series("tilt C-PHAST (rad)", tf, pick(fc, tilt), "dashed c1"), "model"),
              tagged(series("height limit", limit_t, {s.fail_height, s.fail_height}, "dotted c3"),
                     "model"),
              tagged(series("tilt limit", limit_t, {s.fail_tilt, s.fail_tilt}, "dotted c4"),
                     "model")},
             hold)});
  // The books per control step over the hold: the change in the robot's energy (MuJoCo's own,
  // mjENBL_ENERGY, against the model's H) and the work of its actuators and contacts and what
  // its joints dissipate, MuJoCo's against the model's.
  const size_t n = std::min(fc.size(), c.branch.frames.size());
  std::vector<double> ts, dE_m, dE_p, act_m, act_p, con_m, con_p, dis_m, dis_p, res_m, res_p;
  std::vector<double> cE_m, cE_p, cA_m, cA_p;
  double sEm = 0, sEp = 0, sAm = 0, sAp = 0;
  for (size_t k = 1; k < n; ++k) {
    const go2_lab_frame &m = c.branch.frames[k], &p = fc[k];
    ts.push_back(p.time - t0);
    dE_m.push_back(m.energy - c.branch.frames[k - 1].energy);
    dE_p.push_back(p.energy - fc[k - 1].energy);
    act_m.push_back(m.books.actuators);
    act_p.push_back(p.books.actuators);
    con_m.push_back(m.books.contacts);
    con_p.push_back(p.books.contacts);
    dis_m.push_back(m.books.damping + m.books.friction);
    dis_p.push_back(p.books.damping + p.books.friction);
    res_m.push_back(m.books.residual);
    res_p.push_back(p.books.residual);
    sEm += dE_m.back();
    sEp += dE_p.back();
    sAm += act_m.back();
    sAp += act_p.back();
    cE_m.push_back(sEm);
    cE_p.push_back(sEp);
    cA_m.push_back(sAm);
    cA_p.push_back(sAp);
  }
  out.push_back(
      {"books",
       chart({tagged(series("dE MuJoCo (mjENBL_ENERGY)", ts, dE_m, "c0"), "mujoco"),
              tagged(series("dH C-PHAST", ts, dE_p, "dashed c0"), "model"),
              tagged(series("actuators MuJoCo", ts, act_m, "c1"), "mujoco"),
              tagged(series("actuators C-PHAST", ts, act_p, "dashed c1"), "model"),
              tagged(series("contacts MuJoCo", ts, con_m, "c2"), "mujoco"),
              tagged(series("contacts C-PHAST", ts, con_p, "dashed c2"), "model"),
              tagged(series("joints' losses MuJoCo", ts, dis_m, "c3"), "mujoco"),
              tagged(series("joints' losses C-PHAST", ts, dis_p, "dashed c3"), "model")})});
  out.push_back(
      {"residual", chart({tagged(series("residual MuJoCo", ts, res_m, "c0"), "mujoco"),
                          tagged(series("residual C-PHAST", ts, res_p, "dashed c0"), "model")})});
  out.push_back(
      {"energy",
       chart({tagged(series("energy change MuJoCo", ts, cE_m, "c0"), "mujoco"),
              tagged(series("energy change C-PHAST", ts, cE_p, "dashed c0"), "model"),
              tagged(series("actuators' work MuJoCo", ts, cA_m, "c1"), "mujoco"),
              tagged(series("actuators' work C-PHAST", ts, cA_p, "dashed c1"), "model")})});
  return se::make_dict(std::move(out));
}

std::string books_text(const go2_push_books &b) {
  return "energy " + fmt(b.energy, "%+.3f") + " J = actuators " + fmt(b.actuators, "%+.3f") +
         ", contacts " + fmt(b.contacts, "%+.3f") + ", damping " + fmt(b.damping, "%+.3f") +
         ", friction " + fmt(b.friction, "%+.3f") + ", other " + fmt(b.other, "%+.3f") +
         ", residual " + fmt(b.residual, "%+.2g");
}

std::string go2_outcome_text(const go2_lab_result &r) {
  const auto name = [&](int a) {
    return a >= 0 ? r.candidates[a].command.name : std::string("none");
  };
  switch (r.predicted.outcome) {
  case verdict::certified:
    return "Certified: " + name(r.predicted.best) +
           " is certified to tilt the least of every candidate not rejected, bounds included.";
  case verdict::inconclusive:
    return "Inconclusive: " + name(r.predicted.best) +
           " is admitted and tilts the least, but its bound overlaps another's; it is executed "
           "without a certified order.";
  default:
    return "Abstain: no candidate is certified to stay up (every one has a bound across a limit, "
           "or breaks one). No choice is certified; the lab executes " +
           name(r.executed) +
           ", the least tilt among those not rejected (or the nominal "
           "command when every one is).";
  }
}

} // namespace

se::value_t go2_lab_view(const go2_lab_result &r, const std::string &preset) {
  const go2_lab_scenario &s = r.scenario;
  const int n = static_cast<int>(r.candidates.size());
  const auto name = [&](int a) { return a >= 0 ? r.candidates[a].command.name : std::string(""); };
  const std::string axis = s.axis == 0 ? "x" : "y";
  const se::value_t scenario = se::make_dict({
      {"preset", text(preset)},
      {"seed", integer(static_cast<long long>(s.seed))},
      {"text",
       text((preset.empty() ? std::string() : preset + ", ") + "seed " + std::to_string(s.seed) +
            ": a push of " + fmt(s.sign * s.push, "%+.3g") + " m/s along " + axis + " at step " +
            std::to_string(s.push_step) + " (" + fmt(s.push_step * s.control_dt, "%.3g") +
            " s), the decision at step " + std::to_string(s.decision_step) +
            "; each command held " + std::to_string(s.hold_steps) + " steps (" +
            fmt(s.hold_steps * s.control_dt, "%.3g") + " s), then the nominal (" +
            fmt(s.nominal.x, "%.2g") + ", " + fmt(s.nominal.y, "%.2g") + ", " +
            fmt(s.nominal.z, "%.2g") + ") to step " + std::to_string(s.episode_steps))},
      {"model", text(std::string(s.body_contacts ? "the full model (feet and 42 body points)"
                                                 : "feet-only contacts (fast)") +
                     ", " + std::to_string(s.draws) + " posterior draws, " +
                     std::to_string(r.threads) + " threads, " + fmt(r.seconds, "%.3g") + " s")},
      {"limit", text("stays up (base >= " + fmt(s.fail_height, "%.3g") + " m, roll and pitch <= " +
                     fmt(s.fail_tilt, "%.3g") + " rad over the hold), then the least tilt")},
      {"decision_step", integer(s.decision_step)},
      {"push_step", integer(s.push_step)},
      {"hold_steps", integer(s.hold_steps)},
      {"episode_steps", integer(s.episode_steps)},
      {"control_dt", text(fmt(s.control_dt, "%.6g"))},
  });
  const std::string estimate =
      "within " + fmt(1e3 * r.estimate_joint_error, "%.3g") + " mrad on the joints, " +
      fmt(r.estimate_rate_error, "%.3g") + " rad/s on their rates, " +
      fmt(1e3 * r.estimate_orientation_error, "%.3g") + " mrad on the base's rotation, " +
      fmt(r.estimate_velocity_error, "%.3g") + " m/s on its velocity and " +
      fmt(1e3 * r.estimate_height_error, "%.3g") + " mm on its height";

  std::vector<se::value_t> candidates, names, order_rows;
  names.push_back(se::make_dict({{"label", text("")}, {"width", text("110")}}));
  for (int a = 0; a < n; ++a) {
    const go2_lab_candidate &c = r.candidates[a];
    names.push_back(se::make_dict({{"label", text(c.command.name)}, {"width", text("70")}}));
    std::vector<se::value_t> rows;
    for (size_t j = 0; j < c.predicted.names.size(); ++j) {
      const double p = c.predicted.values[j], d = c.bounds.delta[j], t = c.actual.values[j];
      std::string limit, held;
      for (const card_limit &l : r.limits)
        if (l.entry == c.predicted.names[j]) {
          limit = std::string(l.upper ? "<= " : ">= ") + fmt(l.bound, "%.3g");
          const double worst = l.upper ? p + d : p - d, best = l.upper ? p - d : p + d;
          held = (l.upper ? worst <= l.bound : worst >= l.bound) ? "holds"
                 : (l.upper ? best <= l.bound : best >= l.bound) ? "unresolved"
                                                                 : "breaks";
          held += std::string("; truth ") +
                  ((l.upper ? t <= l.bound : t >= l.bound) ? "holds" : "breaks");
        }
      const char *label = go2_entry_label(c.predicted.names[j]);
      rows.push_back(se::make_list({text(label[0] ? label : c.predicted.names[j].c_str()),
                                    text(fmt(p, "%.4f")), text("+- " + fmt(d, "%.3g")),
                                    text(fmt(t, "%.4f")), text(limit), text(held)}));
    }
    std::vector<se::value_t> orow = {text(c.command.name)};
    for (int b = 0; b < n; ++b) {
      const int o = r.predicted.order[a][b];
      orow.push_back(text(a == b ? "" : o > 0 ? "better" : o < 0 ? "worse" : "?"));
    }
    order_rows.push_back(se::make_list(std::move(orow)));
    candidates.push_back(se::make_dict({
        {"name", text(c.command.name)},
        {"command", text(command_text(c.command))},
        {"feasible", text(to_string(r.predicted.feasible[a]))},
        {"feasible_text", text(feasibility_text(r.predicted.feasible[a]))},
        {"score", text(fmt(r.predicted.score[a], "%.3f") + " +- " +
                       fmt(r.predicted.score_bound[a], "%.2g"))},
        {"true_score", text(fmt(r.actual.score[a], "%.3f"))},
        {"truth", text(survival_text(c.branch.survival, s.episode_steps, c.branch.failure_step))},
        {"survival", integer(c.branch.survival)},
        {"recovered", se::value_t(c.branch.recovered)},
        {"chosen", se::value_t(a == r.chosen)},
        {"executed", se::value_t(a == r.executed)},
        {"oracle", se::value_t(a == r.oracle)},
        {"covered",
         text(c.covered ? "every entry's truth within its bound" : "a bound missed the truth")},
        {"errors",
         text("over the hold: joints " + fmt(1e3 * c.joint_rmse, "%.3g") + " mrad RMSE, height " +
              fmt(1e3 * c.height_rmse, "%.3g") + " mm, tilt " + fmt(1e3 * c.tilt_rmse, "%.3g") +
              " mrad, base " + fmt(1e3 * c.position_error, "%.3g") + " mm apart at the end")},
        {"forecast_failure",
         text(c.forecast.failure_step < 0 ? "none in the hold"
                                          : "at step " + std::to_string(c.forecast.failure_step))},
        {"books_forecast", text("C-PHAST: " + books_text(c.forecast_books))},
        {"books_truth", text("MuJoCo: " + books_text(c.truth_books))},
        {"rows", se::make_list(std::move(rows))},
    }));
  }
  // Table 12's rows for this scenario.
  const auto row = [&](const std::string &rule, int cand, int survival) {
    return se::make_list(
        {text(rule), text(cand >= 0 ? name(cand) : std::string("—")),
         text(survival >= 0 ? std::to_string(survival) + "/" + std::to_string(s.episode_steps)
                            : std::string("—")),
         text(survival >= s.episode_steps ? "recovers"
              : survival >= 0             ? "falls"
                                          : "")});
  };
  std::vector<se::value_t> table12 = {
      row("nominal continuation", r.nominal, r.survival_nominal),
      row("fixed command (" + s.fixed + ")", r.fixed, r.survival_fixed),
      row(r.chosen >= 0 ? "C-PHAST's choice" : "C-PHAST abstains; executed", r.executed,
          r.survival_executed),
      row("outcome oracle", r.oracle, r.survival_oracle),
  };
  std::vector<se::value_t> charts;
  for (const go2_lab_candidate &c : r.candidates)
    charts.push_back(go2_charts(r, c));
  std::string regret = "—";
  if (r.chosen_breaks_limit)
    regret = "the choice breaks a limit in MuJoCo";
  else if (std::isfinite(r.regret))
    regret = fmt(r.regret, "%.3g") + " rad";

  auto data = std::make_shared<se::data_object>();
  data->payload = std::shared_ptr<const go2_lab_result>(std::make_shared<const go2_lab_result>(r));
  data->type_name = "cvc::ph::go2_lab_result";
  return se::make_dict({
      {"scenario", scenario},
      {"estimate", text(estimate)},
      {"outcome", text(to_string(r.predicted.outcome))},
      {"outcome_text", text(go2_outcome_text(r))},
      {"chosen", text(name(r.chosen))},
      {"chosen_index", integer(r.chosen)},
      {"executed", text(name(r.executed))},
      {"executed_index", integer(r.executed)},
      {"true_best", text(r.actual.best >= 0 ? name(r.actual.best) : "none (MuJoCo admits none)")},
      {"oracle", text(name(r.oracle))},
      {"regret", text(regret)},
      {"replayed", text(r.replayed ? "executing it again gave its forced branch's bits"
                                   : "executing it again did NOT give its forced branch's bits")},
      {"summary",
       text(std::to_string(r.recoveries) + " of " + std::to_string(n) + " commands recover; " +
            std::to_string(r.longest) + " survive as long as the oracle; the executed one " +
            (r.executed_longest ? "is among them"
                                : "falls short by " + std::to_string(r.shortfall) + " steps"))},
      {"certificates", text(std::to_string(r.certified_orders - r.wrong_orders) + "/" +
                            std::to_string(r.certified_orders) + " certified orders and " +
                            std::to_string(r.certified_feasibility - r.wrong_feasibility) + "/" +
                            std::to_string(r.certified_feasibility) +
                            " certified feasibility verdicts hold in MuJoCo")},
      {"wrong", integer(r.wrong_orders + r.wrong_feasibility)},
      {"candidates", se::make_list(std::move(candidates))},
      {"order_columns", se::make_list(std::move(names))},
      {"order", se::make_list(std::move(order_rows))},
      {"table12", se::make_list(std::move(table12))},
      {"table12_columns", columns({"decision rule", "command", "survival", "outcome"})},
      {"card_columns", columns({"entry", "predicted", "bound", "MuJoCo", "limit", "limit holds?"})},
      {"charts", se::make_list(std::move(charts))},
      {"data", se::value_t(std::move(data))},
  });
}

se::value_t go2_lab_pose(const go2_lab_result &r, int candidate, int step) {
  const go2_lab_scenario &s = r.scenario;
  const int nc = static_cast<int>(r.candidates.size());
  if (nc == 0 || r.runup.empty())
    throw std::invalid_argument("cvc::ph: a Go2 lab run with no candidates or no run-up");
  const int c = std::clamp(candidate, 0, nc - 1);
  step = std::clamp(step, 0, s.episode_steps);
  const go2_lab_branch &b = r.candidates[c].branch;
  const go2_lab_frame &t = truth_at(r, b, step);
  std::vector<std::pair<std::string, se::value_t>> out = {
      {"truth", robot_parts(t, r.base_half_extents)},
      {"step", integer(step)},
      {"time", text(fmt(step * s.control_dt, "%.2f") + " s")},
      // Where MuJoCo's base is (m), for a camera that follows it.
      {"x", text(fmt(t.base_position[0], "%.6g"))},
      {"y", text(fmt(t.base_position[1], "%.6g"))},
      {"z", text(fmt(t.base_position[2], "%.6g"))}};
  const int d = s.decision_step;
  const bool hold = step >= d && step <= d + s.hold_steps &&
                    step - d < static_cast<int>(r.candidates[c].forecast.frames.size());
  out.push_back({"forecast_on", se::value_t(hold)});
  if (hold)
    out.push_back(
        {"forecast", robot_parts(r.candidates[c].forecast.frames[static_cast<size_t>(step - d)],
                                 r.base_half_extents)});
  std::string phase = step < s.push_step         ? "trotting on the nominal command"
                      : step < d                 ? "pushed"
                      : step <= d + s.hold_steps ? "holding " + r.candidates[c].command.name
                                                 : "back on the nominal command";
  if (b.failure_step >= 0 && step > b.failure_step)
    phase += " (fallen at step " + std::to_string(b.failure_step) + ")";
  out.push_back({"phase", text(phase)});
  // The push: an arrow at the base along the push for a few steps.
  const bool push = step >= s.push_step && step < s.push_step + 6;
  out.push_back({"push_on", se::value_t(push)});
  std::array<double, 3> a = t.base_position, e = t.base_position;
  a[s.axis] -= s.sign * 0.55;
  e[s.axis] -= s.sign * 0.2;
  out.push_back({"push", text(rod_matrix(a, e, 0.03))});
  return se::make_dict(std::move(out));
}

namespace {

struct go2_run {
  go2_lab_result r;
  std::string preset;
};

// A run as a one-step stepper. What the host lacks (the model, MuJoCo) fails the job, so a
// document reads why in its status rather than an error at the call.
struct go2_stepper {
  go2_lab_scenario sc;
  std::string preset;
  std::optional<go2_run> out;
  bool step(std::size_t) {
    if (sc.model.empty())
      throw std::invalid_argument(
          "ph.lab-go2: no Go2 model: give `model`, or set CVC_MUJOCO_MENAGERIE to the MuJoCo "
          "Menagerie (cvcpkg's mujoco-menagerie, share/mujoco-menagerie)");
    go2_lab_check(sc);
    out = go2_run{run_go2_lab(sc), preset};
    return true;
  }
  double progress() const { return out ? 1.0 : 0.0; }
  const char *phase() const {
    return out ? "done" : "MuJoCo's run-up, the forecasts, every branch in MuJoCo";
  }
  go2_run take() { return std::move(*out); }
};

} // namespace

job_op ph_lab_go2_op(sliced_threading threading) {
  job_op op = make_job_op<ph_lab_go2_params, go2_run>(
      "ph.lab-go2", 0,
      [](const job_call &c, const ph_lab_go2_params &p) {
        std::string model = p.model;
        if (model.empty()) {
          const std::string m =
              ariadne::find_mujoco_menagerie(c.app().properties(ariadne::kMujocoMenagerieProperty));
          model = m.empty() ? std::string() : m + "/unitree_go2/scene.xml";
        }
        go2_stepper s;
        s.preset = p.preset;
        s.sc = go2_lab_preset(p.preset, model);
        s.sc.seed = static_cast<std::uint64_t>(p.seed);
        s.sc.fast = p.fast;
        return make_result_job(std::move(s));
      },
      [](go2_run &&m) { return go2_lab_view(m.r, m.preset); },
      [](const job_call &, const ph_lab_go2_params &p) {
        return p.preset + " seed " + std::to_string(p.seed) + (p.fast ? " fast" : "");
      });
  op.threading = threading;
  return op;
}

void register_ph_lab_go2_intrinsics(se::environment_ptr env, se::intrinsics_context &ictx,
                                    cvc::app &app) {
  register_job_op(env, ictx, app, ph_lab_go2_op());
  // (ph.lab-go2-pose data candidate step): the Go2 drawn at a control step of a run's view (its
  // `data`), as go2_lab_pose gives it.
  se::builtins::register_fn(env, "ph.lab-go2-pose", [](se::call_args args) -> se::value_t {
    if (args.size() != 3)
      throw se::dsl_error("TypeError",
                          "ph.lab-go2-pose: expected the run's data, a candidate and a step");
    const se::data_object_ptr *obj = std::get_if<se::data_object_ptr>(&args[0].v);
    const std::shared_ptr<const go2_lab_result> *r =
        obj && *obj ? boost::any_cast<std::shared_ptr<const go2_lab_result>>(&(*obj)->payload)
                    : nullptr;
    if (!r || !*r)
      throw se::dsl_error("TypeError",
                          "ph.lab-go2-pose: the first argument is not a Go2 lab run's data");
    const auto whole = [](const se::value_t &v, const char *what) -> int {
      if (const std::int64_t *i = std::get_if<std::int64_t>(&v.v))
        return static_cast<int>(*i);
      if (const double *d = std::get_if<double>(&v.v))
        return static_cast<int>(std::lround(*d));
      if (const std::string *s = std::get_if<std::string>(&v.v))
        return std::atoi(s->c_str());
      throw se::dsl_error("TypeError",
                          std::string("ph.lab-go2-pose: the ") + what + " is not a number");
    };
    return go2_lab_pose(**r, whole(args[1], "candidate"), whole(args[2], "step"));
  });
}

} // namespace ph
} // namespace cvc

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The Go2 lab (inc/cvc/ph/go2_lab.h, C-PHAST's Table 12 natively): one recovery command chosen
// after a push, every candidate forecast from the noisy measured state and executed in MuJoCo.
// The scenario's checks, the library and the presets need nothing but cvc::ph; the runs need
// MuJoCo (the CI's MuJoCo lane runs them and fails on a skip).

#include <algorithm>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <cmath>
#include <cstring>
#include <cvc/core/exception.h>
#include <cvc/ph/go2_lab.h>
#include <cvc/physics/mujoco_robot.h>
#include <gtest/gtest.h>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace cvc::ph;
using cvc::physics::mujoco_robot;

std::string menagerie_go2() {
  return std::string(CVC_MUJOCO_MENAGERIE_DIR) + "/unitree_go2/scene.xml";
}

// At most eight workers: the results are the same bits for any count.
go2_lab_scenario scenario(const std::string &preset = "lateral") {
  go2_lab_scenario s = go2_lab_preset(preset, menagerie_go2());
  s.threads = 8;
  return s;
}

// ── without MuJoCo ──────────────────────────────────────────────────────────────────────────────

TEST(PhGo2Lab, TheNineLabels) {
  // Appendix L.2's nine labels, scaled into the stand-in's range: the nominal one is the running
  // command, default stance the only one that is not a command, every command within the range.
  const cvc::physics::go2_gait_options gait;
  const std::vector<go2_lab_command> lib = go2_lab_library({0.3, 0.0, 0.1});
  ASSERT_EQ(lib.size(), 9u);
  const std::vector<std::string> names = {"nominal",   "hold",       "forward",
                                          "backward",  "left",       "right",
                                          "turn-left", "turn-right", "default-stance"};
  for (size_t i = 0; i < lib.size(); ++i) {
    EXPECT_EQ(lib[i].name, names[i]);
    EXPECT_EQ(lib[i].stance, lib[i].name == "default-stance");
    EXPECT_GE(lib[i].vx, gait.command_min.x);
    EXPECT_LE(lib[i].vx, gait.command_max.x);
    EXPECT_GE(lib[i].vy, gait.command_min.y);
    EXPECT_LE(lib[i].vy, gait.command_max.y);
    EXPECT_GE(lib[i].wz, gait.command_min.z);
    EXPECT_LE(lib[i].wz, gait.command_max.z);
  }
  EXPECT_EQ(lib[0].vx, 0.3);
  EXPECT_EQ(lib[0].wz, 0.1);
  EXPECT_EQ(lib[1].vx, 0.0); // hold
  EXPECT_GT(lib[2].vx, 0.0); // forward
  EXPECT_LT(lib[3].vx, 0.0); // backward
  EXPECT_GT(lib[4].vy, 0.0); // left
  EXPECT_LT(lib[5].vy, 0.0); // right
  EXPECT_GT(lib[6].wz, 0.0); // turn-left
  EXPECT_LT(lib[7].wz, 0.0); // turn-right
  const std::vector<card_entry> spec = go2_lab_card_spec();
  std::vector<std::string> entries;
  for (const card_entry &e : spec)
    entries.push_back(e.name);
  EXPECT_EQ(entries,
            (std::vector<std::string>{"min_height", "max_tilt", "energy_growth", "end_speed",
                                      "actuator_work", "dissipation", "ledger_residual"}));
}

TEST(PhGo2Lab, Presets) {
  const std::vector<std::string> names = go2_lab_presets();
  ASSERT_FALSE(names.empty());
  EXPECT_EQ(names.front(), "lateral");
  std::set<std::string> seen;
  for (const std::string &n : names) {
    EXPECT_TRUE(seen.insert(n).second) << n;
    const go2_lab_scenario s = go2_lab_preset(n, "go2.xml");
    EXPECT_EQ(s.model, "go2.xml");
    EXPECT_NO_THROW(go2_lab_check(s)) << n;
  }
  EXPECT_THROW(go2_lab_preset("sideways"), std::invalid_argument);
}

TEST(PhGo2Lab, ChecksItsScenario) {
  // Each bad option is refused before anything runs, with or without MuJoCo; a good scenario
  // without MuJoCo is refused as unsupported.
  const go2_lab_scenario good = go2_lab_preset("lateral", "go2.xml");
  EXPECT_NO_THROW(go2_lab_check(good));
  std::vector<std::pair<std::string, go2_lab_scenario>> bad;
  auto with = [&](const std::string &what, auto change) {
    go2_lab_scenario s = good;
    change(s);
    bad.emplace_back(what, s);
  };
  with("no model", [](go2_lab_scenario &s) { s.model.clear(); });
  with("axis 2", [](go2_lab_scenario &s) { s.axis = 2; });
  with("sign 0", [](go2_lab_scenario &s) { s.sign = 0; });
  with("push < 0", [](go2_lab_scenario &s) { s.push = -1; });
  with("push NaN", [](go2_lab_scenario &s) { s.push = std::nan(""); });
  with("decision before the push", [](go2_lab_scenario &s) { s.decision_step = s.push_step - 1; });
  with("no hold", [](go2_lab_scenario &s) { s.hold_steps = 0; });
  with("hold past the episode", [](go2_lab_scenario &s) { s.episode_steps = 90; });
  with("negative settle", [](go2_lab_scenario &s) { s.settle_steps = -1; });
  with("control_dt not the gait's", [](go2_lab_scenario &s) { s.control_dt = 0.01; });
  with("gait refused", [](go2_lab_scenario &s) { s.gait.period = -1; });
  with("nominal NaN", [](go2_lab_scenario &s) { s.nominal.x = std::nan(""); });
  with("unnamed command", [](go2_lab_scenario &s) { s.commands = {{"", false, 0, 0, 0}}; });
  with("a name twice", [](go2_lab_scenario &s) {
    s.commands = {{"a", false, 0, 0, 0}, {"a", true, 0, 0, 0}};
    s.fixed.clear();
  });
  with("command NaN", [](go2_lab_scenario &s) {
    s.commands = {{"a", false, std::nan(""), 0, 0}};
    s.fixed.clear();
  });
  with("fixed not a candidate", [](go2_lab_scenario &s) {
    s.commands = {{"a", false, 0, 0, 0}};
    s.fixed = "b";
  });
  with("negative noise", [](go2_lab_scenario &s) { s.noise.velocity = -0.1; });
  with("draws < 0", [](go2_lab_scenario &s) { s.draws = -1; });
  with("draw sigmas inf", [](go2_lab_scenario &s) { s.draw_sigmas = INFINITY; });
  with("no substeps", [](go2_lab_scenario &s) { s.substeps = 0; });
  with("fail_tilt 0", [](go2_lab_scenario &s) { s.fail_tilt = 0; });
  with("threads < 0", [](go2_lab_scenario &s) { s.threads = -1; });
  for (const auto &b : bad) {
    EXPECT_THROW(go2_lab_check(b.second), std::invalid_argument) << b.first;
    EXPECT_THROW(run_go2_lab(b.second), std::invalid_argument) << b.first;
  }
  if (!mujoco_robot::available())
    EXPECT_THROW(run_go2_lab(good), cvc::unsupported_exception);
}

// ── with MuJoCo ─────────────────────────────────────────────────────────────────────────────────

namespace pt = boost::property_tree;

void print(const go2_lab_result &r, const std::string &what) {
  std::cout << "Go2 lab " << what << ": " << to_string(r.predicted.outcome) << ", chosen "
            << (r.chosen >= 0 ? r.candidates[r.chosen].command.name : std::string("none"))
            << ", executed "
            << (r.executed >= 0 ? r.candidates[r.executed].command.name : std::string("none"))
            << " (survival " << r.survival_executed << "; nominal " << r.survival_nominal
            << ", fixed " << r.survival_fixed << ", oracle " << r.survival_oracle << ", "
            << r.recoveries << " of " << r.candidates.size() << " recover); certificates "
            << r.certified_orders - r.wrong_orders << "/" << r.certified_orders << " orders, "
            << r.certified_feasibility - r.wrong_feasibility << "/" << r.certified_feasibility
            << " feasibility; " << r.seconds << " s on " << r.threads << " threads\n";
}

// The fast setting (feet-only contacts): the body points only matter once the robot is down.
go2_lab_scenario fast(const std::string &preset = "lateral") {
  go2_lab_scenario s = scenario(preset);
  s.fast = true;
  return s;
}

// Every certified statement holds in MuJoCo, and the structure of a run is whole.
void check_run(const go2_lab_result &r) {
  const go2_lab_scenario &s = r.scenario;
  EXPECT_EQ(r.wrong_orders, 0);
  EXPECT_EQ(r.wrong_feasibility, 0);
  EXPECT_EQ(r.runup.size(), size_t(s.decision_step + 1));
  EXPECT_EQ(r.runup_failure, -1);
  ASSERT_GE(r.executed, 0);
  EXPECT_TRUE(r.replayed); // executing the choice again gave its forced branch's bits
  for (const go2_lab_candidate &c : r.candidates) {
    SCOPED_TRACE(c.command.name);
    ASSERT_EQ(c.forecast.frames.size(), size_t(s.hold_steps + 1));
    ASSERT_EQ(c.branch.frames.size(), size_t(s.episode_steps - s.decision_step + 1));
    EXPECT_EQ(c.forecast.frames.front().step, s.decision_step);
    EXPECT_EQ(c.branch.frames.back().step, s.episode_steps);
    EXPECT_EQ(c.forecast.unsolved, 0);
    EXPECT_EQ(c.draws.size(), size_t(s.draws));
    EXPECT_GE(c.branch.survival, 0);
    EXPECT_LE(c.branch.survival, s.episode_steps);
    EXPECT_EQ(c.branch.recovered, c.branch.survival == s.episode_steps);
    if (!c.branch.recovered)
      EXPECT_GE(c.branch.failure_step, s.settle_steps);
    // The model's books close over every control step; MuJoCo's to its integrator's residual.
    EXPECT_LT(c.predicted.value("ledger_residual"), 0.01);
    EXPECT_LT(c.actual.value("ledger_residual"), 0.5);
    // The drawn points: each leg's hip joint on the base's side of its foot, the foot near the
    // floor while the robot stands.
    const go2_lab_frame &f = c.forecast.frames.front(), &t = c.branch.frames.front();
    for (int k = 0; k < 16; ++k)
      for (int a = 0; a < 3; ++a)
        EXPECT_NEAR(f.legs[k][a], t.legs[k][a], 0.02) << k << " " << a;
  }
  EXPECT_EQ(r.survival_executed, r.candidates[r.executed].branch.survival);
  EXPECT_EQ(r.shortfall, r.survival_oracle - r.survival_executed);
}

TEST(PhGo2Lab, ChoosesARecoveryAfterALateralPush) {
  // The default push (+2 m/s sideways at step 75): MuJoCo's nominal trot falls inside the hold;
  // the ranking picks a command that recovers, and every certificate holds.
  if (!mujoco_robot::available())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  const go2_lab_result r = run_go2_lab(fast());
  print(r, "lateral (fast)");
  check_run(r);
  ASSERT_EQ(r.candidates.size(), 9u);
  EXPECT_GT(r.recoveries, 0); // the library discriminates: some branches recover, some fall
  EXPECT_LT(r.recoveries, 9);
  ASSERT_GE(r.nominal, 0);
  EXPECT_LT(r.survival_nominal, r.scenario.episode_steps);
  EXPECT_EQ(r.survival_executed, r.scenario.episode_steps);
  EXPECT_TRUE(r.executed_longest);
  EXPECT_GE(r.certified_orders, 1);
  // Default stance (the stand pose held, no gait) falls in MuJoCo and in the forecast.
  const go2_lab_candidate &stance = r.candidates.back();
  EXPECT_TRUE(stance.command.stance);
  EXPECT_FALSE(stance.branch.recovered);
  EXPECT_GE(stance.forecast.failure_step, 0);
  EXPECT_EQ(r.predicted.feasible.back(), feasibility::rejected);
  // On the branches that recover, the forecast follows MuJoCo's joints over the hold.
  for (const go2_lab_candidate &c : r.candidates)
    if (c.branch.recovered) {
      EXPECT_LT(c.joint_rmse, 0.075) << c.command.name;
      EXPECT_LT(c.height_rmse, 0.02) << c.command.name;
    }

  // The JSON parses and holds the trajectories.
  std::istringstream in(go2_lab_json(r));
  pt::ptree j;
  ASSERT_NO_THROW(pt::read_json(in, j));
  EXPECT_EQ(j.get_child("runup.time").size(), r.runup.size());
  EXPECT_EQ(j.get_child("base_half_extents").size(), 3u);
  EXPECT_EQ(j.get_child("candidates").size(), r.candidates.size());
  for (const auto &c : j.get_child("candidates")) {
    const pt::ptree &f = c.second.get_child("forecast.trajectory");
    const pt::ptree &b = c.second.get_child("branch.trajectory");
    EXPECT_EQ(f.get_child("time").size(), size_t(r.scenario.hold_steps + 1));
    EXPECT_EQ(b.get_child("legs").size(),
              size_t(r.scenario.episode_steps - r.scenario.decision_step + 1));
    EXPECT_EQ(b.get_child("legs").front().second.size(), 48u);
    EXPECT_EQ(f.get_child("base").front().second.size(), 7u);
    EXPECT_EQ(b.get_child("books").front().second.size(), 7u);
    EXPECT_EQ(c.second.get_child("card").size(), go2_lab_card_spec().size());
  }
  EXPECT_EQ(j.get<int>("survival.executed"), r.survival_executed);
  EXPECT_EQ(j.get<int>("wrong_orders"), 0);
  EXPECT_FALSE(go2_lab_report(r).empty());
}

TEST(PhGo2Lab, SameBitsForAnySeedAndThreadCount) {
  // Three candidates, one draw: the same seed gives the same bits on one thread and on three;
  // another seed gives another estimate, and the same MuJoCo branches.
  if (!mujoco_robot::available())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  go2_lab_scenario s = fast();
  const std::vector<go2_lab_command> lib = go2_lab_library(s.nominal);
  s.commands = {lib[0], lib[4], lib[8]}; // nominal, left, default stance
  s.fixed = "left";
  s.draws = 1;
  s.threads = 1;
  const go2_lab_result a = run_go2_lab(s);
  s.threads = 3;
  const go2_lab_result b = run_go2_lab(s);
  EXPECT_EQ(a.threads, 1);
  EXPECT_EQ(b.threads, 3);
  auto same_frames = [](const std::vector<go2_lab_frame> &x, const std::vector<go2_lab_frame> &y) {
    if (x.size() != y.size())
      return false;
    for (size_t i = 0; i < x.size(); ++i)
      if (x[i].base_position != y[i].base_position || x[i].base_rotation != y[i].base_rotation ||
          x[i].joints != y[i].joints || x[i].legs != y[i].legs || x[i].energy != y[i].energy ||
          x[i].books.residual != y[i].books.residual)
        return false;
    return true;
  };
  ASSERT_EQ(a.candidates.size(), 3u);
  ASSERT_EQ(b.candidates.size(), 3u);
  EXPECT_TRUE(same_frames(a.runup, b.runup));
  for (size_t c = 0; c < 3; ++c) {
    SCOPED_TRACE(a.candidates[c].command.name);
    EXPECT_EQ(a.candidates[c].predicted.values, b.candidates[c].predicted.values);
    EXPECT_EQ(a.candidates[c].bounds.delta, b.candidates[c].bounds.delta);
    EXPECT_EQ(a.candidates[c].draws[0].values, b.candidates[c].draws[0].values);
    EXPECT_TRUE(same_frames(a.candidates[c].forecast.frames, b.candidates[c].forecast.frames));
    EXPECT_TRUE(same_frames(a.candidates[c].branch.frames, b.candidates[c].branch.frames));
    EXPECT_EQ(a.candidates[c].branch.digest, b.candidates[c].branch.digest);
  }
  EXPECT_EQ(a.predicted.order, b.predicted.order);
  EXPECT_EQ(a.executed, b.executed);
  EXPECT_TRUE(a.replayed);

  s.seed = 7;
  const go2_lab_result c = run_go2_lab(s);
  EXPECT_NE(c.estimate_joint_error, a.estimate_joint_error);
  EXPECT_NE(c.candidates[0].predicted.values, a.candidates[0].predicted.values);
  for (size_t k = 0; k < 3; ++k) // the truth does not see the noise
    EXPECT_EQ(c.candidates[k].branch.digest, a.candidates[k].branch.digest);
}

TEST(PhGo2Lab, EveryPresetKeepsItsCertificates) {
  // The presets on feet only: every certificate holds in MuJoCo. Where some command recovers, the
  // lab executes one that does; past the library's limit ("hard") every branch falls and the
  // lab rejects every candidate.
  if (!mujoco_robot::available())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  for (const std::string &name : go2_lab_presets()) {
    if (name == "lateral")
      continue; // ChoosesARecoveryAfterALateralPush
    SCOPED_TRACE(name);
    const go2_lab_result r = run_go2_lab(fast(name));
    print(r, name + " (fast)");
    check_run(r);
    if (name == "hard") {
      EXPECT_EQ(r.recoveries, 0);
      EXPECT_EQ(r.predicted.outcome, verdict::abstain);
      for (feasibility f : r.predicted.feasible)
        EXPECT_EQ(f, feasibility::rejected);
    } else {
      EXPECT_GT(r.recoveries, 0);
      EXPECT_EQ(r.survival_executed, r.scenario.episode_steps);
    }
  }
}

TEST(PhGo2Lab, BodyContactsLandTheFall) {
  // Default stance after the default push falls in MuJoCo; with the 42 body points the forecast
  // lands the body on the floor beside MuJoCo's, and its books still close.
  if (!mujoco_robot::available())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  go2_lab_scenario s = scenario();
  s.commands = {go2_lab_library(s.nominal).back()};
  s.fixed.clear();
  s.draws = 0;
  const go2_lab_result r = run_go2_lab(s);
  print(r, "default stance with body contacts");
  ASSERT_EQ(r.candidates.size(), 1u);
  const go2_lab_candidate &c = r.candidates[0];
  EXPECT_FALSE(c.branch.recovered);
  EXPECT_GE(c.forecast.failure_step, 0);
  EXPECT_EQ(c.forecast.unsolved, 0);
  EXPECT_GT(c.predicted.value("min_height"), 0.05); // on the floor, not through it
  EXPECT_LT(c.height_rmse, 0.03);
  EXPECT_LT(std::fabs(c.predicted.value("ledger_residual")), 0.01);
  EXPECT_EQ(r.predicted.feasible[0], feasibility::rejected);
  EXPECT_EQ(r.actual.feasible[0], feasibility::rejected);
}

} // namespace

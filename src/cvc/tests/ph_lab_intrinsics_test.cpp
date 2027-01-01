/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The C-PHAST lab in the DSL (cvc/ph/lab_intrinsics.h): ph.lab-microgrid in its three forms, the
// view it returns (what the lab's components bind), and the components and the lab document
// loading clean from this tree.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <cvc/core/job_intrinsics.h>
#include <cvc/ph/lab_intrinsics.h>
#include <cvc/ph/microgrid_lab.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef CVC_REPO_DIR
#define CVC_REPO_DIR "."
#endif
#ifndef CVC_MUJOCO_MENAGERIE_DIR
#define CVC_MUJOCO_MENAGERIE_DIR ""
#endif

namespace {

namespace se = cvc::state_exec;
using steady = std::chrono::steady_clock;

class PhLabIntrinsics : public ::testing::TestWithParam<cvc::sliced_threading> {
protected:
  void SetUp() override {
    se::async_scheduler &sched = app.exec_scheduler();
    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app);
    ictx.tracker = &tracker;
    ictx.host = &app.exec_async_host();
    ictx.proc = se::make_process();
    ictx.proc->status = se::process_status::ready;
    env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &ictx);
    cvc::register_job_op(env, ictx, app, cvc::ph::ph_lab_microgrid_op(GetParam()));
    cvc::ph::register_ph_lab_go2_intrinsics(env, ictx, app);
    cvc::register_job_intrinsics(env, app);
  }

  int run(const std::string &program) {
    se::execute_options eo;
    eo.env = env;
    return app.exec_scheduler().execute(program, eo);
  }
  template <class Pred> bool pump_until(Pred pred, double seconds = 300.0) {
    const auto t0 = steady::now();
    se::async_scheduler &sched = app.exec_scheduler();
    while (!pred()) {
      if (std::chrono::duration<double>(steady::now() - t0).count() > seconds)
        return false;
      sched.drain_ingress();
      sched.wake_awaiting();
      sched.sync_step();
      sched.sync_run(200000, 0.1);
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
  }
  bool finished(int pid) {
    const auto info = app.exec_scheduler().get_process_info(pid);
    return !info || se::is_finished(info->status);
  }
  std::string key(const std::string &k) { return app.root()(k).value(); }
  std::string exit_error(int pid) {
    const auto info = app.exec_scheduler().get_process_info(pid);
    return info ? info->exit_error.value_or(std::string()) : std::string("(reaped)");
  }

  cvc::app app;
  se::memory_tracker tracker;
  se::intrinsics_context ictx;
  se::environment_ptr env;
};

// How many comma-separated items a chart's x holds.
size_t items(const std::string &csv) {
  return csv.empty() ? 0 : 1 + static_cast<size_t>(std::count(csv.begin(), csv.end(), ','));
}

TEST_P(PhLabIntrinsics, TheWaitingFormReturnsTheView) {
  const cvc::ph::microgrid_lab_result direct =
      cvc::ph::run_microgrid_lab(cvc::ph::microgrid_lab_preset("honest", 4));
  const int pid =
      run("(state-set-tree \"v\" (ph.lab-microgrid (dict \"preset\" \"honest\" \"seed\" 4)))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); })) << "the waiting call never resumed";
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("v.outcome"), cvc::ph::to_string(direct.predicted.outcome));
  EXPECT_EQ(key("v.chosen_index"), std::to_string(direct.chosen));
  EXPECT_EQ(key("v.scenario.preset"), "honest");
  EXPECT_EQ(key("v.scenario.seed"), "4");
  EXPECT_EQ(key("v.candidates"), "2");
  EXPECT_EQ(key("v.candidates.0.name"), "bus0");
  EXPECT_EQ(key("v.candidates.1.name"), "bus2");
  EXPECT_EQ(key("v.candidates.0.rows"), "5");
  EXPECT_EQ(key("v.candidates.0.rows.0.0"), "peak line current (A)");
  EXPECT_EQ(key("v.pairs"), "1");
  EXPECT_FALSE(key("v.pairs.0.verdict").empty());
  EXPECT_EQ(key("v.graph.shapes.b0.kind"), "circle");
  EXPECT_EQ(key("v.graph.shapes.l2.kind"), "line");
  EXPECT_EQ(key("v.graph.shapes.c_bus0.kind"), "circle");
  EXPECT_EQ(key("v.graph.shapes.c_bus2_line.kind"), "line");
  // A future: the truth's second before the decision and its two seconds after, the model's two
  // seconds in their band, and the measured samples; the predicted-only twin leaves the truth's
  // future out.
  EXPECT_EQ(key("v.charts.future.0.voltage.s.0.label"), "v0 actual");
  EXPECT_EQ(items(key("v.charts.future.0.voltage.s.0.x")), 101u + 200u);
  EXPECT_EQ(key("v.charts.future.0.voltage.s.1.label"), "v0 predicted");
  EXPECT_EQ(items(key("v.charts.future.0.voltage.s.1.lo")), 201u);
  EXPECT_EQ(key("v.charts.future.0.voltage.s.2.style"), "points c0");
  EXPECT_EQ(key("v.charts.predicted.0.voltage.s.0.label"), "v0 truth so far");
  EXPECT_EQ(items(key("v.charts.predicted.0.voltage.s.0.x")), 101u);
  EXPECT_EQ(key("v.charts.future.0.voltage.m.0.label"), "decision");
  EXPECT_EQ(key("v.charts.currents_measured"), "false");
}

TEST_P(PhLabIntrinsics, TheStartFormPublishesTheView) {
  const int caller = run("(state-set \"r.pid\" (ph.lab-microgrid-start "
                         "(dict \"preset\" \"certifying\" \"seed\" 2) \"job\"))");
  ASSERT_TRUE(pump_until([&] { return finished(caller); }, 5.0)) << "-start returns at once";
  EXPECT_EQ(exit_error(caller), "");
  ASSERT_TRUE(pump_until([&] { return key("job.status").rfind("done", 0) == 0; }))
      << "status: " << key("job.status") << ", busy " << key("job.busy");
  EXPECT_EQ(key("job.busy"), "0");
  const boost::any r = app.root()("job.result").data();
  const se::value_t *v = boost::any_cast<se::value_t>(&r);
  ASSERT_NE(v, nullptr) << "the view lands at job.result";
  const se::value_t *scenario = se::field(*v, "scenario");
  ASSERT_NE(scenario, nullptr);
  EXPECT_EQ(std::get<std::string>(se::field(*scenario, "preset")->v), "certifying");
  EXPECT_EQ(std::get<std::string>(se::field(*scenario, "measure")->v), "all_currents");
}

TEST_P(PhLabIntrinsics, AParameterOutOfItsTableIsRefused) {
  const int bad = run("(ph.lab-microgrid (dict \"preset\" \"kind\"))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("preset"), std::string::npos) << exit_error(bad);
  const int seed = run("(ph.lab-microgrid (dict \"seed\" 0))");
  ASSERT_TRUE(pump_until([&] { return finished(seed); }));
  EXPECT_NE(exit_error(seed).find("seed"), std::string::npos) << exit_error(seed);
  const int defaults =
      run("(state-set \"r.seed\" (get-attr (params.defaults \"ph.lab-microgrid\") \"seed\"))");
  ASSERT_TRUE(pump_until([&] { return finished(defaults); }));
  EXPECT_EQ(key("r.seed"), "1");
}

// What the host lacks fails the job, with the reason in its status, not the call: here the model
// (an empty path, and no Menagerie where find_mujoco_menagerie looks).
TEST_P(PhLabIntrinsics, AGo2RunWithoutItsModelSaysWhy) {
  const int defaults =
      run("(state-set \"r.preset\" (get-attr (params.defaults \"ph.lab-go2\") \"preset\"))");
  ASSERT_TRUE(pump_until([&] { return finished(defaults); }));
  EXPECT_EQ(key("r.preset"), "lateral");
  const int bad = run("(ph.lab-go2 (dict \"preset\" \"sideways\" \"model\" \"x.xml\"))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("sideways"), std::string::npos) << exit_error(bad);
  const int caller = run("(ph.lab-go2-start (dict \"model\" \"/nonexistent/scene.xml\") \"go2\")");
  ASSERT_TRUE(pump_until([&] { return finished(caller); }, 5.0)) << "-start returns at once";
  EXPECT_EQ(exit_error(caller), "");
  ASSERT_TRUE(pump_until([&] { return key("go2.busy") == "0" && !key("go2.status").empty(); }));
  EXPECT_EQ(key("go2.status").rfind("failed", 0), 0u) << key("go2.status");
}

// A fast Go2 run through the DSL on MuJoCo's Go2: its view, and ph.lab-go2-pose over it.
TEST_P(PhLabIntrinsics, AGo2RunsViewAndPose) {
  const std::string model = std::string(CVC_MUJOCO_MENAGERIE_DIR) + "/unitree_go2/scene.xml";
  if (std::string(CVC_MUJOCO_MENAGERIE_DIR).empty() || !std::filesystem::is_regular_file(model))
    GTEST_SKIP() << "no MuJoCo Menagerie in this build";
  const int pid = run("(begin (set v (ph.lab-go2 (dict \"fast\" true \"model\" \"" + model +
                      "\")))"
                      "  (state-data-set \"r.data\" (get-attr v \"data\"))"
                      "  (del-attr v \"data\")"
                      "  (state-set-tree \"v\" v)"
                      "  (set p (ph.lab-go2-pose (state-data-get \"r.data\") 0 85))"
                      "  (state-set \"r.on\" (if (get-attr p \"forecast_on\") \"1\" \"0\"))"
                      "  (state-set \"r.base\" (get-attr (get-attr p \"truth\") \"base\"))"
                      "  (state-set \"r.rods\" (length (get-attr (get-attr p \"truth\") \"rods\")))"
                      "  (set q (ph.lab-go2-pose (state-data-get \"r.data\") 0 120))"
                      "  (state-set \"r.later\" (if (get-attr q \"forecast_on\") \"1\" \"0\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }, 900.0)) << "the Go2 run never finished";
  ASSERT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("v.candidates"), "9");
  EXPECT_EQ(key("v.table12"), "4");
  EXPECT_EQ(key("v.charts"), "9");
  EXPECT_EQ(key("v.wrong"), "0") << key("v.certificates");
  EXPECT_EQ(key("v.charts.0.joints_FL.s.0.who"), "mujoco");
  EXPECT_EQ(key("v.charts.0.joints_FL.s.1.who"), "model");
  EXPECT_EQ(items(key("r.base")), 16u);
  EXPECT_EQ(key("r.rods"), "12");
  EXPECT_EQ(key("r.on"), "1") << "step 85 is in the hold (76 .. 100)";
  EXPECT_EQ(key("r.later"), "0");
}

INSTANTIATE_TEST_SUITE_P(Modes, PhLabIntrinsics,
                         ::testing::Values(cvc::sliced_threading::cooperative,
                                           cvc::sliced_threading::threaded),
                         [](const auto &info) {
                           return info.param == cvc::sliced_threading::cooperative ? "cooperative"
                                                                                   : "threaded";
                         });

// The view against the run it shows.
TEST(PhLabView, ItShowsTheRun) {
  const cvc::ph::microgrid_lab_result r =
      cvc::ph::run_microgrid_lab(cvc::ph::microgrid_lab_preset("certifying", 3));
  const se::value_t v = cvc::ph::microgrid_lab_view(r, "certifying");
  EXPECT_EQ(std::get<std::int64_t>(se::field(v, "chosen_index")->v), r.chosen);
  EXPECT_EQ(std::get<std::int64_t>(se::field(v, "wrong")->v), r.wrong_orders + r.wrong_feasibility);
  const auto &candidates = *std::get<se::list_ptr>(se::field(v, "candidates")->v);
  ASSERT_EQ(candidates.size(), r.candidates.size());
  for (size_t a = 0; a < candidates.size(); ++a) {
    EXPECT_EQ(std::get<bool>(se::field(candidates[a], "chosen")->v),
              static_cast<int>(a) == r.chosen);
    EXPECT_EQ(std::get<std::string>(se::field(candidates[a], "feasible")->v),
              cvc::ph::to_string(r.predicted.feasible[a]));
  }
  // Certified pairs are named certified, and their truth agrees (no certificate is wrong here).
  const auto &pairs = *std::get<se::list_ptr>(se::field(v, "pairs")->v);
  ASSERT_EQ(pairs.size(), 1u);
  const bool certified = r.predicted.order[0][1] != 0;
  EXPECT_EQ(std::get<std::string>(se::field(pairs[0], "verdict")->v),
            certified ? "certified" : "inconclusive");
  if (certified)
    EXPECT_EQ(std::get<std::string>(se::field(pairs[0], "truth")->v), "the truth agrees");
  // With currents measured, the history has its own chart of them.
  const se::value_t *charts = se::field(v, "charts");
  EXPECT_TRUE(std::get<bool>(se::field(*charts, "currents_measured")->v));
  const se::value_t *hc = se::field(*charts, "history_currents");
  EXPECT_FALSE(std::get<se::list_ptr>(se::field(*hc, "s")->v)->empty());
}

// ---- the components and the document ----------------------------------------------------------

namespace fs = std::filesystem;

fs::path ariadne_dir() { return fs::path(CVC_REPO_DIR) / "src" / "cvc" / "ariadne"; }

bool have_yaml() {
  cvc::app probe;
  return cvc::ariadne::load_string(probe, "meta: { min_libcvc: \"0.0.0\" }\n").ok;
}

TEST(PhLabComponents, LoadClean) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path file = ariadne_dir() / "components" / "ph" / "ph_microgrid_lab.ari";
  if (!fs::is_regular_file(file))
    GTEST_SKIP() << "component sources not found at " << file.string();
  cvc::app app;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } g{app};
  cvc::ph::install_ph_lab_intrinsics(app);
  cvc::ariadne::register_cvc_uri_handler(app, {ariadne_dir().string()});
  const std::vector<std::pair<const char *, const char *>> units = {
      {"ph_microgrid_lab", "ph_mg_controls"}, {"ph_microgrid_lab", "ph_mg_network"},
      {"ph_microgrid_lab", "ph_mg_cards"},    {"ph_microgrid_lab", "ph_mg_history"},
      {"ph_microgrid_lab", "ph_mg_future"},   {"ph_go2_lab", "ph_go2_controls"},
      {"ph_go2_lab", "ph_go2_playback"},      {"ph_go2_lab", "ph_go2_cards"},
      {"ph_go2_lab", "ph_go2_charts"}};
  for (const auto &[component, unit] : units) {
    const cvc::ariadne::LoadResult r = cvc::ariadne::load_string(
        app, std::string("meta: { min_libcvc: \"0.0.0\" }\n"
                         "requires: [canvas, {name: chart, optional: true}]\n"
                         "import: cvc://components/ph/") +
                 component + ".ari\nwindows:\n  - include: " + unit + "\n");
    ASSERT_TRUE(r.ok) << unit << ": " << r.error;
    EXPECT_TRUE(r.schema_issues.empty()) << unit << ": " << r.schema_issues.front().text();
    for (const std::string &w : r.warnings)
      if (w.find("optional requirement") == std::string::npos)
        ADD_FAILURE() << unit << ": " << w;
    ASSERT_FALSE(r.root.children.empty());
    EXPECT_EQ(r.root.children.front().kind, cvc::ariadne::Kind::Window) << unit;
  }
}

TEST(PhLabComponents, TheLabDocumentsLoadClean) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  for (const char *name : {"cphast_lab.ari", "cphast_microgrid_lab.ari"}) {
    const fs::path doc = fs::path(CVC_REPO_DIR) / "examples" / "ariadne" / "documents" / name;
    if (!fs::is_regular_file(doc))
      GTEST_SKIP() << "the lab document not found at " << doc.string();
    cvc::app app;
    struct guard {
      cvc::app &app;
      ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
    } g{app};
    cvc::ph::install_ph_lab_intrinsics(app);
    cvc::ariadne::register_cvc_uri_handler(app, {ariadne_dir().string()});
    const cvc::ariadne::LoadResult r = cvc::ariadne::load_file(app, doc.string());
    ASSERT_TRUE(r.ok) << name << ": " << r.error;
    EXPECT_TRUE(r.schema_issues.empty()) << name << ": " << r.schema_issues.front().text();
    for (const std::string &w : r.warnings)
      ADD_FAILURE() << name << ": " << w;
  }
}

} // namespace

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// secondary-structures.compute and .select (cvc/geometry/secondary_structures_intrinsics.h), the
// SecondaryStructures port in the DSL, and its component
// (cvc://components/mesh/secondary_structures.ari): the VolumeRover ports' T10 and T13 rows
// (docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.6, §1.7; VOLROVER-TEXMOL-APPS-ROADMAP.md T5b).
// Both ops' forms on the app's scheduler, cooperative and threaded, each the same as
// cvc::find_secondary_structures and cvc::select_secondary_structures; a bad parameter raising at
// the call; job.cancel and a kill part-way through; params.defaults; installed on one app alone
// (T6); an Ariadne action starting it with -start under the default limits; the component loading
// clean; and the component run headless over a dataset the app made, its Run and Select buttons
// clicked and the parts put back in the dataset. Runs natively and under node (the ports lane).

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/uri.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/core/job_intrinsics.h>
#include <cvc/geometry/geometry.h>
#include <cvc/geometry/secondary_structures.h>
#include <cvc/geometry/secondary_structures_intrinsics.h>
#include <cvc/geometry/secondary_structures_params.h>
#include <cvc/geometry/tet_complex.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifndef CVC_REPO_DIR
#define CVC_REPO_DIR "."
#endif

namespace {

namespace se = cvc::state_exec;
using steady = std::chrono::steady_clock;
constexpr double pi = 3.14159265358979323846;

// The committed input tools/volrover-goldens/inputs/secondary/helices_and_sheet.pts (three
// capsules of a helix's radius and a slab of a sheet's thickness), its points only. Empty when the
// source tree is not there.
cvc::geometry helices_and_sheet() {
  std::ifstream in(std::string(CVC_REPO_DIR) +
                   "/tools/volrover-goldens/inputs/secondary/helices_and_sheet.pts");
  cvc::geometry g;
  double x, y, z;
  while (in >> x >> y >> z)
    g.points().push_back(cvc::geometry::point_t{{x, y, z}});
  return g;
}

// n points on a sphere of radius r (a Fibonacci spiral, a little off its lattice).
cvc::geometry sphere(int n, double r = 1.0) {
  cvc::geometry g;
  const double golden = pi * (3.0 - std::sqrt(5.0));
  for (int i = 0; i < n; ++i) {
    const double z = 1.0 - 2.0 * (i + 0.5) / n, s = std::sqrt(1.0 - z * z);
    const double a = golden * i + 0.1 * std::sin(7.0 * i);
    g.points().push_back(cvc::geometry::point_t{{r * s * std::cos(a), r * s * std::sin(a), r * z}});
  }
  return g;
}

// The geometry a dict's field holds (a data object of std::shared_ptr<const cvc::geometry>).
std::shared_ptr<const cvc::geometry> geometry_in(const se::value_t &dict, const char *field) {
  const se::value_t *f = se::field(dict, field);
  if (!f)
    return nullptr;
  const se::data_object_ptr *obj = std::get_if<se::data_object_ptr>(&f->v);
  if (!obj || !*obj || (*obj)->type_name != "cvc::geometry")
    return nullptr;
  const auto *g = boost::any_cast<std::shared_ptr<const cvc::geometry>>(&(*obj)->payload);
  return g ? *g : nullptr;
}

bool same(const cvc::geometry &a, const cvc::geometry &b) {
  return a.const_points() == b.const_points() && a.const_colors() == b.const_colors() &&
         a.const_tris() == b.const_tris() && a.const_lines() == b.const_lines();
}

// A result dict against the C++ result: its parts, lists and counts.
void expect_same(const se::value_t &r, const cvc::secondary_structures &want) {
  const auto helices = geometry_in(r, "helix_geometry");
  const auto sheets = geometry_in(r, "sheet_geometry");
  const auto skeleton = geometry_in(r, "skeleton_geometry");
  ASSERT_TRUE(helices && sheets && skeleton);
  EXPECT_TRUE(same(*helices, want.helix_geometry));
  EXPECT_TRUE(same(*sheets, want.sheet_geometry));
  EXPECT_TRUE(same(*skeleton, want.skeleton_geometry));
  EXPECT_EQ(std::get<std::int64_t>(se::field(r, "helix_count")->v),
            std::int64_t(want.helices.size()));
  EXPECT_EQ(std::get<std::int64_t>(se::field(r, "sheet_count")->v),
            std::int64_t(want.sheets.size()));
  EXPECT_EQ(std::get<std::int64_t>(se::field(r, "helix_candidates")->v),
            std::int64_t(want.helix_candidates));
  EXPECT_EQ(std::get<std::int64_t>(se::field(r, "sheet_candidates")->v),
            std::int64_t(want.sheet_candidates));
  const se::value_t *hl = se::field(r, "helices");
  ASSERT_TRUE(hl);
  const auto *hv = std::get_if<se::list_ptr>(&hl->v);
  ASSERT_TRUE(hv && *hv);
  ASSERT_EQ((*hv)->size(), want.helices.size());
  for (std::size_t i = 0; i < want.helices.size(); ++i) {
    const se::value_t &h = (**hv)[i];
    EXPECT_EQ(std::get<double>(se::field(h, "length")->v), want.helices[i].length) << i;
    EXPECT_EQ(std::get<double>(se::field(h, "radius")->v), want.helices[i].radius) << i;
    EXPECT_EQ(std::get<std::int64_t>(se::field(h, "points")->v),
              std::int64_t(want.helices[i].points.size()));
    const auto *start = std::get_if<se::list_ptr>(&se::field(h, "start")->v);
    ASSERT_TRUE(start && *start && (*start)->size() == 3);
    for (std::size_t k = 0; k < 3; ++k)
      EXPECT_EQ(std::get<double>((**start)[k].v), want.helices[i].start[k]);
  }
  const se::value_t *sl = se::field(r, "sheets");
  ASSERT_TRUE(sl);
  const auto *sv = std::get_if<se::list_ptr>(&sl->v);
  ASSERT_TRUE(sv && *sv);
  ASSERT_EQ((*sv)->size(), want.sheets.size());
  for (std::size_t i = 0; i < want.sheets.size(); ++i) {
    const se::value_t &s = (**sv)[i];
    EXPECT_EQ(std::get<double>(se::field(s, "area")->v), want.sheets[i].area) << i;
    EXPECT_EQ(std::get<std::int64_t>(se::field(s, "polygons")->v),
              std::int64_t(want.sheets[i].polygons));
    EXPECT_EQ(std::get<std::int64_t>(se::field(s, "component")->v),
              std::int64_t(want.sheets[i].component));
  }
  const auto *widths = std::get_if<se::list_ptr>(&se::field(r, "helix_widths")->v);
  ASSERT_TRUE(widths && *widths);
  EXPECT_EQ((*widths)->size(), want.helix_widths.size());
  // The skeleton, for select.
  const se::value_t *sk = se::field(r, "skeleton");
  ASSERT_TRUE(sk);
  const se::data_object_ptr *obj = std::get_if<se::data_object_ptr>(&sk->v);
  ASSERT_TRUE(obj && *obj);
  EXPECT_EQ((*obj)->type_name, "cvc::secondary_skeleton");
  const auto *graph =
      boost::any_cast<std::shared_ptr<const cvc::secondary_skeleton>>(&(*obj)->payload);
  ASSERT_TRUE(graph && *graph);
  EXPECT_EQ((*graph)->points, want.skeleton.points);
  EXPECT_EQ((*graph)->edges.size(), want.skeleton.edges.size());
  EXPECT_EQ((*graph)->faces.size(), want.skeleton.faces.size());
}

class SecondaryStructuresIntrinsics : public ::testing::TestWithParam<cvc::sliced_threading> {
protected:
  void SetUp() override {
    if (!cvc::tet_complex_available())
      GTEST_SKIP() << "libcvc built without Shewchuk's predicates (CVC_WITH_SHEWCHUK)";
    geom = helices_and_sheet();
    if (geom.const_points().empty())
      GTEST_SKIP() << "tools/volrover-goldens/inputs/secondary/helices_and_sheet.pts not found";
    se::async_scheduler &sched = app.exec_scheduler();
    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app);
    ictx.tracker = &tracker;
    ictx.host = &app.exec_async_host();
    ictx.proc = se::make_process();
    ictx.proc->status = se::process_status::ready;
    env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &ictx);
    cvc::register_job_op(env, ictx, app, cvc::secondary_structures_op(GetParam()));
    cvc::register_job_op(env, ictx, app, cvc::secondary_select_op(GetParam()));
    cvc::register_job_intrinsics(env, app);
    app.root()("doc.surface").data(boost::any(geom));
    expected = cvc::find_secondary_structures(app, geom);
  }

  int run(const std::string &program) {
    se::execute_options eo;
    eo.env = env;
    return app.exec_scheduler().execute(program, eo);
  }
  template <class Pred> bool pump_until(Pred pred, double seconds = 120.0) {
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
  // The DSL value a program stored with state-data-set at `path`.
  const se::value_t *stored(const std::string &path) {
    held = app.root()(path).data();
    return boost::any_cast<se::value_t>(&held);
  }

  cvc::app app;
  se::memory_tracker tracker;
  se::intrinsics_context ictx;
  se::environment_ptr env;
  cvc::geometry geom;
  cvc::secondary_structures expected;
  boost::any held;
};

TEST_P(SecondaryStructuresIntrinsics, TheWaitingFormReturnsTheParts) {
  ASSERT_EQ(expected.helices.size(), 3u);
  ASSERT_EQ(expected.sheets.size(), 1u);
  const int pid = run("(state-data-set \"r.out\" (secondary-structures.compute \"doc.surface\"))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); })) << "the waiting call never resumed";
  EXPECT_EQ(exit_error(pid), "");
  const se::value_t *r = stored("r.out");
  ASSERT_NE(r, nullptr);
  expect_same(*r, expected);
}

TEST_P(SecondaryStructuresIntrinsics, SelectChoosesAgainFromTheSkeleton) {
  // A run, then select on its skeleton with other helix and sheet parameters: the same as a run
  // with them, and as select_secondary_structures on the C++ skeleton.
  cvc::secondary_params q;
  q.helix_count = 1;
  q.helix_min_length = 16.0;
  q.helix_radius = 2.2;
  q.sheet_count = 0;
  const cvc::secondary_structures want =
      cvc::select_secondary_structures(app, expected.skeleton, q);
  ASSERT_EQ(want.helices.size(), 1u);
  ASSERT_TRUE(want.sheets.empty());
  const int pid =
      run("(let ((r (secondary-structures.compute \"doc.surface\")))"
          "  (state-data-set \"r.first\" r)"
          "  (state-data-set \"r.again\" (secondary-structures.select"
          "    (get-attr r \"skeleton\") (dict \"helix_count\" 1 \"helix_min_length\" 16"
          "     \"helix_radius\" \"2.2\" \"sheet_count\" 0))))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  const se::value_t *again = stored("r.again");
  ASSERT_NE(again, nullptr);
  expect_same(*again, want);
  // The -async and -start forms of select; -start's input a state path holding the skeleton.
  const int async =
      run("(let ((r (state-data-get \"r.first\")))"
          "  (state-data-set \"r.skeleton\" (get-attr r \"skeleton\"))"
          "  (state-set \"r.async\" (get-attr (await (secondary-structures.select-async"
          "    (get-attr r \"skeleton\"))) \"helix_count\")))");
  ASSERT_TRUE(pump_until([&] { return finished(async); }));
  EXPECT_EQ(exit_error(async), "");
  EXPECT_EQ(key("r.async"), std::to_string(expected.helices.size()));
  const int start = run("(secondary-structures.select-start \"r.skeleton\""
                        "  (dict \"helix_count\" 1 \"helix_min_length\" 16 \"helix_radius\" 2.2"
                        "        \"sheet_count\" 0) \"sel\")");
  ASSERT_TRUE(pump_until([&] { return finished(start); }, 5.0));
  ASSERT_TRUE(pump_until([&] { return key("sel.status").rfind("done", 0) == 0; }))
      << key("sel.status");
  const se::value_t *sel = stored("sel.result");
  ASSERT_NE(sel, nullptr);
  expect_same(*sel, want);
  // A skeleton select cannot read raises at the call, naming the op.
  const int bad = run("(secondary-structures.select \"doc.surface\")");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("secondary-structures.select"), std::string::npos)
      << exit_error(bad);
}

TEST_P(SecondaryStructuresIntrinsics, TheAsyncFormAndParameters) {
  cvc::secondary_params p;
  p.helix_count = 2;
  const cvc::secondary_structures two = cvc::find_secondary_structures(app, geom, p);
  const int pid = run("(let ((f (secondary-structures.compute-async \"doc.surface\""
                      "                (dict \"helix_count\" 2))))"
                      "  (state-set \"r.between\" \"ran\")"
                      "  (state-set \"r.helices\" (get-attr (await f) \"helix_count\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.between"), "ran");
  EXPECT_EQ(key("r.helices"), std::to_string(two.helices.size()));
  EXPECT_EQ(two.helices.size(), 2u);
  // Parameters as the text a state key holds read the same (what the component passes).
  const int text = run("(state-set \"r.text\" (get-attr (secondary-structures.compute"
                       "  \"doc.surface\" (dict \"helix_count\" \"2\" \"helix_radius\" \"1.8\"))"
                       "  \"helix_count\"))");
  ASSERT_TRUE(pump_until([&] { return finished(text); }));
  EXPECT_EQ(exit_error(text), "");
  EXPECT_EQ(key("r.text"), "2");
  // A bad parameter raises at the call, naming it; so does the table's own check.
  const int bad = run("(secondary-structures.compute \"doc.surface\" (dict \"medial_theta\" 5))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("medial_theta"), std::string::npos) << exit_error(bad);
  const int crossed = run("(secondary-structures.compute \"doc.surface\""
                          "  (dict \"helix_min_width\" 4 \"helix_max_width\" 3))");
  ASSERT_TRUE(pump_until([&] { return finished(crossed); }));
  EXPECT_NE(exit_error(crossed).find("helix_min_width"), std::string::npos) << exit_error(crossed);
  // The table, through params.defaults, for both ops.
  const int defaults =
      run("(begin (state-set \"r.count\" (get-attr (params.defaults "
          "\"secondary-structures.compute\") \"helix_count\"))"
          "  (state-set \"r.sheets\" (get-attr (params.defaults \"secondary-structures.select\")"
          "  \"sheet_count\")))");
  ASSERT_TRUE(pump_until([&] { return finished(defaults); }));
  EXPECT_EQ(key("r.count"), "20");
  EXPECT_EQ(key("r.sheets"), "2");
}

TEST_P(SecondaryStructuresIntrinsics, TheStartFormPublishesTheKeysAndTheResult) {
  const int caller =
      run("(state-set \"r.pid\" (secondary-structures.compute-start \"doc.surface\" \"job\"))");
  ASSERT_TRUE(pump_until([&] { return finished(caller); }, 5.0)) << "-start returns at once";
  EXPECT_EQ(exit_error(caller), "");
  ASSERT_FALSE(key("r.pid").empty());
  ASSERT_TRUE(pump_until([&] { return key("job.status").rfind("done", 0) == 0; }))
      << "status: " << key("job.status") << ", busy " << key("job.busy");
  EXPECT_EQ(key("job.busy"), "0");
  EXPECT_EQ(key("job.pid"), key("r.pid"));
  const se::value_t *v = stored("job.result");
  ASSERT_NE(v, nullptr) << "the result lands at job.result";
  expect_same(*v, expected);
}

TEST_P(SecondaryStructuresIntrinsics, JobCancelAndKillStopIt) {
  // A bigger cloud, so the job is still running when the cancel arrives.
  app.root()("doc.big").data(boost::any(sphere(20000, 20.0)));
  const int caller =
      run("(state-set \"r.pid\" (secondary-structures.compute-start \"doc.big\" \"big\"))");
  ASSERT_TRUE(pump_until([&] { return finished(caller); }));
  ASSERT_TRUE(pump_until([&] { return key("big.busy") == "1"; }));
  const int canceller = run("(state-set \"r.cancelled\" (job.cancel (int (state-get \"r.pid\"))))");
  ASSERT_TRUE(pump_until([&] { return finished(canceller); }));
  EXPECT_EQ(key("r.cancelled"), "true");
  ASSERT_TRUE(pump_until([&] { return key("big.busy") == "0"; }));
  EXPECT_EQ(key("big.status"), "cancelled");
  EXPECT_TRUE(app.root()("big.result").data().empty());
  // Killing the waiting process cancels its job: the scheduler ends up with no task running.
  const int waiting = run("(secondary-structures.compute \"doc.big\")");
  for (int i = 0; i < 10; ++i)
    pump_until([] { return false; }, 0.002);
  EXPECT_FALSE(finished(waiting));
  app.exec_scheduler().kill(waiting);
  EXPECT_TRUE(pump_until([&] { return finished(waiting); }));
}

INSTANTIATE_TEST_SUITE_P(Modes, SecondaryStructuresIntrinsics,
                         ::testing::Values(cvc::sliced_threading::cooperative,
                                           cvc::sliced_threading::threaded),
                         [](const auto &info) {
                           return info.param == cvc::sliced_threading::cooperative ? "cooperative"
                                                                                   : "threaded";
                         });

// ---- T6: installed on one app alone ---------------------------------------------------------

TEST(SecondaryStructuresIntrinsicsApps, InstalledOnOneAppAlone) {
  cvc::app a, b;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } ga{a}, gb{b};
  cvc::install_secondary_structures_intrinsics(a);
  const std::string script = "(state-set \"r.width\" (get-attr (params.defaults "
                             "\"secondary-structures.compute\") \"helix_max_width\"))";
  std::vector<std::string> errors_a, errors_b;
  EXPECT_TRUE(cvc::ariadne::run_init(a, "", script, &errors_a))
      << (errors_a.empty() ? "" : errors_a.front());
  EXPECT_EQ(std::stod(a.root()("r.width").value()), 3.0) << a.root()("r.width").value();
  EXPECT_FALSE(cvc::ariadne::run_init(b, "", script, &errors_b))
      << "an app that did not install it has no secondary-structures.compute";
  EXPECT_TRUE(b.root()("r.width").value().empty());
}

// ---- an Ariadne document starts it from an action, under the default limits ----------------

// Clicks the button labelled `click` once, unless it is drawn disabled (as ImGui reports no click
// inside BeginDisabled).
struct ClickBackend : cvc::ariadne::Backend {
  std::string click;
  int disabled = 0;
  void begin_disabled() override { ++disabled; }
  void end_disabled() override { --disabled; }
  cvc::ariadne::Capabilities capabilities() const override {
    cvc::ariadne::Capabilities c;
    c.windows = true;
    return c;
  }
  bool begin_main_menu_bar() override { return false; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return false; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const cvc::ariadne::Size &, float,
                    bool *) override {
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const cvc::ariadne::Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  void separator() override {}
  bool button(const char *l) override {
    if (click == l) {
      click.clear();
      return disabled == 0;
    }
    return false;
  }
  bool menu_item_action(const char *) override { return false; }
  cvc::ariadne::BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  cvc::ariadne::BoolEdit checkbox(const char *, bool) override { return {}; }
  cvc::ariadne::IntEdit slider_int(const char *, const char *, int, int, int) override {
    return {};
  }
  cvc::ariadne::DoubleEdit slider_double(const char *, const char *, double, double, double,
                                         const char *) override {
    return {};
  }
  cvc::ariadne::IndexEdit combo(const char *, int, const std::vector<std::string> &) override {
    return {};
  }
  cvc::ariadne::StringEdit input_text(const char *, const char *, const std::string &,
                                      bool) override {
    return {};
  }
};

TEST(SecondaryStructuresIntrinsicsAriadne, AnActionStartsItUnderTheDefaultLimits) {
  if (!cvc::tet_complex_available())
    GTEST_SKIP() << "libcvc built without Shewchuk's predicates (CVC_WITH_SHEWCHUK)";
  cvc::app app;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } g{app};
  cvc::install_secondary_structures_intrinsics(app);
  // Big enough to span many frames and several 100 ms progress notes.
  const cvc::geometry pts = sphere(8000, 10.0);
  app.root()("doc.surface").data(boost::any(pts));
  EXPECT_TRUE(app.root()("ariadne.limits.action_max_time").value().empty());
  EXPECT_TRUE(app.root()("ariadne.limits.action_max_steps").value().empty());

  cvc::ariadne::Runtime rt(app, "");
  ClickBackend be;
  rt.set_backend(&be);
  rt.set_root(cvc::ariadne::group({cvc::ariadne::button(
      "Go",
      "(state-set \"r.pid\" (secondary-structures.compute-start \"doc.surface\" \"job\"))")}));
  be.click = "Go";
  std::set<std::string> progress_seen;
  std::size_t frames = 0, frames_busy = 0;
  const auto t0 = steady::now();
  while (std::chrono::duration<double>(steady::now() - t0).count() < 300.0) {
    rt.render();
    rt.drain();
    ++frames;
    const std::string busy = app.root()("job.busy").value();
    if (busy == "1") {
      ++frames_busy;
      progress_seen.insert(app.root()("job.progress").value());
    }
    if (!app.root()("r.pid").value().empty() && busy == "0")
      break;
  }
  ASSERT_FALSE(app.root()("r.pid").value().empty()) << "the action never ran its -start";
  EXPECT_EQ(app.root()("job.status").value().rfind("done", 0), 0u)
      << app.root()("job.status").value();
  EXPECT_GT(frames_busy, 2u) << "the frames kept coming while the job ran";
  EXPECT_GE(progress_seen.size(), 2u) << "progress rose while the frame loop ran";
  std::cout << "[ T10 ] secondary-structures.compute-start from an action: " << frames
            << " frames, " << frames_busy << " while busy, " << progress_seen.size()
            << " progress values\n";
}

// ---- the component --------------------------------------------------------------------------

namespace fs = std::filesystem;

fs::path ariadne_dir() { return fs::path(CVC_REPO_DIR) / "src" / "cvc" / "ariadne"; }

bool have_yaml() {
  cvc::app probe;
  return cvc::ariadne::load_string(probe, "meta: { min_libcvc: \"0.0.0\" }\n").ok;
}

// Its own check beside ShippedComponentsLoadClean: the unit is a window and loads with no warning,
// from this tree's copy, bare and with every arg given.
TEST(SecondaryStructuresComponent, LoadsClean) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path file = ariadne_dir() / "components" / "mesh" / "secondary_structures.ari";
  if (!fs::is_regular_file(file))
    GTEST_SKIP() << "component sources not found at " << file.string();
  cvc::app app;
  cvc::ariadne::register_cvc_uri_handler(app, {ariadne_dir().string()});
  const cvc::ariadne::UriResult src =
      cvc::ariadne::resolve(app, "cvc://components/mesh/secondary_structures.ari");
  std::error_code ec;
  ASSERT_TRUE(src.ok) << src.error;
  EXPECT_TRUE(fs::equivalent(fs::path(src.canonical), file, ec)) << src.canonical;
  for (const char *args : {"", "\n    args: { source: map, item: geometry, result: map, job: "
                               "ss.map, title: Map structures, id: map_structures }"}) {
    const cvc::ariadne::LoadResult r = cvc::ariadne::load_string(
        app, std::string("meta: { min_libcvc: \"0.0.0\" }\n"
                         "import: cvc://components/mesh/secondary_structures.ari\n"
                         "windows:\n  - include: secondary_structures") +
                 args + "\n");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.schema_issues.empty()) << r.schema_issues.front().text();
    for (const std::string &w : r.warnings)
      ADD_FAILURE() << w;
    ASSERT_FALSE(r.root.children.empty());
    EXPECT_EQ(r.root.children.front().kind, cvc::ariadne::Kind::Window);
  }
}

// The component headless (an AppRuntime and a backend that clicks), over a dataset the app made:
// the surface comes from the state tree, Run starts the job, and on_tick's
// secondary-structures-step puts the parts in the dataset as its outputs and the counts under the
// job's info.*; then, with the helix count changed, Select chooses again from the kept skeleton.
TEST(SecondaryStructuresComponent, RunsOnTheAppsSurfaceThenSelectsAgain) {
  if (!cvc::tet_complex_available())
    GTEST_SKIP() << "libcvc built without Shewchuk's predicates (CVC_WITH_SHEWCHUK)";
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path doc = fs::path(CVC_REPO_DIR) / "src" / "cvc" / "tests" / "data" /
                       "secondary_structures" / "component_run.ari";
  if (!fs::is_regular_file(doc))
    GTEST_SKIP() << "test document not found at " << doc.string();
  const cvc::geometry input = helices_and_sheet();
  ASSERT_FALSE(input.const_points().empty());
  cvc::app app;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } g{app};
  cvc::install_secondary_structures_intrinsics(app);
  cvc::ariadne::register_data_generator(app, "secondary_structures_test_case",
                                        [input](cvc::ariadne::DataDecode &d) {
                                          d.out("geometry").value(std::string("geometry"));
                                          d.out("geometry")
                                              .data(boost::any(std::shared_ptr<const cvc::geometry>(
                                                  std::make_shared<const cvc::geometry>(input))));
                                          return std::vector<cvc::archive::file>();
                                        });
  const cvc::secondary_structures expected = cvc::find_secondary_structures(app, input);
  cvc::secondary_params one;
  one.helix_count = 1;
  const cvc::secondary_structures selected =
      cvc::select_secondary_structures(app, expected.skeleton, one);

  ClickBackend be;
  cvc::ariadne::AppRuntime art(app, "ui.ss");
  art.set_backend(be);
  art.add_component_path(ariadne_dir().string());
  const std::vector<std::string> warnings = art.load(doc.string());
  for (const std::string &w : warnings)
    ADD_FAILURE() << "load: " << w;
  auto at = [&](const std::string &k) { return app.root()("ui.ss." + k).value(); };
  auto dataset = [&](const std::string &k) {
    const std::string store = art.data_store()->resolve("ui.ss.data.surface");
    cvc::state *s =
        store.empty() ? nullptr : app.root().findDescendant(store + cvc::state::SEPARATOR + k);
    return s ? s->value() : std::string();
  };
  auto output = [&](const std::string &name) -> std::shared_ptr<const cvc::geometry> {
    const std::string store = art.data_store()->resolve("ui.ss.data.surface");
    cvc::state *s =
        store.empty() ? nullptr : app.root().findDescendant(store + cvc::state::SEPARATOR + name);
    if (!s)
      return nullptr;
    const boost::any a = s->data();
    const auto *gp = boost::any_cast<std::shared_ptr<const cvc::geometry>>(&a);
    return gp ? *gp : nullptr;
  };
  // Render until `done`, at most two minutes.
  auto frames_until = [&](auto done) {
    const auto t0 = steady::now();
    while (std::chrono::duration<double>(steady::now() - t0).count() < 120.0) {
      art.runtime().render();
      art.drain();
      if (done())
        return true;
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
  };
  ASSERT_TRUE(frames_until([&] { return dataset("status") == "ready"; }))
      << "the surface never got ready: '" << dataset("status") << "' " << dataset("error");
  EXPECT_NE(at("ss.ready"), "1") << "nothing to select from before a run";
  be.click = "Select";
  art.runtime().render();
  art.drain();
  EXPECT_TRUE(be.click.empty()) << "Select is drawn (disabled until a run)";
  EXPECT_TRUE(at("ss.select.pid").empty()) << "Select before a run starts nothing";
  be.click = "Run";
  ASSERT_TRUE(frames_until([&] { return !at("ss.info.helices").empty(); }));
  for (const std::string &w : art.take_warnings())
    ADD_FAILURE() << "runtime: " << w;
  EXPECT_EQ(at("ss.status").rfind("done", 0), 0u) << at("ss.status");
  EXPECT_EQ(at("ss.ready"), "1");
  // The window's keys hold the table's defaults, exactly.
  {
    const auto seeded =
        cvc::params_from_state<cvc::secondary_params>(app.root()("ui.ss.ss.params"));
    ASSERT_TRUE(seeded.ok()) << seeded.message();
    const cvc::secondary_params defaults;
    cvc::for_each_param<cvc::secondary_params>([&](const auto &f) {
      EXPECT_EQ(seeded.value.*(f.member), defaults.*(f.member))
          << f.name << " = " << at(std::string("ss.params.") + f.name);
    });
  }
  EXPECT_EQ(at("ss.info.helices"), std::to_string(expected.helices.size()));
  EXPECT_EQ(at("ss.info.sheets"), std::to_string(expected.sheets.size()));
  EXPECT_EQ(at("ss.info.helix_candidates"), std::to_string(expected.helix_candidates));
  EXPECT_EQ(at("ss.info.sheet_candidates"), std::to_string(expected.sheet_candidates));
  EXPECT_EQ(at("ss.info.warnings"), "");
  // One length per helix, longest first.
  const std::string lengths = at("ss.info.helix_lengths");
  EXPECT_EQ(std::count(lengths.begin(), lengths.end(), ' ') + 1,
            std::ptrdiff_t(expected.helices.size()))
      << lengths;
  EXPECT_NEAR(std::stod(lengths), expected.helices[0].length, 0.006) << lengths;
  // The parts are on the tree, in the dataset, beside the surface the component read.
  {
    const auto helices = output("helices"), sheets = output("sheets"), lines = output("skeleton");
    ASSERT_TRUE(helices && sheets && lines);
    EXPECT_TRUE(same(*helices, expected.helix_geometry));
    EXPECT_TRUE(same(*sheets, expected.sheet_geometry));
    EXPECT_TRUE(same(*lines, expected.skeleton_geometry));
    EXPECT_TRUE(output("geometry")) << "the surface read is still there";
  }
  // Select with one helix: the parts are select's, from the same skeleton, with no second run.
  const std::string run_pid = at("ss.pid");
  app.root()("ui.ss.ss.params.helix_count").value(std::string("1"));
  be.click = "Select";
  ASSERT_TRUE(frames_until([&] { return at("ss.info.helices") == "1"; }))
      << "select: " << at("ss.select.status");
  EXPECT_EQ(at("ss.select.status").rfind("done", 0), 0u) << at("ss.select.status");
  EXPECT_EQ(at("ss.pid"), run_pid) << "Select is not a run";
  const auto helices = output("helices");
  ASSERT_TRUE(helices);
  EXPECT_TRUE(same(*helices, selected.helix_geometry));
  for (const std::string &w : art.take_warnings())
    ADD_FAILURE() << "runtime: " << w;
}

} // namespace

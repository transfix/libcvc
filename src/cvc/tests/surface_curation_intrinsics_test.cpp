/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// curation.compute (cvc/geometry/surface_curation_intrinsics.h), the Curation port in the DSL, and
// its component (cvc://components/mesh/curation.ari): the VolumeRover ports' T10 and T13 rows
// (docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.6, §1.7; VOLROVER-TEXMOL-APPS-ROADMAP.md
// §2.4, V2). The three forms on the app's scheduler, cooperative and threaded, each the same as
// cvc::surface_curation; a bad parameter raising at the call; job.cancel and a kill part-way
// through; params.defaults; installed on one app alone (T6); an Ariadne action starting it with
// -start under the default limits, its progress keys rising while the frame loop runs; the
// component loading clean; and the component run headless over a dataset the app made, its Run
// button clicked and the curated surface put back in the dataset beside the input. Runs natively
// and under node (the ports lane).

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
#include <cvc/geometry/surface_curation.h>
#include <cvc/geometry/surface_curation_intrinsics.h>
#include <cvc/geometry/surface_curation_params.h>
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

// A committed input (tools/volrover-goldens/inputs/pockettunnel): a ball with chambers and necks
// cut out, its points only. Empty when the source tree is not there.
cvc::geometry read_case(const std::string &name) {
  std::ifstream in(std::string(CVC_REPO_DIR) + "/tools/volrover-goldens/inputs/pockettunnel/" +
                   name + ".pts");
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

int kept_count(const cvc::surface_curation_result &r) {
  int n = 0;
  for (const cvc::curation_feature &f : r.features)
    n += f.kept;
  return n;
}

class SurfaceCurationIntrinsics : public ::testing::TestWithParam<cvc::sliced_threading> {
protected:
  void SetUp() override {
    if (!cvc::tet_complex_available())
      GTEST_SKIP() << "libcvc built without Shewchuk's predicates (CVC_WITH_SHEWCHUK)";
    geom = read_case("tunnel");
    if (geom.const_points().empty())
      GTEST_SKIP() << "tools/volrover-goldens/inputs/pockettunnel/tunnel.pts not found";
    se::async_scheduler &sched = app.exec_scheduler();
    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app);
    ictx.tracker = &tracker;
    ictx.host = &app.exec_async_host();
    ictx.proc = se::make_process();
    ictx.proc->status = se::process_status::ready;
    env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &ictx);
    cvc::register_job_op(env, ictx, app, cvc::surface_curation_op(GetParam()));
    cvc::register_job_intrinsics(env, app);
    app.root()("doc.surface").data(boost::any(geom));
    expected = cvc::surface_curation(geom, filling());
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

  cvc::app app;
  se::memory_tracker tracker;
  se::intrinsics_context ictx;
  se::environment_ptr env;
  cvc::geometry geom;
  cvc::surface_curation_result expected;
  // The parameters most tests run with: every feature filled, so the surface differs from the
  // defaults' (which keep the tunnel).
  static cvc::surface_curation_params filling() {
    cvc::surface_curation_params p;
    p.pockets = 0;
    p.tunnels = 0;
    return p;
  }
};

TEST_P(SurfaceCurationIntrinsics, TheWaitingFormReturnsTheCuratedSurface) {
  ASSERT_FALSE(expected.features.empty());
  ASSERT_EQ(expected.features[0].kind, cvc::curation_feature_kind::tunnel);
  const int pid = run("(let ((r (curation.compute \"doc.surface\""
                      "                (dict \"pockets\" 0 \"tunnels\" 0))))"
                      "  (state-set \"r.triangles\" (get-attr r \"triangles\"))"
                      "  (state-set \"r.surface_points\" (get-attr r \"surface_points\"))"
                      "  (state-set \"r.pockets\" (get-attr r \"pockets\"))"
                      "  (state-set \"r.tunnels\" (get-attr r \"tunnels\"))"
                      "  (state-set \"r.voids\" (get-attr r \"voids\"))"
                      "  (state-set \"r.filled\" (get-attr r \"filled\"))"
                      "  (state-set \"r.kept\" (get-attr r \"kept\"))"
                      "  (state-set \"r.points\" (get-attr r \"points\"))"
                      "  (state-set \"r.filled_cells\" (get-attr r \"filled_cells\"))"
                      "  (state-set \"r.features\" (length (get-attr r \"features\")))"
                      "  (let ((f (nth (get-attr r \"features\") 0)))"
                      "    (state-set \"r.kind\" (get-attr f \"kind\"))"
                      "    (state-set \"r.mouths\" (get-attr f \"mouths\"))"
                      "    (state-set \"r.cells\" (get-attr f \"cells\"))"
                      "    (state-set \"r.maxima\" (get-attr f \"maxima\"))"
                      "    (state-set \"r.feature_kept\" (if (get-attr f \"kept\") \"yes\" \"no\"))"
                      "    (state-set \"r.volume\" (get-attr f \"volume\")))"
                      "  (state-data-set \"r.surface\" (get-attr r \"surface\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); })) << "the waiting call never resumed";
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.triangles"), std::to_string(expected.surface.num_tris()));
  EXPECT_EQ(key("r.surface_points"), std::to_string(expected.surface.num_points()));
  EXPECT_EQ(key("r.pockets"), std::to_string(expected.pockets));
  EXPECT_EQ(key("r.tunnels"), std::to_string(expected.tunnels));
  EXPECT_EQ(key("r.voids"), std::to_string(expected.voids));
  EXPECT_EQ(key("r.filled"), std::to_string(expected.filled));
  EXPECT_EQ(key("r.kept"), std::to_string(kept_count(expected)));
  EXPECT_EQ(key("r.points"), std::to_string(expected.points));
  EXPECT_EQ(key("r.filled_cells"), std::to_string(expected.filled_cells));
  EXPECT_EQ(key("r.features"), std::to_string(expected.features.size()));
  const cvc::curation_feature &f = expected.features[0];
  EXPECT_EQ(key("r.kind"), "tunnel");
  EXPECT_EQ(key("r.mouths"), std::to_string(f.mouths));
  EXPECT_EQ(key("r.cells"), std::to_string(f.cells));
  EXPECT_EQ(key("r.maxima"), std::to_string(f.maxima));
  EXPECT_EQ(key("r.feature_kept"), "no");
  EXPECT_DOUBLE_EQ(std::stod(key("r.volume")), f.volume); // by value: wasm writes doubles its way
  const boost::any a = app.root()("r.surface").data();
  const se::value_t *v = boost::any_cast<se::value_t>(&a);
  ASSERT_NE(v, nullptr);
  const se::data_object_ptr *obj = std::get_if<se::data_object_ptr>(&v->v);
  ASSERT_TRUE(obj && *obj);
  EXPECT_EQ((*obj)->type_name, "cvc::geometry");
  // As a dataset holds a geometry, so data-put and the scene take it as it is: a new surface, the
  // input (a point cloud on the tree) unchanged.
  const auto *surface = boost::any_cast<std::shared_ptr<const cvc::geometry>>(&(*obj)->payload);
  ASSERT_TRUE(surface && *surface);
  EXPECT_EQ((*surface)->const_tris(), expected.surface.const_tris());
  EXPECT_EQ((*surface)->const_points(), expected.surface.const_points());
  const boost::any in = app.root()("doc.surface").data();
  const auto *g = boost::any_cast<cvc::geometry>(&in);
  ASSERT_NE(g, nullptr);
  EXPECT_EQ(g->num_tris(), 0u);
  EXPECT_EQ(g->num_points(), geom.num_points());
}

TEST_P(SurfaceCurationIntrinsics, TheAsyncFormAndParameters) {
  cvc::surface_curation_params p;
  p.merge_ratio = 0.0;
  p.pockets = 0;
  p.tunnels = 1;
  const cvc::surface_curation_result one = cvc::surface_curation(geom, p);
  ASSERT_NE(one.surface.num_tris(), expected.surface.num_tris());
  const int pid = run("(let ((f (curation.compute-async \"doc.surface\""
                      "                (dict \"merge_ratio\" 0 \"pockets\" 0 \"tunnels\" 1))))"
                      "  (state-set \"r.between\" \"ran\")"
                      "  (let ((r (await f)))"
                      "    (state-set \"r.triangles\" (get-attr r \"triangles\"))"
                      "    (state-set \"r.kept\" (get-attr r \"kept\"))))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.between"), "ran");
  EXPECT_EQ(key("r.triangles"), std::to_string(one.surface.num_tris()));
  EXPECT_EQ(key("r.kept"), std::to_string(kept_count(one)));
  // Parameters as the text a state key holds read the same (what the component passes); a
  // fractional merge ratio stays one (the legacy dialog made it an int).
  cvc::surface_curation_params q;
  q.merge_ratio = 2.5;
  q.pockets = 0;
  q.tunnels = 0;
  const cvc::surface_curation_result frac = cvc::surface_curation(geom, q);
  const int text = run("(state-set \"r.text\" (get-attr (curation.compute \"doc.surface\""
                       "  (dict \"merge_ratio\" \"2.5\" \"pockets\" \"0\" \"tunnels\" \"0\""
                       "        \"cocone_phi\" \"0.39269908169872414\"))"
                       "  \"triangles\"))");
  ASSERT_TRUE(pump_until([&] { return finished(text); }));
  EXPECT_EQ(exit_error(text), "");
  EXPECT_EQ(key("r.text"), std::to_string(frac.surface.num_tris()));
  // A bad parameter raises at the call, naming it.
  const int bad = run("(curation.compute \"doc.surface\" (dict \"merge_ratio\" -1))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("merge_ratio"), std::string::npos) << exit_error(bad);
  const int unknown = run("(curation.compute \"doc.surface\" (dict \"no_such\" 1))");
  ASSERT_TRUE(pump_until([&] { return finished(unknown); }));
  EXPECT_NE(exit_error(unknown).find("no_such"), std::string::npos) << exit_error(unknown);
  // Too few points raises the core's error at the call.
  cvc::geometry three;
  for (int i = 0; i < 3; ++i)
    three.points().push_back(cvc::geometry::point_t{{double(i), double(i * i), 0.0}});
  app.root()("doc.three").data(boost::any(three));
  const int few = run("(curation.compute \"doc.three\")");
  ASSERT_TRUE(pump_until([&] { return finished(few); }));
  EXPECT_FALSE(exit_error(few).empty());
  // The table, through params.defaults.
  const int defaults = run("(let ((d (params.defaults \"curation.compute\")))"
                           "  (state-set \"r.mr_default\" (get-attr d \"merge_ratio\"))"
                           "  (state-set \"r.pockets_default\" (get-attr d \"pockets\"))"
                           "  (state-set \"r.tunnels_default\" (get-attr d \"tunnels\")))");
  ASSERT_TRUE(pump_until([&] { return finished(defaults); }));
  EXPECT_EQ(std::stod(key("r.mr_default")), 9999.0);
  EXPECT_EQ(key("r.pockets_default"), "3");
  EXPECT_EQ(key("r.tunnels_default"), "3");
}

TEST_P(SurfaceCurationIntrinsics, TheStartFormPublishesTheKeysAndTheResult) {
  const int caller = run("(state-set \"r.pid\" (curation.compute-start \"doc.surface\""
                         "  (dict \"pockets\" 0 \"tunnels\" 0) \"job\"))");
  ASSERT_TRUE(pump_until([&] { return finished(caller); }, 5.0)) << "-start returns at once";
  EXPECT_EQ(exit_error(caller), "");
  ASSERT_FALSE(key("r.pid").empty());
  ASSERT_TRUE(pump_until([&] { return key("job.status").rfind("done", 0) == 0; }))
      << "status: " << key("job.status") << ", busy " << key("job.busy");
  EXPECT_EQ(key("job.busy"), "0");
  EXPECT_EQ(key("job.pid"), key("r.pid"));
  const boost::any r = app.root()("job.result").data();
  const se::value_t *v = boost::any_cast<se::value_t>(&r);
  ASSERT_NE(v, nullptr) << "the result lands at job.result";
  EXPECT_EQ(std::get<std::int64_t>(se::field(*v, "triangles")->v),
            std::int64_t(expected.surface.num_tris()));
  EXPECT_EQ(std::get<std::int64_t>(se::field(*v, "filled")->v), std::int64_t(expected.filled));
}

TEST_P(SurfaceCurationIntrinsics, JobCancelAndKillStopIt) {
  // A bigger cloud, so the job is still running when the cancel arrives.
  app.root()("doc.big").data(boost::any(sphere(20000)));
  const int caller = run("(state-set \"r.pid\" (curation.compute-start \"doc.big\" \"big\"))");
  ASSERT_TRUE(pump_until([&] { return finished(caller); }));
  ASSERT_TRUE(pump_until([&] { return key("big.busy") == "1"; }));
  const int canceller = run("(state-set \"r.cancelled\" (job.cancel (int (state-get \"r.pid\"))))");
  ASSERT_TRUE(pump_until([&] { return finished(canceller); }));
  EXPECT_EQ(key("r.cancelled"), "true");
  ASSERT_TRUE(pump_until([&] { return key("big.busy") == "0"; }));
  EXPECT_EQ(key("big.status"), "cancelled");
  EXPECT_TRUE(app.root()("big.result").data().empty());
  // Killing the waiting process cancels its job: the scheduler ends up with no task running.
  const int waiting = run("(curation.compute \"doc.big\")");
  for (int i = 0; i < 10; ++i)
    pump_until([] { return false; }, 0.002);
  EXPECT_FALSE(finished(waiting));
  app.exec_scheduler().kill(waiting);
  EXPECT_TRUE(pump_until([&] { return finished(waiting); }));
}

INSTANTIATE_TEST_SUITE_P(Modes, SurfaceCurationIntrinsics,
                         ::testing::Values(cvc::sliced_threading::cooperative,
                                           cvc::sliced_threading::threaded),
                         [](const auto &info) {
                           return info.param == cvc::sliced_threading::cooperative ? "cooperative"
                                                                                   : "threaded";
                         });

// ---- T6: installed on one app alone ---------------------------------------------------------

TEST(SurfaceCurationIntrinsicsApps, InstalledOnOneAppAlone) {
  cvc::app a, b;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } ga{a}, gb{b};
  cvc::install_surface_curation_intrinsics(a);
  const std::string script = "(state-set \"r.phi\" (get-attr (params.defaults "
                             "\"curation.compute\") \"cocone_phi\"))";
  std::vector<std::string> errors_a, errors_b;
  EXPECT_TRUE(cvc::ariadne::run_init(a, "", script, &errors_a))
      << (errors_a.empty() ? "" : errors_a.front());
  EXPECT_NE(a.root()("r.phi").value().rfind("0.3926990816", 0), std::string::npos)
      << a.root()("r.phi").value();
  EXPECT_FALSE(cvc::ariadne::run_init(b, "", script, &errors_b))
      << "an app that did not install it has no curation.compute";
  EXPECT_TRUE(b.root()("r.phi").value().empty());
}

// ---- an Ariadne document starts it from an action, under the default limits ----------------

struct ClickBackend : cvc::ariadne::Backend {
  std::string click;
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
      return true;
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

TEST(SurfaceCurationIntrinsicsAriadne, AnActionStartsItUnderTheDefaultLimits) {
  if (!cvc::tet_complex_available())
    GTEST_SKIP() << "libcvc built without Shewchuk's predicates (CVC_WITH_SHEWCHUK)";
  cvc::app app;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } g{app};
  cvc::install_surface_curation_intrinsics(app);
  // Big enough to span many frames and several 100 ms progress notes.
  const cvc::geometry pts = sphere(8000, 10.0);
  app.root()("doc.surface").data(boost::any(pts));
  EXPECT_TRUE(app.root()("ariadne.limits.action_max_time").value().empty());
  EXPECT_TRUE(app.root()("ariadne.limits.action_max_steps").value().empty());

  cvc::ariadne::Runtime rt(app, "");
  ClickBackend be;
  rt.set_backend(&be);
  rt.set_root(cvc::ariadne::group({cvc::ariadne::button(
      "Go", "(state-set \"r.pid\" (curation.compute-start \"doc.surface\" \"job\"))")}));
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
  const boost::any r = app.root()("job.result").data();
  const se::value_t *v = boost::any_cast<se::value_t>(&r);
  ASSERT_NE(v, nullptr) << "the result landed at job.result";
  EXPECT_EQ(std::get<std::int64_t>(se::field(*v, "points")->v), std::int64_t(8000));
  std::cout << "[ T10 ] curation.compute-start from an action: " << frames << " frames, "
            << frames_busy << " while busy, " << progress_seen.size() << " progress values\n";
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
TEST(CurationComponent, LoadsClean) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path file = ariadne_dir() / "components" / "mesh" / "curation.ari";
  if (!fs::is_regular_file(file))
    GTEST_SKIP() << "component sources not found at " << file.string();
  cvc::app app;
  cvc::ariadne::register_cvc_uri_handler(app, {ariadne_dir().string()});
  const cvc::ariadne::UriResult src =
      cvc::ariadne::resolve(app, "cvc://components/mesh/curation.ari");
  std::error_code ec;
  ASSERT_TRUE(src.ok) << src.error;
  EXPECT_TRUE(fs::equivalent(fs::path(src.canonical), file, ec)) << src.canonical;
  for (const char *args : {"", "\n    args: { source: mol, item: geometry, result: mol, job: "
                               "cu.mol, title: Molecule curation, id: mol_curation }"}) {
    const cvc::ariadne::LoadResult r =
        cvc::ariadne::load_string(app, std::string("meta: { min_libcvc: \"0.0.0\" }\n"
                                                   "import: cvc://components/mesh/curation.ari\n"
                                                   "windows:\n  - include: curation") +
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
// the surface comes from the state tree, Run starts the job, and on_tick's curation-step puts the
// curated surface in the dataset as its output `curated` (the input `geometry` stays beside it)
// and the counts under the job's info.*.
TEST(CurationComponent, RunsOnTheAppsSurfaceAndPutsTheCuratedSurfaceBack) {
  if (!cvc::tet_complex_available())
    GTEST_SKIP() << "libcvc built without Shewchuk's predicates (CVC_WITH_SHEWCHUK)";
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path doc =
      fs::path(CVC_REPO_DIR) / "src" / "cvc" / "tests" / "data" / "curation" / "component_run.ari";
  if (!fs::is_regular_file(doc))
    GTEST_SKIP() << "test document not found at " << doc.string();
  const cvc::geometry tunnel = read_case("tunnel");
  ASSERT_FALSE(tunnel.const_points().empty());
  cvc::app app;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } g{app};
  cvc::install_surface_curation_intrinsics(app);
  cvc::ariadne::register_data_generator(app, "curation_test_case",
                                        [tunnel](cvc::ariadne::DataDecode &d) {
                                          d.out("geometry").value(std::string("geometry"));
                                          d.out("geometry")
                                              .data(boost::any(std::shared_ptr<const cvc::geometry>(
                                                  std::make_shared<const cvc::geometry>(tunnel))));
                                          return std::vector<cvc::archive::file>();
                                        });
  const cvc::surface_curation_result expected = cvc::surface_curation(tunnel);

  ClickBackend be;
  cvc::ariadne::AppRuntime art(app, "ui.cu");
  art.set_backend(be);
  art.add_component_path(ariadne_dir().string());
  const std::vector<std::string> warnings = art.load(doc.string());
  for (const std::string &w : warnings)
    ADD_FAILURE() << "load: " << w;
  auto at = [&](const std::string &k) { return app.root()("ui.cu." + k).value(); };
  // The dataset's own node (data.surface is a link to it: reading through the link with
  // operator() would make a node in its place).
  auto dataset = [&](const std::string &k) {
    const std::string store = art.data_store()->resolve("ui.cu.data.surface");
    cvc::state *s =
        store.empty() ? nullptr : app.root().findDescendant(store + cvc::state::SEPARATOR + k);
    return s ? s->value() : std::string();
  };
  const auto t0 = steady::now();
  bool clicked = false;
  while (std::chrono::duration<double>(steady::now() - t0).count() < 120.0) {
    if (!clicked && dataset("status") == "ready") {
      be.click = "Run";
      clicked = true;
    }
    art.runtime().render();
    art.drain();
    if (!at("cu.info.triangles").empty())
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  for (const std::string &w : art.take_warnings())
    ADD_FAILURE() << "runtime: " << w;
  ASSERT_TRUE(clicked) << "the surface never got ready: '" << dataset("status") << "' "
                       << dataset("error");
  EXPECT_EQ(at("cu.status").rfind("done", 0), 0u) << at("cu.status");
  // The window's keys hold the table's defaults, exactly (PP1's panel's def: values are the
  // table's, so a widget drawn before on_tick seeds them writes the same).
  {
    const auto seeded =
        cvc::params_from_state<cvc::surface_curation_params>(app.root()("ui.cu.cu.params"));
    ASSERT_TRUE(seeded.ok()) << seeded.message();
    const cvc::surface_curation_params defaults;
    cvc::for_each_param<cvc::surface_curation_params>([&](const auto &f) {
      EXPECT_EQ(seeded.value.*(f.member), defaults.*(f.member))
          << f.name << " = " << at(std::string("cu.params.") + f.name);
    });
  }
  EXPECT_EQ(at("cu.info.triangles"), std::to_string(expected.surface.num_tris()));
  EXPECT_EQ(at("cu.info.tunnels"), std::to_string(expected.tunnels));
  EXPECT_EQ(at("cu.info.pockets"), std::to_string(expected.pockets));
  EXPECT_EQ(at("cu.info.voids"), std::to_string(expected.voids));
  EXPECT_EQ(at("cu.info.filled"), std::to_string(expected.filled));
  EXPECT_EQ(at("cu.info.kept"), std::to_string(kept_count(expected)));
  EXPECT_EQ(at("cu.info.points"), std::to_string(expected.points));
  std::string warned;
  for (const std::string &w : expected.warnings)
    warned += (warned.empty() ? "" : "; ") + w;
  EXPECT_EQ(at("cu.info.warnings"), warned);
  // The features, a line each, the largest first: the first is the tunnel, kept by default.
  const std::string features = at("cu.info.features");
  EXPECT_EQ(features.rfind("1. tunnel, 2 mouths, volume ", 0), 0u) << features;
  EXPECT_NE(features.find(", kept"), std::string::npos) << features;
  EXPECT_EQ(std::count(features.begin(), features.end(), '\n') + 1,
            std::ptrdiff_t(expected.features.size()))
      << features;
  // The curated surface is on the tree, in the dataset, where a `source: { data: surface, item:
  // curated }` node draws it; the surface the component read is still there beside it.
  const std::string store = art.data_store()->resolve("ui.cu.data.surface");
  ASSERT_FALSE(store.empty());
  cvc::state *out = app.root().findDescendant(store + cvc::state::SEPARATOR + "curated");
  ASSERT_NE(out, nullptr);
  const boost::any put = out->data();
  const auto *curated = boost::any_cast<std::shared_ptr<const cvc::geometry>>(&put);
  ASSERT_TRUE(curated && *curated);
  EXPECT_EQ((*curated)->const_tris(), expected.surface.const_tris());
  EXPECT_EQ((*curated)->const_points(), expected.surface.const_points());
  cvc::state *in = app.root().findDescendant(store + cvc::state::SEPARATOR + "geometry");
  ASSERT_NE(in, nullptr);
  const boost::any kept_in = in->data();
  const auto *input = boost::any_cast<std::shared_ptr<const cvc::geometry>>(&kept_in);
  ASSERT_TRUE(input && *input);
  EXPECT_EQ((*input)->num_points(), tunnel.num_points());
  EXPECT_EQ((*input)->num_tris(), 0u);
}

} // namespace

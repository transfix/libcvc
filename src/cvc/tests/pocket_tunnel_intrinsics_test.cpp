/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// pocket-tunnel.compute (cvc/geometry/pocket_tunnel_intrinsics.h), the PocketTunnel port in the
// DSL, and its component (cvc://components/mesh/pocket_tunnel.ari): the VolumeRover ports' T10 and
// T13 rows (docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md §1.6, §1.7;
// VOLROVER-TEXMOL-APPS-ROADMAP.md T5b). The three forms on the app's scheduler, cooperative and
// threaded, each the same as cvc::pocket_tunnel; a bad parameter raising at the call; job.cancel
// and a kill part-way through; params.defaults; installed on one app alone (T6); an Ariadne action
// starting it with -start under the default limits, its progress keys rising while the frame loop
// runs; the component loading clean; and the component run headless over a dataset the app made,
// its Run button clicked and the features put back in the dataset. Runs natively and under node
// (the ports lane).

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
#include <cvc/geometry/pocket_tunnel.h>
#include <cvc/geometry/pocket_tunnel_intrinsics.h>
#include <cvc/geometry/pocket_tunnel_params.h>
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

int shown_count(const cvc::pocket_tunnels &r) {
  int n = 0;
  for (const cvc::pocket_feature &f : r.features)
    n += f.shown >= 0;
  return n;
}

class PocketTunnelIntrinsics : public ::testing::TestWithParam<cvc::sliced_threading> {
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
    cvc::register_job_op(env, ictx, app, cvc::pocket_tunnel_op(GetParam()));
    cvc::register_job_intrinsics(env, app);
    app.root()("doc.surface").data(boost::any(geom));
    expected = cvc::pocket_tunnel(geom);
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
  cvc::pocket_tunnels expected;
};

TEST_P(PocketTunnelIntrinsics, TheWaitingFormReturnsTheFeatures) {
  ASSERT_FALSE(expected.features.empty());
  ASSERT_EQ(expected.features[0].kind, cvc::pocket_kind::tunnel);
  const int pid = run("(let ((r (pocket-tunnel.compute \"doc.surface\")))"
                      "  (state-set \"r.triangles\" (get-attr r \"triangles\"))"
                      "  (state-set \"r.pockets\" (get-attr r \"pockets\"))"
                      "  (state-set \"r.tunnels\" (get-attr r \"tunnels\"))"
                      "  (state-set \"r.voids\" (get-attr r \"voids\"))"
                      "  (state-set \"r.points\" (get-attr r \"points\"))"
                      "  (state-set \"r.shown\" (get-attr r \"shown\"))"
                      "  (state-set \"r.features\" (length (get-attr r \"features\")))"
                      "  (let ((f (nth (get-attr r \"features\") 0)))"
                      "    (state-set \"r.kind\" (get-attr f \"kind\"))"
                      "    (state-set \"r.mouths\" (get-attr f \"mouths\"))"
                      "    (state-set \"r.cells\" (get-attr f \"cells\"))"
                      "    (state-set \"r.maxima\" (get-attr f \"maxima\"))"
                      "    (state-set \"r.rank\" (get-attr f \"shown\"))"
                      "    (state-set \"r.volume\" (get-attr f \"volume\")))"
                      "  (state-data-set \"r.surface\" (get-attr r \"surface\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); })) << "the waiting call never resumed";
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.triangles"), std::to_string(expected.surface.num_tris()));
  EXPECT_EQ(key("r.pockets"), std::to_string(expected.pockets));
  EXPECT_EQ(key("r.tunnels"), std::to_string(expected.tunnels));
  EXPECT_EQ(key("r.voids"), std::to_string(expected.voids));
  EXPECT_EQ(key("r.points"), std::to_string(expected.points));
  EXPECT_EQ(key("r.shown"), std::to_string(shown_count(expected)));
  EXPECT_EQ(key("r.features"), std::to_string(expected.features.size()));
  const cvc::pocket_feature &f = expected.features[0];
  EXPECT_EQ(key("r.kind"), "tunnel");
  EXPECT_EQ(key("r.mouths"), std::to_string(f.mouths));
  EXPECT_EQ(key("r.cells"), std::to_string(f.cells));
  EXPECT_EQ(key("r.maxima"), std::to_string(f.maxima));
  EXPECT_EQ(key("r.rank"), std::to_string(f.shown));
  EXPECT_DOUBLE_EQ(std::stod(key("r.volume")), f.volume); // by value: wasm writes doubles its way
  const boost::any a = app.root()("r.surface").data();
  const se::value_t *v = boost::any_cast<se::value_t>(&a);
  ASSERT_NE(v, nullptr);
  const se::data_object_ptr *obj = std::get_if<se::data_object_ptr>(&v->v);
  ASSERT_TRUE(obj && *obj);
  EXPECT_EQ((*obj)->type_name, "cvc::geometry");
  // As a dataset holds a geometry, so data-put and the scene take it as it is: the coloured
  // facets over every input point.
  const auto *surface = boost::any_cast<std::shared_ptr<const cvc::geometry>>(&(*obj)->payload);
  ASSERT_TRUE(surface && *surface);
  EXPECT_EQ((*surface)->const_tris(), expected.surface.const_tris());
  EXPECT_EQ((*surface)->const_points(), expected.surface.const_points());
  EXPECT_EQ((*surface)->const_colors(), expected.surface.const_colors());
}

TEST_P(PocketTunnelIntrinsics, TheAsyncFormAndParameters) {
  cvc::pocket_tunnel_params p;
  p.pockets = 0;
  p.tunnels = 1;
  const cvc::pocket_tunnels one = cvc::pocket_tunnel(geom, p);
  ASSERT_NE(one.surface.num_tris(), expected.surface.num_tris());
  const int pid = run("(let ((f (pocket-tunnel.compute-async \"doc.surface\""
                      "                (dict \"pockets\" 0 \"tunnels\" 1))))"
                      "  (state-set \"r.between\" \"ran\")"
                      "  (let ((r (await f)))"
                      "    (state-set \"r.triangles\" (get-attr r \"triangles\"))"
                      "    (state-set \"r.shown\" (get-attr r \"shown\"))))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.between"), "ran");
  EXPECT_EQ(key("r.triangles"), std::to_string(one.surface.num_tris()));
  EXPECT_EQ(key("r.shown"), std::to_string(shown_count(one)));
  // Parameters as the text a state key holds read the same (what the component passes).
  const int text =
      run("(state-set \"r.text\" (get-attr (pocket-tunnel.compute \"doc.surface\""
          "  (dict \"pockets\" \"0\" \"tunnels\" \"1\" \"cocone_phi\" \"0.39269908169872414\"))"
          "  \"triangles\"))");
  ASSERT_TRUE(pump_until([&] { return finished(text); }));
  EXPECT_EQ(exit_error(text), "");
  EXPECT_EQ(key("r.text"), std::to_string(one.surface.num_tris()));
  // A bad parameter raises at the call, naming it.
  const int bad = run("(pocket-tunnel.compute \"doc.surface\" (dict \"cocone_phi\" 5))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("cocone_phi"), std::string::npos) << exit_error(bad);
  const int unknown = run("(pocket-tunnel.compute \"doc.surface\" (dict \"no_such\" 1))");
  ASSERT_TRUE(pump_until([&] { return finished(unknown); }));
  EXPECT_NE(exit_error(unknown).find("no_such"), std::string::npos) << exit_error(unknown);
  // Too few points raises the core's error at the call.
  cvc::geometry three;
  for (int i = 0; i < 3; ++i)
    three.points().push_back(cvc::geometry::point_t{{double(i), double(i * i), 0.0}});
  app.root()("doc.three").data(boost::any(three));
  const int few = run("(pocket-tunnel.compute \"doc.three\")");
  ASSERT_TRUE(pump_until([&] { return finished(few); }));
  EXPECT_FALSE(exit_error(few).empty());
  // The table, through params.defaults.
  const int defaults = run("(let ((d (params.defaults \"pocket-tunnel.compute\")))"
                           "  (state-set \"r.pockets_default\" (get-attr d \"pockets\"))"
                           "  (state-set \"r.tunnels_default\" (get-attr d \"tunnels\")))");
  ASSERT_TRUE(pump_until([&] { return finished(defaults); }));
  EXPECT_EQ(key("r.pockets_default"), "3");
  EXPECT_EQ(key("r.tunnels_default"), "3");
}

TEST_P(PocketTunnelIntrinsics, TheStartFormPublishesTheKeysAndTheResult) {
  const int caller =
      run("(state-set \"r.pid\" (pocket-tunnel.compute-start \"doc.surface\" \"job\"))");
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
  EXPECT_EQ(std::get<std::int64_t>(se::field(*v, "tunnels")->v), std::int64_t(expected.tunnels));
}

TEST_P(PocketTunnelIntrinsics, JobCancelAndKillStopIt) {
  // A bigger cloud, so the job is still running when the cancel arrives.
  app.root()("doc.big").data(boost::any(sphere(20000)));
  const int caller = run("(state-set \"r.pid\" (pocket-tunnel.compute-start \"doc.big\" \"big\"))");
  ASSERT_TRUE(pump_until([&] { return finished(caller); }));
  ASSERT_TRUE(pump_until([&] { return key("big.busy") == "1"; }));
  const int canceller = run("(state-set \"r.cancelled\" (job.cancel (int (state-get \"r.pid\"))))");
  ASSERT_TRUE(pump_until([&] { return finished(canceller); }));
  EXPECT_EQ(key("r.cancelled"), "true");
  ASSERT_TRUE(pump_until([&] { return key("big.busy") == "0"; }));
  EXPECT_EQ(key("big.status"), "cancelled");
  EXPECT_TRUE(app.root()("big.result").data().empty());
  // Killing the waiting process cancels its job: the scheduler ends up with no task running.
  const int waiting = run("(pocket-tunnel.compute \"doc.big\")");
  for (int i = 0; i < 10; ++i)
    pump_until([] { return false; }, 0.002);
  EXPECT_FALSE(finished(waiting));
  app.exec_scheduler().kill(waiting);
  EXPECT_TRUE(pump_until([&] { return finished(waiting); }));
}

INSTANTIATE_TEST_SUITE_P(Modes, PocketTunnelIntrinsics,
                         ::testing::Values(cvc::sliced_threading::cooperative,
                                           cvc::sliced_threading::threaded),
                         [](const auto &info) {
                           return info.param == cvc::sliced_threading::cooperative ? "cooperative"
                                                                                   : "threaded";
                         });

// ---- T6: installed on one app alone ---------------------------------------------------------

TEST(PocketTunnelIntrinsicsApps, InstalledOnOneAppAlone) {
  cvc::app a, b;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } ga{a}, gb{b};
  cvc::install_pocket_tunnel_intrinsics(a);
  const std::string script = "(state-set \"r.phi\" (get-attr (params.defaults "
                             "\"pocket-tunnel.compute\") \"cocone_phi\"))";
  std::vector<std::string> errors_a, errors_b;
  EXPECT_TRUE(cvc::ariadne::run_init(a, "", script, &errors_a))
      << (errors_a.empty() ? "" : errors_a.front());
  EXPECT_NE(a.root()("r.phi").value().rfind("0.3926990816", 0), std::string::npos)
      << a.root()("r.phi").value();
  EXPECT_FALSE(cvc::ariadne::run_init(b, "", script, &errors_b))
      << "an app that did not install it has no pocket-tunnel.compute";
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

TEST(PocketTunnelIntrinsicsAriadne, AnActionStartsItUnderTheDefaultLimits) {
  if (!cvc::tet_complex_available())
    GTEST_SKIP() << "libcvc built without Shewchuk's predicates (CVC_WITH_SHEWCHUK)";
  cvc::app app;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } g{app};
  cvc::install_pocket_tunnel_intrinsics(app);
  // Big enough to span many frames and several 100 ms progress notes.
  const cvc::geometry pts = sphere(8000, 10.0);
  app.root()("doc.surface").data(boost::any(pts));
  EXPECT_TRUE(app.root()("ariadne.limits.action_max_time").value().empty());
  EXPECT_TRUE(app.root()("ariadne.limits.action_max_steps").value().empty());

  cvc::ariadne::Runtime rt(app, "");
  ClickBackend be;
  rt.set_backend(&be);
  rt.set_root(cvc::ariadne::group({cvc::ariadne::button(
      "Go", "(state-set \"r.pid\" (pocket-tunnel.compute-start \"doc.surface\" \"job\"))")}));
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
  std::cout << "[ T10 ] pocket-tunnel.compute-start from an action: " << frames << " frames, "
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
TEST(PocketTunnelComponent, LoadsClean) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path file = ariadne_dir() / "components" / "mesh" / "pocket_tunnel.ari";
  if (!fs::is_regular_file(file))
    GTEST_SKIP() << "component sources not found at " << file.string();
  cvc::app app;
  cvc::ariadne::register_cvc_uri_handler(app, {ariadne_dir().string()});
  const cvc::ariadne::UriResult src =
      cvc::ariadne::resolve(app, "cvc://components/mesh/pocket_tunnel.ari");
  std::error_code ec;
  ASSERT_TRUE(src.ok) << src.error;
  EXPECT_TRUE(fs::equivalent(fs::path(src.canonical), file, ec)) << src.canonical;
  for (const char *args : {"", "\n    args: { source: mol, item: geometry, result: mol, job: "
                               "pt.mol, title: Molecule pockets, id: mol_pockets }"}) {
    const cvc::ariadne::LoadResult r = cvc::ariadne::load_string(
        app, std::string("meta: { min_libcvc: \"0.0.0\" }\n"
                         "import: cvc://components/mesh/pocket_tunnel.ari\n"
                         "windows:\n  - include: pocket_tunnel") +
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
// the surface comes from the state tree, Run starts the job, and on_tick's pocket-tunnel-step puts
// the facets in the dataset as its output `pockets` and the counts under the job's info.*.
TEST(PocketTunnelComponent, RunsOnTheAppsSurfaceAndPutsTheFeaturesBack) {
  if (!cvc::tet_complex_available())
    GTEST_SKIP() << "libcvc built without Shewchuk's predicates (CVC_WITH_SHEWCHUK)";
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path doc = fs::path(CVC_REPO_DIR) / "src" / "cvc" / "tests" / "data" / "pocket_tunnel" /
                       "component_run.ari";
  if (!fs::is_regular_file(doc))
    GTEST_SKIP() << "test document not found at " << doc.string();
  const cvc::geometry tunnel = read_case("tunnel");
  ASSERT_FALSE(tunnel.const_points().empty());
  cvc::app app;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } g{app};
  cvc::install_pocket_tunnel_intrinsics(app);
  cvc::ariadne::register_data_generator(app, "pocket_tunnel_test_case",
                                        [tunnel](cvc::ariadne::DataDecode &d) {
                                          d.out("geometry").value(std::string("geometry"));
                                          d.out("geometry")
                                              .data(boost::any(std::shared_ptr<const cvc::geometry>(
                                                  std::make_shared<const cvc::geometry>(tunnel))));
                                          return std::vector<cvc::archive::file>();
                                        });
  const cvc::pocket_tunnels expected = cvc::pocket_tunnel(tunnel);

  ClickBackend be;
  cvc::ariadne::AppRuntime art(app, "ui.pt");
  art.set_backend(be);
  art.add_component_path(ariadne_dir().string());
  const std::vector<std::string> warnings = art.load(doc.string());
  for (const std::string &w : warnings)
    ADD_FAILURE() << "load: " << w;
  auto at = [&](const std::string &k) { return app.root()("ui.pt." + k).value(); };
  // The dataset's own node (data.surface is a link to it: reading through the link with
  // operator() would make a node in its place).
  auto dataset = [&](const std::string &k) {
    const std::string store = art.data_store()->resolve("ui.pt.data.surface");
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
    if (!at("pt.info.triangles").empty())
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  for (const std::string &w : art.take_warnings())
    ADD_FAILURE() << "runtime: " << w;
  ASSERT_TRUE(clicked) << "the surface never got ready: '" << dataset("status") << "' "
                       << dataset("error");
  EXPECT_EQ(at("pt.status").rfind("done", 0), 0u) << at("pt.status");
  // The window's keys hold the table's defaults, exactly (PP1's panel's def: values are the
  // table's, so a widget drawn before on_tick seeds them writes the same).
  {
    const auto seeded =
        cvc::params_from_state<cvc::pocket_tunnel_params>(app.root()("ui.pt.pt.params"));
    ASSERT_TRUE(seeded.ok()) << seeded.message();
    const cvc::pocket_tunnel_params defaults;
    cvc::for_each_param<cvc::pocket_tunnel_params>([&](const auto &f) {
      EXPECT_EQ(seeded.value.*(f.member), defaults.*(f.member))
          << f.name << " = " << at(std::string("pt.params.") + f.name);
    });
  }
  EXPECT_EQ(at("pt.info.triangles"), std::to_string(expected.surface.num_tris()));
  EXPECT_EQ(at("pt.info.tunnels"), std::to_string(expected.tunnels));
  EXPECT_EQ(at("pt.info.pockets"), std::to_string(expected.pockets));
  EXPECT_EQ(at("pt.info.voids"), std::to_string(expected.voids));
  EXPECT_EQ(at("pt.info.shown"), std::to_string(shown_count(expected)));
  EXPECT_EQ(at("pt.info.points"), std::to_string(expected.points));
  // The core's warnings, joined with "; " (here: fewer tunnels than the 3 shown by default).
  std::string warned;
  for (const std::string &w : expected.warnings)
    warned += (warned.empty() ? "" : "; ") + w;
  EXPECT_EQ(at("pt.info.warnings"), warned);
  // The shown features, a line each, in the order shown: the first is the tunnel.
  const std::string features = at("pt.info.features");
  EXPECT_EQ(features.rfind("1. tunnel, 2 mouths, volume ", 0), 0u) << features;
  EXPECT_EQ(std::count(features.begin(), features.end(), '\n') + 1,
            std::ptrdiff_t(shown_count(expected)))
      << features;
  // The facets are on the tree, in the dataset, where a `source: { data: surface, item: pockets }`
  // node draws them; the surface the component read is still there beside them.
  const std::string store = art.data_store()->resolve("ui.pt.data.surface");
  ASSERT_FALSE(store.empty());
  cvc::state *out = app.root().findDescendant(store + cvc::state::SEPARATOR + "pockets");
  ASSERT_NE(out, nullptr);
  const boost::any put = out->data();
  const auto *pockets = boost::any_cast<std::shared_ptr<const cvc::geometry>>(&put);
  ASSERT_TRUE(pockets && *pockets);
  EXPECT_EQ((*pockets)->const_tris(), expected.surface.const_tris());
  EXPECT_EQ((*pockets)->const_colors(), expected.surface.const_colors());
  cvc::state *in = app.root().findDescendant(store + cvc::state::SEPARATOR + "geometry");
  ASSERT_NE(in, nullptr);
  EXPECT_FALSE(in->data().empty());
}

} // namespace

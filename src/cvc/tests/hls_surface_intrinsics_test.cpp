/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// hls.surface and mol.hls (cvc/volume/hls_surface_intrinsics.h), the HLevelSet port in the DSL, and
// its component (cvc://components/volume/hls_surface.ari): docs/roadmap/
// VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V4. The three forms on the app's scheduler, cooperative and
// threaded, over points and over a molecule's atoms; parameters as values and as the text state
// keys hold; a bad parameter or input raising at the call; job.cancel and a kill part-way through;
// params.defaults; installed on one app alone (T6); an Ariadne action starting it with -start under
// the default limits, its progress keys rising while the frame loop runs; the component loading
// clean; and the component run headless over a point set and over a molecule the app made, its Run
// button clicked and the volume put back in the dataset. Runs natively and under node (the ports
// lane).

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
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
#include <cvc/mol/molecule.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/tf/model.h>
#include <cvc/volume/hls_surface.h>
#include <cvc/volume/hls_surface_intrinsics.h>
#include <cvc/volume/hls_surface_params.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifndef CVC_REPO_DIR
#define CVC_REPO_DIR "."
#endif

namespace {

namespace se = cvc::state_exec;
namespace fs = std::filesystem;
using steady = std::chrono::steady_clock;

const std::string k1grl = std::string(CVC_REPO_DIR) + "/examples/data/molecules/1grl.pdb";

// A jittered Fibonacci sample of a sphere of radius r about the origin.
cvc::geometry sphere(int n, double r) {
  cvc::geometry g;
  unsigned s = 9;
  auto rnd = [&s] {
    s = 1664525u * s + 1013904223u;
    return double(s) / 4294967296.0;
  };
  const double golden = 3.14159265358979323846 * (3.0 - std::sqrt(5.0));
  for (int i = 0; i < n; ++i) {
    const double z = 1.0 - 2.0 * (i + 0.5) / n, w = std::sqrt(std::max(0.0, 1.0 - z * z));
    const double ph = i * golden, j = 0.01 * (2 * rnd() - 1);
    g.points().push_back(cvc::geometry::point_t{
        {r * (w * std::cos(ph) + j), r * (w * std::sin(ph) - j), r * (z + j)}});
  }
  return g;
}

// 1GRL as TexMol's parser read it (hls_surface_test's texmol_1grl).
cvc::mol::molecule texmol_1grl(cvc::app &app) {
  cvc::mol::molecule_read_params p;
  p.unknown_radius = 1.0;
  return cvc::mol::read_molecule(app, k1grl, p);
}

bool have_1grl() { return fs::is_regular_file(k1grl); }

// The parameters the points tests use: a 24-point grid, a fast run.
cvc::hls_surface_params small_points() {
  cvc::hls_surface_params p;
  p.max_dim = 24;
  p.edge_length = 0.8;
  return p;
}

cvc::hls_surface_params small_atoms() {
  cvc::hls_surface_params p;
  p.dim = 16;
  p.iterations = 1;
  return p;
}

bool same_field(const cvc::volume &a, const cvc::volume &b) {
  if (a.XDim() != b.XDim() || a.YDim() != b.YDim() || a.ZDim() != b.ZDim())
    return false;
  const std::size_t n = std::size_t(a.XDim()) * a.YDim() * a.ZDim();
  return std::memcmp(*a, *b, n * sizeof(float)) == 0;
}

// The volume a data object value holds, or null.
std::shared_ptr<const cvc::volume> volume_of(const se::value_t &v) {
  const se::data_object_ptr *obj = std::get_if<se::data_object_ptr>(&v.v);
  if (!obj || !*obj || (*obj)->type_name != "cvc::volume")
    return nullptr;
  const auto *p = boost::any_cast<std::shared_ptr<const cvc::volume>>(&(*obj)->payload);
  return p ? *p : nullptr;
}

class HlsSurfaceIntrinsics : public ::testing::TestWithParam<cvc::sliced_threading> {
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
    cvc::register_job_op(env, ictx, app, cvc::hls_surface_op(GetParam()));
    cvc::register_job_op(env, ictx, app, cvc::mol_hls_op(GetParam()));
    cvc::register_job_intrinsics(env, app);
    geom = sphere(500, 5.0);
    app.root()("doc.points").data(boost::any(geom));
    expected.emplace(cvc::hls_surface(app, geom, small_points()));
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
  // The data-channel value at `k` as a DSL value, or null.
  const se::value_t *data_value(const std::string &k) {
    held = app.root()(k).data();
    return boost::any_cast<se::value_t>(&held);
  }

  cvc::app app;
  se::memory_tracker tracker;
  se::intrinsics_context ictx;
  se::environment_ptr env;
  cvc::geometry geom;
  std::optional<cvc::hls_surface_result> expected; // a volume has no default
  boost::any held;
};

TEST_P(HlsSurfaceIntrinsics, TheWaitingFormReturnsTheVolume) {
  const int pid = run("(let ((s (hls.surface \"doc.points\" (dict \"max_dim\" 24 "
                      "                                           \"edge_length\" 0.8))))"
                      "  (state-set \"r.source\" (get-attr s \"source\"))"
                      "  (state-set \"r.inputs\" (get-attr s \"inputs\"))"
                      "  (state-set \"r.iterations\" (get-attr s \"iterations\"))"
                      "  (state-set \"r.nx\" (nth (get-attr s \"dims\") 0))"
                      "  (state-set \"r.nz\" (nth (get-attr s \"dims\") 2))"
                      "  (state-data-set \"r.isovalue\" (get-attr s \"isovalue\"))"
                      "  (state-data-set \"r.volume\" (get-attr s \"volume\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); })) << "the waiting call never resumed";
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.source"), "points");
  EXPECT_EQ(key("r.inputs"), "500");
  EXPECT_EQ(key("r.iterations"), std::to_string(expected->iterations));
  EXPECT_EQ(key("r.nx"), std::to_string(expected->field.XDim()));
  EXPECT_EQ(key("r.nz"), std::to_string(expected->field.ZDim()));
  const se::value_t *iso = data_value("r.isovalue");
  ASSERT_NE(iso, nullptr);
  ASSERT_TRUE(std::holds_alternative<double>(iso->v));
  EXPECT_EQ(std::get<double>(iso->v), expected->isovalue);
  const se::value_t *v = data_value("r.volume");
  ASSERT_NE(v, nullptr);
  // As a dataset holds a volume, so data-put and the scene take it as it is.
  const std::shared_ptr<const cvc::volume> field = volume_of(*v);
  ASSERT_TRUE(field);
  EXPECT_TRUE(same_field(*field, expected->field));
}

TEST_P(HlsSurfaceIntrinsics, AMoleculeIsItsAtoms) {
  if (!have_1grl())
    GTEST_SKIP() << "1GRL not found at " << k1grl;
  const cvc::mol::molecule m = texmol_1grl(app);
  app.root()("doc.mol").data(boost::any(std::make_shared<const cvc::mol::molecule>(m)));
  const cvc::hls_surface_result want = cvc::hls_surface(app, m, small_atoms());
  // hls.surface and mol.hls read a molecule the same way; mol.hls takes nothing else.
  const int pid = run("(let ((p (dict \"dim\" 16 \"iterations\" 1)))"
                      "  (state-data-set \"r.a\" (hls.surface \"doc.mol\" p))"
                      "  (state-data-set \"r.b\" (mol.hls \"doc.mol\" p)))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  for (const char *k : {"r.a", "r.b"}) {
    SCOPED_TRACE(k);
    const se::value_t *r = data_value(k);
    ASSERT_NE(r, nullptr);
    EXPECT_EQ(std::get<std::string>(se::field(*r, "source")->v), "atoms");
    EXPECT_EQ(std::get<std::int64_t>(se::field(*r, "inputs")->v), std::int64_t(m.atoms.size()));
    EXPECT_EQ(std::get<double>(se::field(*r, "isovalue")->v), -1.4);
    const std::shared_ptr<const cvc::volume> field = volume_of(*se::field(*r, "volume"));
    ASSERT_TRUE(field);
    EXPECT_TRUE(same_field(*field, want.field));
  }
  const int points = run("(mol.hls \"doc.points\")");
  ASSERT_TRUE(pump_until([&] { return finished(points); }));
  EXPECT_NE(exit_error(points).find("cvc::mol::molecule"), std::string::npos) << exit_error(points);
}

TEST_P(HlsSurfaceIntrinsics, TheAsyncFormAndParameters) {
  cvc::hls_surface_params p = small_points();
  p.iterations = 2;
  const cvc::hls_surface_result two = cvc::hls_surface(app, geom, p);
  const int pid = run("(let ((f (hls.surface-async \"doc.points\" (dict \"max_dim\" 24 "
                      "           \"edge_length\" 0.8 \"iterations\" 2))))"
                      "  (state-set \"r.between\" \"ran\")"
                      "  (state-data-set \"r.r\" (await f)))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.between"), "ran");
  {
    const se::value_t *r = data_value("r.r");
    ASSERT_NE(r, nullptr);
    const std::shared_ptr<const cvc::volume> field = volume_of(*se::field(*r, "volume"));
    ASSERT_TRUE(field);
    EXPECT_TRUE(same_field(*field, two.field));
  }
  // Parameters as the text state keys hold (what the component passes): a list as [a, b], a bool
  // as 0 or 1, an enum by name.
  const int text = run("(state-data-set \"r.t\" (hls.surface \"doc.points\" (dict \"max_dim\" "
                       "\"24\" \"edge_length\" \"0.8\" \"iterations\" \"1\" \"scheme\" \"dialog\" "
                       "\"box\" \"[]\" \"dims\" \"[]\" \"volrover_quirks\" \"0\" \"dim\" \"64\" "
                       "\"weight\" \"1e-05\")))");
  ASSERT_TRUE(pump_until([&] { return finished(text); }));
  EXPECT_EQ(exit_error(text), "");
  {
    const se::value_t *r = data_value("r.t");
    ASSERT_NE(r, nullptr);
    const std::shared_ptr<const cvc::volume> field = volume_of(*se::field(*r, "volume"));
    ASSERT_TRUE(field);
    EXPECT_TRUE(same_field(*field, expected->field));
  }
  // A bad parameter raises at the call, naming it; so does input that is neither points nor atoms.
  const int bad = run("(hls.surface \"doc.points\" (dict \"max_dim\" 5))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("max_dim"), std::string::npos) << exit_error(bad);
  app.root()("doc.number").data(boost::any(42));
  const int neither = run("(hls.surface \"doc.number\")");
  ASSERT_TRUE(pump_until([&] { return finished(neither); }));
  EXPECT_NE(exit_error(neither).find("not a cvc::geometry"), std::string::npos)
      << exit_error(neither);
  // A cloud too thin for the grid's padding raises the core's message.
  cvc::geometry flat;
  for (int i = 0; i < 40; ++i)
    flat.points().push_back(
        cvc::geometry::point_t{{std::cos(i * 0.157), std::sin(i * 0.157), 0.0}});
  app.root()("doc.flat").data(boost::any(flat));
  const int thin = run("(hls.surface \"doc.flat\")");
  ASSERT_TRUE(pump_until([&] { return finished(thin); }));
  EXPECT_NE(exit_error(thin).find("the points"), std::string::npos) << exit_error(thin);
  // The table, through params.defaults.
  const int defaults = run("(let ((d (params.defaults \"hls.surface\")))"
                           "  (state-set \"r.dim\" (get-attr d \"dim\"))"
                           "  (state-set \"r.scheme\" (get-attr d \"scheme\")))");
  ASSERT_TRUE(pump_until([&] { return finished(defaults); }));
  EXPECT_EQ(exit_error(defaults), "");
  EXPECT_EQ(key("r.dim"), "64");
  EXPECT_EQ(key("r.scheme"), "dialog");
}

TEST_P(HlsSurfaceIntrinsics, TheStartFormPublishesTheKeysAndTheResult) {
  const int caller = run("(state-set \"r.pid\" (hls.surface-start \"doc.points\" "
                         "  (dict \"max_dim\" 24 \"edge_length\" 0.8) \"job\"))");
  ASSERT_TRUE(pump_until([&] { return finished(caller); }, 5.0)) << "-start returns at once";
  EXPECT_EQ(exit_error(caller), "");
  ASSERT_FALSE(key("r.pid").empty());
  ASSERT_TRUE(pump_until([&] { return key("job.status").rfind("done", 0) == 0; }))
      << "status: " << key("job.status") << ", busy " << key("job.busy");
  EXPECT_EQ(key("job.busy"), "0");
  EXPECT_EQ(key("job.pid"), key("r.pid"));
  const se::value_t *v = data_value("job.result");
  ASSERT_NE(v, nullptr) << "the result lands at job.result";
  const std::shared_ptr<const cvc::volume> field = volume_of(*se::field(*v, "volume"));
  ASSERT_TRUE(field);
  EXPECT_TRUE(same_field(*field, expected->field));
}

TEST_P(HlsSurfaceIntrinsics, JobCancelAndKillStopIt) {
  // A finer grid, so the job is still running when the cancel arrives.
  const char *big = "(dict \"max_dim\" 256 \"edge_length\" 0.8)";
  const int caller = run(std::string("(state-set \"r.pid\" (hls.surface-start \"doc.points\" ") +
                         big + " \"big\"))");
  ASSERT_TRUE(pump_until([&] { return finished(caller); }));
  ASSERT_TRUE(pump_until([&] { return key("big.busy") == "1"; }));
  const int canceller = run("(state-set \"r.cancelled\" (job.cancel (int (state-get \"r.pid\"))))");
  ASSERT_TRUE(pump_until([&] { return finished(canceller); }));
  EXPECT_EQ(key("r.cancelled"), "true");
  ASSERT_TRUE(pump_until([&] { return key("big.busy") == "0"; }));
  EXPECT_EQ(key("big.status"), "cancelled");
  EXPECT_TRUE(app.root()("big.result").data().empty());
  // Killing the waiting process cancels its job: the scheduler ends up with no task running.
  const int waiting = run(std::string("(hls.surface \"doc.points\" ") + big + ")");
  for (int i = 0; i < 10; ++i)
    pump_until([] { return false; }, 0.002);
  EXPECT_FALSE(finished(waiting));
  app.exec_scheduler().kill(waiting);
  EXPECT_TRUE(pump_until([&] { return finished(waiting); }));
}

INSTANTIATE_TEST_SUITE_P(Modes, HlsSurfaceIntrinsics,
                         ::testing::Values(cvc::sliced_threading::cooperative,
                                           cvc::sliced_threading::threaded),
                         [](const auto &info) {
                           return info.param == cvc::sliced_threading::cooperative ? "cooperative"
                                                                                   : "threaded";
                         });

// ---- T6: installed on one app alone ---------------------------------------------------------

TEST(HlsSurfaceIntrinsicsApps, InstalledOnOneAppAlone) {
  cvc::app a, b;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } ga{a}, gb{b};
  cvc::install_hls_surface_intrinsics(a);
  const std::string script =
      "(state-set \"r.dim\" (get-attr (params.defaults \"mol.hls\") \"dim\"))";
  std::vector<std::string> errors_a, errors_b;
  EXPECT_TRUE(cvc::ariadne::run_init(a, "", script, &errors_a))
      << (errors_a.empty() ? "" : errors_a.front());
  EXPECT_EQ(a.root()("r.dim").value(), "64");
  EXPECT_FALSE(cvc::ariadne::run_init(b, "", script, &errors_b))
      << "an app that did not install it has no mol.hls";
  EXPECT_TRUE(b.root()("r.dim").value().empty());
}

// Two apps run the op at once, each on its own scheduler and tree, and each gets the one-shot's
// volume: nothing the stepper keeps is shared.
TEST(HlsSurfaceIntrinsicsApps, TwoAppsRunAtOnce) {
  cvc::app a, b;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } ga{a}, gb{b};
  cvc::install_hls_surface_intrinsics(a);
  cvc::install_hls_surface_intrinsics(b);
  const cvc::geometry inner = sphere(400, 4.0), outer = sphere(700, 6.0);
  a.root()("doc.points").data(boost::any(inner));
  b.root()("doc.points").data(boost::any(outer));
  const std::string script = "(hls.surface-start \"doc.points\" (dict \"max_dim\" 32 "
                             "\"edge_length\" 0.8) \"job\")";
  std::vector<std::string> errors;
  ASSERT_TRUE(cvc::ariadne::run_init(a, "", script, &errors)) << errors.front();
  ASSERT_TRUE(cvc::ariadne::run_init(b, "", script, &errors)) << errors.front();
  const auto t0 = steady::now();
  auto done = [](cvc::app &x) { return x.root()("job.status").value().rfind("done", 0) == 0; };
  while ((!done(a) || !done(b)) &&
         std::chrono::duration<double>(steady::now() - t0).count() < 120.0) {
    for (cvc::app *x : {&a, &b}) {
      se::async_scheduler &s = x->exec_scheduler();
      s.drain_ingress();
      s.wake_awaiting();
      s.sync_step();
      s.sync_run(20000, 0.002);
    }
    std::this_thread::sleep_for(std::chrono::microseconds(200));
  }
  ASSERT_TRUE(done(a) && done(b)) << a.root()("job.status").value() << " / "
                                  << b.root()("job.status").value();
  cvc::hls_surface_params p;
  p.max_dim = 32;
  p.edge_length = 0.8;
  for (auto [x, g] : {std::pair<cvc::app *, const cvc::geometry *>{&a, &inner}, {&b, &outer}}) {
    const boost::any r = x->root()("job.result").data();
    const se::value_t *v = boost::any_cast<se::value_t>(&r);
    ASSERT_NE(v, nullptr);
    const std::shared_ptr<const cvc::volume> field = volume_of(*se::field(*v, "volume"));
    ASSERT_TRUE(field);
    EXPECT_TRUE(same_field(*field, cvc::hls_surface(*x, *g, p).field));
  }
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

TEST(HlsSurfaceIntrinsicsAriadne, AnActionStartsItUnderTheDefaultLimits) {
  cvc::app app;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } g{app};
  cvc::install_hls_surface_intrinsics(app);
  // Big enough to span many frames and several 100 ms progress notes (a 96 grid: about 2.5 s
  // optimized, and a Debug build's suite near its time limit gets a quarter of 128's).
  const cvc::geometry pts = sphere(4000, 10.0);
  app.root()("doc.points").data(boost::any(pts));
  EXPECT_TRUE(app.root()("ariadne.limits.action_max_time").value().empty());
  EXPECT_TRUE(app.root()("ariadne.limits.action_max_steps").value().empty());

  cvc::ariadne::Runtime rt(app, "");
  ClickBackend be;
  rt.set_backend(&be);
  rt.set_root(cvc::ariadne::group({cvc::ariadne::button(
      "Go", "(state-set \"r.pid\" (hls.surface-start \"doc.points\" (dict \"max_dim\" 96 "
            "\"edge_length\" 0.5) \"job\"))")}));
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
  EXPECT_EQ(std::get<std::string>(se::field(*v, "source")->v), "points");
  std::cout << "[ T10 ] hls.surface-start from an action: " << frames << " frames, " << frames_busy
            << " while busy, " << progress_seen.size() << " progress values\n";
}

// ---- the component --------------------------------------------------------------------------

fs::path ariadne_dir() { return fs::path(CVC_REPO_DIR) / "src" / "cvc" / "ariadne"; }

bool have_yaml() {
  cvc::app probe;
  return cvc::ariadne::load_string(probe, "meta: { min_libcvc: \"0.0.0\" }\n").ok;
}

// Its own check beside ShippedComponentsLoadClean: the unit is a window and loads with no warning,
// from this tree's copy, with its defaults and with every arg given.
TEST(HlsSurfaceComponent, LoadsClean) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path file = ariadne_dir() / "components" / "volume" / "hls_surface.ari";
  if (!fs::is_regular_file(file))
    GTEST_SKIP() << "component sources not found at " << file.string();
  cvc::app app;
  cvc::ariadne::register_cvc_uri_handler(app, {ariadne_dir().string()});
  const cvc::ariadne::UriResult src =
      cvc::ariadne::resolve(app, "cvc://components/volume/hls_surface.ari");
  std::error_code ec;
  ASSERT_TRUE(src.ok) << src.error;
  EXPECT_TRUE(fs::equivalent(fs::path(src.canonical), file, ec)) << src.canonical;
  for (const char *args : {"", "\n    args: { source: mol, item: molecule, result: mol, job: "
                               "hls.mol, title: Molecular surface, id: mol_surface }"}) {
    const cvc::ariadne::LoadResult r = cvc::ariadne::load_string(
        app, std::string("meta: { min_libcvc: \"0.0.0\" }\n"
                         "import: cvc://components/volume/hls_surface.ari\n"
                         "windows:\n  - include: hls_surface") +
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
// the input comes from the state tree, Run starts the job, and on_tick's hls-surface-step puts the
// volume in the dataset as its output `hls` and the numbers under the job's info.*.
struct component_case {
  const char *doc;     // under src/cvc/tests/data/hls_surface
  const char *dataset; // its data: entry
  const char *item;    // the input's output in it
  bool atoms;
};

void run_component(const component_case &cc) {
  const fs::path doc =
      fs::path(CVC_REPO_DIR) / "src" / "cvc" / "tests" / "data" / "hls_surface" / cc.doc;
  if (!fs::is_regular_file(doc))
    GTEST_SKIP() << "test document not found at " << doc.string();
  cvc::app app;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } g{app};
  cvc::install_hls_surface_intrinsics(app);
  cvc::ariadne::register_data_generator(
      app, "hls_surface_test_sphere", [](cvc::ariadne::DataDecode &d) {
        d.out("geometry").value(std::string("geometry"));
        d.out("geometry")
            .data(boost::any(std::shared_ptr<const cvc::geometry>(
                std::make_shared<const cvc::geometry>(sphere(500, 5.0)))));
        return std::vector<cvc::archive::file>();
      });
  cvc::app reader;
  const auto molecule = std::make_shared<const cvc::mol::molecule>(cc.atoms ? texmol_1grl(reader)
                                                                            : cvc::mol::molecule());
  cvc::ariadne::register_data_generator(
      app, "hls_surface_test_molecule", [molecule](cvc::ariadne::DataDecode &d) {
        d.out("molecule").value(std::to_string(molecule->atoms.size()));
        d.out("molecule").data(boost::any(molecule));
        return std::vector<cvc::archive::file>();
      });
  const cvc::hls_surface_params params = cc.atoms ? small_atoms() : small_points();
  const cvc::hls_surface_result want = cc.atoms ? cvc::hls_surface(app, *molecule, params)
                                                : cvc::hls_surface(app, sphere(500, 5.0), params);

  ClickBackend be;
  cvc::ariadne::AppRuntime art(app, "ui.hs");
  art.set_backend(be);
  art.add_component_path(ariadne_dir().string());
  const std::vector<std::string> warnings = art.load(doc.string());
  for (const std::string &w : warnings)
    ADD_FAILURE() << "load: " << w;
  auto at = [&](const std::string &k) { return app.root()("ui.hs." + k).value(); };
  // The dataset's own node (data.<name> is a link to it: reading through the link with
  // operator() would make a node in its place).
  const std::string link = std::string("ui.hs.data.") + cc.dataset;
  auto dataset = [&](const std::string &k) {
    const std::string store = art.data_store()->resolve(link);
    cvc::state *s =
        store.empty() ? nullptr : app.root().findDescendant(store + cvc::state::SEPARATOR + k);
    return s ? s->value() : std::string();
  };
  const auto t0 = steady::now();
  bool clicked = false;
  while (std::chrono::duration<double>(steady::now() - t0).count() < 120.0) {
    if (!clicked && dataset("status") == "ready" && !at("hs.params.iterations").empty()) {
      // The window's keys hold the table's defaults, exactly, once on_tick has seeded them, and
      // as the op reads them: the text a widget shows (a name bare, a list in brackets).
      const auto seeded =
          cvc::params_from_state<cvc::hls_surface_params>(app.root()("ui.hs.hs.params"));
      EXPECT_TRUE(seeded.ok()) << seeded.message();
      const cvc::hls_surface_params defaults;
      cvc::for_each_param<cvc::hls_surface_params>([&](const auto &f) {
        EXPECT_EQ(seeded.value.*(f.member), defaults.*(f.member))
            << f.name << " = " << at(std::string("hs.params.") + f.name);
      });
      EXPECT_EQ(at("hs.params.scheme"), "dialog");
      EXPECT_EQ(at("hs.params.box"), "[]");
      EXPECT_EQ(at("hs.params.volrover_quirks"), "0");
      // A smaller run than the defaults', the two keys a user would change in the panel; the
      // rest go to the op as seeded.
      if (cc.atoms) {
        app.root()("ui.hs.hs.params.dim").value(std::string("16"));
        app.root()("ui.hs.hs.params.iterations").value(std::string("1"));
      } else {
        app.root()("ui.hs.hs.params.max_dim").value(std::string("24"));
        app.root()("ui.hs.hs.params.edge_length").value(std::string("0.8"));
      }
      be.click = "Run";
      clicked = true;
    }
    art.runtime().render();
    art.drain();
    if (!at("hs.info.isovalue").empty())
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  for (const std::string &w : art.take_warnings())
    ADD_FAILURE() << "runtime: " << w;
  ASSERT_TRUE(clicked) << "the input never got ready: '" << dataset("status") << "' "
                       << dataset("error");
  EXPECT_EQ(at("hs.status").rfind("done", 0), 0u) << at("hs.status");
  EXPECT_EQ(at("hs.info.source"), cc.atoms ? "atoms" : "points");
  EXPECT_EQ(at("hs.info.inputs"), std::to_string(cc.atoms ? molecule->atoms.size() : 500));
  EXPECT_EQ(at("hs.info.dims"), std::to_string(want.field.XDim()) + " x " +
                                    std::to_string(want.field.YDim()) + " x " +
                                    std::to_string(want.field.ZDim()));
  EXPECT_NEAR(std::stod(at("hs.info.isovalue")), want.isovalue, 1e-6);
  // The window's range: min .. max, to 4 decimals.
  const std::string range = at("hs.info.range");
  const std::size_t dots = range.find(" .. ");
  ASSERT_NE(dots, std::string::npos) << range;
  EXPECT_NEAR(std::stod(range.substr(0, dots)), std::stod(at("hs.info.min")), 1e-4) << range;
  EXPECT_NEAR(std::stod(range.substr(dots + 4)), std::stod(at("hs.info.max")), 1e-4) << range;
  // The volume is on the tree, in the dataset, where a volren's `source: { data: NAME, item: hls }`
  // draws it; the input the component read is still there beside it.
  const std::string store = art.data_store()->resolve(link);
  ASSERT_FALSE(store.empty());
  cvc::state *out = app.root().findDescendant(store + cvc::state::SEPARATOR + "hls");
  ASSERT_NE(out, nullptr);
  const boost::any put = out->data();
  const auto *field = boost::any_cast<std::shared_ptr<const cvc::volume>>(&put);
  ASSERT_TRUE(field && *field);
  EXPECT_TRUE(same_field(**field, want.field));
  cvc::state *in = app.root().findDescendant(store + cvc::state::SEPARATOR + cc.item);
  ASSERT_NE(in, nullptr);
  EXPECT_FALSE(in->data().empty());

  // hls-surface-show: a volren's first isosurface at the run's level. It waits for the renderer
  // to seed the node's model, which no renderer here does: until the test writes one, nothing.
  auto ticks = [&](int n) {
    for (int i = 0; i < n; ++i) {
      art.runtime().render();
      art.drain();
    }
  };
  const std::string tf = "ui.hs.graphics.root.children.surf.transfer_function";
  ticks(3);
  EXPECT_EQ(app.root()(tf).value(), "");
  // A seed as a renderer writes one from a document's isosurface, at the wrong level for this run.
  app.root()(tf).value(
      std::string(R"({"color":[[0,1,1,1],[1,1,1,1]],"alpha":[[0,0],[1,0]],)"
                  R"("isocontours":[{"id":"iso0","at":0.5,"rgb":[0.7,0.6,0.5],"opacity":0.8}],)"
                  R"("domain":"auto","opacity_cubed":false,"resolution":256})"));
  ticks(3);
  cvc::tf::model m;
  std::string err;
  ASSERT_TRUE(cvc::tf::from_string(app.root()(tf).value(), m, &err))
      << err << ": " << app.root()(tf).value();
  // Its domain is the run's range, its one isocontour at the run's level, its look kept.
  const double lo = std::stod(at("hs.info.min")), hi = std::stod(at("hs.info.max"));
  EXPECT_FALSE(m.domain.automatic);
  EXPECT_DOUBLE_EQ(m.domain.min, lo);
  EXPECT_DOUBLE_EQ(m.domain.max, hi);
  ASSERT_EQ(m.isocontours.size(), 1u);
  EXPECT_EQ(m.isocontours[0].id, "iso0");
  EXPECT_TRUE(m.isocontours[0].has_rgb);
  EXPECT_FLOAT_EQ(float(m.isocontours[0].r), 0.7f);
  EXPECT_TRUE(m.isocontours[0].has_opacity);
  EXPECT_FLOAT_EQ(float(m.isocontours[0].opacity), 0.8f);
  const std::vector<double> levels = cvc::tf::isovalues(m, lo, hi);
  ASSERT_EQ(levels.size(), 1u);
  EXPECT_NEAR(levels[0], want.isovalue, 1e-9 * std::max(1.0, std::abs(want.isovalue)));
  // Once a run: an editor's move after it stays until the next run.
  app.root()(tf).value(std::string(R"({"isocontours":[{"id":"iso0","at":0.25}],"domain":[0,1]})"));
  ticks(3);
  EXPECT_EQ(app.root()(tf).value(), R"({"isocontours":[{"id":"iso0","at":0.25}],"domain":[0,1]})");
}

TEST(HlsSurfaceComponent, RunsOnTheAppsPointsAndPutsTheVolumeBack) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  run_component({"component_points.ari", "points", "geometry", false});
}

TEST(HlsSurfaceComponent, RunsOnTheAppsMoleculeAndPutsTheVolumeBack) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  if (!have_1grl())
    GTEST_SKIP() << "1GRL not found at " << k1grl;
  run_component({"component_atoms.ari", "mol", "molecule", true});
}

} // namespace

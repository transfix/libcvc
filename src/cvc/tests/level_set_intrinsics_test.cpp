/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// segment.level-set (cvc/volume/level_set_intrinsics.h) and its component
// (cvc://components/volume/level_set.ari): docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4, V6.
// The three forms on the app's scheduler, cooperative and threaded; the labels so far under a
// -start form's target; parameters as values and as the text state keys hold; a bad parameter or
// input raising at the call; job.cancel; two apps at once; the component loading clean, and run
// headless over a volume the app made, in an app beside another. Runs natively and under node (the
// ports lane).

#include <chrono>
#include <cstring>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <cvc/core/job_intrinsics.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/volume/level_set.h>
#include <cvc/volume/level_set_intrinsics.h>
#include <cvc/volume/level_set_params.h>
#include <cvc/volume/volume.h>
#include <filesystem>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef CVC_REPO_DIR
#define CVC_REPO_DIR "."
#endif

namespace {

namespace se = cvc::state_exec;
namespace fs = std::filesystem;
using steady = std::chrono::steady_clock;

// An n^3 volume of 20 with a ball of 200 about its middle, in noise.
cvc::volume ball(cvc::app &app, int n, double r) {
  cvc::volume v(app, cvc::dimension(n, n, n), cvc::Float,
                cvc::bounding_box(0.0, 0.0, 0.0, n - 1.0, n - 1.0, n - 1.0));
  unsigned s = 11;
  const double c = (n - 1) / 2.0;
  for (int z = 0; z < n; ++z)
    for (int y = 0; y < n; ++y)
      for (int x = 0; x < n; ++x) {
        s = 1664525u * s + 1013904223u;
        const double d2 = (x - c) * (x - c) + (y - c) * (y - c) + (z - c) * (z - c);
        v(x, y, z, (d2 < r * r ? 200.0 : 20.0) + 30.0 * (double(s) / 4294967296.0));
      }
  return v;
}

// Starting balls that fit the small volumes here, as values and as a DSL dict.
cvc::level_set_params small_start(int iterations) {
  cvc::level_set_params p;
  p.iterations = iterations;
  p.init_radius = 4;
  p.init_band = 2;
  p.init_gap = 3;
  return p;
}
std::string start_dict(int iterations, const std::string &more = "") {
  return "(dict \"iterations\" " + std::to_string(iterations) +
         " \"init_radius\" 4 \"init_band\" 2 \"init_gap\" 3 " + more + ")";
}

bool same_voxels(const cvc::volume &a, const cvc::volume &b) {
  return a.XDim() == b.XDim() && a.YDim() == b.YDim() && a.ZDim() == b.ZDim() &&
         a.voxelType() == b.voxelType() &&
         std::memcmp(*a, *b, std::size_t(a.XDim()) * a.YDim() * a.ZDim() * a.voxelSize()) == 0;
}

// The volume a data object value holds, or null.
std::shared_ptr<const cvc::volume> volume_of(const se::value_t &v) {
  const se::data_object_ptr *obj = std::get_if<se::data_object_ptr>(&v.v);
  if (!obj || !*obj || (*obj)->type_name != "cvc::volume")
    return nullptr;
  const auto *p = boost::any_cast<std::shared_ptr<const cvc::volume>>(&(*obj)->payload);
  return p ? *p : nullptr;
}

const auto &items(const se::value_t &dict, const char *key) {
  return *std::get<se::list_ptr>(se::field(dict, key)->v);
}

class LevelSetIntrinsics : public ::testing::TestWithParam<cvc::sliced_threading> {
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
    cvc::register_job_op(env, ictx, app, cvc::level_set_op(GetParam()));
    cvc::register_job_intrinsics(env, app);
    vol.emplace(ball(app, 24, 7.0));
    app.root()("doc.volume").data(boost::any(*vol));
    expected.emplace(cvc::level_set_segmentation(app, *vol, small_start(4)));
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
  // Run a program to its end; what it raised ("" for nothing).
  std::string outcome(const std::string &program) {
    const int pid = run(program);
    if (!pump_until([&] { return finished(pid); }))
      return "(never finished)";
    const auto info = app.exec_scheduler().get_process_info(pid);
    return info ? info->exit_error.value_or(std::string()) : std::string("(reaped)");
  }
  std::string key(const std::string &k) { return app.root()(k).value(); }
  const se::value_t *data_value(const std::string &k) {
    held = app.root()(k).data();
    return boost::any_cast<se::value_t>(&held);
  }

  cvc::app app;
  se::memory_tracker tracker;
  se::intrinsics_context ictx;
  se::environment_ptr env;
  std::optional<cvc::volume> vol; // no default
  std::optional<cvc::level_set_result> expected;
  boost::any held;
};

TEST_P(LevelSetIntrinsics, TheWaitingAndAsyncFormsReturnTheResult) {
  ASSERT_EQ(
      outcome("(state-data-set \"r.a\" (segment.level-set \"doc.volume\" " + start_dict(4) + "))"),
      "");
  // Parameters as the text state keys hold, which is what the component passes.
  ASSERT_EQ(outcome("(let ((f (segment.level-set-async \"doc.volume\" (dict \"mode\" \"two_phase\" "
                    "  \"iterations\" \"4\" \"init_radius\" \"4\" \"init_band\" \"2\" "
                    "  \"init_gap\" \"3\" \"mu\" \"32.5125\" \"volrover_quirks\" \"0\"))))"
                    "  (state-data-set \"r.b\" (await f)))"),
            "");
  for (const char *k : {"r.a", "r.b"}) {
    SCOPED_TRACE(k);
    const se::value_t *r = data_value(k);
    ASSERT_NE(r, nullptr);
    const auto labels = volume_of(*se::field(*r, "labels"));
    ASSERT_TRUE(labels);
    EXPECT_TRUE(same_voxels(*labels, expected->labels));
    ASSERT_EQ(items(*r, "fields").size(), 1u);
    const auto phi = volume_of(items(*r, "fields")[0]);
    ASSERT_TRUE(phi);
    EXPECT_TRUE(same_voxels(*phi, expected->fields[0]));
    ASSERT_EQ(items(*r, "counts").size(), 2u);
    for (int n = 0; n < 2; ++n) {
      EXPECT_EQ(std::get<std::int64_t>(items(*r, "counts")[n].v),
                std::int64_t(expected->counts[n]));
      EXPECT_EQ(std::get<double>(items(*r, "means")[n].v), expected->means[n]);
    }
    EXPECT_EQ(std::get<std::string>(se::field(*r, "mode")->v), "two_phase");
    EXPECT_EQ(std::get<std::int64_t>(se::field(*r, "iterations")->v), 4);
    EXPECT_EQ(std::get<std::int64_t>(se::field(*r, "changed")->v), std::int64_t(expected->changed));
  }
  // Several functions, one volume each.
  ASSERT_EQ(outcome("(state-data-set \"r.m\" (segment.level-set \"doc.volume\" " +
                    start_dict(1, "\"mode\" \"multiphase\" \"functions\" 3") + "))"),
            "");
  const se::value_t *m = data_value("r.m");
  ASSERT_NE(m, nullptr);
  EXPECT_EQ(items(*m, "fields").size(), 3u);
  EXPECT_EQ(items(*m, "counts").size(), 8u);
}

TEST_P(LevelSetIntrinsics, BadArgumentsRaiseAtTheCall) {
  std::string e = outcome("(segment.level-set \"doc.volume\" (dict \"functions\" 9))");
  EXPECT_NE(e.find("functions"), std::string::npos) << e;
  e = outcome("(segment.level-set \"doc.volume\" (dict \"mode\" \"three_phase\"))");
  EXPECT_NE(e.find("mode"), std::string::npos) << e;
  app.root()("doc.number").data(boost::any(42));
  e = outcome("(segment.level-set \"doc.number\")");
  EXPECT_NE(e.find("segment.level-set: argument 1"), std::string::npos) << e;
  // A volume with no room for a starting ball of the default size raises the core's message.
  e = outcome("(segment.level-set \"doc.volume\")");
  EXPECT_NE(e.find("init_radius"), std::string::npos) << e;
  ASSERT_EQ(outcome("(let ((d (params.defaults \"segment.level-set\")))"
                    "  (state-set \"r.mode\" (get-attr d \"mode\"))"
                    "  (state-set \"r.iterations\" (get-attr d \"iterations\")))"),
            "");
  EXPECT_EQ(key("r.mode"), "two_phase");
  EXPECT_EQ(key("r.iterations"), "15");
}

// -start: the keys, the labels so far with a count going up beside them, and the result.
TEST_P(LevelSetIntrinsics, TheStartFormPublishesTheLabelsSoFar) {
  const cvc::volume big = ball(app, 48, 15.0);
  app.root()("doc.big").data(boost::any(big));
  // What an earlier run left: each start clears it first. A cooperative run takes its first steps,
  // and shows their labels, before the call returns.
  const auto leave = [&] {
    app.root()("job.live").data(boost::any(std::string("old")));
    app.root()("job.live").value("99");
  };
  const auto fresh = [&] {
    const se::value_t *v = data_value("job.live");
    return key("r.live") == "0" ? true : key("r.live") == "1" && v && volume_of(*v);
  };
  leave();
  cvc::level_set_params p; // the defaults' balls
  p.iterations = 12;
  const cvc::level_set_result want = cvc::level_set_segmentation(app, big, p);
  ASSERT_EQ(outcome("(state-set \"r.pid\" (segment.level-set-start \"doc.big\" "
                    "  (dict \"iterations\" 12) \"job\"))"
                    "(state-set \"r.live\" (state-get \"job.live\"))"),
            "");
  EXPECT_TRUE(fresh()) << key("r.live") << " as the call returns";
  std::vector<std::shared_ptr<const cvc::volume>> seen;
  std::string last = "0";
  ASSERT_TRUE(pump_until([&] {
    if (key("job.live") != last) {
      last = key("job.live");
      const se::value_t *v = data_value("job.live");
      if (v)
        seen.push_back(volume_of(*v));
    }
    return key("job.status").rfind("done", 0) == 0;
  })) << key("job.status");
  EXPECT_EQ(key("job.busy"), "0");
  EXPECT_EQ(key("job.pid"), key("r.pid"));
  // At most every 100 ms and, on a thread, between its chunks, so how many a run shows is the
  // machine's (none when it is over in a chunk; the run below is not); each is a label volume.
  EXPECT_EQ(last, std::to_string(seen.size()));
  for (const auto &l : seen) {
    ASSERT_TRUE(l);
    EXPECT_EQ(l->voxelType(), cvc::UChar);
    EXPECT_EQ(l->XDim(), 48u);
  }
  const se::value_t *r = data_value("job.result");
  ASSERT_NE(r, nullptr);
  const auto labels = volume_of(*se::field(*r, "labels"));
  ASSERT_TRUE(labels);
  EXPECT_TRUE(same_voxels(*labels, want.labels));
  // A cancelled run keeps the labels it showed, and has no result.
  leave();
  ASSERT_EQ(outcome("(state-set \"r.pid\" (segment.level-set-start \"doc.big\" "
                    "  (dict \"iterations\" 5000) \"job\"))"
                    "(state-set \"r.live\" (state-get \"job.live\"))"),
            "");
  EXPECT_TRUE(fresh()) << key("r.live") << " as the call returns";
  ASSERT_TRUE(pump_until([&] { return key("job.live") != "0"; }));
  ASSERT_EQ(outcome("(job.cancel (int (state-get \"r.pid\")))"), "");
  ASSERT_TRUE(pump_until([&] { return key("job.busy") == "0"; }));
  EXPECT_EQ(key("job.status"), "cancelled");
  EXPECT_TRUE(app.root()("job.result").data().empty());
  ASSERT_NE(data_value("job.live"), nullptr);
}

INSTANTIATE_TEST_SUITE_P(Modes, LevelSetIntrinsics,
                         ::testing::Values(cvc::sliced_threading::cooperative,
                                           cvc::sliced_threading::threaded),
                         [](const auto &info) {
                           return info.param == cvc::sliced_threading::cooperative ? "cooperative"
                                                                                   : "threaded";
                         });

// ---- T6: installed on one app alone ---------------------------------------------------------

TEST(LevelSetIntrinsicsApps, InstalledOnOneAppAlone) {
  cvc::app a, b;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } ga{a}, gb{b};
  cvc::install_level_set_intrinsics(a);
  const std::string script =
      "(state-set \"r.mode\" (get-attr (params.defaults \"segment.level-set\") \"mode\"))";
  std::vector<std::string> errors_a, errors_b;
  EXPECT_TRUE(cvc::ariadne::run_init(a, "", script, &errors_a))
      << (errors_a.empty() ? "" : errors_a.front());
  EXPECT_EQ(a.root()("r.mode").value(), "two_phase");
  EXPECT_FALSE(cvc::ariadne::run_init(b, "", script, &errors_b))
      << "an app that did not install it has no segment.level-set";
  EXPECT_TRUE(b.root()("r.mode").value().empty());
}

// ---- the component --------------------------------------------------------------------------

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

fs::path ariadne_dir() { return fs::path(CVC_REPO_DIR) / "src" / "cvc" / "ariadne"; }

bool have_yaml() {
  cvc::app probe;
  return cvc::ariadne::load_string(probe, "meta: { min_libcvc: \"0.0.0\" }\n").ok;
}

TEST(LevelSetComponent, LoadsClean) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  if (!fs::is_regular_file(ariadne_dir() / "components" / "volume" / "level_set.ari"))
    GTEST_SKIP() << "component sources not found under " << ariadne_dir().string();
  cvc::app app;
  cvc::ariadne::register_cvc_uri_handler(app, {ariadne_dir().string()});
  for (const char *args : {"", "\n    args: { data: ct, result: ct_regions, job: tools.ls, title: "
                               "Regions, id: regions }"}) {
    const cvc::ariadne::LoadResult r =
        cvc::ariadne::load_string(app, std::string("meta: { min_libcvc: \"0.0.0\" }\n"
                                                   "import: cvc://components/volume/level_set.ari\n"
                                                   "windows:\n  - include: level_set") +
                                           args + "\n");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.schema_issues.empty()) << r.schema_issues.front().text();
    for (const std::string &w : r.warnings)
      ADD_FAILURE() << w;
    ASSERT_FALSE(r.root.children.empty());
    EXPECT_EQ(r.root.children.front().kind, cvc::ariadne::Kind::Window);
  }
}

// One application over the component: its dataset `ct` (a ball the app made), its window and the
// keys under `<prefix>.ls`.
struct component_app {
  cvc::app app;
  ClickBackend be;
  std::unique_ptr<cvc::ariadne::AppRuntime> art;
  std::optional<cvc::volume> ct;

  component_app(int n, double r, const fs::path &doc) {
    cvc::install_level_set_intrinsics(app);
    ct.emplace(ball(app, n, r));
    const auto shared = std::make_shared<const cvc::volume>(*ct);
    cvc::ariadne::register_data_generator(app, "level_set_test_ball",
                                          [shared](cvc::ariadne::DataDecode &d) {
                                            d.out("volume").value(std::string("volume"));
                                            d.out("volume").data(boost::any(shared));
                                            return std::vector<cvc::archive::file>();
                                          });
    art = std::make_unique<cvc::ariadne::AppRuntime>(app, "ui");
    art->set_backend(be);
    art->add_component_path(ariadne_dir().string());
    for (const std::string &w : art->load(doc.string()))
      ADD_FAILURE() << "load: " << w;
  }
  ~component_app() {
    art.reset();
    cvc::ariadne::clear_action_intrinsics(app);
  }
  std::string at(const std::string &k) { return app.root()("ui." + k).value(); }
  void set(const std::string &k, const std::string &v) { app.root()("ui." + k).value(v); }
  // What a dataset's output holds: through the store, as a scene node reads it.
  std::shared_ptr<const cvc::volume> output(const std::string &dataset, const std::string &item) {
    const std::string store = art->data_store()->resolve("ui.data." + dataset);
    cvc::state *s =
        store.empty() ? nullptr : app.root().findDescendant(store + cvc::state::SEPARATOR + item);
    if (!s)
      return nullptr;
    const boost::any d = s->data();
    const auto *v = boost::any_cast<std::shared_ptr<const cvc::volume>>(&d);
    return v ? *v : nullptr;
  }
  void tick() {
    art->runtime().render();
    art->drain();
  }
};

// The component headless, in two apps at once over different volumes: Run starts the job, on_tick
// puts the labels so far in the app's own dataset as they come and the whole result at the end, and
// each app gets its own.
TEST(LevelSetComponent, RunsInTwoAppsAndPutsTheLabelsAsTheyCome) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path doc =
      fs::path(CVC_REPO_DIR) / "src" / "cvc" / "tests" / "data" / "level_set" / "component.ari";
  if (!fs::is_regular_file(doc))
    GTEST_SKIP() << "test document not found at " << doc.string();
  component_app one(44, 14.0, doc), two(40, 9.0, doc);
  struct watched {
    component_app *a;
    bool clicked = false;
    std::vector<std::shared_ptr<const cvc::volume>> labels = {}; // as the dataset showed them
  } w[2] = {{&one}, {&two}};
  const auto t0 = steady::now();
  while (std::chrono::duration<double>(steady::now() - t0).count() < 240.0) {
    bool all = true;
    for (watched &x : w) {
      component_app &a = *x.a;
      if (!x.clicked && a.output("ct", "volume") && !a.at("ls.params.iterations").empty()) {
        // The window's keys hold the table's defaults, as the op reads them.
        const auto seeded =
            cvc::params_from_state<cvc::level_set_params>(a.app.root()("ui.ls.params"));
        EXPECT_TRUE(seeded.ok()) << seeded.message();
        const cvc::level_set_params defaults;
        cvc::for_each_param<cvc::level_set_params>([&](const auto &f) {
          EXPECT_EQ(seeded.value.*(f.member), defaults.*(f.member))
              << f.name << " = " << a.at(std::string("ls.params.") + f.name);
        });
        a.set("ls.params.iterations", "8");
        if (&x == &w[1]) {
          a.set("ls.params.mode", "multiphase");
          a.set("ls.params.functions", "2");
        }
        a.be.click = "Run";
        x.clicked = true;
      }
      a.tick();
      const auto l = a.output("regions", "labels");
      if (l && (x.labels.empty() || x.labels.back() != l))
        x.labels.push_back(l);
      all = all && !a.at("ls.info.list").empty();
    }
    if (all)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  for (watched &x : w) {
    component_app &a = *x.a;
    SCOPED_TRACE(&x == &w[0] ? "the first app" : "the second app");
    for (const std::string &s : a.art->take_warnings())
      ADD_FAILURE() << "runtime: " << s;
    ASSERT_TRUE(x.clicked);
    ASSERT_EQ(a.at("ls.status").rfind("done", 0), 0u) << a.at("ls.status");
    cvc::level_set_params p;
    p.iterations = 8;
    if (&x == &w[1]) {
      p.mode = cvc::level_set_mode::multiphase;
      p.functions = 2;
    }
    const cvc::level_set_result want = cvc::level_set_segmentation(a.app, *a.ct, p);
    const auto labels = a.output("regions", "labels");
    ASSERT_TRUE(labels);
    EXPECT_TRUE(same_voxels(*labels, want.labels));
    const auto phi = a.output("regions", "phi");
    ASSERT_TRUE(phi);
    EXPECT_TRUE(same_voxels(*phi, want.fields[0]));
    if (want.fields.size() > 1) {
      const auto phi1 = a.output("regions", "phi_1");
      ASSERT_TRUE(phi1);
      EXPECT_TRUE(same_voxels(*phi1, want.fields[1]));
    } else {
      EXPECT_FALSE(a.output("regions", "phi_1"));
    }
    EXPECT_EQ(a.at("ls.info.iterations"), "8");
    EXPECT_EQ(a.at("ls.info.mode"), cvc::to_string(p.mode));
    EXPECT_EQ(a.at("ls.info.changed"), std::to_string(want.changed));
    // A line per phase that holds a voxel.
    std::size_t phases = 0;
    for (std::size_t n = 0; n < want.counts.size(); ++n)
      if (want.counts[n]) {
        ++phases;
        EXPECT_NE(
            a.at("ls.info.list")
                .find(std::to_string(n) + ": " + std::to_string(want.counts[n]) + " voxels ("),
            std::string::npos)
            << a.at("ls.info.list");
      }
    EXPECT_EQ(a.at("ls.info.phases"), std::to_string(phases));
    // A long run shows its labels as they come, and Stop leaves the last.
    const auto until = [&](const std::function<bool()> &f) {
      const auto from = steady::now();
      while (!f()) {
        if (std::chrono::duration<double>(steady::now() - from).count() > 120.0)
          return false;
        a.tick();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      }
      return true;
    };
    a.set("ls.params.iterations", "5000");
    a.be.click = "Run";
    ASSERT_TRUE(until([&] { return a.output("regions", "labels") != labels; }))
        << a.at("ls.status");
    EXPECT_EQ(a.at("ls.busy"), "1") << a.at("ls.status");
    a.be.click = "Stop";
    ASSERT_TRUE(until([&] { return a.at("ls.busy") == "0"; })) << a.at("ls.status");
    EXPECT_EQ(a.at("ls.status"), "cancelled");
    a.tick();
    const auto last = a.output("regions", "labels");
    ASSERT_TRUE(last);
    EXPECT_NE(last, labels);
    EXPECT_EQ(last->XDim(), a.ct->XDim());
    EXPECT_EQ(a.at("ls.info.iterations"), "8") << "the numbers stay the last whole run's";
    // The volume it read is as it was.
    ASSERT_TRUE(a.output("ct", "volume"));
    EXPECT_TRUE(same_voxels(*a.output("ct", "volume"), *a.ct));
  }
}

} // namespace

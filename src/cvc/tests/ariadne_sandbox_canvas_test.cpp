/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A canvas of an application in a process of its own (docs/roadmap/ARIADNE_CANVAS.md section 7,
// CV2's test 8). Nothing new crosses the pipe: its programs write the list in their replica, the
// shell's canvas draws the shell's copy, hit tests it, and runs the handlers in the application's
// process with the event as a value. The gate holds what the list may be: a value past 1 MiB is
// refused, and a shape past a cap is left out by the shell's reader while the application runs on.

#include "temp_path.h"

#include <array>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/canvas.h>
#include <cvc/ariadne/sandbox.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_replica.h>
#include <cvc/core/app.h>
#include <cvc/core/process.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace ca = cvc::ariadne;
namespace se = cvc::state_exec;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

fs::path test_binary() {
  fs::path p = cvc::process::self_path().parent_path() / "ari-sandbox-test";
#if defined(_WIN32)
  p += ".exe";
#endif
  return p;
}

std::string val(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? n->value() : std::string();
}

fs::path write_doc(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories((dir / name).parent_path());
  std::ofstream(dir / name, std::ios::binary) << text;
  return dir / name;
}

// A backend that opens every window and notes what the canvas in them was given, reporting the
// pointer event it is handed once.
struct PlanBackend : ca::Backend {
  std::vector<std::string> names; // the last canvas's shapes, in drawing order
  std::size_t canvases = 0;
  std::optional<ca::CanvasEvent> report;
  ca::Capabilities capabilities() const override {
    ca::Capabilities c;
    c.windows = true;
    c.menubar = true;
    return c;
  }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return true; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const ca::Size &, float, bool *) override {
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const ca::Layout &, const char *) override { return false; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  void separator() override {}
  bool button(const char *) override { return false; }
  bool menu_item_action(const char *) override { return false; }
  ca::BoolEdit menu_item_toggle(const char *, bool current) override {
    return {false, false, current};
  }
  ca::BoolEdit checkbox(const char *, bool current) override { return {false, false, current}; }
  ca::IntEdit slider_int(const char *, const char *, int current, int, int) override {
    return {false, false, current};
  }
  ca::DoubleEdit slider_double(const char *, const char *, double current, double, double,
                               const char *) override {
    return {false, false, current};
  }
  ca::IndexEdit combo(const char *, int current, const std::vector<std::string> &) override {
    return {false, false, current};
  }
  ca::StringEdit input_text(const char *, const char *, const std::string &current, bool) override {
    ca::StringEdit e;
    e.value = current;
    return e;
  }
  ca::CanvasEvent canvas(const char *, const ca::CanvasSpec &spec) override {
    ++canvases;
    names.clear();
    if (spec.geo)
      for (int i : spec.geo->order)
        names.push_back(spec.geo->shapes[i].name);
    if (!report)
      return {};
    ca::CanvasEvent e = *report;
    report.reset();
    return e;
  }
};

const char *const kShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    processes: { bind: settings.processes }
)";

// ARIADNE_CANVAS.md 5.2 a main window 200 x 200, the pointer in the same units, and the shapes of
// the canvas draw_main_window was last given.
struct MainPlanBackend : PlanBackend {
  std::vector<std::string> main_names;
  std::size_t main_canvases = 0;
  ca::Capabilities capabilities() const override {
    ca::Capabilities c = PlanBackend::capabilities();
    c.color = true; // a canvas is drawn where there is colour
    return c;
  }
  std::array<float, 4> main_window_area() const override { return {200.0f, 200.0f, 1.0f, 1.0f}; }
  // §8.4 the tooltip the main canvas gave at the pointer, with its options.
  std::string tip;
  std::optional<ca::TooltipOptions> tip_options;
  void set_main_window_tooltip(const char *text, const ca::TooltipOptions *o) override {
    tip = text ? text : "";
    tip_options.reset();
    if (o)
      tip_options = *o;
  }
  void draw_main_window(const ca::MainWindowDraw &mw) override {
    if (!mw.canvas)
      return;
    ++main_canvases;
    main_names.clear();
    if (mw.canvas->geo)
      for (int i : mw.canvas->geo->order)
        main_names.push_back(mw.canvas->geo->shapes[i].name);
  }
};

// A shell with a front: key whose apps: slot runs the desk in a process of its own.
const char *const kFrontShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
front: front
main_window: { show: color }
root:
  - mounts: apps
    processes: { bind: settings.processes }
)";

// The desk: its list written by its program in its process, shown by its main_window: while it is
// in front, view [0, 0, 100, 100] in 200 x 200 px. A click writes what the event named.
const char *const kDesk = R"(meta: { name: Desk, min_libcvc: "0.0.0" }
init: |
  (begin
    (state-set "desk.shapes.a.kind" "rect") (state-set "desk.shapes.a.x" "10")
    (state-set "desk.shapes.a.y" "10") (state-set "desk.shapes.a.w" "20")
    (state-set "desk.shapes.a.h" "20")
    (state-set "ran" 1))
main_window:
  show: canvas
  canvas:
    bind: desk
    view: [0, 0, 100, 100]
    fit: fill
    pick: desk.selected
    on_click: |
      (state-set "clicked" (str-concat (get-attr event "shape") ":" (str (get-attr event "cx"))))
root:
  - text: desk
)";

// Its list: a room's floor `a` and a group `g` holding `b`, which its tick slides by the group's
// one translate a frame. A click writes what the event named and moves `a`.
const char *const kPlan = R"(meta: { name: Plan, min_libcvc: "0.0.0" }
state: { ticks: 0 }
init: |
  (begin
    (state-set "plan.shapes.a.kind" "rect") (state-set "plan.shapes.a.x" "10")
    (state-set "plan.shapes.a.y" "10") (state-set "plan.shapes.a.w" "20")
    (state-set "plan.shapes.a.h" "20")
    (state-set "plan.shapes.g.kind" "group") (state-set "plan.shapes.g.translate" "0,0")
    (state-set "plan.shapes.b.kind" "rect") (state-set "plan.shapes.b.parent" "g")
    (state-set "plan.shapes.b.x" "60") (state-set "plan.shapes.b.y" "60")
    (state-set "plan.shapes.b.w" "10") (state-set "plan.shapes.b.h" "10")
    (state-set "ran" 1))
on_tick: |
  (begin
    (state-set "ticks" (+ (int (state-get "ticks")) 1))
    (state-set "plan.shapes.g.translate" (str-concat (str (% (int (state-get "ticks")) 20)) ",0")))
root:
  - window: Plan
    id: main
    children:
      - canvas: Plan
        bind: plan
        size: [200, 200]
        view: [0, 0, 100, 100]
        pick: plan.selected
        on_click: |
          (begin
            (state-set "clicked" (str-concat (get-attr event "shape") ":"
                                             (str (length (get-attr event "parents"))) ":"
                                             (str (get-attr event "cx"))))
            (state-set "plan.shapes.a.x" "40"))
)";

// A shell whose apps: slot runs the plan in a process of its own.
struct Shell {
  fs::path dir;
  cvc::app app;
  PlanBackend be;
  std::unique_ptr<ca::AppRuntime> art;
  const std::string sub = "ui.shell.includes.plan";
  explicit Shell(const fs::path &d) : dir(d) {
    art = std::make_unique<ca::AppRuntime>(app, "ui.shell");
    art->set_backend(be);
    ca::SandboxOptions o;
    o.binary = test_binary();
    art->runtime().set_sandbox_options(o);
    cvc::state &t = cvc::state::instance(app);
    t("ui.shell.settings.processes.own").value("1");
    t("ariadne.limits.action_max_time").value(30.0);
    // Room for a program that makes a 2 MiB text (the gate's test, not the action's cap).
    t("ariadne.limits.action_max_memory").value(std::to_string(64 << 20));
  }
  ~Shell() { art.reset(); }
  ca::Runtime &rt() { return art->runtime(); }
  void frame() {
    rt().render();
    art->drain();
  }
  template <class Pred> bool pump_until(Pred pred, int ms = 60000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
      frame();
      if (pred())
        return true;
      std::this_thread::sleep_for(2ms);
    }
    return pred();
  }
  std::string status() { return val(app, "ui.shell.apps.plan.status"); }
  std::string error() { return val(app, "ui.shell.apps.plan.error"); }
  bool open() {
    art->load(write_doc(dir, "shell.ari", kShell).string());
    const fs::path p = write_doc(dir, "apps/plan.ari", kPlan);
    cvc::state::instance(app)("ui.shell.apps.plan.uri").value(p.generic_string());
    return pump_until([&] { return status() == "open" && val(app, sub + ".ran") == "1"; });
  }
  // Runs `program` in the application, to its end: "" or how it failed.
  std::string run(const std::string &program, int ms = 60000) {
    bool ended = false;
    std::string how = "unset";
    if (!rt().run_program_in_mount("plan", program, [&](const std::string &h) {
          ended = true;
          how = h;
        }))
      return "not running";
    if (!pump_until([&] { return ended; }, ms))
      return "timed out";
    return how;
  }
  // The shell's own processes under the application's scope.
  std::size_t shell_processes_in_app() {
    std::size_t n = 0;
    for (const se::process_info &p : app.exec_scheduler().list_processes())
      n += !se::is_finished(p.status) && p.scope.find("includes.plan") != std::string::npos ? 1 : 0;
    return n;
  }
};

struct SandboxCanvas : ::testing::Test {
  fs::path dir;
  void SetUp() override {
    dir = cvc_test::own_temp_path(
        "ari_sandbox_canvas_" +
        std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    fs::remove_all(dir);
    fs::create_directories(dir);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

bool has(const std::vector<std::string> &v, const std::string &name) {
  for (const std::string &s : v)
    if (s == name)
      return true;
  return false;
}

} // namespace

// Its program writes the list in its process; the shell's canvas draws the shell's copy. A click
// is hit tested here and its handler runs there, with the event as a value (its parents a list),
// and the shape it moved is drawn so on a later frame.
TEST_F(SandboxCanvas, ItsListIsDrawnHereAndItsClickRunsThere) {
  Shell s(dir);
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  ASSERT_TRUE(s.rt().sandbox_process(s.sub));
  ASSERT_TRUE(s.pump_until([&] { return has(s.be.names, "a") && has(s.be.names, "b"); }))
      << s.be.canvases << " canvases drawn";
  EXPECT_EQ(s.shell_processes_in_app(), 0u) << "its programs are not the shell's";
  ca::CanvasEvent e;
  e.hovered = e.clicked = true;
  e.x = e.y = 40.0f; // (20, 20) in its units: inside a
  e.button = 1;
  s.be.report = e;
  ASSERT_TRUE(s.pump_until([&] { return val(s.app, s.sub + ".clicked").size() > 0; }))
      << "its on_click ran";
  EXPECT_EQ(val(s.app, s.sub + ".clicked").substr(0, 4), "a:0:");
  EXPECT_DOUBLE_EQ(std::stod(val(s.app, s.sub + ".clicked").substr(4)), 20.0);
  EXPECT_EQ(val(s.app, s.sub + ".plan.selected"), "a") << "pick: is the shell's write";
  EXPECT_TRUE(s.pump_until([&] { return val(s.app, s.sub + ".plan.shapes.a.x") == "40"; }));
  const ca::SandboxReplica *r = s.rt().sandbox_replica(s.sub);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;
  EXPECT_EQ(s.status(), "open");
}

// One group translate a frame animates its members within the gate's 2000 writes a frame: no
// backlog builds and nothing is refused.
TEST_F(SandboxCanvas, AGroupsTranslateAFrameStaysWithinTheGate) {
  Shell s(dir);
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  const ca::SandboxReplica *r = s.rt().sandbox_replica(s.sub);
  ASSERT_TRUE(r);
  ASSERT_TRUE(s.pump_until([&] { return std::stoi("0" + val(s.app, s.sub + ".ticks")) >= 30; }));
  EXPECT_LE(r->stats().backlog, ca::kSandboxApplyPerFrame);
  EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;
  EXPECT_FALSE(val(s.app, s.sub + ".plan.shapes.g.translate").empty());
  EXPECT_EQ(s.status(), "open");
}

// A `points` past 1 MiB is refused by the gate: the shell's copy keeps the shape's last value. A
// shape past a cap (more than 16384 points) is left out by the shell's reader, the others drawn,
// and the application runs on.
TEST_F(SandboxCanvas, TheGateAndTheCapsHoldAndItRunsOn) {
  Shell s(dir);
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  EXPECT_EQ(s.run(R"((begin (state-set "plan.shapes.p.kind" "polyline")
                             (state-set "plan.shapes.p.points" "0,0 10,10")))"),
            "");
  ASSERT_TRUE(s.pump_until([&] { return has(s.be.names, "p"); }));
  // 16 bytes, then 16 times, four times: 1 MiB; twice: 2 MiB.
  EXPECT_EQ(s.run(R"((let ((a "1,1 2,2 3,3 4,4 "))
  (let ((b (str-concat a a a a a a a a a a a a a a a a)))
    (let ((c (str-concat b b b b b b b b b b b b b b b b)))
      (let ((d (str-concat c c c c c c c c c c c c c c c c)))
        (let ((e (str-concat d d d d d d d d d d d d d d d d)))
          (state-set "plan.shapes.p.points" (str-concat e e))))))))"),
            "");
  const ca::SandboxReplica *r = s.rt().sandbox_replica(s.sub);
  ASSERT_TRUE(r);
  EXPECT_TRUE(s.pump_until([&] { return r->stats().refused > 0; })) << "the 2 MiB value";
  EXPECT_EQ(val(s.app, s.sub + ".plan.shapes.p.points"), "0,0 10,10");
  // 4 points of 16 bytes, 16 times, 16 times, 16 times, and one more: 16385 points, 64 KiB.
  EXPECT_EQ(s.run(R"((let ((a "1,1 2,2 3,3 4,4 "))
  (let ((b (str-concat a a a a a a a a a a a a a a a a)))
    (let ((c (str-concat b b b b b b b b b b b b b b b b)))
      (let ((d (str-concat c c c c c c c c c c c c c c c c)))
        (begin (state-set "plan.shapes.q.kind" "polyline")
               (state-set "plan.shapes.q.points" (str-concat d "5,5"))))))))"),
            "");
  ASSERT_TRUE(s.pump_until([&] {
    return val(s.app, s.sub + ".plan.shapes.q.points").size() > 65536 && has(s.be.names, "a");
  }));
  for (int i = 0; i < 5; ++i)
    s.frame();
  EXPECT_FALSE(has(s.be.names, "q")) << "past the cap: left out";
  EXPECT_TRUE(has(s.be.names, "a"));
  EXPECT_TRUE(has(s.be.names, "p"));
  EXPECT_EQ(s.status(), "open");
}

// A shell with a front: key (kFrontShell) whose desk runs in a process of its own.
struct FrontDesk {
  cvc::app app;
  MainPlanBackend be;
  ca::AppRuntime art{app, "ui.shell"};
  const std::string sub = "ui.shell.includes.desk";
  FrontDesk() {
    art.set_backend(be);
    ca::SandboxOptions o;
    o.binary = test_binary();
    art.runtime().set_sandbox_options(o);
    cvc::state &t = cvc::state::instance(app);
    t("ui.shell.settings.processes.own").value("1");
    t("ariadne.limits.action_max_time").value(30.0);
  }
  template <class Pred> bool pump_until(Pred pred) {
    const auto end = std::chrono::steady_clock::now() + 60s;
    while (std::chrono::steady_clock::now() < end) {
      art.runtime().render();
      art.drain();
      if (pred())
        return true;
      std::this_thread::sleep_for(2ms);
    }
    return pred();
  }
  // The shell and `doc` as its desk: "" once the desk is open with its init run, else its slot's
  // status and error.
  std::string open(const fs::path &dir, const std::string &doc) {
    art.load(write_doc(dir, "shell.ari", kFrontShell).string());
    cvc::state::instance(app)("ui.shell.apps.desk.uri")
        .value(write_doc(dir, "apps/desk.ari", doc).generic_string());
    if (pump_until([&] {
          return val(app, "ui.shell.apps.desk.status") == "open" && val(app, sub + ".ran") == "1";
        }))
      return std::string();
    return val(app, "ui.shell.apps.desk.status") + ": " + val(app, "ui.shell.apps.desk.error");
  }
};

// ARIADNE_CANVAS.md 5.2 the same with a main canvas: the application in a process of its own goes
// in front (the shell's front: names it), its canvas is drawn from the shell's copy of its list,
// and a click over no window is hit tested here and runs its on_click: there.
TEST_F(SandboxCanvas, ItsMainCanvasInFrontIsDrawnHereAndItsClickRunsThere) {
  FrontDesk f;
  cvc::app &app = f.app;
  MainPlanBackend &be = f.be;
  ca::AppRuntime &art = f.art;
  const std::string &sub = f.sub;
  const auto pump_until = [&](auto pred) { return f.pump_until(pred); };
  ASSERT_EQ(f.open(dir, kDesk), "");
  ASSERT_TRUE(art.runtime().sandbox_process(sub));

  cvc::state::instance(app)("ui.shell.front").value("desk"); // the shell puts it in front
  ASSERT_TRUE(pump_until([&] { return be.main_names.size() == 1 && be.main_names[0] == "a"; }))
      << be.main_canvases << " main canvases drawn";
  EXPECT_EQ(val(app, "ui.shell.front"), "desk") << "a canvas can be in front without gl.scene";
  EXPECT_EQ(val(app, "ui.shell.ariadne.main_window.shows"), "front");

  ca::InputEvent e;
  e.x = e.y = 40.0f; // (20, 20) in its units: inside a
  e.button = 1;
  e.clicks = 1;
  for (const ca::InputEvent::Kind k :
       {ca::InputEvent::Kind::MouseMove, ca::InputEvent::Kind::MouseButtonDown,
        ca::InputEvent::Kind::MouseButtonUp}) {
    e.kind = k;
    art.runtime().post_input(e);
  }
  ASSERT_TRUE(pump_until([&] { return !val(app, sub + ".clicked").empty(); }))
      << "its on_click ran";
  EXPECT_EQ(val(app, sub + ".clicked").substr(0, 2), "a:");
  EXPECT_DOUBLE_EQ(std::stod(val(app, sub + ".clicked").substr(2)), 20.0);
  EXPECT_EQ(val(app, sub + ".desk.selected"), "a") << "pick: is the shell's write";
  const ca::SandboxReplica *r = art.runtime().sandbox_replica(sub);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;
}

// Its pictures' load state is its own, as in process: the shell fetches them and writes the state
// under its scope, where its process reads it.
TEST_F(SandboxCanvas, ItsMainCanvasPicturesLoadStateReachesItsProcess) {
  std::string doc = kDesk;
  const std::size_t at = doc.find("(state-set \"ran\" 1)");
  ASSERT_NE(at, std::string::npos);
  doc.insert(at,
             "(state-set \"desk.shapes.p.kind\" \"image\") (state-set \"desk.shapes.p.w\" \"9\")\n"
             "    (state-set \"desk.shapes.p.h\" \"9\")\n"
             "    (state-set \"desk.shapes.p.src\" \"file://no_such.png\")\n    ");
  FrontDesk f;
  ASSERT_EQ(f.open(dir, doc), "");
  ASSERT_TRUE(f.art.runtime().sandbox_process(f.sub));
  cvc::state::instance(f.app)("ui.shell.front").value("desk");
  const std::string own = f.sub + ".ariadne.main_window.";
  EXPECT_TRUE(f.pump_until([&] { return val(f.app, own + "status") == "failed"; }))
      << "its status: " << val(f.app, own + "status");
  EXPECT_FALSE(val(f.app, own + "error").empty()) << "why it failed";
  EXPECT_NE(val(f.app, "ui.shell.ariadne.main_window.status"), "failed") << "not the shell's";

  bool ended = false;
  std::string how = "unset";
  ASSERT_TRUE(f.art.runtime().run_program_in_mount(
      "desk", "(state-set \"seen\" (state-get \"ariadne.main_window.status\"))",
      [&](const std::string &h) {
        ended = true;
        how = h;
      }));
  ASSERT_TRUE(f.pump_until([&] { return ended; }));
  EXPECT_EQ(how, "");
  EXPECT_TRUE(f.pump_until([&] { return val(f.app, f.sub + ".seen") == "failed"; }))
      << "its process read: " << val(f.app, f.sub + ".seen");
}

// §8.4 its main canvas's tooltip: as one in process, read here in its scope: its shape's tip, a
// colour and a picture named by its own keys, which its program wrote in its process, reach the
// shell's backend with the text, at the pointer.
TEST_F(SandboxCanvas, ItsMainCanvasTooltipComesWithItsOptions) {
  std::string doc = kDesk;
  const std::size_t at = doc.find("(state-set \"ran\" 1)");
  ASSERT_NE(at, std::string::npos);
  doc.insert(at,
             "(state-set \"desk.shapes.a.tip\" \"the floor\") (state-set \"tip_bg\" \"#204060\")\n"
             "    (state-set \"tip_pic\" \"tip_photo\")\n    ");
  const std::string pick = "    pick: desk.selected\n";
  const std::size_t pk = doc.find(pick);
  ASSERT_NE(pk, std::string::npos);
  doc.insert(pk + pick.size(), "    tooltip:\n"
                               "      text: \"{shape}: {tip}\"\n"
                               "      padding: [12, 3]\n"
                               "      background: { bind: tip_bg }\n"
                               "      image: { bind: tip_pic }\n");
  FrontDesk f;
  ASSERT_EQ(f.open(dir, doc), "");
  ASSERT_TRUE(f.art.runtime().sandbox_process(f.sub));
  cvc::state::instance(f.app)("ui.shell.front").value("desk");
  ASSERT_TRUE(f.pump_until([&] { return f.be.main_names.size() == 1; }))
      << f.be.main_canvases << " main canvases drawn";
  ca::InputEvent e;
  e.kind = ca::InputEvent::Kind::MouseMove;
  e.x = e.y = 40.0f; // (20, 20) in its units: inside a
  f.art.runtime().post_input(e);
  ASSERT_TRUE(f.pump_until([&] { return f.be.tip == "a: the floor" && f.be.tip_options; }))
      << "the tooltip: " << f.be.tip;
  const ca::TooltipOptions &o = *f.be.tip_options;
  EXPECT_FLOAT_EQ(o.pad_x, 12.0f);
  EXPECT_FLOAT_EQ(o.pad_y, 3.0f);
  ASSERT_TRUE(o.background.set) << "its colour, read from its key";
  EXPECT_NEAR(o.background.rgb[0], 0x20 / 255.0f, 1e-3);
  EXPECT_NEAR(o.background.rgb[2], 0x60 / 255.0f, 1e-3);
  EXPECT_EQ(o.image, "tip_photo") << "its picture, named by its key";
}

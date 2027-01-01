/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The arena of an application in a process of its own (docs/roadmap/ARIADNE_CANVAS_CV10.md 10.3,
// BK3b's test 9). Its game is played in that process, a frame for each of the shell's drains and
// as long as the shell says it was, by the class that plays one here: after the same frames it is
// at the same picture. The shell sees only what it writes, through the gate, and sends it the keys
// as any application of its gets them.

#include "temp_path.h"

#include <algorithm>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/arena.h>
#include <cvc/ariadne/arena_host.h>
#include <cvc/ariadne/arena_spec.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/canvas.h>
#include <cvc/ariadne/input.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/sandbox.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_replica.h>
#include <cvc/core/app.h>
#include <cvc/core/process.h>
#include <cvc/core/text.h> // read_number
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h> // value_t, make_dict
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace ca = cvc::ariadne;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

constexpr double kFrame = 1.0 / 60.0;
// Level 1 of the generator's default seed (arena_levels_test.cpp pins its rows).
const char *const kLevel1 = "6eba073629c378b2d14bbe79e03a996a869ced28081738c517a63f0df7f3b5a7";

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

// The numbers of a list a canvas reads: "x,y,x,y".
std::vector<double> numbers(const std::string &text) {
  std::vector<double> out;
  std::string_view rest(text);
  while (!rest.empty()) {
    double v = 0.0;
    const std::size_t n = cvc::text::read_number(rest, v);
    if (n > 0)
      out.push_back(v);
    rest.remove_prefix(n > 0 ? n : 1);
  }
  return out;
}

// Eight rows of twelve cells: a brick of the kind `brick` in the first, and nothing else.
std::string rows(char brick) {
  std::string out = brick + std::string(11, '.');
  for (int i = 0; i < 7; ++i)
    out += "," + std::string(12, '.');
  return out;
}

// The digest of the level those rows are.
std::string digest_of(const std::string &text) {
  std::vector<std::string_view> each;
  for (std::size_t from = 0; from < text.size(); from += 13)
    each.push_back(std::string_view(text).substr(from, 12));
  ca::arena::level level;
  std::string why;
  EXPECT_TRUE(ca::arena::parse_level_rows(each, level, &why)) << why;
  return level.digest;
}

// A backend that opens every window and notes which shapes the canvas in them drew. It picks the
// menu's toggle whose label is `toggle`.
struct BoardBackend : ca::Backend {
  std::string toggle;
  std::vector<std::string> names; // the last canvas's, in drawing order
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
  ca::BoolEdit menu_item_toggle(const char *label, bool current) override {
    const bool hit = !toggle.empty() && toggle == label;
    return {hit, hit, hit != current};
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
    names.clear();
    if (spec.geo)
      for (int i : spec.geo->order)
        names.push_back(spec.geo->shapes[i].name);
    return {};
  }
};

const char *const kShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    grants: [delegate.keys]
    processes: { bind: settings.processes }
)";

// Four bots and quick balls, launched after a quarter of a second: they reach level 1's bricks
// within 1.4 s of the start, and the lowest rows break at one hit.
const char *const kBots = R"(requires: [arena]
arena:
  kind: bricks@1
  bots: [1, 2, 3, 4]
  rules: { ball_speed: 18, autolaunch_s: 0.25 }
  draw: { bind: board }
)";
// The user alone, whose ball leaves the paddle only when launched.
const char *const kPlayer = R"(requires: [arena, delegate.keys]
arena:
  kind: bricks@1
  rules: { autolaunch_s: 0 }
  draw: { bind: board }
)";

// The rest of either document: what the game draws on, and the window it is in.
const char *const kBoard = R"(meta: { name: Game, min_libcvc: "0.0.0" }
state:
  board:
    shapes:
      lane1: { kind: rect, x: 0, y: 1, w: 24, h: 1 }
      lane2: { kind: rect, x: 0, y: 3, w: 24, h: 1 }
      lane3: { kind: rect, x: 0, y: 5, w: 24, h: 1 }
      lane4: { kind: rect, x: 0, y: 7, w: 24, h: 1 }
      bricks: { kind: sprites }
      paddles: { kind: sprites }
      goalie: { kind: sprites }
      balls: { kind: sprites }
      tag1: { kind: text, x: 1, y: 1 }
      tag2: { kind: text, x: 1, y: 3 }
      tag3: { kind: text, x: 1, y: 5 }
      tag4: { kind: text, x: 1, y: 7 }
      score: { kind: text, x: 1, y: 30 }
      lives: { kind: text, x: 12, y: 30 }
      level: { kind: text, x: 20, y: 30 }
      banner: { kind: text, x: 12, y: 16 }
root:
  - window: Game
    id: main
    children:
      - canvas: Board
        bind: board
        size: [240, 320]
        view: [0, 0, 24, 32]
)";

// Bots on a hand-made level: a one-hit brick as its state: seeds it, a two-hit one as its init:
// leaves it. init: waits until `go` is there, then writes `pads` other leaves, and the level last.
std::string levels_doc(int pads) {
  return R"(meta: { name: Levels, min_libcvc: "0.0.0" }
requires: [arena]
arena:
  kind: bricks@1
  bots: [1, 2, 3, 4]
  levels: { rows: mine }
  draw: { bind: board }
state:
  mine.1.rows: ")" +
         rows('1') + R"("
init: |
  (state-set "waits" 1)
  (while (is-null (state-get "go")) (await #f))
  (set i 0)
  (while (< i )" +
         std::to_string(pads) + R"()
    (state-set (str-concat "pad." (str i)) i)
    (set i (+ i 1)))
  (state-set "mine.1.rows" ")" +
         rows('2') + R"(")
root:
  - window: Levels
    id: main
    children:
      - text: playing
)";
}

// Bots, and in a window that can be closed a component with a game and an init: of its own.
const char *const kOuter = R"(meta: { name: Outer, min_libcvc: "0.0.0" }
requires: [arena]
arena: { kind: bricks@1, bots: [1, 2, 3, 4], draw: { bind: board } }
root:
  - window: Outer
    id: main
    children:
      - text: playing
  - window: Side
    id: side
    closable: true
    children:
      - load: ./mini.ari
        as: mini
)";
const char *const kMini = R"(meta: { name: Mini, min_libcvc: "0.0.0" }
arena: { kind: bricks@1, bots: [1, 2, 3, 4], draw: { bind: game } }
init: |
  (state-set "waits" 1)
  (while (is-null (state-get "go")) (await #f))
  (state-set "ready" 1)
root:
  - text: playing
)";

// A shell whose apps: slot runs the game in a process of its own. No time passes for the game but
// what frames() gives it, however many drains the process takes to open or to answer.
struct Shell {
  fs::path dir;
  cvc::app app;
  BoardBackend be;
  std::unique_ptr<ca::AppRuntime> art;
  const std::string sub = "ui.shell.includes.game";
  int marks = 0;
  explicit Shell(const fs::path &d) : dir(d) {
    art = std::make_unique<ca::AppRuntime>(app, "ui.shell");
    art->set_backend(be);
    art->set_frame_step(0.0);
    ca::SandboxOptions o;
    o.binary = test_binary();
    art->runtime().set_sandbox_options(o);
    cvc::state &t = cvc::state::instance(app);
    t("ui.shell.settings.processes.own").value("1");
    t("ariadne.limits.action_max_time").value(30.0);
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
  std::string status() { return val(app, "ui.shell.apps.game.status"); }
  std::string error() { return val(app, "ui.shell.apps.game.error"); }
  // `key` of the application's state, as the shell has it.
  std::string at(const std::string &key) { return val(app, sub + "." + key); }
  void put(const std::string &key, const std::string &value) {
    cvc::state::instance(app)(sub + "." + key).value(value);
  }
  void start(const std::string &doc) {
    art->load(write_doc(dir, "shell.ari", kShell).string());
    const fs::path p = write_doc(dir, "apps/game.ari", doc);
    cvc::state::instance(app)("ui.shell.apps.game.uri").value(p.generic_string());
  }
  // Whether the game at `key`'s first picture came: the application's own, or a load:'s.
  bool played(const std::string &key = std::string()) {
    return pump_until([&] { return !at(key + "arena.status.digest").empty(); });
  }
  // Until the game's first picture is here.
  bool open(const char *arena) {
    start(std::string(arena) + kBoard);
    return pump_until([&] { return status() == "open" && !at("arena.status.digest").empty(); });
  }
  // The run of the document at `scope` by the shell's count (SceneMount::serial): 0, not begun.
  std::uint64_t run_of(const std::string &scope) {
    std::vector<ca::Runtime::SceneMount> mounts;
    if (rt().scene_mounts(mounts))
      for (const ca::Runtime::SceneMount &m : mounts)
        if (m.scope == scope)
          return m.serial;
    return 0;
  }
  // Opens levels_doc and lets its init: end, with more writes than a drain applies: the shell has
  // been told that it ended, and the last write, the level, still waits. Says what went otherwise.
  static constexpr int kPads = 3000; // kSandboxApplyPerFrame and half as many again
  testing::AssertionResult end_init_with_writes_left() {
    using clock = std::chrono::steady_clock;
    const auto no = [&](const std::string &what) {
      return testing::AssertionFailure() << what << " (" << status() << ") " << error();
    };
    start(levels_doc(kPads));
    if (!pump_until([&] { return at("waits") == "1"; }))
      return no("init: did not start");
    const auto here = [&]() -> std::uint64_t { // its writes that came: applied, or waiting
      const ca::SandboxReplica *const r = rt().sandbox_replica(sub);
      const ca::SandboxReplicaStats s = r ? r->stats() : ca::SandboxReplicaStats();
      return s.applied + s.backlog;
    };
    // A program of the scope starts there once init: has ended: when what it writes is here, so is
    // the word of that end, sent before.
    if (!rt().run_program_in_mount("game", "(state-set \"after\" 1)", nullptr))
      return no("it runs no program");
    const std::uint64_t before = here(), all = before + kPads + 2;
    put("go", "1");
    frame();
    clock::time_point since = clock::now();
    for (const clock::time_point end = since + 60s; here() < all;) { // and no drain meanwhile
      if (clock::now() >= end)
        return no("only " + std::to_string(here() - before) + " of its writes came");
      if (here() == before && clock::now() - since > 2s) { // `go` came after the tick
        frame();
        since = clock::now();
      }
      std::this_thread::sleep_for(2ms);
    }
    frame();
    if (status() != "open")
      return no("its end was not heard of");
    if (at("mine.1.rows") != rows('1'))
      return no("the drain applied all it wrote");
    return testing::AssertionSuccess();
  }
  // `n` drains of a sixtieth of a second, each a frame of the game.
  void frames(int n) {
    art->set_frame_step(kFrame);
    for (int i = 0; i < n; ++i)
      frame();
    art->set_frame_step(0.0);
  }
  // Until all that the frames so far wrote is here: a program started after them writes last, and
  // the pipe and the gate keep the order.
  bool settle() {
    const std::string mark = std::to_string(++marks);
    std::string how = "unset";
    return rt().run_program_in_mount("game", "(state-set \"mark\" " + mark + ")",
                                     [&how](const std::string &h) { how = h; }) &&
           pump_until([&] { return how != "unset" && at("mark") == mark; }) && how.empty();
  }
  void key(ca::InputEvent::Kind kind, const char *name) {
    ca::InputEvent e;
    e.kind = kind;
    e.key = name;
    rt().post_input(e);
  }
  // Gives the application the user's keys, and waits until its game takes them.
  bool focus() {
    rt().post_focus_gained();
    bool ended = false;
    art->run_program("(app-focus \"game\")", [&ended](const std::string &) { ended = true; });
    return pump_until([&] { return ended && at("ariadne.input.on") == "1"; });
  }
};

struct SandboxArenaProcess : ::testing::Test {
  fs::path dir;
  void SetUp() override {
    dir = cvc_test::own_temp_path(
        "ari_sandbox_arena_" +
        std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    fs::remove_all(dir);
    fs::create_directories(dir);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

} // namespace

// Six seconds of four bots: the game its process played is, leaf for leaf, the one played here
// with the same frames. The replica's gate refused none of its writes, and the canvas drew them.
TEST_F(SandboxArenaProcess, ItsGameIsTheOnePlayedInProcess) {
  constexpr int kFrames = 360;
  Shell s(dir);
  ASSERT_TRUE(s.open(kBots)) << s.status() << ": " << s.error();
  ASSERT_TRUE(s.rt().sandbox_process(s.sub));
  EXPECT_EQ(s.art->arena(s.sub), nullptr) << "none is played in the shell";
  EXPECT_EQ(s.at("arena.status.digest"), kLevel1);
  const std::string whole = s.at("board.shapes.bricks.alphas");
  s.frames(kFrames);
  ASSERT_TRUE(s.settle()) << s.status() << ": " << s.error();

  cvc::app here;
  const ca::LoadResult doc = ca::load_string(here, std::string(kBots) + kBoard);
  ASSERT_TRUE(doc.root.arena);
  ca::arena_host::options opt;
  opt.scope = s.sub;
  std::string why;
  const std::unique_ptr<ca::arena_host> twin =
      ca::arena_host::make(here, doc.root.arena, std::move(opt), &why);
  ASSERT_TRUE(twin) << why;
  twin->frame(0.0);
  for (int i = 0; i < kFrames; ++i)
    twin->frame(kFrame);
  twin->frame(0.0);

  std::map<std::string, std::string> want, got;
  for (const char *part : {".board", ".arena"}) {
    cvc::state *const n = cvc::state::instance(here).findDescendant(s.sub + part);
    ASSERT_TRUE(n) << part;
    n->traverse([&](std::string path) {
      want[path] = val(here, path);
      got[path] = val(s.app, path);
    });
  }
  EXPECT_EQ(got, want);
  ASSERT_TRUE(twin->game());
  std::uint32_t broken = 0;
  for (const ca::arena::seat &t : twin->game()->state().seats)
    broken += t.bricks;
  EXPECT_GE(broken, 1u);
  const std::string left = s.at("board.shapes.bricks.alphas");
  EXPECT_LT(std::count(left.begin(), left.end(), '1'), std::count(whole.begin(), whole.end(), '1'))
      << "bricks are gone from the shell's canvas";

  const ca::SandboxReplica *const r = s.rt().sandbox_replica(s.sub);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;
  EXPECT_EQ(s.status(), "open");
  s.frame();
  for (const char *name : {"bricks", "paddles", "goalie", "balls", "score"})
    EXPECT_EQ(std::count(s.be.names.begin(), s.be.names.end(), name), 1) << name;
}

// The user sits at the goalie's paddle, and the keys posted to the shell are its in the process:
// A held moves it left at its speed, let go it stands still, and Space launches the ball.
TEST_F(SandboxArenaProcess, TheUsersKeysMoveThePaddleThere) {
  using Kind = ca::InputEvent::Kind;
  Shell s(dir);
  ASSERT_TRUE(s.open(kPlayer)) << s.status() << ": " << s.error();
  ASSERT_TRUE(s.rt().sandbox_process(s.sub));
  ASSERT_TRUE(s.focus());
  s.frames(90); // past the second it counts down when it takes the keys only now
  ASSERT_TRUE(s.settle()) << s.status() << ": " << s.error();
  ASSERT_EQ(s.at("arena.status.phase"), "play");
  ASSERT_EQ(s.at("arena.status.seats.s4"), "you");
  const std::string paddle = "board.shapes.goalie.at", ball = "board.shapes.balls.at";
  std::vector<double> at = numbers(s.at(paddle));
  ASSERT_EQ(at.size(), 2u) << s.at(paddle);
  EXPECT_NEAR(at[0], 12.0, 1e-6) << "the middle";

  s.key(Kind::KeyDown, "A");
  s.frames(30);
  s.key(Kind::KeyUp, "A");
  s.frames(3);
  ASSERT_TRUE(s.settle());
  const std::string moved = s.at(paddle);
  at = numbers(moved);
  ASSERT_EQ(at.size(), 2u) << moved;
  EXPECT_LT(at[0], 6.0) << "half a second at 16 a second, less the key's ramp";
  s.frames(10);
  ASSERT_TRUE(s.settle());
  EXPECT_EQ(s.at(paddle), moved) << "let go";
  at = numbers(s.at(ball));
  ASSERT_EQ(at.size(), 2u) << s.at(ball);
  EXPECT_NEAR(at[1], 1.75, 1e-6) << "still held on the paddle";

  s.key(Kind::KeyDown, "Space");
  s.frames(1);
  s.key(Kind::KeyUp, "Space");
  s.frames(20);
  ASSERT_TRUE(s.settle());
  at = numbers(s.at(ball));
  ASSERT_EQ(at.size(), 2u) << s.at(ball);
  EXPECT_GT(at[1], 4.0) << "a third of a second up, at 11 a second";
  const ca::SandboxReplica *const r = s.rt().sandbox_replica(s.sub);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;
  EXPECT_EQ(s.status(), "open");
}

// Its init: runs there, and its game waits for it and for all it wrote: the levels it plays are the
// ones init: left, not the ones seeded before it.
TEST_F(SandboxArenaProcess, ItPlaysTheLevelsItsInitLeft) {
  Shell s(dir);
  s.start(levels_doc(0));
  ASSERT_TRUE(s.pump_until([&] { return s.at("waits") == "1"; })) << s.status() << s.error();
  ASSERT_TRUE(s.rt().sandbox_process(s.sub));
  for (int i = 0; i < 20; ++i)
    s.frame();
  EXPECT_EQ(s.at("mine.1.rows"), rows('1'));
  EXPECT_EQ(s.run_of(s.sub), 0u);
  EXPECT_EQ(s.at("arena.status.digest"), "") << "no game while init: runs";
  s.put("go", "1");
  ASSERT_TRUE(s.played()) << s.status() << s.error();
  EXPECT_NE(s.run_of(s.sub), 0u);
  EXPECT_EQ(s.at("arena.status.digest"), digest_of(rows('2')));
}

// The end of init: is taken with writes of its still waiting, when they are more than a drain
// applies: its game waits for the last.
TEST_F(SandboxArenaProcess, ItsGameWaitsForAllItsInitWrote) {
  Shell s(dir);
  ASSERT_TRUE(s.end_init_with_writes_left());
  const std::string last = std::to_string(Shell::kPads - 1);
  EXPECT_EQ(s.run_of(s.sub), 0u);
  EXPECT_EQ(s.at("pad.0"), "0");
  EXPECT_EQ(s.at("pad." + last), "");
  ASSERT_TRUE(s.played()) << s.status() << s.error();
  EXPECT_EQ(s.at("pad." + last), last);
  EXPECT_EQ(s.at("arena.status.digest"), digest_of(rows('2')));
  const ca::SandboxReplica *const r = s.rt().sandbox_replica(s.sub);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;
}

// Its process stops before all that init: wrote is here: opened again, it runs init: again, as it
// does when init: itself was cut short, and plays that one's level.
TEST_F(SandboxArenaProcess, AnInitWhoseWritesWereLostRunsAgain) {
  namespace se = cvc::state_exec;
  Shell s(dir);
  ASSERT_TRUE(s.end_init_with_writes_left());
  const std::shared_ptr<ca::SandboxProcess> first = s.rt().sandbox_process(s.sub);
  ASSERT_TRUE(first);
  ASSERT_TRUE(first->send(se::make_dict({{"k", se::value_t(std::string("test.crash"))}})));
  ASSERT_TRUE(first->wait(ca::SandboxState::stopped, 30.0)); // no drain meanwhile
  ASSERT_TRUE(s.pump_until([&] { return s.status() == "stopped"; })) << s.status();
  EXPECT_EQ(s.at("mine.1.rows"), rows('1'));
  s.be.toggle = "Levels"; // Windows > Applications
  s.frame();
  s.be.toggle.clear();
  ASSERT_TRUE(s.played()) << s.status() << s.error();
  EXPECT_NE(s.rt().sandbox_process(s.sub), first);
  EXPECT_EQ(s.at("arena.status.digest"), digest_of(rows('2')));
}

// Closed while its init: runs, it runs init: again when it opens, and plays that one's level.
TEST_F(SandboxArenaProcess, AnInitThatACloseCutShortRunsAgain) {
  Shell s(dir);
  s.start(levels_doc(0));
  ASSERT_TRUE(s.pump_until([&] { return s.at("waits") == "1"; })) << s.status() << s.error();
  const std::shared_ptr<ca::SandboxProcess> first = s.rt().sandbox_process(s.sub);
  ASSERT_TRUE(first);
  const std::string uri = val(s.app, "ui.shell.apps.game.uri");
  cvc::state::instance(s.app)("ui.shell.apps").removeChild("game");
  ASSERT_TRUE(s.pump_until([&] { return !s.rt().sandbox_process(s.sub); }));
  s.put("waits", "0");
  cvc::state::instance(s.app)("ui.shell.apps.game.uri").value(uri);
  ASSERT_TRUE(s.pump_until([&] { return s.at("waits") == "1"; }))
      << "init: did not run again: " << s.status() << s.error();
  EXPECT_NE(s.rt().sandbox_process(s.sub), first);
  EXPECT_EQ(s.run_of(s.sub), 0u);
  s.put("go", "1");
  ASSERT_TRUE(s.played()) << s.status() << s.error();
  EXPECT_EQ(s.at("arena.status.digest"), digest_of(rows('2')));
}

// A load: in it that opens later has its own init:, which holds that one's game alone: the
// application's plays on, and is no other one once that init: has ended.
TEST_F(SandboxArenaProcess, ALoadsInitHoldsOnlyItsOwnGame) {
  const std::string in = "includes.mini.";
  Shell s(dir);
  const std::string mini = s.sub + ".includes.mini";
  write_doc(dir, "apps/mini.ari", kMini);
  s.put("tree.side.open", "0");
  s.start(kOuter);
  ASSERT_TRUE(s.played()) << s.status() << s.error();
  const std::uint64_t run = s.run_of(s.sub);
  ASSERT_NE(run, 0u);
  EXPECT_EQ(s.run_of(mini), 0u) << "in a closed window";
  bool kept = true, early = false;
  s.put("tree.side.open", "1");
  ASSERT_TRUE(s.pump_until([&] {
    kept = kept && s.run_of(s.sub) == run;
    return s.at(in + "waits") == "1";
  })) << s.status()
      << s.error();
  for (int i = 0; i < 20; ++i) {
    s.frame();
    kept = kept && s.run_of(s.sub) == run;
    early = early || s.run_of(mini) != 0;
  }
  EXPECT_FALSE(early) << "its init: still runs";
  EXPECT_EQ(s.at(in + "arena.status.digest"), "");
  s.put(in + "go", "1");
  ASSERT_TRUE(s.pump_until([&] {
    kept = kept && s.run_of(s.sub) == run;
    return s.run_of(mini) != 0;
  }));
  EXPECT_EQ(s.at(in + "ready"), "1") << "what it wrote is here";
  ASSERT_TRUE(s.played(in));
  EXPECT_TRUE(kept) << "the application's own";
  EXPECT_EQ(s.run_of(s.sub), run);
}

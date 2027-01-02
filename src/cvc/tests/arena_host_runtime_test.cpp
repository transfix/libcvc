/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

// A document's arena: under its runtime (cvc/ariadne/app_runtime.h, set_arena_scopes and
// set_frame_step in ariadne.h): the outermost document's game and the mounted ones', who gets the
// user's input as the focus moves, the Controls window's rows and what the user bound there, and
// when a game starts, starts again and goes. arena_host_test.cpp has the game by itself.
//
// Every second a game counts is set_frame_step's, and what a test waits for is counted in frames.
// In these games no ball leaves by itself (autolaunch_s: 0), so nothing is lost meanwhile. Seat 4's
// paddle starts at 12 and is 3.75 wide on a field of 24: held against a side it stands at 1.875 or
// at 22.125.

#include "temp_path.h"

#include <algorithm>
#include <cstdint>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/arena.h>
#include <cvc/ariadne/arena_host.h>
#include <cvc/ariadne/arena_spec.h>
#include <cvc/ariadne/arena_world.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_roster
#include <cvc/ariadne/input.h>
#include <cvc/ariadne/keys.h>
#include <cvc/ariadne/saved_settings.h>
#include <cvc/ariadne/server_document.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace ari = cvc::ariadne;
namespace arena = cvc::ariadne::arena;
namespace fs = std::filesystem;

namespace {

using texts = std::vector<std::string>;

constexpr double kTick = 1.0 / 120.0;  // a quantum of these games
constexpr double kBeat = 32.0 * kTick; // exactly 32 of them
constexpr int kCrossing = 6;           // the beats a paddle needs from side to side: 4.75, a ramp
constexpr double kLeftStop = 1.875;    // where a paddle held to the left stands
constexpr double kMiddle = 12.0;       // where it starts
constexpr double kRightStop = 22.125;  // where one held to the right stands
constexpr int kPatience = 300;         // the frames a mount or a program gets to be done
constexpr const char *kLevel1Digest =  // the default seed's
    "6eba073629c378b2d14bbe79e03a996a869ced28081738c517a63f0df7f3b5a7";

#define NEEDS_YAML()                                                                               \
  if (!ari::AppRuntime::have_yaml())                                                               \
  GTEST_SKIP() << "libcvc built without yaml-cpp"

// A backend that draws nothing. It keeps the texts and the buttons of the last frame, picks the
// menu item whose label is `pick` and presses the button whose label is `press`. With `reports` it
// tells which window has the focus, as ImGui does: `focus`, by its title ("" none), which the
// Runtime moves (focus_next_window, focus_main_view) and a test sets for a click on one.
struct Headless : ari::Backend {
  std::string pick, press;
  bool reports = false;
  std::string focus;
  texts drawn;   // a caption, or "<label>=<value>" for a bound text
  texts buttons; // their labels

  ari::Capabilities capabilities() const override {
    ari::Capabilities c;
    c.windows = true;
    c.menubar = true;
    c.keyboard = true;
    c.mouse = true;
    return c;
  }
  void begin_frame() override {
    drawn.clear();
    buttons.clear();
  }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return true; }
  void end_menu() override {}
  bool begin_window(const char *title, const char *, const ari::Size &, float, bool *) override {
    if (focus_next)
      focus = title;
    focus_next = false;
    focused_now = focus == title;
    return true;
  }
  void end_window() override { focused_now = false; }
  bool reports_focus() const override { return reports; }
  bool window_focused() const override { return focused_now; }
  void focus_next_window() override { focus_next = true; }
  void focus_main_view() override { focus.clear(); }
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const ari::Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *t) override { drawn.emplace_back(t); }
  void text_value(const char *l, const std::string &v) override {
    drawn.push_back(std::string(l) + "=" + v);
  }
  void separator() override {}
  bool button(const char *label) override {
    buttons.emplace_back(label);
    return !press.empty() && press == label;
  }
  bool menu_item_action(const char *label) override { return !pick.empty() && pick == label; }
  ari::BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  ari::BoolEdit checkbox(const char *, bool) override { return {}; }
  ari::IntEdit slider_int(const char *, const char *, int, int, int) override { return {}; }
  ari::DoubleEdit slider_double(const char *, const char *, double, double, double,
                                const char *) override {
    return {};
  }
  ari::IndexEdit combo(const char *, int, const std::vector<std::string> &) override { return {}; }
  ari::StringEdit input_text(const char *, const char *, const std::string &current,
                             bool) override {
    ari::StringEdit e;
    e.value = current;
    return e;
  }

private:
  bool focus_next = false, focused_now = false;
};

// How many of `all` hold `part`; are it; and where the first that is it stands (-1: none is).
int holding(const texts &all, const std::string &part) {
  return static_cast<int>(std::count_if(all.begin(), all.end(), [&](const std::string &t) {
    return t.find(part) != std::string::npos;
  }));
}
int times(const texts &all, const std::string &text) {
  return static_cast<int>(std::count(all.begin(), all.end(), text));
}
int place(const texts &all, const std::string &text) {
  const auto it = std::find(all.begin(), all.end(), text);
  return it == all.end() ? -1 : static_cast<int>(it - all.begin());
}
std::string lines(const texts &all) {
  std::string out;
  for (const std::string &t : all)
    out += t + "\n";
  return out;
}

// The value at `path`, or "" when there is none (it makes no node).
std::string value_at(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? n->value() : std::string();
}
bool there(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app).findDescendant(path) != nullptr;
}
bool room_empty(cvc::app &app, const std::string &room) {
  return ari::conference::room_roster(app, room).empty();
}

// ── the documents ───────────────────────────────────────────────────────────────────────────────

constexpr const char *kAsksKeys = "requires: [delegate.keys]\n";
constexpr const char *kMaybeKeys = "requires:\n  - {name: delegate.keys, optional: true}\n";
constexpr const char *kKeepsControls = "saved: [arena.controls]\n";
constexpr const char *kApps = "root:\n  - mounts: apps\n    grants: [delegate.keys]\n";
// A message box, open while the document's `ask` is 1.
constexpr const char *kAsksTheUser =
    "root:\n  - message_box: \"Sure?\"\n    show: ask\n    bind: answer\n";

// A document called `name` with a game and a window of its own, and no on_tick:. `more` is further
// blocks of its, `rules` further lines of its arena:.
std::string game_doc(const std::string &name, const std::string &more = std::string(),
                     const std::string &rules = std::string()) {
  return "meta: { name: " + name + R"(, min_libcvc: "0.0.0" }
arena:
  kind: bricks@1
  rules: { autolaunch_s: 0 }
  draw: { bind: game }
)" + rules +
         R"(windows:
  - window: )" +
         name + R"(
    id: game
    children:
      - text: playing
)" + more;
}

// A shell with no game of its own, whose applications may take the keys.
constexpr const char *kShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
menubar:
  - menu: File
    children:
      - menu_item: New
root:
  - mounts: apps
    grants: [delegate.keys]
)";

// ── a runtime with a document ───────────────────────────────────────────────────────────────────

// One app with a runtime at `prefix`. A frame is a render and a drain, as a host's is.
struct Stage {
  cvc_test::TempPath dir;
  cvc::app app;
  ari::AppRuntime art;
  Headless be;
  texts warned; // the loads' warnings, and the frames'

  explicit Stage(const std::string &name, const std::string &prefix = "ui.doc")
      : dir(name), art(app, prefix) {
    art.set_backend(be);
    art.set_frame_step(0.0);
  }
  ari::Runtime &rt() { return art.runtime(); }

  std::string write(const std::string &file, const std::string &text) const {
    fs::create_directories(dir);
    std::ofstream(dir / file, std::ios::binary) << text;
    return (dir / file).generic_string();
  }
  void load(const std::string &path) {
    for (std::string &w : art.load(path))
      warned.push_back(std::move(w));
  }
  void drain() {
    art.drain();
    for (std::string &w : art.take_warnings())
      warned.push_back(std::move(w));
  }
  void frames(int n, double dt) {
    art.set_frame_step(dt);
    for (int i = 0; i < n; ++i) {
      rt().render();
      drain();
    }
  }
  // Frames that count no time, until `done`.
  bool until(const std::function<bool()> &done) {
    for (int i = 0; i < kPatience && !done(); ++i)
      frames(1, 0.0);
    return done();
  }

  // The state at `key` in the document's scope, or in its application `as`.
  std::string at(const std::string &key, const std::string &as = std::string()) const {
    return art.prefix() + (as.empty() ? "" : ".includes." + as) + (key.empty() ? "" : "." + key);
  }
  std::string leaf(const std::string &key, const std::string &as = std::string()) {
    return value_at(app, at(key, as));
  }
  void put(const std::string &key, const std::string &value) {
    cvc::state::instance(app)(at(key)).value(value);
  }

  // Opens the document at `path` as application `as`, with a frame for its game to start.
  bool open(const std::string &as, const std::string &path) {
    put("apps." + as + ".uri", path);
    const bool open = until([&] { return leaf("apps." + as + ".status") == "open"; });
    frames(2, 0.0);
    return open;
  }
  void ask_focus(const std::string &as) { rt().run_program("(app-focus \"" + as + "\")", nullptr); }
  bool focused(const std::string &as) {
    return leaf("ariadne.focus") == (as.empty() ? "" : "includes." + as);
  }
  bool focus(const std::string &as) {
    ask_focus(as);
    return until([&] { return focused(as); });
  }

  void key(ari::InputEvent::Kind kind, const std::string &name) {
    ari::InputEvent ev;
    ev.kind = kind;
    ev.key = name;
    rt().post_input(ev);
  }
  void down(const std::string &name) { key(ari::InputEvent::Kind::KeyDown, name); }
  void up(const std::string &name) { key(ari::InputEvent::Kind::KeyUp, name); }
  // Holds `name` long enough to take a paddle to the side, and lets go.
  void hold(const std::string &name) {
    down(name);
    frames(kCrossing, kBeat);
    up(name);
    frames(1, kTick);
  }

  // The game of the document, or of its application `as`: null, or one that runs.
  const ari::arena_host *game(const std::string &as = std::string()) const {
    return art.arena(at("", as));
  }
  double x(const std::string &as = std::string()) const { // seat 4's paddle; -1 without a game
    const ari::arena_host *h = game(as);
    return h && h->game() ? h->game()->state().seats[3].x : -1.0;
  }
  std::uint64_t tick(const std::string &as = std::string()) const { // 0 without a game
    const ari::arena_host *h = game(as);
    return h && h->game() ? h->game()->tick() : 0;
  }
  std::string gate(const std::string &as = std::string()) { return leaf("ariadne.input.on", as); }
  std::string phase(const std::string &as = std::string()) {
    return leaf("arena.status.phase", as);
  }
  std::string banner(const std::string &as = std::string()) {
    return leaf("game.shapes.banner.text", as);
  }
};

} // namespace

// ── the outermost document's ────────────────────────────────────────────────────────────────────

// The first frame plays one quantum, however long it was, with you in seat 4 of the room `local`
// at level 1; from there on the frames' seconds count.
TEST(ArenaRuntime, ADocumentPlaysItsGame) {
  NEEDS_YAML();
  Stage s("arena_runtime_alone");
  s.load(s.write("tier.ari", game_doc("Tier")));
  s.frames(1, 5.0);
  EXPECT_EQ(lines(s.warned), "");
  const ari::arena_host *g = s.game();
  ASSERT_NE(g, nullptr);
  ASSERT_NE(g->game(), nullptr);
  EXPECT_EQ(g->room(), "local");
  EXPECT_EQ(g->scope(), "ui.doc");
  EXPECT_EQ(s.tick(), 1u);
  EXPECT_EQ(g->game()->seat_of("you"), 4);
  EXPECT_EQ(s.gate(), "1") << "written before the game's first frame";
  EXPECT_EQ(s.leaf("arena.status.seats.s4"), "you");
  EXPECT_EQ(s.leaf("arena.status.seats.s3"), "");
  EXPECT_EQ(s.leaf("arena.status.level"), "1");
  EXPECT_EQ(s.leaf("arena.status.digest"), kLevel1Digest);
  EXPECT_EQ(s.phase(), "play");
  EXPECT_EQ(s.banner(), "Press launch");
  s.frames(10, 2.0 * kTick);
  EXPECT_EQ(s.tick(), 21u);
}

// set_frame_step: each drain counts what it says; below 0, the real time since the last drain, and
// the time a load took is no frame's.
TEST(ArenaRuntime, AFrameCountsItsStep) {
  NEEDS_YAML();
  Stage s("arena_runtime_step");
  const std::string doc = s.write("tier.ari", game_doc("Tier"));
  s.load(doc);
  s.frames(1, 0.0);
  EXPECT_EQ(s.tick(), 1u);
  s.frames(1, kBeat);
  EXPECT_EQ(s.rt().frame_step(), kBeat);
  EXPECT_EQ(s.tick(), 33u);
  s.frames(5, 0.0);
  EXPECT_EQ(s.rt().frame_step(), 0.0);
  EXPECT_EQ(s.tick(), 33u);

  s.art.set_frame_step(-1.0);
  s.load(doc);
  s.rt().render();
  s.drain();
  EXPECT_EQ(s.rt().frame_step(), 0.0) << "the first drain after a load";
}

// The gate follows the host window's focus: its loss pauses the game at once, an idle gamepad's
// empty reading is no sign of it, and it goes on, after a second, with post_focus_gained() or with
// a key, for a host that reports only the loss. That key was not a move.
TEST(ArenaRuntime, TheHostWindowsFocusIsTheGamesInput) {
  NEEDS_YAML();
  Stage s("arena_runtime_window");
  s.load(s.write("tier.ari", game_doc("Tier")));
  s.frames(1, kBeat);
  ASSERT_EQ(s.gate(), "1");
  s.rt().post_focus_lost();
  s.frames(1, kBeat);
  EXPECT_EQ(s.gate(), "0");
  EXPECT_EQ(s.phase(), "paused");
  EXPECT_EQ(s.banner(), "Click to play");
  s.rt().post_pad(0, {});
  s.frames(2, kBeat);
  EXPECT_EQ(s.gate(), "0");
  EXPECT_EQ(s.phase(), "paused");
  s.rt().post_focus_gained();
  s.frames(1, kBeat);
  EXPECT_EQ(s.gate(), "1");
  EXPECT_EQ(s.phase(), "countdown");
  EXPECT_EQ(s.banner(), "Get ready");
  s.frames(4, kBeat);
  EXPECT_EQ(s.phase(), "play");
  EXPECT_EQ(s.banner(), "Press launch");

  s.rt().post_focus_lost();
  s.frames(1, kBeat);
  ASSERT_EQ(s.gate(), "0");
  s.down("D");
  s.frames(1, kBeat);
  EXPECT_EQ(s.gate(), "1");
  EXPECT_EQ(s.leaf("ariadne.input.keys"), R"(["D"])");
  s.frames(8, kBeat);
  EXPECT_EQ(s.phase(), "play");
  EXPECT_EQ(s.x(), kMiddle) << "D was down as the gate opened";
  s.up("D");
  s.frames(1, kTick);
  s.hold("D");
  EXPECT_EQ(s.x(), kRightStop);
}

// The camera shares A and D: its keys rest while the game reads them, and only then. A game that
// bots play takes nothing.
TEST(ArenaRuntime, TheCamerasKeysRestWhileTheGameReadsThem) {
  NEEDS_YAML();
  Stage s("arena_runtime_camera");
  s.load(s.write("tier.ari", game_doc("Tier")));
  s.frames(1, kTick);
  EXPECT_FALSE(s.rt().main_view_has_keys());
  s.down("A");
  s.frames(kCrossing, kBeat);
  EXPECT_EQ(s.x(), kLeftStop) << "and A is the paddle's";
  EXPECT_FALSE(s.rt().main_view_has_keys());
  s.up("A");
  s.frames(1, kTick);
  s.rt().post_focus_lost();
  s.frames(1, kTick);
  EXPECT_TRUE(s.rt().main_view_has_keys());
  s.rt().post_focus_gained();
  s.frames(1, kTick);
  EXPECT_FALSE(s.rt().main_view_has_keys());
  s.load(s.write("bots.ari", game_doc("Bots", "", "  bots: [1, 2, 3, 4]\n")));
  s.frames(1, kTick);
  ASSERT_NE(s.game(), nullptr);
  EXPECT_EQ(s.gate(), "1");
  EXPECT_TRUE(s.rt().main_view_has_keys());
}

// set_root() takes the last document's game with it, and plays the new tree's.
TEST(ArenaRuntime, ANewTreeTakesTheGamesPlace) {
  NEEDS_YAML();
  Stage s("arena_runtime_set_root");
  s.load(s.write("tier.ari", game_doc("Tier")));
  s.frames(3, kBeat);
  ASSERT_FALSE(room_empty(s.app, "local"));
  s.art.set_root(ari::group({ari::text("no game")}));
  EXPECT_EQ(s.game(), nullptr);
  EXPECT_TRUE(room_empty(s.app, "local"));
  s.frames(1, kBeat);
  EXPECT_EQ(s.gate(), "0");
  EXPECT_TRUE(s.rt().main_view_has_keys());

  ari::Widget with = ari::group({ari::text("a game")});
  with.arena = std::make_shared<ari::arena_spec>();
  s.art.set_root(std::move(with));
  s.frames(1, kBeat);
  ASSERT_NE(s.game(), nullptr);
  EXPECT_EQ(s.game()->room(), "local");
  EXPECT_EQ(s.tick(), 1u) << "another game, from its start";
  EXPECT_EQ(s.gate(), "1");
}

// Hand-made levels: no game before they are whole, and one warning for levels that are none.
TEST(ArenaRuntime, AGameWaitsForItsLevels) {
  NEEDS_YAML();
  const std::string doc = game_doc("Tier", "", "  levels: { rows: boards }\n");
  const std::string blank = "............";
  std::string rows = "1.......2..#";
  for (int i = 0; i < 7; ++i)
    rows += "," + blank;
  {
    Stage s("arena_runtime_levels");
    s.load(s.write("tier.ari", doc));
    s.frames(5, kBeat);
    EXPECT_EQ(s.game(), nullptr);
    EXPECT_EQ(s.gate(), "") << "nothing takes input yet";
    s.put("boards.1.rows", rows);
    s.frames(1, kBeat);
    EXPECT_EQ(s.tick(), 1u);
    ASSERT_NE(s.game(), nullptr);
    ASSERT_NE(s.game()->game(), nullptr);
    const arena::state &now = s.game()->game()->state();
    EXPECT_EQ(now.cells[0], static_cast<std::uint8_t>(arena::cell::plain1));
    EXPECT_EQ(now.cells[8], static_cast<std::uint8_t>(arena::cell::plain2));
    EXPECT_EQ(now.cells[11], static_cast<std::uint8_t>(arena::cell::steel));
    EXPECT_EQ(now.cells[12], static_cast<std::uint8_t>(arena::cell::empty));
    EXPECT_EQ(lines(s.warned), "");
  }
  {
    Stage s("arena_runtime_no_levels");
    s.load(s.write("tier.ari", doc));
    s.put("boards.1.rows", "1.......2..#," + blank);
    s.frames(5, kBeat);
    EXPECT_EQ(s.game(), nullptr);
    EXPECT_EQ(holding(s.warned, "ari: arena.levels.rows: boards.1: "), 1) << lines(s.warned);
    EXPECT_EQ(s.warned.size(), 1u) << lines(s.warned);
  }
}

// A listener on the tree that throws as the document's game joins its room: the drain goes on, with
// one warning and that game over for good, and the mounted one starts.
TEST(ArenaRuntime, AGameThatCannotStartStopsNothingElse) {
  NEEDS_YAML();
  Stage s("arena_runtime_shut_room", "ui.shell");
  cvc::state &rooms = cvc::state::instance(s.app)("conf.rooms");
  auto shut = rooms.childChanged.connect([](const std::string &at) {
    if (at.rfind("local.", 0) == 0) // the document's, not the mount's "local:..."
      throw std::runtime_error("the room is shut");
  });
  s.load(s.write("shell.ari", game_doc("Shell", kApps)));
  s.put("apps.t1.uri", s.write("tier.ari", game_doc("Tier", kAsksKeys)));
  EXPECT_NO_THROW(s.frames(1, kBeat));
  EXPECT_EQ(s.game(), nullptr);
  EXPECT_EQ(s.gate(), "0") << "at rest";
  EXPECT_TRUE(s.until([&] { return s.game("t1") != nullptr; })) << s.leaf("apps.t1.error");
  s.frames(3, kBeat);
  EXPECT_GT(s.tick("t1"), 3u * 32u);
  EXPECT_EQ(holding(s.warned, "ari: arena: the room is shut"), 1) << lines(s.warned);

  shut.disconnect();
  s.frames(3, kBeat);
  EXPECT_EQ(s.game(), nullptr) << "not tried again";
  EXPECT_EQ(holding(s.warned, "arena: "), 1) << lines(s.warned);
}

// A world to walk in has the user's keys: the arena beside it is left out, with one warning, and
// none of its rows or leaves are there.
TEST(ArenaRuntime, AWorldToWalkRunsWithoutTheArena) {
  NEEDS_YAML();
  Stage s("arena_runtime_world");
  s.load(s.write("walk.ari", game_doc("Walk", R"(world:
  avatars:
    archetypes:
      person: { body: { mass: 70, width: 0.5, height: 1.7, density: 985 },
                controllers: [walker@2] }
)")));
  s.frames(3, kBeat);
  EXPECT_NE(s.art.avatar_rules(), nullptr);
  EXPECT_EQ(s.game(), nullptr);
  EXPECT_EQ(holding(s.warned, "a world to walk in"), 1) << lines(s.warned);
  EXPECT_EQ(holding(s.warned, "arena"), 1) << lines(s.warned);
  EXPECT_FALSE(there(s.app, s.at("arena")));
  EXPECT_FALSE(there(s.app, s.at("ariadne.input.on")));
  EXPECT_TRUE(room_empty(s.app, "local"));
  EXPECT_TRUE(s.rt().main_view_has_keys());
}

// A relay's server document plays none, and says so once.
TEST(ArenaRuntime, ARelaysDocumentPlaysNone) {
  NEEDS_YAML();
  const cvc_test::TempPath dir("arena_runtime_relay");
  fs::create_directories(dir);
  const std::string path = (dir / "server.ari").string();
  std::ofstream(path, std::ios::binary) << R"(meta: { name: Server, min_libcvc: "0.0.0" }
server: { publish: [board] }
arena: { kind: bricks@1 }
)";
  cvc::app app;
  ari::ServerDocument doc(app, "standup");
  ASSERT_EQ(doc.read(path), "");
  texts warned = doc.load(path);
  for (std::uint64_t tick = 0; tick < 5; ++tick)
    doc.step(tick, static_cast<double>(tick) * kTick);
  for (std::string &w : doc.runtime().take_warnings())
    warned.push_back(std::move(w));
  EXPECT_EQ(holding(warned, "a relay plays no arena yet"), 1) << lines(warned);
  EXPECT_EQ(doc.runtime().arena(doc.prefix()), nullptr);
  EXPECT_FALSE(there(app, doc.prefix() + ".arena"));
  EXPECT_FALSE(there(app, doc.prefix() + ".ariadne.input.on"));
  EXPECT_TRUE(room_empty(app, "local"));
}

// Nor does a load: fragment of it, one in another's included: each is said once, by its scope, as
// the document loads, since a document that draws nothing opens none of them.
TEST(ArenaRuntime, ARelaysLoadedDocumentsPlayNone) {
  NEEDS_YAML();
  const cvc_test::TempPath dir("arena_runtime_relay_load");
  fs::create_directories(dir);
  const auto write_doc = [&](const char *name, const char *text) {
    std::ofstream(dir / name, std::ios::binary) << text;
    return (dir / name).string();
  };
  write_doc("inner.ari", R"(meta: { name: Inner, min_libcvc: "0.0.0" }
arena: { kind: bricks@1 }
root:
  - text: inner
)");
  write_doc("tier.ari", R"(meta: { name: Tier, min_libcvc: "0.0.0" }
arena: { kind: bricks@1 }
root:
  - load: inner.ari
    as: inner
)");
  const std::string path = write_doc("server.ari", R"(meta: { name: Server, min_libcvc: "0.0.0" }
server: { publish: [board] }
root:
  - load: tier.ari
    as: tier
)");
  cvc::app app;
  ari::ServerDocument doc(app, "standup");
  ASSERT_EQ(doc.read(path), "");
  texts warned = doc.load(path);
  for (std::uint64_t tick = 0; tick < 5; ++tick)
    doc.step(tick, static_cast<double>(tick) * kTick);
  for (std::string &w : doc.runtime().take_warnings())
    warned.push_back(std::move(w));
  const std::string tier = doc.prefix() + ".includes.tier";
  const std::string why = "': arena: a relay plays no arena yet";
  EXPECT_EQ(holding(warned, "a relay plays no arena yet"), 2) << lines(warned);
  EXPECT_EQ(holding(warned, "mount '" + tier + why), 1) << lines(warned);
  EXPECT_EQ(holding(warned, "mount '" + tier + ".includes.inner" + why), 1) << lines(warned);
  EXPECT_EQ(doc.runtime().arena(tier), nullptr);
  EXPECT_FALSE(there(app, tier + ".arena"));
}

// ── the Controls window ─────────────────────────────────────────────────────────────────────────

namespace {
// What the host's camera reads: A strafes.
std::vector<ari::KeyBinding> camera_keys() {
  ari::KeyBinding left;
  left.id = "cam_left";
  left.label = "Strafe left";
  left.group = "Camera";
  left.keys = {"A"};
  left.path = "/cam.keys.left";
  return {left};
}
constexpr const char *kLeftKeys = "arena.controls.l1.keys.left";
constexpr const char *kRightKeys = "arena.controls.l1.keys.right";
} // namespace

// The game's rows come after the host's, under the document's name, with a Change for the keys and
// one for the gamepad; each says what else its keys do, from the load on and as a binding changes.
TEST(ArenaRuntime, ControlsListsTheGameAfterTheHost) {
  NEEDS_YAML();
  Stage s("arena_runtime_rows");
  s.art.set_host_keys(camera_keys());
  s.load(s.write("tier.ari", game_doc("Tier")));
  const std::string clash = "tree.ariadne_keys.clash.arena_l1_";
  EXPECT_EQ(s.leaf(clash + "left"), "also: Strafe left (Camera)") << "before any frame";
  s.put(ari::kKeysWindowOpen, "1");
  s.frames(2, 0.0);
  const texts &t = s.be.drawn;
  EXPECT_LT(-1, place(t, "Camera")) << lines(t);
  EXPECT_LT(place(t, "Camera"), place(t, "Strafe left")) << lines(t);
  EXPECT_LT(place(t, "Strafe left"), place(t, "Tier, player 1")) << lines(t);
  EXPECT_LT(place(t, "Tier, player 1"), place(t, "Move left")) << lines(t);
  EXPECT_LT(place(t, "Move left"), place(t, "Move right")) << lines(t);
  EXPECT_LT(place(t, "Move right"), place(t, "Launch")) << lines(t);
  EXPECT_LT(place(t, "Launch"), place(t, "Pause")) << lines(t);
  for (const char *shown : {"=A, Left", "=LeftX-, DPadLeft", "=D, Right", "=LeftX+, DPadRight",
                            "=Space, W, Up", "=P", "=Start", "=also: Strafe left (Camera)"})
    EXPECT_EQ(times(t, shown), 1) << shown << "\n" << lines(t);
  EXPECT_EQ(times(t, "=A"), 2) << "the camera's key, and the button that launches\n" << lines(t);
  EXPECT_EQ(times(s.be.buttons, "Change"), 1 + 4 * 2);

  cvc::state::instance(s.app)("cam.keys.left").value("P");
  s.frames(1, 0.0);
  EXPECT_EQ(s.leaf(clash + "left"), "");
  EXPECT_EQ(s.leaf(clash + "pause"), "also: Strafe left (Camera)");
}

// `controls: group:` names the rows' heading.
TEST(ArenaRuntime, TheDocumentNamesItsRows) {
  NEEDS_YAML();
  Stage s("arena_runtime_group");
  s.load(s.write("tier.ari", game_doc("Tier", "", "  controls: { group: The lower lane }\n")));
  s.put(ari::kKeysWindowOpen, "1");
  s.frames(2, 0.0);
  EXPECT_EQ(times(s.be.drawn, "The lower lane"), 1) << lines(s.be.drawn);
  EXPECT_EQ(holding(s.be.drawn, "player 1"), 0) << lines(s.be.drawn);
}

// A Change waiting takes the game's input, and what it captures is down as the input comes back:
// no move until let go and pressed again. Then the new key and button steer, and the old do not.
TEST(ArenaRuntime, AChangeRebindsTheGame) {
  NEEDS_YAML();
  Stage s("arena_runtime_change");
  s.load(s.write("tier.ari", game_doc("Tier")));
  s.put(ari::kKeysWindowOpen, "1");
  s.frames(2, 0.0);
  ASSERT_EQ(s.gate(), "1");

  s.put(ari::kKeyCapture, std::string(ari::kPadCapture) + "arena_l1_right");
  s.frames(1, kBeat);
  EXPECT_EQ(s.gate(), "0");
  EXPECT_EQ(s.phase(), "paused");
  s.rt().post_pad_press("RT");
  s.rt().post_pad(0, {{"RT", 1.0}});
  s.frames(1, kBeat);
  EXPECT_EQ(s.leaf("arena.controls.l1.pad.right"), "RT");
  EXPECT_EQ(s.gate(), "0") << "the drain that ended the Change";
  s.frames(1, kBeat);
  EXPECT_EQ(s.gate(), "0") << "and the one after";
  s.frames(1, kBeat);
  EXPECT_EQ(s.gate(), "1");
  s.frames(6, kBeat);
  EXPECT_EQ(s.phase(), "play");
  EXPECT_EQ(s.x(), kMiddle) << "the trigger is still the one that was captured";
  s.rt().post_pad(0, {});
  s.frames(1, kTick);
  s.rt().post_pad(0, {{"LeftX", 1.0}});
  s.frames(kCrossing, kBeat);
  EXPECT_EQ(s.x(), kMiddle) << "the stick is bound to it no more";
  s.rt().post_pad(0, {{"RT", 1.0}});
  s.frames(kCrossing, kBeat);
  EXPECT_EQ(s.x(), kRightStop);
  s.rt().post_pad(0, {});

  s.put(ari::kKeyCapture, "arena_l1_left");
  s.frames(1, kBeat);
  EXPECT_EQ(s.gate(), "0");
  s.down("J");
  s.frames(1, kBeat);
  EXPECT_EQ(s.leaf(kLeftKeys), "J");
  s.frames(8, kBeat);
  EXPECT_EQ(s.phase(), "play");
  EXPECT_EQ(s.x(), kRightStop) << "J is still the press that was captured";
  s.up("J");
  s.frames(1, kTick);
  s.hold("A");
  EXPECT_EQ(s.x(), kRightStop) << "A is bound to it no more";
  s.hold("J");
  EXPECT_EQ(s.x(), kLeftStop);

  // What writes the binding's leaf rebinds it as well.
  s.put(kRightKeys, "L");
  s.frames(1, kTick);
  s.hold("L");
  EXPECT_EQ(s.x(), kRightStop);
  EXPECT_EQ(times(s.be.drawn, "=L"), 1) << lines(s.be.drawn);
}

// `saved: [arena.controls]` keeps what the user bound across runs. Another document in the same
// place has its own, and the first one's are back with it. The rows are listed once throughout.
TEST(ArenaRuntime, SavedControlsAreTheDocuments) {
  NEEDS_YAML();
  const std::shared_ptr<ari::SettingsStore> store = ari::memory_settings_store();
  {
    Stage s("arena_runtime_saved_1");
    s.art.set_settings_store(store);
    s.load(s.write("tier.ari", game_doc("Tier", kKeepsControls)));
    s.frames(1, kTick);
    EXPECT_EQ(s.leaf(kLeftKeys), "A, Left");
    s.put(kLeftKeys, "J");
    EXPECT_EQ(s.art.save_settings(), "");
  }
  Stage s("arena_runtime_saved_2");
  s.art.set_settings_store(store);
  s.art.set_host_keys(camera_keys());
  const std::string tier = s.write("tier.ari", game_doc("Tier", kKeepsControls));
  const std::string other = s.write("other.ari", game_doc("Other", kKeepsControls));
  s.load(tier);
  s.frames(1, kTick);
  EXPECT_EQ(s.leaf(kLeftKeys), "J");
  EXPECT_EQ(s.leaf(kRightKeys), "D, Right");
  EXPECT_EQ(s.leaf("arena.controls.l1.pad.left"), "LeftX-, DPadLeft");
  s.hold("J");
  EXPECT_EQ(s.x(), kLeftStop);

  s.load(other);
  s.frames(1, kTick);
  EXPECT_EQ(s.leaf(kLeftKeys), "A, Left") << "not the last document's";
  s.put(kLeftKeys, "K");
  s.frames(1, kTick);
  s.load(tier);
  EXPECT_EQ(s.leaf(kLeftKeys), "J");
  s.load(other);
  EXPECT_EQ(s.leaf(kLeftKeys), "K") << "kept as the next document came";

  s.put(ari::kKeysWindowOpen, "1");
  s.frames(2, 0.0);
  EXPECT_EQ(value_at(s.app, "cam.keys.left"), "A");
  for (const char *row : {"Strafe left", "Move left", "Move right", "Launch", "Pause"})
    EXPECT_EQ(times(s.be.drawn, row), 1) << row << "\n" << lines(s.be.drawn);
  EXPECT_EQ(times(s.be.drawn, "Other, player 1"), 1) << lines(s.be.drawn);
  EXPECT_EQ(holding(s.be.drawn, "Tier"), 0) << lines(s.be.drawn);
}

// Without saved: they last as long as the document: over a reload, whose game starts again, and
// not into the next document, whatever tree was there in between.
TEST(ArenaRuntime, UnsavedControlsGoWithTheDocument) {
  NEEDS_YAML();
  Stage s("arena_runtime_unsaved");
  const std::string tier = s.write("tier.ari", game_doc("Tier"));
  s.load(tier);
  s.frames(3, kBeat);
  s.put(kLeftKeys, "J");
  s.load(tier);
  s.frames(1, kBeat);
  EXPECT_EQ(s.leaf(kLeftKeys), "J");
  EXPECT_EQ(s.tick(), 1u);
  s.art.set_root(ari::group({ari::text("no game")}));
  s.load(s.write("other.ari", game_doc("Other")));
  s.frames(1, kBeat);
  EXPECT_EQ(s.leaf(kLeftKeys), "A, Left");
}

// ── mounted documents ───────────────────────────────────────────────────────────────────────────

// A mounted game with no on_tick: gets the keys and the gamepad with the focus and moves its
// paddle. As the focus goes to another, in that same frame, it has let go and is paused; it goes
// on where it was once the focus is back.
TEST(ArenaRuntime, AMountedGamePlaysWithTheFocus) {
  NEEDS_YAML();
  Stage s("arena_runtime_mounted", "ui.shell");
  s.load(s.write("shell.ari", kShell));
  const std::string tier = s.write("tier.ari", game_doc("Tier", kAsksKeys));
  ASSERT_TRUE(s.open("t1", tier)) << s.leaf("apps.t1.error");
  ASSERT_TRUE(s.open("t2", tier)) << s.leaf("apps.t2.error");
  for (const char *as : {"t1", "t2"}) {
    EXPECT_EQ(s.gate(as), "0") << as;
    EXPECT_EQ(s.phase(as), "paused") << as << " starts paused";
    EXPECT_EQ(s.banner(as), "Click to play") << as;
    EXPECT_EQ(s.leaf("arena.status.seats.s4", as), "you") << as;
  }

  ASSERT_TRUE(s.focus("t1"));
  EXPECT_EQ(s.gate("t1"), "1");
  s.frames(5, kBeat);
  EXPECT_EQ(s.phase("t1"), "play");
  EXPECT_EQ(s.phase("t2"), "paused");
  s.down("D");
  s.frames(kCrossing, kBeat);
  EXPECT_EQ(s.leaf("ariadne.input.keys", "t1"), R"(["D"])");
  EXPECT_EQ(s.x("t1"), kRightStop);
  EXPECT_EQ(s.x("t2"), kMiddle);
  s.up("D");
  s.frames(1, kTick);
  s.rt().post_pad(0, {{"LeftX", -1.0}});
  s.frames(kCrossing, kBeat);
  EXPECT_EQ(s.leaf("ariadne.input.pads.0", "t1"), R"({"LeftX":-1})");
  EXPECT_EQ(s.x("t1"), kLeftStop);
  for (const char *key : {"ariadne.input.keys", "ariadne.input.pads", "ariadne.input.pad"})
    EXPECT_FALSE(there(s.app, s.at(key, "t2"))) << key;
  s.rt().post_pad(0, {});
  s.frames(1, kTick);

  // On its way to the right as the focus goes.
  s.down("D");
  s.frames(1, 8.0 * kTick);
  const double set_out = s.x("t1");
  EXPECT_GT(set_out, kLeftStop);
  s.ask_focus("t2");
  double last = set_out;
  for (int i = 0; i < kPatience && !s.focused("t2"); ++i) {
    last = s.x("t1");
    s.frames(1, kTick);
  }
  ASSERT_TRUE(s.focused("t2"));
  EXPECT_LT(last, kRightStop) << "it had further to go";
  EXPECT_EQ(s.x("t1"), last) << "it stops in the frame the focus goes";
  EXPECT_EQ(s.phase("t1"), "paused");
  EXPECT_EQ(s.gate("t1"), "0");
  EXPECT_EQ(s.leaf("ariadne.input.keys", "t1"), "[]");
  EXPECT_EQ(s.gate("t2"), "1");
  EXPECT_EQ(s.leaf("ariadne.input.keys", "t2"), R"(["D"])");
  s.frames(6, kBeat);
  EXPECT_EQ(s.phase("t2"), "play");
  EXPECT_EQ(s.x("t2"), kMiddle) << "D was pressed for the other one";
  s.up("D");
  s.frames(1, kTick);
  s.hold("D");
  EXPECT_EQ(s.x("t2"), kRightStop);
  EXPECT_EQ(s.x("t1"), last);

  ASSERT_TRUE(s.focus("t1"));
  s.frames(1, kBeat);
  EXPECT_EQ(s.phase("t1"), "countdown");
  EXPECT_EQ(s.phase("t2"), "paused");
  s.frames(4, kBeat);
  EXPECT_EQ(s.phase("t1"), "play");
  EXPECT_EQ(s.x("t1"), last);
  s.hold("A");
  EXPECT_EQ(s.x("t1"), kLeftStop);
  EXPECT_EQ(s.x("t2"), kRightStop);
}

// A mounted game whose document does not hold delegate.keys takes nothing, with the focus too:
// one that does not ask for the token its slot grants, and one its slot withholds it from.
TEST(ArenaRuntime, AMountedGameWithoutTheTokenGetsNoInput) {
  NEEDS_YAML();
  Stage s("arena_runtime_tokenless", "ui.shell");
  s.load(s.write("shell.ari", kShell));
  ASSERT_TRUE(s.open("asks_not", s.write("asks_not.ari", game_doc("Plain"))))
      << s.leaf("apps.asks_not.error");
  s.put("apps.denied.grants", "");
  ASSERT_TRUE(s.open("denied", s.write("denied.ari", game_doc("Denied", kMaybeKeys))))
      << s.leaf("apps.denied.error");
  for (const char *as : {"asks_not", "denied"}) {
    ASSERT_TRUE(s.focus(as));
    s.down("A");
    s.rt().post_pad(0, {{"LeftX", -1.0}});
    s.frames(6, kBeat);
    EXPECT_GT(s.tick(as), 6u * 32u) << as << " is there all the same";
    EXPECT_EQ(s.x(as), kMiddle) << as;
    EXPECT_EQ(s.phase(as), "paused") << as;
    EXPECT_EQ(s.gate(as), "0") << as;
    for (const char *key : {"ariadne.input.keys", "ariadne.input.pads", "ariadne.input.pad"})
      EXPECT_FALSE(there(s.app, s.at(key, as))) << as << ": " << key;
    s.up("A");
    s.rt().post_pad(0, {});
    s.frames(1, kBeat);
  }
}

// The document's own game shares its keys with an application that has the focus, which gets them:
// the game reads none then. The document's keys: stay its own.
TEST(ArenaRuntime, AnApplicationKeepsTheKeysTheGameUses) {
  NEEDS_YAML();
  Stage s("arena_runtime_keys_above", "ui.shell");
  s.load(
      s.write("shell.ari", game_doc("Shell", std::string("keys:\n  own: { label: Own, key: Q, on: "
                                                         "(state-set \"own\" \"1\") }\n") +
                                                 kApps)));
  ASSERT_TRUE(s.open("typist", s.write("typist.ari", R"(meta: { name: Typist, min_libcvc: "0.0.0" }
requires: [delegate.keys]
keys:
  act: { label: Act, key: W, on: (state-set "acted" "1") }
on_key: |
  (if (= (get-attr event "kind") "key_down")
      (state-set "typed" (str-concat (if (is-null (state-get "typed")) "" (state-get "typed"))
                                     (get-attr event "key")))
      #f)
windows:
  - window: Typist
    id: typist
    children:
      - text: typing
)"))) << s.leaf("apps.typist.error");
  ASSERT_NE(s.game(), nullptr);
  ASSERT_TRUE(s.focus("typist"));
  EXPECT_EQ(s.gate(), "0");
  for (const char *key : {"A", "Q", "D", "P"}) {
    s.down(key);
    s.frames(1, kBeat);
    s.up(key);
    s.frames(1, kBeat);
  }
  EXPECT_TRUE(s.until([&] { return s.leaf("typed", "typist").size() >= 3; }));
  EXPECT_EQ(s.leaf("typed", "typist"), "ADP");
  EXPECT_EQ(s.leaf("own"), "1");
  s.down("W");
  EXPECT_TRUE(s.until([&] { return s.leaf("acted", "typist") == "1"; }))
      << "its own binding of a key the game launches with";
  EXPECT_EQ(holding(s.warned, "never reaches"), 0) << lines(s.warned);
  EXPECT_EQ(s.x(), kMiddle);
  EXPECT_EQ(s.phase(), "paused");
}

// A document's game and a mounted document's: a room and a clock each.
TEST(ArenaRuntime, TwoDocumentsHaveAGameEach) {
  NEEDS_YAML();
  Stage s("arena_runtime_two", "ui.shell");
  s.load(s.write("shell.ari", game_doc("Shell", kApps)));
  s.frames(11, kBeat);
  EXPECT_EQ(s.tick(), 1u + 10u * 32u);
  ASSERT_TRUE(
      s.open("t1", s.write("tier.ari", game_doc("Tier", kAsksKeys, "  levels: { seed: 7302 }\n"))))
      << s.leaf("apps.t1.error");
  ASSERT_NE(s.game("t1"), nullptr);
  EXPECT_EQ(s.game()->room(), "local");
  EXPECT_EQ(s.game("t1")->room(), "local:ui:shell:includes:t1");
  EXPECT_EQ(s.tick("t1"), 1u);
  s.frames(1, kBeat);
  EXPECT_EQ(s.tick(), 1u + 11u * 32u);
  EXPECT_EQ(s.tick("t1"), 1u + 32u);
  EXPECT_EQ(s.leaf("arena.status.digest"), kLevel1Digest);
  EXPECT_NE(s.leaf("arena.status.digest", "t1"), kLevel1Digest);
  EXPECT_NE(s.leaf("arena.status.digest", "t1"), "");
  EXPECT_EQ(s.phase(), "play") << "the document's own has the focus";
  EXPECT_EQ(s.phase("t1"), "paused");
  s.hold("D");
  EXPECT_EQ(s.x(), kRightStop);
  EXPECT_EQ(s.x("t1"), kMiddle);
}

// A mounted game that throws in a frame is over for good, with one warning: its scope takes no
// input from the next drain on. The document's own plays on.
TEST(ArenaRuntime, AMountedGameThatThrowsIsGone) {
  NEEDS_YAML();
  Stage s("arena_runtime_throws", "ui.shell");
  s.load(s.write("shell.ari", game_doc("Shell", kApps)));
  ASSERT_TRUE(s.open("t1", s.write("tier.ari", game_doc("Tier", kAsksKeys))))
      << s.leaf("apps.t1.error");
  ASSERT_TRUE(s.focus("t1"));
  s.frames(5, kBeat);
  ASSERT_EQ(s.phase("t1"), "play");
  const ari::arena_host *const own = s.game();
  ASSERT_NE(own, nullptr);

  bool armed = true;
  cvc::state &rooms = cvc::state::instance(s.app)("conf.rooms");
  auto full = rooms.childChanged.connect([&armed](const std::string &at) {
    if (!armed || at.rfind("local:ui:shell:includes:t1.", 0) != 0)
      return;
    armed = false;
    throw std::runtime_error("the disk is full");
  });
  s.down("A"); // what it asks of its game goes through the room
  const std::uint64_t before = s.tick();
  s.frames(1, kBeat);
  full.disconnect();
  ASSERT_FALSE(armed);
  EXPECT_EQ(s.game("t1"), nullptr);
  s.frames(1, kBeat);
  EXPECT_TRUE(s.focused("t1"));
  EXPECT_EQ(s.gate("t1"), "0") << "with the focus still its own";
  EXPECT_EQ(s.leaf("ariadne.input.keys", "t1"), "[]");
  s.frames(8, kBeat);
  EXPECT_EQ(s.game("t1"), nullptr) << "no other one";
  EXPECT_EQ(holding(s.warned, "arena: the game stopped: the disk is full"), 1) << lines(s.warned);
  EXPECT_EQ(holding(s.warned, "arena: "), 1) << lines(s.warned);
  EXPECT_EQ(s.game(), own);
  EXPECT_EQ(s.tick(), before + 10u * 32u);
}

// While a message box shows no game takes input, whoever opened it. An application's takes the
// focus back to the document, whose game, at rest behind that application, does not start for it.
TEST(ArenaRuntime, AnApplicationsDialogStartsNoGame) {
  NEEDS_YAML();
  Stage s("arena_runtime_app_dialog", "ui.shell");
  s.load(s.write("shell.ari", game_doc("Shell", kApps)));
  ASSERT_TRUE(
      s.open("t1", s.write("tier.ari", game_doc("Tier", std::string(kAsksKeys) + kAsksTheUser))))
      << s.leaf("apps.t1.error");
  ASSERT_TRUE(s.focus("t1"));
  s.frames(5, kBeat);
  ASSERT_EQ(s.phase("t1"), "play");
  ASSERT_EQ(s.gate(), "0");
  ASSERT_EQ(s.phase(), "paused");

  s.put("includes.t1.ask", "1");
  s.frames(1, kBeat);
  ASSERT_EQ(times(s.be.drawn, "Sure?"), 1) << lines(s.be.drawn);
  for (int i = 0; i < 6; ++i) {
    s.frames(1, kBeat);
    ASSERT_TRUE(s.focused("")) << "the dialog has it";
    EXPECT_EQ(s.gate(), "0") << i;
    EXPECT_EQ(s.phase(), "paused") << i;
    EXPECT_EQ(s.gate("t1"), "0") << i;
    EXPECT_EQ(s.phase("t1"), "paused") << i;
  }
  s.be.press = "OK";
  s.frames(1, kBeat);
  s.be.press.clear();
  EXPECT_EQ(s.leaf("answer", "t1"), "OK");
  EXPECT_EQ(s.gate(), "0");
  s.frames(1, kBeat);
  EXPECT_TRUE(s.focused("t1"));
  EXPECT_EQ(s.gate("t1"), "1");
  EXPECT_EQ(s.gate(), "0");
  s.frames(5, kBeat);
  EXPECT_EQ(s.phase("t1"), "play");
  EXPECT_EQ(s.phase(), "paused");
}

// What an application asks the user for takes the focus back to the document as it opens (SH20
// F0): a game of the document's, at rest behind another application, does not start for it. The
// prompt blocks nothing: a click on the game's window gives the game its input, the prompt still
// up.
TEST(ArenaRuntime, AnApplicationsAskStartsNoGame) {
  NEEDS_YAML();
  Stage s("arena_runtime_app_ask", "ui.shell");
  s.be.reports = true;
  s.load(s.write("shell.ari", game_doc("Shell", R"(root:
  - mounts: apps
    grants: { grant: [delegate.keys], ask: [delegate.pointer] }
)")));
  ASSERT_TRUE(s.open("t1", s.write("tier.ari", game_doc("Tier", kAsksKeys))))
      << s.leaf("apps.t1.error");
  ASSERT_TRUE(s.focus("t1"));
  s.frames(5, kBeat);
  ASSERT_EQ(s.phase("t1"), "play");
  ASSERT_EQ(s.phase(), "paused");

  s.put("apps.t2.uri", s.write("pointer.ari", R"(meta: { name: Pointer, min_libcvc: "0.0.0" }
requires: [delegate.pointer]
root:
  - text: pointer
)"));
  ASSERT_TRUE(s.until([&] { return times(s.be.buttons, "Deny") == 1; })) << lines(s.be.drawn);
  ASSERT_TRUE(s.until([&] { return s.be.focus == "Pointer asks" && s.focused(""); })) << s.be.focus;
  for (int i = 0; i < 6; ++i) {
    s.frames(1, kBeat);
    EXPECT_EQ(s.gate(), "0") << i;
    EXPECT_EQ(s.phase(), "paused") << i;
    EXPECT_EQ(s.gate("t1"), "0") << i;
  }
  s.be.focus = "Shell"; // a click on it
  s.frames(6, kBeat);
  ASSERT_EQ(times(s.be.buttons, "Deny"), 1) << "still up";
  EXPECT_EQ(s.gate(), "1");
  EXPECT_EQ(s.phase(), "play");
  EXPECT_EQ(s.gate("t1"), "0");
}

// The document's own dialog rests its game too, and leaves it the gamepads' readings, as in a
// document with no arena. A modal: window of its own, which may hold the canvas, stops nothing.
TEST(ArenaRuntime, TheDocumentsOwnDialogRestsItsGame) {
  NEEDS_YAML();
  Stage s("arena_runtime_dialog");
  s.load(s.write("tier.ari", game_doc("Tier", kAsksTheUser)));
  s.frames(1, kBeat);
  ASSERT_EQ(s.gate(), "1");
  ASSERT_EQ(s.phase(), "play");
  s.put("ask", "1");
  s.frames(2, kBeat);
  ASSERT_EQ(times(s.be.drawn, "Sure?"), 1) << lines(s.be.drawn);
  EXPECT_EQ(s.gate(), "0");
  EXPECT_EQ(s.phase(), "paused");
  s.rt().post_pad(0, {{"RightX", 1.0}});
  s.frames(1, kBeat);
  EXPECT_EQ(s.leaf("ariadne.input.pad"), R"({"RightX":1})");
  s.rt().post_pad(0, {});
  s.be.press = "OK";
  s.frames(1, kBeat);
  s.be.press.clear();
  EXPECT_EQ(s.leaf("answer"), "OK");
  s.frames(1, kBeat);
  EXPECT_EQ(s.gate(), "1");
  s.frames(4, kBeat);
  EXPECT_EQ(s.phase(), "play");

  s.load(s.write("modal.ari", game_doc("Modal", R"(root:
  - window: Board
    id: board
    modal: true
    children:
      - text: the board
)")));
  s.frames(4, kBeat);
  EXPECT_EQ(times(s.be.drawn, "the board"), 1) << lines(s.be.drawn);
  EXPECT_EQ(s.gate(), "1");
  EXPECT_EQ(s.phase(), "play");
}

// Two apps, each with its document on its own thread, in both orders: each has its own keys.
TEST(ArenaRuntime, TwoAppsPlayTheirOwn) {
  NEEDS_YAML();
  const auto play = [](const std::string &name, const std::string &key, double *x,
                       std::string *room) {
    Stage s(name);
    s.load(s.write("tier.ari", game_doc("Tier")));
    s.frames(1, kTick);
    s.hold(key);
    *x = s.x();
    *room = s.game() ? s.game()->room() : std::string();
  };
  for (const bool left_first : {true, false}) {
    double left = 0.0, right = 0.0;
    std::string left_room, right_room;
    const std::string tag = left_first ? "1" : "2";
    const auto go_left = [&] { play("arena_runtime_left" + tag, "A", &left, &left_room); };
    const auto go_right = [&] { play("arena_runtime_right" + tag, "D", &right, &right_room); };
    std::thread first = left_first ? std::thread(go_left) : std::thread(go_right);
    std::thread second = left_first ? std::thread(go_right) : std::thread(go_left);
    first.join();
    second.join();
    EXPECT_EQ(left, kLeftStop);
    EXPECT_EQ(right, kRightStop);
    EXPECT_EQ(left_room, "local");
    EXPECT_EQ(right_room, "local");
  }
}

// Restart starts the document again, and its game with it: once its state: is written again, which
// the new game draws over.
TEST(ArenaRuntime, ARestartStartsAnotherGame) {
  NEEDS_YAML();
  Stage s("arena_runtime_restart", "ui.shell");
  s.load(s.write("shell.ari", kShell));
  ASSERT_TRUE(s.open("t1", s.write("tier.ari", game_doc("Tier", std::string(kAsksKeys) +
                                                                    R"(state:
  game:
    shapes:
      banner: { text: Loading }
      score: { text: none }
)")))) << s.leaf("apps.t1.error");
  EXPECT_EQ(s.banner("t1"), "Click to play") << "over its seed";
  EXPECT_EQ(s.leaf("game.shapes.score.text", "t1"), "0");
  ASSERT_TRUE(s.focus("t1"));
  s.frames(5, kBeat);
  s.hold("D");
  ASSERT_EQ(s.x("t1"), kRightStop);

  s.be.pick = "Restart Tier";
  s.frames(1, kBeat);
  s.be.pick.clear();
  EXPECT_EQ(s.game("t1"), nullptr) << "its game went with its state";
  s.rt().render();
  EXPECT_EQ(s.banner("t1"), "Loading") << "seeded again";
  s.drain();
  ASSERT_NE(s.game("t1"), nullptr);
  EXPECT_EQ(s.tick("t1"), 1u);
  EXPECT_EQ(s.x("t1"), kMiddle);
  EXPECT_EQ(s.banner("t1"), s.gate("t1") == "1" ? "Press launch" : "Click to play");
  EXPECT_EQ(s.leaf("game.shapes.score.text", "t1"), "0");
  EXPECT_EQ(s.leaf("arena.status.seats.s4", "t1"), "you");
}

// An application that quits, or whose entry goes, leaves its room and its input at rest. Opened
// again it has a new game.
TEST(ArenaRuntime, AClosedGameLeavesItsInputAtRest) {
  NEEDS_YAML();
  for (const bool quits : {true, false}) {
    Stage s(quits ? "arena_runtime_quit" : "arena_runtime_close", "ui.shell");
    s.load(s.write("shell.ari", kShell));
    const std::string tier = s.write("tier.ari", game_doc("Tier", kAsksKeys));
    ASSERT_TRUE(s.open("t1", tier)) << s.leaf("apps.t1.error");
    const std::string room = s.game("t1") ? s.game("t1")->room() : std::string();
    ASSERT_FALSE(room_empty(s.app, room));
    ASSERT_TRUE(s.focus("t1"));
    s.down("D");
    s.rt().post_pad(0, {{"RightX", 1.0}});
    s.frames(5, kBeat);
    ASSERT_EQ(s.gate("t1"), "1");
    ASSERT_EQ(s.leaf("ariadne.input.keys", "t1"), R"(["D"])");
    ASSERT_EQ(s.leaf("ariadne.input.pads.0", "t1"), R"({"RightX":1})");
    if (quits) {
      ASSERT_TRUE(s.rt().quit_mounted(s.at("", "t1")));
    } else {
      cvc::state::instance(s.app)("ui.shell.apps").removeChild("t1");
    }
    s.frames(4, kBeat);
    EXPECT_EQ(s.game("t1"), nullptr) << quits;
    EXPECT_TRUE(room_empty(s.app, room)) << quits;
    EXPECT_EQ(s.gate("t1"), "0") << quits;
    EXPECT_EQ(s.leaf("ariadne.input.keys", "t1"), "[]") << quits;
    EXPECT_EQ(s.leaf("ariadne.input.pads.0", "t1"), "{}") << quits;
    if (quits)
      continue;
    ASSERT_TRUE(s.open("t1", tier)) << s.leaf("apps.t1.error");
    EXPECT_EQ(s.tick("t1"), 1u) << "its state is the old one, its game is not";
    EXPECT_EQ(s.phase("t1"), "paused");
  }
}

// A load: in a closed window has not started: its document's state: and init: run as it is first
// drawn, and its game after them.
TEST(ArenaRuntime, ALoadInAClosedWindowPlaysOnceShown) {
  NEEDS_YAML();
  Stage s("arena_runtime_closed_window", "ui.shell");
  s.write("mini.ari", R"(meta: { name: Mini, min_libcvc: "0.0.0" }
arena: { kind: bricks@1, draw: { bind: game } }
state:
  game: { shapes: { banner: { text: Loading } } }
root:
  - text: playing
)");
  s.put("tree.cabinet.open", "0");
  s.load(s.write("shell.ari", R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - window: Cabinet
    id: cabinet
    closable: true
    children:
      - load: mini.ari
        as: mini
)"));
  s.frames(5, kBeat);
  std::vector<ari::Runtime::SceneMount> mounts;
  ASSERT_TRUE(s.rt().scene_mounts(mounts));
  ASSERT_EQ(mounts.size(), 1u);
  EXPECT_EQ(mounts[0].scope, s.at("", "mini"));
  EXPECT_EQ(mounts[0].serial, 0u);
  EXPECT_EQ(s.game("mini"), nullptr);
  EXPECT_FALSE(there(s.app, s.at("arena", "mini")));

  s.put("tree.cabinet.open", "1");
  s.frames(1, kBeat);
  ASSERT_TRUE(s.rt().scene_mounts(mounts));
  ASSERT_EQ(mounts.size(), 1u);
  EXPECT_NE(mounts[0].serial, 0u);
  EXPECT_EQ(mounts[0].place, 0u) << "it runs in this process";
  EXPECT_EQ(s.tick("mini"), 1u);
  EXPECT_EQ(s.banner("mini"), "Click to play");
}

// A reload keeps the mounted games as they are, and starts the document's own again.
TEST(ArenaRuntime, AReloadKeepsAMountedGame) {
  NEEDS_YAML();
  Stage s("arena_runtime_reload", "ui.shell");
  const std::string shell = s.write("shell.ari", game_doc("Shell", kApps));
  s.load(shell);
  ASSERT_TRUE(s.open("t1", s.write("tier.ari", game_doc("Tier", kAsksKeys))))
      << s.leaf("apps.t1.error");
  s.frames(5, kBeat);
  const ari::arena_host *const kept = s.game("t1");
  ASSERT_NE(kept, nullptr);
  ASSERT_EQ(s.tick("t1"), 1u + 5u * 32u);
  s.load(shell);
  s.art.set_frame_step(kBeat);
  s.drain(); // before the new tree is drawn
  EXPECT_EQ(s.game("t1"), kept);
  EXPECT_EQ(s.tick("t1"), 1u + 6u * 32u);
  EXPECT_EQ(s.tick(), 1u) << "the document's own starts again";
  s.frames(3, kBeat);
  EXPECT_EQ(s.game("t1"), kept);
  EXPECT_EQ(s.tick("t1"), 1u + 9u * 32u);
  EXPECT_EQ(s.tick(), 1u + 3u * 32u);
}

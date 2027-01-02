/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A document's arena, played alone (docs/roadmap/ARIADNE_CANVAS_CV10.md 6.10, 8.2, 10.2 and 10.3):
// arena_host and arena_picture on a bare app. No Runtime: the test writes the leaves one writes in
// the document's scope (ariadne.input.on, .keys, .pads.0) and gives the seconds of each frame, so
// nothing here reads the time. What a Runtime does with a host is arena_host_runtime_test's, what
// a key does to an intent arena_player_test's, and what the game does arena_test's.
//
// A frame here is two ticks at 120 Hz unless a test says otherwise, exactly: 1/60 is twice 1/120
// in doubles too. A frame of whole ticks draws the state before the last tick.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cvc/ariadne/arena.h>
#include <cvc/ariadne/arena_host.h>
#include <cvc/ariadne/arena_picture.h>
#include <cvc/ariadne/arena_spec.h>
#include <cvc/ariadne/arena_world.h>
#include <cvc/ariadne/avatar_sim.h>
#include <cvc/ariadne/conference/room_arena.h>
#include <cvc/ariadne/conference/room_intrinsics.h>
#include <cvc/ariadne/holon_sync.h>
#include <cvc/ariadne/world_worker.h>
#include <cvc/core/app.h>
#include <cvc/core/text.h>
#include <cvc/state/state.h>
#include <functional>
#include <gtest/gtest.h>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace ra = cvc::ariadne;
namespace arena = cvc::ariadne::arena;
namespace conf = cvc::ariadne::conference;

namespace {

using names = std::set<std::string>;
using leaves = std::map<std::string, std::string>;

constexpr double kTick = 1.0 / 120.0;
constexpr double kFrame = 1.0 / 60.0;
constexpr const char *kLevel1Digest =
    "6eba073629c378b2d14bbe79e03a996a869ced28081738c517a63f0df7f3b5a7";

std::string leaf(cvc::app &app, const std::string &path) {
  cvc::state *n = app.root().findDescendant(path);
  return n ? n->value() : std::string("<missing>");
}

// A leaf's comma-separated numbers.
std::vector<double> numbers(const std::string &text) {
  std::vector<double> out;
  std::string_view rest = text;
  while (!rest.empty()) {
    double v = 0.0;
    const std::size_t n = cvc::text::read_number(rest, v);
    if (n == 0) {
      ADD_FAILURE() << "no number at '" << rest << "'";
      break;
    }
    out.push_back(v);
    rest.remove_prefix(std::min(rest.size(), n + 1)); // and its comma
  }
  return out;
}

names both(names a, const names &b) {
  a.insert(b.begin(), b.end());
  return a;
}
// What A has and B has not.
names beyond(const names &a, const names &b) {
  names out;
  for (const std::string &n : a)
    if (!b.count(n))
      out.insert(n);
  return out;
}

// The design's example, but for its look: its shapes under `game`, the default rules.
ra::arena_spec example() {
  ra::arena_spec spec;
  spec.draw.bind = "game";
  return spec;
}

arena::level level_of(const std::vector<std::string_view> &rows) {
  arena::level l;
  std::string why;
  EXPECT_TRUE(arena::parse_level_rows(rows, l, &why)) << why;
  return l;
}
constexpr std::string_view kNone = "............";
// One brick, in the top left corner: a ball that goes straight up from the middle misses it.
arena::level corner_level() {
  return level_of({"1...........", kNone, kNone, kNone, kNone, kNone, kNone, kNone});
}
// The same, and one over x from 12 to 14, its bottom at 22.
arena::level two_brick_level() {
  return level_of({"1...........", kNone, kNone, kNone, kNone, kNone, kNone, "......1....."});
}
// One brick of three hits, over x from 12 to 14.
arena::level hard_level() {
  return level_of({kNone, kNone, kNone, kNone, kNone, kNone, kNone, "......3....."});
}
arena::level next_level() {
  return level_of({kNone, kNone, "..2......2..", kNone, kNone, kNone, kNone, kNone});
}

int in_flight(const arena::state &s) {
  int n = 0;
  for (int i = 0; i < s.ball_count; ++i)
    n += s.balls[i].held_by == 0;
  return n;
}

// Every leaf an arena draws, by its name in the document's shapes, or "status." and its name.
leaves drawn_in(cvc::app &app, const std::string &scope) {
  leaves out;
  const std::pair<std::string, std::string> roots[] = {{scope + "game.shapes.", ""},
                                                       {scope + "arena.status.", "status."}};
  for (const auto &[base, prefix] : roots)
    if (cvc::state *n = app.root().findDescendant(base.substr(0, base.size() - 1)))
      for (const std::string &full : n->children()) {
        cvc::state *c = app.root().findDescendant(full);
        if (c && c->numChildren() == 0)
          out[prefix + full.substr(base.size())] = c->value();
      }
  return out;
}

struct where {
  std::string scope = "doc";
  std::string room = "local";
  std::vector<arena::level> levels;
  bool on = true;
};

// A document with an arena, and its user.
struct cabinet {
  cvc::app &app;
  std::string prefix; // the scope and a '.', or empty
  std::vector<std::string> warnings;
  std::unique_ptr<ra::arena_host> host;

  explicit cabinet(cvc::app &a, ra::arena_spec spec = example(), where at = {})
      : app(a), prefix(at.scope.empty() ? std::string() : at.scope + ".") {
    takes_input(at.on);
    hold({});
    ra::arena_host::options opt;
    opt.scope = at.scope;
    opt.room = at.room;
    opt.levels = std::move(at.levels);
    opt.warn = [this](const std::string &line) { warnings.push_back(line); };
    std::string why;
    host = ra::arena_host::make(app, std::make_shared<const ra::arena_spec>(std::move(spec)),
                                std::move(opt), &why);
    EXPECT_NE(host, nullptr) << why;
  }

  // ── the user ──
  void set(const std::string &path, const std::string &text) {
    app.root()(prefix + path).value(text);
  }
  void takes_input(bool on) { set("ariadne.input.on", on ? "1" : "0"); }
  void hold(const std::vector<std::string> &keys) {
    std::string list;
    for (const std::string &k : keys)
      list += (list.empty() ? "\"" : ",\"") + k + "\"";
    set("ariadne.input.keys", "[" + list + "]");
  }
  void pad(const std::string &readings) { set("ariadne.input.pads.0", readings); }

  // ── time ──
  void frame(double dt = kFrame) { host->frame(dt); }
  void frames(int n) {
    for (int i = 0; i < n; ++i)
      frame();
  }
  // Frames until DONE, for at most SECONDS.
  bool until(const std::function<bool()> &done, double seconds) {
    for (int i = 0; i < static_cast<int>(seconds * 60.0); ++i) {
      if (done())
        return true;
      frame();
    }
    return done();
  }
  // Press, one frame, and let go, one more.
  void tap(const std::string &key) {
    hold({key});
    frame();
    hold({});
    frame();
  }
  // Six frames to the right, the keys' ramp: 224/64 of a full frame's 4/15, to x 12.93, near the
  // middle of a brick over x from 12 to 14.
  void step_right() {
    hold({"D"});
    frames(6);
    hold({});
    frame();
    EXPECT_NEAR(me().x, 12.0 + 3.5 * 4.0 / 15.0, 1e-9);
  }
  // Launches, walks out from under the ball, and waits until the last life is lost.
  void lose() {
    hold({"Space"});
    frame();
    hold({"A"});
    ASSERT_TRUE(until([this] { return state().ph == arena::phase::game_over; }, 10.0));
  }

  // ── what there is ──
  const arena::state &state() const { return host->game()->state(); }
  int seat() const { return host->game()->seat_of("you"); }
  const arena::seat &me() const { return state().seats[seat() - 1]; }
  std::string shape(const std::string &name) const {
    return leaf(app, prefix + "game.shapes." + name);
  }
  std::string status(const std::string &name) const {
    return leaf(app, prefix + "arena.status." + name);
  }
  std::string intent(const std::string &name) const {
    return leaf(app, conf::room_participant_path(host->room(), "you") + ".intent." + name);
  }
  std::uint64_t seat_asks() const {
    return conf::read_arena_seat_request(app, host->room(), "you").seq;
  }
  std::uint64_t pause_asks() const {
    return conf::read_arena_pause_request(app, host->room(), "you").seq;
  }
  leaves drawn() const { return drawn_in(app, prefix); }

  // One frame, and which leaves it changed: each was written once, and no other was.
  names changed(double dt = kFrame) {
    const leaves before = drawn();
    const std::uint64_t writes = host->picture().writes();
    frame(dt);
    names out;
    for (const auto &[name, text] : drawn()) {
      const auto it = before.find(name);
      if (it == before.end() || it->second != text)
        out.insert(name);
    }
    EXPECT_EQ(host->picture().writes() - writes, out.size());
    return out;
  }
};

// A game of one life: what `lose` ends.
ra::arena_spec one_life() {
  ra::arena_spec spec = example();
  spec.game.rules.lives = 1;
  return spec;
}

ra::arena_spec attract() {
  ra::arena_spec spec = example();
  spec.attract = true;
  return spec;
}

ra::arena_spec with_bots(std::uint8_t bots, std::uint32_t seats = 4) {
  ra::arena_spec spec = example();
  spec.game.rules.bots = bots;
  spec.game.rules.seats = seats;
  return spec;
}

} // namespace

// ── 1. the room, the seat, the level ────────────────────────────────────────────────────────────

// `start: play`: the first frame, however long, is the first tick alone, with the user in seat 4 at
// level 1, their ball in hand.
TEST(ArenaHost, TheFirstFrameSeatsYouAtLevelOne) {
  cvc::app app;
  cabinet c(app);
  ASSERT_EQ(c.host->room(), "local");
  c.frame(0.3);
  EXPECT_EQ(c.state().tick, 1u);
  EXPECT_FALSE(c.state().attract);
  EXPECT_EQ(c.seat(), 4);
  EXPECT_EQ(conf::read_arena_seat(app, "local", 4), "you");
  EXPECT_EQ(conf::room_roster(app, "local").size(), 1u);
  EXPECT_EQ(in_flight(c.state()), 0);

  EXPECT_EQ(c.status("seats.s4"), "you");
  for (const char *other : {"seats.s1", "seats.s2", "seats.s3"})
    EXPECT_EQ(c.status(other), "") << other;
  EXPECT_EQ(c.status("phase"), "play");
  EXPECT_EQ(c.status("level"), "1");
  EXPECT_EQ(c.status("lives"), "3");
  EXPECT_EQ(c.status("score"), "0");
  EXPECT_EQ(c.status("digest"), kLevel1Digest) << "seed 7301, the default";

  EXPECT_EQ(c.shape("goalie.at"), "12,1.3");
  EXPECT_EQ(c.shape("goalie.frames"), "3") << "seat 4's colour";
  EXPECT_EQ(c.shape("goalie.alphas"), "1");
  EXPECT_EQ(c.shape("goalie.w"), "3.75");
  EXPECT_EQ(c.shape("goalie.h"), "0.4");
  EXPECT_EQ(c.shape("paddles.at"), "");
  EXPECT_EQ(c.shape("balls.at"), "12,1.75");
  EXPECT_EQ(c.shape("balls.frames"), "3");
  EXPECT_EQ(c.shape("balls.w"), "0.5");
  EXPECT_EQ(c.shape("lane1.visible"), "1");
  EXPECT_EQ(c.shape("lane2.visible"), "0");
  EXPECT_EQ(c.shape("tag1.text"), "Goalie");
  EXPECT_EQ(c.shape("tag2.text"), "");
  EXPECT_EQ(c.shape("banner.text"), "Press launch");
}

// Level 1's rows and tones as the levels digest pins them: row 0 is ".....22....." with tones
// "011101010000", row 5 "..*111111*..".
TEST(ArenaHost, TheBricksAreTheLevels) {
  cvc::app app;
  cabinet c(app);
  c.frame();
  const std::vector<double> at = numbers(c.shape("bricks.at"));
  const std::vector<double> frames = numbers(c.shape("bricks.frames"));
  const std::vector<double> alphas = numbers(c.shape("bricks.alphas"));
  ASSERT_EQ(at.size(), 192u);
  ASSERT_EQ(frames.size(), 96u);
  ASSERT_EQ(alphas.size(), 96u);
  EXPECT_EQ(at[0], 1.0);
  EXPECT_EQ(at[1], 27.625);
  EXPECT_EQ(at[2 * 95], 23.0);
  EXPECT_EQ(at[2 * 95 + 1], 22.375);
  EXPECT_EQ(alphas[0], 0.0) << "an empty cell";
  EXPECT_EQ(alphas[5], 1.0);
  EXPECT_EQ(frames[5], 3.0) << "two hits, tone 1";
  EXPECT_EQ(frames[6], 2.0) << "two hits, tone 0";
  EXPECT_EQ(frames[5 * 12 + 2], 9.0) << "a split brick";
  EXPECT_EQ(c.shape("bricks.w"), "2");
  EXPECT_EQ(c.shape("bricks.h"), "0.75");
}

// `start: attract`: four bots, and no seat asked for, until the user's first launch.
TEST(ArenaHost, AttractIsFourBotsUntilALaunch) {
  cvc::app app;
  cabinet c(app, attract());
  c.frame();
  EXPECT_EQ(c.state().tick, 1u);
  EXPECT_EQ(c.status("phase"), "attract");
  for (const char *seat : {"seats.s1", "seats.s2", "seats.s3", "seats.s4"})
    EXPECT_EQ(c.status(seat), "bot") << seat;
  EXPECT_EQ(c.shape("goalie.alphas"), "0.6");
  EXPECT_EQ(c.shape("paddles.at"), "12,3.3,12,5.3,12,7.3");
  EXPECT_EQ(c.shape("paddles.frames"), "2,1,0") << "seats 3, 2 and 1, bottom first";
  EXPECT_EQ(c.shape("paddles.alphas"), "0.6,0.6,0.6");
  EXPECT_EQ(c.shape("tag1.text"), "Goalie, bot");
  EXPECT_EQ(c.shape("tag4.text"), "Lane 4, bot");
  EXPECT_EQ(c.shape("banner.text"), "Press launch");
  c.frames(5);
  c.tap("A");
  c.tap("P");
  EXPECT_TRUE(c.state().attract) << "only launch starts it";
  EXPECT_EQ(c.state().pause, arena::pause_mode::running);
  EXPECT_EQ(c.seat_asks(), 0u);

  c.hold({"Space"});
  c.frame();
  EXPECT_EQ(c.seat_asks(), 1u);
  EXPECT_FALSE(c.state().attract);
  EXPECT_EQ(c.status("seats.s4"), "you");
  EXPECT_EQ(c.status("seats.s1"), "");
  EXPECT_EQ(c.status("phase"), "play");
  EXPECT_EQ(c.status("digest"), kLevel1Digest);
  EXPECT_EQ(c.shape("goalie.alphas"), "1");
}

// The press that takes a seat launches nothing, however many ticks its frame has, nor while it is
// held; the next one launches.
TEST(ArenaHost, ThePressThatSeatsLaunchesNothing) {
  for (const int steps : {1, 2, 4}) {
    SCOPED_TRACE(steps);
    cvc::app app;
    cabinet c(app, attract());
    c.frames(3);
    const std::uint64_t tick = c.state().tick;
    c.hold({"Space"});
    c.frame(steps * kTick);
    EXPECT_EQ(c.state().tick, tick + steps);
    ASSERT_EQ(c.seat(), 4);
    EXPECT_EQ(in_flight(c.state()), 0);
    c.frames(60);
    EXPECT_EQ(in_flight(c.state()), 0) << "held";
    c.hold({});
    c.frame();
    EXPECT_EQ(in_flight(c.state()), 0);
    c.hold({"Space"});
    c.frame();
    EXPECT_EQ(in_flight(c.state()), 1);
  }
}

// ── 2. keys and gamepad ─────────────────────────────────────────────────────────────────────────

// The ramp of a press is a tenth of a second, in 64ths; letting go stops the paddle in that frame.
TEST(ArenaHostInput, AHeldKeyMovesYourPaddle) {
  cvc::app app;
  cabinet c(app);
  c.frame();
  c.hold({"A"});
  c.frame();
  EXPECT_EQ(c.intent("steer"), "0.171875") << "11/64, positive to the left";
  EXPECT_EQ(c.me().axis64, -11);
  EXPECT_LT(c.me().x, 12.0);
  c.frames(5);
  EXPECT_EQ(c.intent("steer"), "1");
  EXPECT_EQ(c.me().axis64, -64);
  const double x = c.me().x;
  c.frame();
  EXPECT_NEAR(x - c.me().x, 16.0 * kFrame, 1e-9) << "16 units a second";
  const double let_go = c.me().x;
  c.hold({});
  c.frame();
  EXPECT_EQ(c.intent("steer"), "0");
  EXPECT_EQ(c.me().x, let_go);
  c.hold({"Right"});
  c.frame();
  EXPECT_EQ(c.me().axis64, 11);
  EXPECT_GT(c.me().x, let_go);
}

TEST(ArenaHostInput, AStickMovesItByItsShare) {
  cvc::app app;
  cabinet c(app);
  c.frame();
  c.pad(R"({"LeftX":-0.575})"); // half of the way from the dead zone's 0.15 to 1
  c.frame();
  EXPECT_EQ(c.intent("steer"), "0.5");
  EXPECT_EQ(c.me().axis64, -32);
  EXPECT_NEAR(12.0 - c.me().x, 8.0 * kFrame, 1e-9);
  c.pad(R"({"LeftX":-0.1})");
  c.frame();
  EXPECT_EQ(c.me().axis64, 0) << "in the dead zone";
}

TEST(ArenaHostInput, SpaceAndTheGamepadsALaunch) {
  for (const bool pad : {false, true}) {
    SCOPED_TRACE(pad);
    cvc::app app;
    cabinet c(app);
    c.frames(3);
    ASSERT_EQ(in_flight(c.state()), 0);
    if (pad)
      c.pad(R"({"A":1})");
    else
      c.hold({"Space"});
    c.frame();
    EXPECT_EQ(c.intent("jump"), "1");
    EXPECT_EQ(in_flight(c.state()), 1);
    EXPECT_EQ(c.shape("banner.text"), "");
  }
}

// Down in a frame that steps nothing, up in the next: the tick after it still sees a launch.
TEST(ArenaHostInput, AOneFrameTapLaunches) {
  cvc::app app;
  cabinet c(app);
  c.frames(3);
  const std::uint64_t tick = c.state().tick;
  c.hold({"Space"});
  c.frame(kTick / 4);
  ASSERT_EQ(c.state().tick, tick);
  c.hold({});
  c.frame(kTick);
  ASSERT_EQ(c.state().tick, tick + 1);
  EXPECT_EQ(in_flight(c.state()), 1);
}

// ── 3. the gate ─────────────────────────────────────────────────────────────────────────────────

// The frame in which the scope stops taking input: a zero intent and the pause at the same tick.
// When it takes input again, the kernel's second of countdown, and what was held all along is not
// the game's.
TEST(ArenaHostGate, ShutItStopsAndPausesAndOpenItGoesOn) {
  cvc::app app;
  cabinet c(app);
  c.frame();
  c.hold({"Space"});
  c.frame();
  c.hold({"Space", "A"});
  c.frames(10);
  ASSERT_EQ(c.me().axis64, -64);
  const double x = c.me().x, ball = c.state().balls[0].y;

  c.takes_input(false);
  c.frame();
  EXPECT_EQ(c.intent("steer"), "0");
  EXPECT_EQ(c.intent("jump"), "0");
  EXPECT_EQ(c.me().axis64, 0);
  EXPECT_EQ(c.me().x, x);
  EXPECT_EQ(c.state().balls[0].y, ball);
  EXPECT_EQ(c.state().pause, arena::pause_mode::paused);
  EXPECT_EQ(c.status("phase"), "paused");
  EXPECT_EQ(c.shape("banner.text"), "Click to play");
  c.frames(120);
  EXPECT_EQ(c.state().pause, arena::pause_mode::paused);
  EXPECT_EQ(c.pause_asks(), 1u);

  c.takes_input(true);
  for (int k = 1; k < 60; ++k) {
    c.frame();
    ASSERT_EQ(c.state().pause, arena::pause_mode::countdown) << k;
    ASSERT_EQ(c.state().countdown_left, 120u - 2u * k);
  }
  EXPECT_EQ(c.status("phase"), "countdown");
  EXPECT_EQ(c.shape("banner.text"), "Get ready");
  EXPECT_EQ(c.state().balls[0].y, ball);
  EXPECT_EQ(c.me().x, x) << "A was down when it opened";
  c.frame();
  EXPECT_EQ(c.state().pause, arena::pause_mode::running);
  c.frame();
  EXPECT_NE(c.state().balls[0].y, ball);
  EXPECT_EQ(c.pause_asks(), 2u);
  c.hold({});
  c.frame();
  c.hold({"A"});
  c.frame();
  EXPECT_LT(c.me().x, x) << "pressed again";
}

// P in the frame before the scope stops taking input: the player's own pause, which stays.
TEST(ArenaHostGate, ThePlayersOwnPauseStays) {
  cvc::app app;
  cabinet c(app);
  c.frame();
  c.tap("Space");
  c.hold({"P"});
  c.frame();
  ASSERT_EQ(c.state().pause, arena::pause_mode::paused);
  EXPECT_EQ(c.shape("banner.text"), "Paused");
  c.takes_input(false);
  c.frame();
  EXPECT_EQ(c.shape("banner.text"), "Click to play");
  c.hold({});
  c.takes_input(true);
  c.frames(120);
  EXPECT_EQ(c.state().pause, arena::pause_mode::paused);
  EXPECT_EQ(c.shape("banner.text"), "Paused");
  EXPECT_EQ(c.pause_asks(), 1u) << "nothing more to ask";
  c.tap("P");
  EXPECT_EQ(c.state().pause, arena::pause_mode::countdown);
  c.frames(60);
  EXPECT_EQ(c.state().pause, arena::pause_mode::running);
}

// ... but not past the seat: whoever paused, gave it up and takes another plays a new game, which
// runs.
TEST(ArenaHostGate, ThePlayersOwnPauseEndsWithTheSeat) {
  cvc::app app;
  cabinet c(app);
  c.frame();
  c.tap("P");
  ASSERT_EQ(c.state().pause, arena::pause_mode::paused);
  conf::request_arena_seat(app, c.host->room(), "you", false);
  c.frame();
  ASSERT_EQ(c.seat(), 0);
  ASSERT_TRUE(c.state().attract) << "nobody is left";
  EXPECT_EQ(c.state().pause, arena::pause_mode::running);
  c.frame();
  c.hold({"Space"});
  c.frame();
  ASSERT_EQ(c.seat(), 4);
  EXPECT_FALSE(c.state().attract);
  EXPECT_EQ(c.state().pause, arena::pause_mode::running);
  EXPECT_EQ(c.shape("banner.text"), "Press launch");
  c.hold({});
  c.frame();
  c.tap("Space");
  EXPECT_EQ(in_flight(c.state()), 1);
}

// P during the countdown that opening starts pauses the game again; P held as it opens does not.
TEST(ArenaHostGate, PJustAfterItOpens) {
  for (const bool held : {false, true}) {
    SCOPED_TRACE(held);
    cvc::app app;
    cabinet c(app);
    c.frame();
    c.tap("Space");
    c.takes_input(false);
    c.frame();
    if (held)
      c.hold({"P"});
    c.takes_input(true);
    c.frame();
    ASSERT_EQ(c.state().pause, arena::pause_mode::countdown);
    c.hold({"P"});
    c.frame();
    if (held) {
      EXPECT_EQ(c.state().pause, arena::pause_mode::countdown);
      EXPECT_EQ(c.state().countdown_left, 116u);
    } else {
      EXPECT_EQ(c.state().pause, arena::pause_mode::paused);
      EXPECT_EQ(c.shape("banner.text"), "Paused");
      c.hold({});
      c.frames(120);
      EXPECT_EQ(c.state().pause, arena::pause_mode::paused);
    }
  }
}

// The seat and the pause at the first tick: nothing plays behind the user's back.
TEST(ArenaHostGate, AGameThatStartsShutStartsPaused) {
  cvc::app app;
  where at;
  at.on = false;
  cabinet c(app, example(), at);
  c.frame();
  EXPECT_EQ(c.seat(), 4);
  EXPECT_EQ(c.state().pause, arena::pause_mode::paused);
  EXPECT_EQ(c.shape("banner.text"), "Click to play");
  c.frames(600); // longer than automatic launch waits
  EXPECT_EQ(in_flight(c.state()), 0);
  c.takes_input(true);
  c.frames(60);
  EXPECT_EQ(c.state().pause, arena::pause_mode::running);
  EXPECT_EQ(c.shape("banner.text"), "Press launch");
}

// Bots play whoever has the input, and a launch key pressed elsewhere starts nothing.
TEST(ArenaHostGate, AttractDoesNotPause) {
  cvc::app app;
  where at;
  at.on = false;
  cabinet c(app, attract(), at);
  c.hold({"Space"});
  c.frames(100);
  EXPECT_EQ(c.state().tick, 199u);
  EXPECT_TRUE(c.state().attract);
  EXPECT_EQ(c.state().pause, arena::pause_mode::running);
  EXPECT_EQ(c.pause_asks(), 0u);
  EXPECT_EQ(c.shape("banner.text"), "Click to play");
  c.takes_input(true);
  c.frame();
  EXPECT_EQ(c.shape("banner.text"), "Press launch");
  EXPECT_TRUE(c.state().attract) << "Space was down when it opened";
}

TEST(ArenaHostGate, WhenTheKeysAreTheGames) {
  cvc::app app;
  where at;
  at.levels = {corner_level()};
  ra::arena_spec spec = one_life();
  spec.attract = true;
  cabinet c(app, spec, at);
  EXPECT_FALSE(c.host->reads_input()) << "not started";
  c.frame();
  EXPECT_TRUE(c.host->reads_input()) << "attract, where launch starts it";
  c.takes_input(false);
  c.frame();
  EXPECT_FALSE(c.host->reads_input());
  c.takes_input(true);
  c.frame();
  c.tap("Space");
  ASSERT_EQ(c.seat(), 4);
  EXPECT_TRUE(c.host->reads_input());
  c.tap("P");
  ASSERT_EQ(c.state().pause, arena::pause_mode::paused);
  EXPECT_TRUE(c.host->reads_input()) << "paused by the player, whose keys go on with it";
  c.takes_input(false);
  c.frame();
  EXPECT_FALSE(c.host->reads_input());
  c.takes_input(true);
  c.frame();
  c.tap("P");
  c.frames(60);
  ASSERT_EQ(c.state().pause, arena::pause_mode::running);
  c.lose();
  EXPECT_TRUE(c.host->reads_input()) << "game over";
}

// ── a game over, and the next ───────────────────────────────────────────────────────────────────

// The press that starts again launches nothing, however many ticks its frame has, nor while it is
// held; the next one launches.
TEST(ArenaHostOver, ThePressThatStartsAgainLaunchesNothing) {
  for (const int steps : {1, 2, 4}) {
    SCOPED_TRACE(steps);
    cvc::app app;
    where at;
    at.levels = {corner_level()};
    cabinet c(app, one_life(), at);
    c.frame();
    c.lose();
    EXPECT_EQ(c.shape("banner.text"), "Game over");
    EXPECT_EQ(c.shape("lives.text"), "0");
    c.hold({});
    c.frame();
    c.tap("Space");
    ASSERT_EQ(c.state().ph, arena::phase::game_over) << "its time still runs";
    ASSERT_TRUE(c.until([&c] { return c.state().phase_left == 0; }, 5.0));
    c.frames(30);
    ASSERT_EQ(c.state().ph, arena::phase::game_over) << "it waits for a press";
    EXPECT_EQ(c.shape("banner.text"), "Press launch");

    const std::uint64_t tick = c.state().tick;
    c.hold({"Space"});
    c.frame(steps * kTick);
    EXPECT_EQ(c.state().tick, tick + steps);
    ASSERT_EQ(c.state().ph, arena::phase::play);
    EXPECT_EQ(c.state().lives, 1u);
    EXPECT_EQ(c.seat(), 4);
    EXPECT_EQ(c.state().ball_count, 1);
    EXPECT_EQ(in_flight(c.state()), 0);
    c.frames(60);
    EXPECT_EQ(in_flight(c.state()), 0) << "held";
    c.hold({});
    c.frame();
    EXPECT_EQ(in_flight(c.state()), 0);
    c.hold({"Space"});
    c.frame();
    EXPECT_EQ(in_flight(c.state()), 1);
  }
}

TEST(ArenaHostOver, ALaunchHeldIntoItStartsNothing) {
  cvc::app app;
  where at;
  at.levels = {corner_level()};
  cabinet c(app, one_life(), at);
  c.frame();
  c.hold({"Space"});
  c.frame();
  c.hold({"Space", "A"});
  ASSERT_TRUE(c.until([&c] { return c.state().ph == arena::phase::game_over; }, 10.0));
  c.frames(300); // the banner is 180
  EXPECT_EQ(c.state().phase_left, 0u);
  EXPECT_EQ(c.state().ph, arena::phase::game_over);
  EXPECT_EQ(c.intent("jump"), "0");
  c.hold({});
  c.frame();
  EXPECT_EQ(c.state().ph, arena::phase::game_over);
  c.hold({"Space"});
  c.frame();
  EXPECT_EQ(c.state().ph, arena::phase::play);
}

// ── 4. what is drawn, and how often ─────────────────────────────────────────────────────────────

namespace {
const char *const kEverything[] = {
    "bricks.at",     "bricks.frames",   "bricks.alphas",   "bricks.w",        "bricks.h",
    "paddles.at",    "paddles.frames",  "paddles.alphas",  "paddles.w",       "paddles.h",
    "goalie.at",     "goalie.frames",   "goalie.alphas",   "goalie.w",        "goalie.h",
    "balls.at",      "balls.frames",    "balls.w",         "balls.h",         "lane1.visible",
    "lane2.visible", "lane3.visible",   "lane4.visible",   "tag1.text",       "tag2.text",
    "tag3.text",     "tag4.text",       "score.text",      "lives.text",      "level.text",
    "banner.text",   "status.score",    "status.lives",    "status.level",    "status.phase",
    "status.digest", "status.seats.s1", "status.seats.s2", "status.seats.s3", "status.seats.s4",
};
names everything() { return names(std::begin(kEverything), std::end(kEverything)); }
// While balls fly and paddles move.
names steady() { return {"balls.at", "paddles.at", "goalie.at"}; }
// More, in a frame in which something was hit, won or lost.
names event_more() {
  return {"bricks.frames", "bricks.alphas", "balls.frames", "paddles.frames", "goalie.frames",
          "score.text",    "lives.text",    "level.text",   "banner.text",    "tag1.text",
          "status.score",  "status.lives",  "status.level", "status.phase"};
}
// More, in the frame that starts a later level.
names level_more() {
  return {"bricks.frames", "bricks.alphas", "balls.frames",  "level.text",
          "banner.text",   "status.level",  "status.digest", "status.phase"};
}
// More, when somebody takes a seat or gives it up: 16.
names seat_more() {
  return {"lane1.visible",   "lane2.visible",   "lane3.visible",   "lane4.visible",
          "tag1.text",       "tag2.text",       "tag3.text",       "tag4.text",
          "paddles.frames",  "paddles.alphas",  "goalie.frames",   "goalie.alphas",
          "status.seats.s1", "status.seats.s2", "status.seats.s3", "status.seats.s4"};
}

// All that a frame shows but where things are: the same facts, and only `steady` may change.
std::string facts(const arena::state &s) {
  std::string out;
  const auto add = [&out](auto v) { out += std::to_string(v) + " "; };
  for (const std::uint8_t cell : s.cells)
    add(int{cell});
  for (int i = 0; i < s.ball_count; ++i) {
    add(s.balls[i].id);
    add(int{s.balls[i].held_by});
    add(int{s.balls[i].toucher});
    add(std::llround(s.balls[i].speed * 1e6));
  }
  for (const arena::seat &t : s.seats) {
    add(static_cast<int>(t.mode));
    add(t.returns);
    add(t.saves);
  }
  for (const std::uint8_t seat : s.lane_seat)
    add(int{seat});
  add(static_cast<int>(s.ph));
  add(static_cast<int>(s.pause));
  add(int{s.phase_left > 0});
  add(int{s.charge});
  add(s.level);
  add(s.lives);
  add(s.score);
  return out;
}
} // namespace

TEST(ArenaHostWrites, TheFirstFrameWritesEachLeafOnce) {
  for (const bool bots : {false, true}) {
    SCOPED_TRACE(bots);
    cvc::app app;
    cabinet c(app, bots ? attract() : example());
    EXPECT_EQ(c.changed(), everything());
    EXPECT_EQ(c.host->picture().writes(), 40u);
  }
}

TEST(ArenaHostWrites, AStillGameWritesNothing) {
  cvc::app app;
  cabinet c(app);
  c.frame();
  for (int i = 0; i < 200; ++i) // the ball is in hand for 240
    ASSERT_EQ(c.changed(), names{}) << i;
  EXPECT_EQ(c.host->picture().writes(), 40u);
}

// One brick of three hits, straight above: up, a crack, down, a return, up, ... until it breaks,
// and the next level. Exactly what changes in every frame of it.
TEST(ArenaHostWrites, OneLevelFrameByFrame) {
  cvc::app app;
  where at;
  at.levels = {hard_level(), next_level()};
  cabinet c(app, example(), at);
  c.frame();
  EXPECT_EQ(c.status("digest"), arena::level_for(c.host->game()->rules(), 1).digest);
  c.step_right();
  const std::size_t brick = 7 * 12 + 6;
  std::vector<double> looks = {numbers(c.shape("bricks.frames"))[brick]};
  EXPECT_TRUE(looks[0] == 4.0 || looks[0] == 5.0) << looks[0];

  const names fly = {"balls.at"}, hit = {"balls.at", "bricks.frames"};
  const std::vector<names> expected = {
      {"balls.at", "banner.text"}, // the launch
      hit,                         // 3 to 2
      fly,                         // the goalie's return, which no leaf shows
      hit,                         // 2 to 1
      fly,
      // Broken, and the level is cleared.
      {"balls.at", "balls.frames", "bricks.frames", "bricks.alphas", "score.text", "status.score",
       "banner.text", "status.phase"},
      // The next one, its ball in hand.
      {"balls.at", "balls.frames", "bricks.frames", "bricks.alphas", "level.text", "banner.text",
       "status.level", "status.digest", "status.phase"}};
  std::vector<names> events;
  c.hold({"Space"});
  for (int i = 0; i < 900 && c.state().level == 1; ++i) {
    const std::string before = facts(c.state());
    const bool flew = in_flight(c.state()) > 0;
    const names got = c.changed();
    c.hold({}); // or the next level's ball would go too
    if (facts(c.state()) == before) {
      ASSERT_EQ(got, flew ? fly : names{}) << i;
      continue;
    }
    events.push_back(got);
    const double look = numbers(c.shape("bricks.frames"))[brick];
    if (look != looks.back())
      looks.push_back(look);
    if (c.state().ph == arena::phase::level_clear) {
      EXPECT_EQ(c.shape("score.text"), "130") << "3 x 10, and 100 for the level";
      EXPECT_EQ(c.status("score"), "130");
      EXPECT_EQ(c.shape("banner.text"), "Level 2");
      EXPECT_EQ(c.status("phase"), "level_clear");
      EXPECT_EQ(c.shape("balls.at"), "");
    }
  }
  ASSERT_EQ(c.state().level, 2u);
  EXPECT_EQ(events, expected);
  ASSERT_GE(looks.size(), 3u);
  EXPECT_EQ(looks[1], 6.0) << "one hit lost";
  EXPECT_EQ(looks[2], 7.0) << "two";
  EXPECT_EQ(c.status("digest"), arena::level_for(c.host->game()->rules(), 2).digest);
  EXPECT_NE(c.status("digest"), arena::level_for(c.host->game()->rules(), 1).digest);
  EXPECT_EQ(c.shape("level.text"), "2");
  EXPECT_EQ(c.shape("banner.text"), "Press launch");
  // The rows the design bounds hold what was seen.
  for (std::size_t i = 0; i + 1 < events.size(); ++i)
    EXPECT_EQ(beyond(events[i], both(steady(), event_more())), names{}) << i;
  EXPECT_EQ(beyond(events.back(), both(steady(), level_more())), names{});
}

// Half a minute with three bots, whatever happens in it: a frame in which nothing did writes only
// where things are, and a paddle's flash as it ends.
TEST(ArenaHostWrites, ALongRallyStaysInBounds) {
  cvc::app app;
  cabinet c(app, with_bots(0b0111));
  c.frame();
  names seen;
  std::uint64_t flash_until = 0;
  for (int i = 0; i < 1800; ++i) {
    const arena::state was = c.state();
    const names got = c.changed();
    const arena::state &is = c.state();
    seen.insert(got.begin(), got.end());
    for (int q = 0; q < arena::kSeats; ++q)
      if (is.seats[q].returns != was.seats[q].returns)
        flash_until = is.tick + 12;
    names may = steady();
    if (facts(is) != facts(was))
      may = both(may, is.level != was.level ? level_more() : event_more());
    if (was.tick <= flash_until)
      may.insert("paddles.frames");
    ASSERT_EQ(beyond(got, may), names{}) << i;
  }
  for (const char *name : {"balls.at", "paddles.at", "paddles.frames", "bricks.alphas",
                           "score.text", "status.score", "banner.text"})
    EXPECT_TRUE(seen.count(name)) << name;
}

TEST(ArenaHostWrites, APauseWritesAtItsEdgesOnly) {
  cvc::app app;
  cabinet c(app);
  c.frame();
  c.hold({"Space"});
  c.frame();
  c.hold({"A"});
  c.frames(8);
  EXPECT_EQ(c.changed(), (names{"balls.at", "goalie.at"}));
  c.hold({"A", "P"});
  EXPECT_EQ(c.changed(), (names{"balls.at", "goalie.at", "banner.text", "status.phase"}));
  c.hold({});
  for (int i = 0; i < 100; ++i)
    ASSERT_EQ(c.changed(), names{}) << i;
  c.hold({"P"});
  EXPECT_EQ(c.changed(), (names{"banner.text", "status.phase"})) << "the countdown";
  c.hold({});
  for (int k = 2; k < 60; ++k)
    ASSERT_EQ(c.changed(), names{}) << k;
  EXPECT_EQ(c.changed(), (names{"banner.text", "status.phase"})) << "it goes on";
  EXPECT_EQ(c.changed(), names{"balls.at"});
  // Between two ticks of a paused game too.
  c.tap("P");
  ASSERT_EQ(c.state().pause, arena::pause_mode::paused);
  for (int i = 0; i < 20; ++i)
    ASSERT_EQ(c.changed(kTick / 4), names{}) << i;
}

// From four bots in the middle of a game to the user alone at the start of one.
TEST(ArenaHostWrites, ThePressThatSeatsIsThirtyAtMost) {
  cvc::app app;
  cabinet c(app, attract());
  c.frames(600);
  ASSERT_NE(c.shape("score.text"), "0");
  c.hold({"Space"});
  const names got = c.changed();
  names most = everything();
  for (const char *fixed : {"bricks.at", "bricks.w", "bricks.h", "paddles.w", "paddles.h",
                            "goalie.w", "goalie.h", "balls.w", "balls.h", "lane1.visible"})
    most.erase(fixed);
  EXPECT_EQ(most.size(), 30u);
  EXPECT_EQ(beyond(got, most), names{});
  const names least = {"lane2.visible",   "lane3.visible",   "lane4.visible",   "tag1.text",
                       "tag2.text",       "tag3.text",       "tag4.text",       "paddles.at",
                       "paddles.frames",  "paddles.alphas",  "goalie.alphas",   "balls.at",
                       "bricks.alphas",   "score.text",      "status.score",    "status.phase",
                       "status.seats.s1", "status.seats.s2", "status.seats.s3", "status.seats.s4"};
  EXPECT_EQ(beyond(least, got), names{});
}

TEST(ArenaHostWrites, ARestartIsSeventeenAtMost) {
  cvc::app app;
  where at;
  at.levels = {two_brick_level()};
  cabinet c(app, one_life(), at);
  c.frame();
  c.step_right();
  c.lose();
  ASSERT_EQ(c.shape("score.text"), "10");
  ASSERT_TRUE(c.until([&c] { return c.state().phase_left == 0; }, 5.0));
  c.hold({});
  c.frames(2);
  c.hold({"Space"});
  names got = c.changed();
  ASSERT_EQ(c.state().ph, arena::phase::play);
  names most = both(steady(), event_more());
  most.erase("paddles.frames"); // of nobody here
  most.insert("status.digest");
  EXPECT_EQ(most.size(), 17u);
  EXPECT_EQ(beyond(got, most), names{});
  got.erase("bricks.frames"); // the broken brick's tone may be the empty cell's frame
  EXPECT_EQ(got, (names{"balls.at", "balls.frames", "bricks.alphas", "score.text", "lives.text",
                        "status.score", "status.lives", "status.phase"}));
}

// ── the picture alone ───────────────────────────────────────────────────────────────────────────

namespace {
// A picture of states made by hand.
struct easel {
  cvc::app app;
  arena::rules rules;
  arena::state before, now;
  std::unique_ptr<ra::arena_picture> picture;
  ra::arena_picture::frame f;

  explicit easel(ra::arena_draw_spec draw = example().draw, std::uint8_t bots = 0) {
    rules.bots = bots;
    std::string why;
    EXPECT_TRUE(arena::build_rules(rules, &why)) << why;
    before = now = arena::initial_state(rules, 0);
    picture = std::make_unique<ra::arena_picture>(app, "doc", std::move(draw));
    f.rules = &rules;
    f.before = &before;
    f.now = &now;
    f.on = true;
  }
  std::string draw(const std::string &name) {
    picture->draw(f);
    return leaf(app, "doc.game.shapes." + name);
  }
};

void put_ball(arena::state &s, std::uint32_t id, int toucher, double speed, double x, double y) {
  arena::ball &b = s.balls[s.ball_count++];
  b = {};
  b.id = id;
  b.toucher = static_cast<std::uint8_t>(toucher);
  b.speed = speed;
  b.x = x;
  b.y = y;
}
void no_balls(arena::state &s) {
  for (arena::ball &b : s.balls)
    b = {};
  s.ball_count = 0;
}
} // namespace

// Four seats of a game drawn straight from the kernel's states, as people come and go.
TEST(ArenaPicture, ASeatChangeIsSixteenAtMost) {
  cvc::app app;
  std::string why;
  ra::arena_world::options opt;
  opt.stalls = false;
  const std::unique_ptr<ra::arena_world> game = ra::arena_world::make(opt, &why);
  ASSERT_NE(game, nullptr) << why;
  ra::arena_picture picture(app, "doc", example().draw);
  const auto person = [](const char *pid, std::uint64_t seq, const char *word) {
    ra::arena_world::attendee a;
    a.pid = pid;
    a.seat = {seq, word};
    return a;
  };
  // One tick with these in the room, drawn: the leaves it changed.
  const auto tick = [&](const std::vector<ra::arena_world::attendee> &here) {
    const leaves before = drawn_in(app, "doc.");
    game->attend(here);
    game->step(game->tick() + 1, {});
    ra::arena_picture::frame f;
    f.rules = &game->rules();
    f.before = &game->previous();
    f.now = &game->state();
    f.on = true;
    for (int q = 1; q <= arena::kSeats; ++q)
      f.seats[q - 1] = game->seat_text(q);
    const std::uint64_t writes = picture.writes();
    picture.draw(f);
    names out;
    for (const auto &[name, text] : drawn_in(app, "doc.")) {
      const auto it = before.find(name);
      if (it == before.end() || it->second != text)
        out.insert(name);
    }
    EXPECT_EQ(picture.writes() - writes, out.size());
    return out;
  };
  const auto ann = person("ann", 1, "play"), bob = person("bob", 1, "play"),
             cid = person("cid", 1, "play"), dan = person("dan", 1, "play");
  tick({ann});
  EXPECT_EQ(leaf(app, "doc.arena.status.seats.s4"), "ann");

  const names three_more = tick({ann, bob, cid, dan});
  EXPECT_EQ(three_more,
            (names{"lane2.visible", "lane3.visible", "lane4.visible", "tag2.text", "tag3.text",
                   "tag4.text", "paddles.at", "paddles.frames", "paddles.alphas", "status.seats.s1",
                   "status.seats.s2", "status.seats.s3"}));
  EXPECT_EQ(leaf(app, "doc.game.shapes.paddles.frames"), "2,1,0");
  EXPECT_EQ(leaf(app, "doc.game.shapes.paddles.alphas"), "1,1,1");

  // Cid goes: a seat held, its paddle driven by a bot.
  const names held = tick({ann, bob, dan});
  EXPECT_EQ(held, (names{"tag3.text", "paddles.alphas", "status.seats.s2"}));
  EXPECT_EQ(leaf(app, "doc.game.shapes.tag3.text"), "Lane 3, held");
  EXPECT_EQ(leaf(app, "doc.game.shapes.paddles.alphas"), "1,0.6,1");

  // Dan gives up the top lane.
  const names top = tick({ann, bob, person("dan", 2, "watch")});
  EXPECT_EQ(top, (names{"lane4.visible", "tag4.text", "paddles.at", "paddles.frames",
                        "paddles.alphas", "status.seats.s1"}));

  // Ann gives up the goal, with the only ball: a life, a serve, and every lane moves down.
  const names goal = tick({person("ann", 2, "watch"), bob, person("dan", 2, "watch")});
  EXPECT_EQ(beyond(goal, both(steady(), seat_more())),
            (names{"balls.frames", "lives.text", "status.lives"}));
  EXPECT_EQ(leaf(app, "doc.game.shapes.goalie.frames"), "2") << "bob, in seat 3";
  EXPECT_EQ(leaf(app, "doc.game.shapes.tag2.text"), "Lane 2, held");
  EXPECT_EQ(leaf(app, "doc.game.shapes.lane3.visible"), "0");

  EXPECT_EQ(seat_more().size(), 16u);
  for (const names &got : {three_more, held, top})
    EXPECT_EQ(beyond(got, both(steady(), seat_more())), names{});
}

// Balls by id between the two states, others where they are; the colour of who touched it last;
// fast from half way between a serve's speed and the most (15.5). Four digits, no exponent, no -0.
TEST(ArenaPicture, Balls) {
  easel e;
  no_balls(e.before);
  no_balls(e.now);
  put_ball(e.before, 7, 1, 11.0, 5.0, 5.0);
  put_ball(e.before, 8, 1, 11.0, 0.0, 0.0);
  put_ball(e.now, 8, 0, 11.0, 1.0, 2.0);
  put_ball(e.now, 9, 2, 15.5, 1.23456, -0.00001);
  put_ball(e.now, 10, 4, 15.4, 23.75, 0.05);
  e.f.alpha = 0.25;
  EXPECT_EQ(e.draw("balls.at"), "0.25,0.5,1.2346,0,23.75,0.05");
  EXPECT_EQ(e.draw("balls.frames"), "4,9,3");
}

// A paddle that changed lanes, or hands, is put there; one that did neither moves there.
TEST(ArenaPicture, Paddles) {
  easel e;
  e.f.alpha = 0.5;
  e.before.seats[2].x = 10.0;
  e.now.seats[2].x = 13.0;
  EXPECT_EQ(e.draw("paddles.at"), "11.5,3.3,12,5.3,12,7.3");
  e.before.seats[2].mode = arena::seat_mode::player;
  EXPECT_EQ(e.draw("paddles.at"), "13,3.3,12,5.3,12,7.3");
  e.before.seats[2].mode = arena::seat_mode::bot;
  std::swap(e.before.lane_seat[1], e.before.lane_seat[2]);
  EXPECT_EQ(e.draw("paddles.at"), "13,3.3,12,5.3,12,7.3");
}

// The paddle just hit, for a tenth of a second of the game's: 12 ticks. A pause holds it, and a
// count that falls (another game) ends it.
TEST(ArenaPicture, TheFlashOfAHit) {
  easel e;
  EXPECT_EQ(e.draw("paddles.frames"), "2,1,0");
  e.now.seats[2].returns = 1;
  e.now.tick = 10;
  EXPECT_EQ(e.draw("paddles.frames"), "6,1,0");
  e.now.tick = 21;
  EXPECT_EQ(e.draw("paddles.frames"), "6,1,0");
  e.now.pause = arena::pause_mode::paused;
  e.now.tick = 400;
  EXPECT_EQ(e.draw("paddles.frames"), "6,1,0");
  e.now.pause = arena::pause_mode::running;
  e.now.tick = 401;
  EXPECT_EQ(e.draw("paddles.frames"), "2,1,0");
  e.now.seats[2].returns = 2;
  EXPECT_EQ(e.draw("paddles.frames"), "6,1,0");
  e.now.seats[2].returns = 0;
  EXPECT_EQ(e.draw("paddles.frames"), "2,1,0");
}

TEST(ArenaPicture, TheGoaliesRescueAndSaves) {
  easel e;
  EXPECT_EQ(e.draw("goalie.frames"), "3");
  EXPECT_EQ(e.draw("tag1.text"), "Goalie, bot");
  e.now.charge = 1;
  e.now.seats[3].saves = 4;
  EXPECT_EQ(e.draw("goalie.frames"), "7");
  EXPECT_EQ(e.draw("tag1.text"), "Goalie, bot, saves 4");
  e.now.seats[3].mode = arena::seat_mode::player;
  EXPECT_EQ(e.draw("tag1.text"), "Goalie, saves 4");
  e.now.seats[2].saves = 9;
  EXPECT_EQ(e.draw("tag2.text"), "Lane 2, bot") << "the goalie's alone";
}

// The banner's lines, in the order in which they go before one another.
TEST(ArenaPicture, TheBanner) {
  easel e;
  EXPECT_EQ(e.draw("banner.text"), "Press launch") << "attract";
  e.f.on = false;
  EXPECT_EQ(e.draw("banner.text"), "Click to play");
  e.f.on = true;
  e.now.attract = false;
  e.f.seat = 4;
  EXPECT_EQ(e.draw("banner.text"), "Press launch") << "a ball in hand";
  no_balls(e.now);
  EXPECT_EQ(e.draw("banner.text"), "");
  e.now.ph = arena::phase::game_over;
  EXPECT_EQ(e.draw("banner.text"), "Press launch");
  e.now.phase_left = 1;
  EXPECT_EQ(e.draw("banner.text"), "Game over");
  e.now.ph = arena::phase::level_clear;
  EXPECT_EQ(e.draw("banner.text"), "Level 2");
  e.now.pause = arena::pause_mode::countdown;
  EXPECT_EQ(e.draw("banner.text"), "Get ready");
  e.now.pause = arena::pause_mode::paused;
  e.f.player_paused = true;
  EXPECT_EQ(e.draw("banner.text"), "Paused");
  e.f.on = false;
  EXPECT_EQ(e.draw("banner.text"), "Click to play");

  easel bots(example().draw, 0b1111);
  EXPECT_EQ(bots.draw("banner.text"), "") << "nobody can have a seat";
  bots.f.on = false;
  EXPECT_EQ(bots.draw("banner.text"), "");
}

// A shape with no name is not written, and with no `bind:` none is: arena.status is there still.
TEST(ArenaPicture, OnlyWhatTheDocumentNames) {
  ra::arena_draw_spec draw = example().draw;
  draw.tags = draw.lanes = draw.score = draw.goalie = "";
  draw.balls = "ball_batch";
  easel some(draw);
  some.picture->draw(some.f);
  const leaves got = drawn_in(some.app, "doc.");
  EXPECT_EQ(got.size(), 40u - 4u - 4u - 1u - 5u);
  EXPECT_EQ(got.count("ball_batch.at"), 1u);
  EXPECT_EQ(got.count("balls.at"), 0u);

  easel none{ra::arena_draw_spec{}};
  none.picture->draw(none.f);
  EXPECT_EQ(none.picture->writes(), 9u);
  EXPECT_EQ(drawn_in(none.app, "doc.").size(), 9u);
  EXPECT_EQ(leaf(none.app, "doc.arena.status.phase"), "attract");
}

// ── between two ticks ───────────────────────────────────────────────────────────────────────────

TEST(ArenaHostDrawing, ABallMovesBetweenTicks) {
  cvc::app app;
  cabinet c(app);
  c.frame();
  c.hold({"Space"});
  c.frames(10);
  const std::uint64_t tick = c.state().tick;
  c.frame(kTick / 2);
  ASSERT_EQ(c.state().tick, tick);
  const double before = c.host->game()->previous().balls[0].y, now = c.state().balls[0].y;
  ASSERT_GT(now, before);
  EXPECT_NEAR(numbers(c.shape("balls.at"))[1], (before + now) / 2.0, 1e-4);
}

// Seat 4's bot has gone after a ball; the user who takes the seat starts in the middle, in frames
// that step nothing too.
TEST(ArenaHostDrawing, YourPaddleDoesNotSlideInFromTheBots) {
  cvc::app app;
  cabinet c(app, attract());
  ASSERT_TRUE(c.until([&c] { return std::fabs(c.state().seats[3].x - 12.0) > 0.5; }, 60.0));
  EXPECT_NE(c.shape("goalie.at"), "12,1.3");
  c.hold({"Space"});
  c.frame(kTick);
  ASSERT_EQ(c.seat(), 4);
  const std::uint64_t tick = c.state().tick;
  EXPECT_EQ(c.shape("goalie.at"), "12,1.3");
  for (int i = 0; i < 3; ++i) {
    c.frame(kTick / 4);
    EXPECT_EQ(c.shape("goalie.at"), "12,1.3") << i;
    EXPECT_EQ(c.shape("balls.at"), "12,1.75") << i;
  }
  EXPECT_EQ(c.state().tick, tick);
}

// ── 5. the rules, the bots, the levels ──────────────────────────────────────────────────────────

TEST(ArenaHostRules, AWiderPaddleIsDrawnWider) {
  cvc::app app;
  ra::arena_spec spec = example();
  spec.game.rules.paddle_w = 4.0;
  cabinet c(app, spec);
  c.frame();
  EXPECT_EQ(c.shape("goalie.w"), "5") << "1.25 of it";
  EXPECT_EQ(c.shape("paddles.w"), "4");
}

// The longest frame is half a second of the game, at every rate; the rest is dropped.
TEST(ArenaHostRules, ALongFramePlaysHalfASecond) {
  for (const int hz : {60, 120, 240}) {
    SCOPED_TRACE(hz);
    cvc::app app;
    ra::arena_spec spec = example();
    spec.game.rules.hz = hz;
    cabinet c(app, spec);
    c.frame(10.0);
    EXPECT_EQ(c.state().tick, 1u);
    c.frame(10.0);
    EXPECT_EQ(c.state().tick, 1u + hz / 2);
    c.frame(0.0);
    c.frame(-1.0);
    EXPECT_EQ(c.state().tick, 1u + hz / 2);
  }
}

// `bots:` on every seat: a game to look at. Nobody is asked to press anything.
TEST(ArenaHostRules, BotsOnEverySeat) {
  for (const bool start_attract : {false, true}) {
    SCOPED_TRACE(start_attract);
    cvc::app app;
    ra::arena_spec spec = with_bots(0b1111);
    spec.attract = start_attract;
    cabinet c(app, spec);
    c.frame();
    c.tap("Space");
    c.tap("P");
    c.takes_input(false);
    c.frames(5);
    EXPECT_EQ(c.state().tick, 19u) << "it goes on";
    EXPECT_EQ(c.status("phase"), "attract");
    EXPECT_EQ(c.seat(), 0);
    EXPECT_EQ(c.seat_asks(), 0u);
    EXPECT_EQ(c.pause_asks(), 0u);
    EXPECT_EQ(c.shape("banner.text"), "");
    c.takes_input(true);
    c.frame();
    EXPECT_EQ(c.shape("banner.text"), "");
    EXPECT_FALSE(c.host->reads_input());
  }
}

// `bots: [4]`: the goalie is a bot's, and the user is the next seat, in lane 2.
TEST(ArenaHostRules, ABotInGoal) {
  for (const std::uint32_t seats : {4u, 2u}) {
    SCOPED_TRACE(seats);
    cvc::app app;
    cabinet c(app, with_bots(0b1000, seats));
    c.frame();
    EXPECT_EQ(c.seat(), 3);
    EXPECT_EQ(c.status("seats.s4"), "bot");
    EXPECT_EQ(c.status("seats.s3"), "you");
    EXPECT_EQ(c.status("seats.s2"), "");
    EXPECT_EQ(c.shape("goalie.alphas"), "0.6");
    EXPECT_EQ(c.shape("paddles.at"), "12,3.3");
    EXPECT_EQ(c.shape("paddles.frames"), "2");
    EXPECT_EQ(c.shape("paddles.alphas"), "1");
    EXPECT_EQ(c.shape("tag1.text"), "Goalie, bot");
    EXPECT_EQ(c.shape("tag2.text"), "Lane 2");
    EXPECT_EQ(c.shape("lane2.visible"), "1");
    EXPECT_EQ(c.shape("lane3.visible"), "0");
    c.hold({"A"});
    c.frame();
    EXPECT_EQ(c.state().seats[2].axis64, -11);
    c.hold({"Space"});
    c.frame();
    EXPECT_EQ(in_flight(c.state()), 1) << "yours alone";
  }
}

// ... and `seats: 2` in attract is two bots, one of which makes room.
TEST(ArenaHostRules, TwoSeatsInAttract) {
  cvc::app app;
  ra::arena_spec spec = with_bots(0b1000, 2);
  spec.attract = true;
  cabinet c(app, spec);
  c.frame();
  EXPECT_EQ(c.status("seats.s4"), "bot");
  EXPECT_EQ(c.status("seats.s3"), "bot");
  EXPECT_EQ(c.status("seats.s2"), "");
  EXPECT_EQ(c.shape("banner.text"), "Press launch");
  c.tap("Space");
  EXPECT_EQ(c.status("seats.s4"), "bot");
  EXPECT_EQ(c.status("seats.s3"), "you");
}

TEST(ArenaHostRules, HandMadeLevels) {
  cvc::app app;
  where at;
  at.levels = {corner_level(), hard_level()};
  cabinet c(app, example(), at);
  c.frame();
  EXPECT_EQ(c.status("digest"), corner_level().digest);
  const std::vector<double> alphas = numbers(c.shape("bricks.alphas"));
  ASSERT_EQ(alphas.size(), 96u);
  EXPECT_EQ(alphas[0], 1.0);
  EXPECT_EQ(std::count(alphas.begin(), alphas.end(), 1.0), 1);
}

// Rules the kernel refuses: no host, its reason, and no room.
TEST(ArenaHostRules, RefusedRulesMakeNone) {
  cvc::app app;
  ra::arena_spec spec = example();
  spec.game.rules.hz = 50;
  ra::arena_host::options opt;
  opt.scope = "doc";
  opt.room = "local";
  std::string why;
  EXPECT_EQ(ra::arena_host::make(app, std::make_shared<const ra::arena_spec>(spec), opt, &why),
            nullptr);
  EXPECT_NE(why.find("hz"), std::string::npos) << why;
  EXPECT_EQ(ra::arena_host::make(app, nullptr, opt, &why), nullptr);
  EXPECT_EQ(app.root().findDescendant("conf.rooms"), nullptr);
}

// ── the room ────────────────────────────────────────────────────────────────────────────────────

// Somebody is in `local` (cvcGL's walking user): the room named after the scope, and the next one
// when that is taken too. Theirs is left alone.
TEST(ArenaHostRoom, ARoomSomebodyIsInIsNotTaken) {
  cvc::app app;
  conf::room_join(app, "local", "you");
  ra::avatar_intent walking;
  walking.move = {1.0, 0.0, 0.0};
  ra::write_intent(app, "local", "you", walking);
  const std::string theirs = conf::room_participant_path("local", "you");
  const std::string moves = leaf(app, theirs + ".intent.move.x");
  ASSERT_NE(moves, "<missing>");
  {
    cabinet c(app);
    EXPECT_EQ(c.host->room(), "local:doc");
    c.frame();
    c.tap("Space");
    EXPECT_EQ(c.seat(), 4);
    EXPECT_EQ(in_flight(c.state()), 1);
    conf::room_join(app, "local:deep:in", "ann");
    where at;
    at.scope = "deep.in";
    at.room = "";
    cabinet second(app, example(), at);
    EXPECT_EQ(second.host->room(), "local:deep:in-2");
    second.frame();
    EXPECT_EQ(second.seat(), 4);
  }
  EXPECT_EQ(conf::room_roster(app, "local").size(), 1u);
  EXPECT_EQ(leaf(app, theirs + ".intent.move.x"), moves);
  EXPECT_EQ(app.root().findDescendant(conf::room_arena_path("local")), nullptr);
  EXPECT_EQ(conf::room_roster(app, "local:deep:in").size(), 1u);
}

TEST(ArenaHostRoom, AtTheRoot) {
  cvc::app app;
  where at;
  at.scope = "";
  at.room = "";
  cabinet c(app, example(), at);
  EXPECT_EQ(c.host->room(), "local:root");
  c.frame();
  EXPECT_EQ(leaf(app, "arena.status.seats.s4"), "you");
  EXPECT_EQ(leaf(app, "game.shapes.goalie.at"), "12,1.3");
}

// What somebody who left the room as "you" held and asked for is not this user's.
TEST(ArenaHostRoom, WhatWasLeftInItIsNotServed) {
  cvc::app app;
  conf::room_join(app, "local", "you");
  ra::avatar_intent launching;
  launching.steer = 1.0;
  launching.jump = true;
  ra::write_intent(app, "local", "you", launching);
  conf::request_arena_pause(app, "local", "you", true);
  conf::room_leave(app, "local", "you");
  cabinet c(app);
  ASSERT_EQ(c.host->room(), "local");
  c.frames(5);
  EXPECT_EQ(c.seat(), 4);
  EXPECT_EQ(in_flight(c.state()), 0);
  EXPECT_EQ(c.me().x, 12.0);
  EXPECT_EQ(c.state().pause, arena::pause_mode::running);
}

// Nor is the seat they asked for: this user has none until they launch.
TEST(ArenaHostRoom, ASeatAskedForBeforeIsNotServed) {
  cvc::app app;
  conf::room_join(app, "local", "you");
  conf::request_arena_seat(app, "local", "you", true);
  conf::room_leave(app, "local", "you");
  cabinet c(app, attract());
  ASSERT_EQ(c.host->room(), "local");
  c.frames(5);
  EXPECT_EQ(c.seat_asks(), 0u);
  EXPECT_EQ(c.seat(), 0);
  EXPECT_TRUE(c.state().attract);
  c.tap("Space");
  EXPECT_EQ(c.seat(), 4);
}

// As it ends it takes itself and the game's leaves out of the room; the document's stay.
TEST(ArenaHostRoom, ItLeavesNothingInIt) {
  cvc::app app;
  cabinet c(app);
  c.frames(3);
  const leaves before = c.drawn();
  ASSERT_EQ(before.size(), 40u);
  ASSERT_NE(app.root().findDescendant(conf::room_arena_path("local")), nullptr);
  c.host.reset();
  EXPECT_EQ(app.root().findDescendant(conf::room_arena_path("local")), nullptr);
  EXPECT_EQ(app.root().findDescendant(conf::room_participant_path("local", "you")), nullptr);
  EXPECT_EQ(c.drawn(), before);
}

// A listener on the tree that throws: one warning, the room left, the picture as it was. The room
// is then another's, which the stopped one does not touch as it goes.
TEST(ArenaHostRoom, AGameThatThrowsStopsForGood) {
  cvc::app app;
  cabinet c(app);
  c.frame();
  bool armed = true;
  auto listener =
      app.root()("conf.rooms.local").childChanged.connect([&armed](const std::string &) {
        if (!armed)
          return;
        armed = false;
        throw std::runtime_error("the disk is full");
      });
  const leaves before = c.drawn();
  c.hold({"A"});
  c.frame();
  listener.disconnect();
  ASSERT_FALSE(armed);
  ASSERT_EQ(c.warnings.size(), 1u);
  EXPECT_NE(c.warnings[0].find("the disk is full"), std::string::npos) << c.warnings[0];
  EXPECT_EQ(c.host->game(), nullptr);
  EXPECT_FALSE(c.host->reads_input());
  EXPECT_TRUE(conf::room_roster(app, "local").empty());
  c.frames(10);
  EXPECT_EQ(c.warnings.size(), 1u);
  EXPECT_FALSE(c.host->reads_input());
  EXPECT_EQ(c.drawn(), before);

  where at;
  at.scope = "other";
  cabinet other(app, example(), at);
  ASSERT_EQ(other.host->room(), "local");
  other.frame();
  c.host.reset();
  EXPECT_EQ(conf::room_roster(app, "local").size(), 1u);
  EXPECT_EQ(conf::read_arena_seat(app, "local", 4), "you");
  other.tap("Space");
  EXPECT_EQ(in_flight(other.state()), 1);
}

// ── 10. two of them ─────────────────────────────────────────────────────────────────────────────

// Two documents of one app: two rooms, two clocks, two users' keys.
TEST(ArenaHostTwo, InOneApp) {
  cvc::app app;
  cabinet a(app);
  where at;
  at.scope = "doc.mounts.b";
  cabinet b(app, example(), at);
  EXPECT_EQ(a.host->room(), "local");
  EXPECT_EQ(b.host->room(), "local:doc:mounts:b");
  a.frames(10);
  b.frames(3);
  EXPECT_EQ(a.state().tick, 19u);
  EXPECT_EQ(b.state().tick, 5u);
  a.hold({"Space"});
  a.frame();
  b.frame();
  EXPECT_EQ(in_flight(a.state()), 1);
  EXPECT_EQ(in_flight(b.state()), 0);
  EXPECT_EQ(a.shape("banner.text"), "");
  EXPECT_EQ(b.shape("banner.text"), "Press launch");
  a.host.reset();
  b.tap("Space");
  EXPECT_EQ(b.seat(), 4);
  EXPECT_EQ(in_flight(b.state()), 1);
}

namespace {
struct played {
  std::uint64_t hash = 0;
  leaves picture;
  bool operator==(const played &) const = default;
};
// A quarter of a minute with three bots, the user going one way, then the other, then resting.
played play_script(std::uint64_t seed, const std::string &first, const std::string &then) {
  cvc::app app;
  ra::arena_spec spec = with_bots(0b0111);
  spec.game.rules.seed = seed;
  cabinet c(app, spec);
  c.frame();
  c.tap("Space");
  const std::vector<std::string> keys[] = {{first}, {then}, {}};
  for (int i = 0; i < 900; ++i) {
    if (i % 30 == 0)
      c.hold(keys[i / 30 % 3]);
    c.frame();
  }
  return {arena::hash(c.state()), c.drawn()};
}
} // namespace

// Two apps on two threads, started in both orders: each plays the game it plays alone.
TEST(ArenaHostTwo, OnTwoThreads) {
  const played alone_a = play_script(7301, "A", "D"), alone_b = play_script(77, "D", "A");
  EXPECT_NE(alone_a.hash, alone_b.hash);
  EXPECT_NE(alone_a.picture.at("status.digest"), alone_b.picture.at("status.digest"));
  EXPECT_EQ(alone_a.picture.size(), 40u);
  if (!ra::world_worker::available())
    return; // no threads
  for (int order = 0; order < 2; ++order) {
    SCOPED_TRACE(order);
    played a, b;
    const auto run_a = [&a] { a = play_script(7301, "A", "D"); };
    const auto run_b = [&b] { b = play_script(77, "D", "A"); };
    std::thread first = order == 0 ? std::thread(run_a) : std::thread(run_b);
    std::thread second = order == 0 ? std::thread(run_b) : std::thread(run_a);
    first.join();
    second.join();
    EXPECT_TRUE(a == alone_a);
    EXPECT_TRUE(b == alone_b);
  }
}

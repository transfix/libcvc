/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The arena under a holon (docs/roadmap/ARIADNE_CANVAS_CV10.md 6.3 to 6.7 and section 15, BK3a),
// against the kernel and with no document: arena_world, holon::attach_arena, server_pump's arena
// branch, conference/room_arena.h and world_worker's arena. What the kernel itself does is
// arena_test's.
//
// `reference` steps the kernel by hand with the inputs and events a test expects at each tick: the
// same hash means that everything else did nothing. Every holon runs in lockstep, a set number of
// ticks a pump, so no test reads the time. Nothing here needs Jolt.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cvc/ariadne/arena.h>
#include <cvc/ariadne/arena_world.h>
#include <cvc/ariadne/avatar_sim.h>
#include <cvc/ariadne/conference/room_arena.h>
#include <cvc/ariadne/conference/room_intrinsics.h>
#include <cvc/ariadne/conference/room_write_gate.h>
#include <cvc/ariadne/holon.h>
#include <cvc/ariadne/holon_sync.h>
#include <cvc/ariadne/world_worker.h>
#include <cvc/core/app.h>
#include <cvc/core/sim_tick.h>
#include <cvc/core/world_clock.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <random>
#include <regex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace ra = cvc::ariadne;
namespace arena = cvc::ariadne::arena;
namespace conf = cvc::ariadne::conference;
using event_kind = arena::control_event::kind;

namespace {

using tweak = std::function<void(ra::arena_world::options &)>;

std::unique_ptr<ra::arena_world> make_game(int hz = 120, const tweak &change = {}) {
  ra::arena_world::options o;
  o.rules.hz = hz;
  if (change)
    change(o);
  std::string why;
  std::unique_ptr<ra::arena_world> g = ra::arena_world::make(std::move(o), &why);
  EXPECT_NE(g, nullptr) << why;
  return g;
}

ra::holon_config config_at(double hz, bool physics = false) {
  ra::holon_config cfg;
  cfg.physics = physics;
  return ra::holon_config_at(cfg, hz);
}

std::string leaf(cvc::app &app, const std::string &path) {
  cvc::state *n = app.root().findDescendant(path);
  return n ? n->value() : std::string("<missing>");
}

// A relay's room with an arena: its app, its game, its holon.
struct table {
  cvc::app app;
  const std::string room = "r";
  std::unique_ptr<ra::arena_world> game;
  std::unique_ptr<ra::holon> h;
  std::map<std::string, std::uint64_t> stamps;

  explicit table(int hz = 120, const tweak &change = {}, bool physics = false)
      : game(make_game(hz, change)) {
    sit(hz, physics);
  }
  ~table() {
    if (h)
      h->attach_arena(nullptr);
  }

  void sit(int hz, bool physics = false) {
    h = std::make_unique<ra::holon>(ra::holon_role::server, config_at(hz, physics));
    h->clock().set_mode(cvc::world_clock::mode::lockstep);
    std::string why;
    EXPECT_TRUE(h->attach_arena(game.get(), &why)) << why;
  }

  void join(const std::string &pid) { conf::room_join(app, room, pid); }
  void leave(const std::string &pid) { conf::room_leave(app, room, pid); }
  std::uint64_t play(const std::string &pid) {
    return conf::request_arena_seat(app, room, pid, true);
  }
  std::uint64_t watch(const std::string &pid) {
    return conf::request_arena_seat(app, room, pid, false);
  }
  // Join, ask to play.
  void sits(const std::string &pid) {
    join(pid);
    play(pid);
  }
  void ask(const std::string &pid, const std::string &name, const std::string &text) {
    app.root()(conf::room_participant_path(room, pid) + ".arena." + name).value(text);
  }
  // Propose: STEER positive to the left, JUMP to launch, from TICK (0: untimed).
  void propose(const std::string &pid, double steer, bool jump, std::uint64_t tick) {
    ra::avatar_intent in;
    in.steer = steer;
    in.jump = jump;
    ra::write_intent(app, room, pid, in, tick);
  }
  // A frame of N ticks.
  void pump(int n = 1) {
    h->clock().set_lockstep_steps(n);
    ra::server_pump(*h, app, room, 0.0);
  }
  // A frame of no tick.
  void look() { ra::server_pump(*h, app, room, 0.0, true, 1.0, /*advance=*/false); }
  // N ticks, one a frame, each of PIDS proposing (the same intent, a new stamp) at every one.
  void play_on(const std::vector<std::string> &pids, int n) {
    for (int i = 0; i < n; ++i) {
      for (const std::string &pid : pids)
        propose(pid, 0.0, false, h->tick() + 1);
      pump();
    }
  }

  const arena::state &state() const { return game->state(); }
  std::uint64_t tick() const { return h->tick(); }
  std::string seat(int n) { return conf::read_arena_seat(app, room, n); }
  std::string lanes() { return conf::read_arena_lanes(app, room); }
  std::string answer(const std::string &pid) {
    return leaf(app, "conf.rooms." + room + ".arena.answers." + pid);
  }
  // The kernel's log, oldest first: "<tick> <kind> <pid> <result>", a join's result its seat or
  // "full", any other's 0.
  std::vector<std::string> log() const {
    static_assert(static_cast<int>(event_kind::resume) == 5);
    const char *const names[] = {"join", "watch", "leave", "stall", "pause", "resume"};
    std::vector<std::string> out;
    const arena::state &s = state();
    const std::uint32_t kept = std::min<std::uint32_t>(s.log_count, arena::kLogSize);
    for (std::uint32_t j = s.log_count - kept; j < s.log_count; ++j) {
      const arena::log_entry &e = s.log[j % arena::kLogSize];
      out.push_back(std::to_string(e.tick) + " " + names[static_cast<int>(e.k)] + " " +
                    std::string(arena::pid_view(e.pid)) + " " +
                    (e.result == arena::kResultFull ? std::string("full")
                                                    : std::to_string(static_cast<int>(e.result))));
    }
    return out;
  }
};

// The kernel, stepped by hand.
struct reference {
  arena::rules r;
  arena::state s;
  explicit reference(const ra::arena_world &g) : r(g.rules()), s(g.state()) {}
  void step(std::vector<arena::player_input> players = {},
            const std::vector<std::pair<event_kind, std::string>> &events = {}) {
    arena::inputs in;
    in.tick = s.tick + 1;
    in.players = std::move(players);
    for (const auto &[k, pid] : events) {
      arena::control_event e;
      e.k = k;
      e.stamp = in.tick;
      EXPECT_TRUE(arena::make_pid(pid, e.pid));
      in.events.push_back(e);
    }
    arena::events done;
    arena::step(r, s, in, done);
  }
};

arena::player_input input(int seat, int axis, bool launch, std::uint64_t stamp) {
  return {static_cast<std::uint8_t>(seat), static_cast<std::int8_t>(axis), launch, stamp};
}

using lines = std::vector<std::string>;

} // namespace

// ── arena_world alone ───────────────────────────────────────────────────────────────────────────

TEST(ArenaWorld, AnAxisIsSixtyFourthsPositiveToTheRight) {
  const auto axis = [](double steer) { return static_cast<int>(ra::arena_world::axis64(steer)); };
  EXPECT_EQ(axis(-1.0), 64) << "steer is positive to the left";
  EXPECT_EQ(axis(1.0), -64);
  EXPECT_EQ(axis(0.25), -16);
  EXPECT_EQ(axis(0.0), 0);
  EXPECT_EQ(axis(-3.0), 64);
  EXPECT_EQ(axis(1e300), -64);
  for (int k = -64; k <= 64; ++k) // a host's own 64ths, to the last one
    EXPECT_EQ(axis(-k / 64.0), k);
  EXPECT_EQ(axis(0.01), -1) << "to the nearest, not toward 0";
  EXPECT_EQ(axis(std::numeric_limits<double>::quiet_NaN()), 0) << "no steer";
  EXPECT_EQ(axis(std::numeric_limits<double>::infinity()), 0);
}

TEST(ArenaWorld, ReadsARequest) {
  const auto is = [](const char *text, std::uint64_t seq, const char *word) {
    const ra::arena_request r = ra::parse_arena_request(text);
    EXPECT_EQ(r.seq, seq) << text;
    EXPECT_EQ(r.word, word) << text;
  };
  is("1:play", 1, "play");
  is("42:watch", 42, "watch");
  is("18446744073709551615:on", 18446744073709551615ull, "on");
  is("7:dance", 7, "dance");
  is("7:a:b", 7, "a:b");
  for (const char *bad : {"", ":", "play", ":play", "x:play", "0:play", "01:play", "1:", "-1:play",
                          "+1:play", " 1:play", "1 :play", "1.5:play", "18446744073709551616:play",
                          "99999999999999999999:play", "1:seventeen_letters"})
    is(bad, 0, "");
  EXPECT_EQ(ra::parse_arena_request(std::string(10000, '1') + ":play").seq, 0u);
  EXPECT_EQ(ra::parse_arena_request("1:" + std::string(10000, 'p')).seq, 0u);
}

TEST(ArenaWorld, NamesTheKernelsAndPlantsItRuns) {
  const auto refusal = [](const tweak &change) {
    ra::arena_world::options o;
    change(o);
    std::string why;
    EXPECT_EQ(ra::arena_world::make(std::move(o), &why), nullptr);
    return why;
  };
  EXPECT_NE(refusal([](auto &o) { o.kernel = "bricks@2"; }).find("bricks@1"), std::string::npos);
  EXPECT_NE(refusal([](auto &o) { o.kernel = ""; }).find("bricks@1"), std::string::npos);
  EXPECT_NE(refusal([](auto &o) { o.plant = "jolt"; }).find("kinematic"), std::string::npos);
  EXPECT_NE(refusal([](auto &o) { o.rules.hz = 100; }), "");
  EXPECT_NE(refusal([](auto &o) { o.rules.ball_r = -1.0; }), "");
  for (const double hz : {60.0, 120.0, 240.0})
    EXPECT_TRUE(ra::arena_world::rate_runs(hz)) << hz;
  for (const double hz : {0.0, 30.0, 100.0, 119.0, 480.0, std::nan("")})
    EXPECT_FALSE(ra::arena_world::rate_runs(hz)) << hz;
}

// What the steps did, for whoever takes it; and the state before the last one, to draw between.
TEST(ArenaWorld, KeepsTheEventsAndTheStateBefore) {
  const auto run = [](ra::arena_world &g, int n) {
    for (int i = 0; i < n; ++i)
      g.step(g.tick() + 1, {});
  };
  const auto taken = [](ra::arena_world &g) {
    arena::events e;
    g.take_events(e);
    return e;
  };
  const std::unique_ptr<ra::arena_world> g = make_game(120, [](auto &o) { o.events = true; });
  EXPECT_EQ(g->previous().tick, 0u);
  run(*g, 900);
  EXPECT_EQ(g->previous().tick, 899u);
  EXPECT_NE(arena::hash(g->previous()), arena::hash(g->state()));
  const arena::events first = taken(*g);
  ASSERT_FALSE(first.hits.empty());
  EXPECT_LT(first.hits.front().tick, first.hits.back().tick) << "of many steps, oldest first";
  EXPECT_FALSE(first.launches.empty());
  EXPECT_TRUE(taken(*g).hits.empty()) << "once";
  g->move_to(5000);
  EXPECT_EQ(g->previous().tick, 5000u);
  const std::unique_ptr<ra::arena_world> quiet = make_game();
  run(*quiet, 900);
  const arena::events last = taken(*quiet);
  EXPECT_TRUE(last.launches.empty()) << "nobody takes them: they do not pile up";
  for (const arena::hit_event &h : last.hits)
    EXPECT_EQ(h.tick, 900u);
}

// ── another clock ───────────────────────────────────────────────────────────────────────────────

// Every tick count in the state, moved from 120 Hz to the other two rates and back in seconds, and
// from tick 1000 to 5000 and to 10.
TEST(ArenaRetime, EveryRunningTimeKeepsItsSeconds) {
  const auto rules_at = [](int hz) {
    arena::rules r;
    r.hz = hz;
    std::string why;
    EXPECT_TRUE(arena::build_rules(r, &why)) << why;
    return r;
  };
  const arena::rules from = rules_at(120);
  arena::state s = arena::initial_state(from, 1000);
  s.phase_left = 120; // 1 s
  s.ph = arena::phase::game_over;
  s.countdown_left = 60;
  s.rescue_left = 90;
  s.relayout_left = 1; // the shortest that runs
  s.seats[3].mode = arena::seat_mode::held;
  ASSERT_TRUE(arena::make_pid("a", s.seats[3].pid));
  s.seats[3].hold_until = 1000 + 600; // 5 s
  s.seats[3].stamp = 990;
  s.seats[1].autolaunch_left = 0;
  s.seats[2].autolaunch_left = 240;
  s.seats[2].stamp = 1010; // from a client ahead of the relay
  s.balls[0].unstick_left = 360;
  s.log_count = 1;
  s.log[0].tick = 700;
  for (const int hz : {60, 120, 240}) {
    for (const std::uint64_t tick : {std::uint64_t{5000}, std::uint64_t{10}}) {
      SCOPED_TRACE(std::to_string(hz) + " Hz from tick " + std::to_string(tick));
      const arena::rules to = rules_at(hz);
      arena::state t = s;
      arena::retime_state(from, to, t, tick);
      const auto ticks = [&](double seconds) {
        return static_cast<std::uint32_t>(std::lround(seconds * hz));
      };
      EXPECT_EQ(t.tick, tick);
      EXPECT_EQ(t.phase_left, ticks(1.0));
      EXPECT_EQ(t.countdown_left, ticks(0.5));
      EXPECT_EQ(t.rescue_left, ticks(0.75));
      EXPECT_EQ(t.relayout_left, hz == 240 ? 2u : 1u) << "still running";
      EXPECT_EQ(t.seats[3].hold_until, tick + ticks(5.0));
      EXPECT_EQ(t.seats[2].autolaunch_left, ticks(2.0));
      EXPECT_EQ(t.balls[0].unstick_left, ticks(3.0));
      EXPECT_EQ(t.seats[1].autolaunch_left, 0u) << "what stood still stands still";
      EXPECT_EQ(t.seats[3].stamp, std::min<std::uint64_t>(990, tick));
      EXPECT_EQ(t.seats[2].stamp, std::min<std::uint64_t>(1010, tick));
      EXPECT_EQ(t.log[0].tick, std::min<std::uint64_t>(700, tick));
      // Nothing else.
      arena::state u = t;
      u.tick = s.tick;
      u.phase_left = s.phase_left;
      u.countdown_left = s.countdown_left;
      u.rescue_left = s.rescue_left;
      u.relayout_left = s.relayout_left;
      for (int q = 0; q < arena::kSeats; ++q) {
        u.seats[q].hold_until = s.seats[q].hold_until;
        u.seats[q].stamp = s.seats[q].stamp;
        u.seats[q].autolaunch_left = s.seats[q].autolaunch_left;
      }
      for (int i = 0; i < arena::kMaxBalls; ++i)
        u.balls[i].unstick_left = s.balls[i].unstick_left;
      u.log[0].tick = s.log[0].tick;
      EXPECT_EQ(arena::hash(u), arena::hash(s));
    }
  }
}

// A time at its rule's most stays within the other rate's, which the codec checks: here every rule
// rounds up at 60 Hz and not at 240.
TEST(ArenaRetime, ATimeAtItsMostStaysWithinTheRule) {
  const auto rules_at = [](int hz) {
    arena::rules r;
    r.hz = hz;
    r.level_banner_s = r.countdown_s = r.rescue_s = r.relayout_max_s = 1.0125;
    r.game_over_s = 3.0125; // not the other banner's: each keeps within its own
    r.autolaunch_s = r.unstick_s = r.hold_s = 1.0125;
    std::string why;
    EXPECT_TRUE(arena::build_rules(r, &why)) << why;
    return r;
  };
  for (const int a : {60, 120, 240})
    for (const int b : {60, 120, 240}) {
      SCOPED_TRACE(std::to_string(a) + " to " + std::to_string(b));
      const arena::rules from = rules_at(a), to = rules_at(b);
      for (const arena::phase ph : {arena::phase::level_clear, arena::phase::game_over}) {
        arena::state s = arena::initial_state(from, 50);
        s.ph = ph;
        s.phase_left =
            ph == arena::phase::game_over ? from.game_over_ticks : from.level_banner_ticks;
        s.countdown_left = from.countdown_ticks;
        s.rescue_left = from.rescue_ticks;
        s.relayout_left = from.relayout_max_ticks;
        s.seats[3].hold_until = 50 + from.hold_ticks;
        s.seats[3].mode = arena::seat_mode::held;
        ASSERT_TRUE(arena::make_pid("a", s.seats[3].pid));
        arena::retime_state(from, to, s, 70);
        EXPECT_LE(s.phase_left,
                  ph == arena::phase::game_over ? to.game_over_ticks : to.level_banner_ticks);
        EXPECT_LE(s.countdown_left, to.countdown_ticks);
        EXPECT_LE(s.rescue_left, to.rescue_ticks);
        EXPECT_LE(s.relayout_left, to.relayout_max_ticks);
        EXPECT_LE(s.seats[3].hold_until, 70 + to.hold_ticks);
        EXPECT_GT(s.phase_left, 0u);
      }
    }
}

#ifdef CVC_REPO_DIR
// A tick count added to the state has to go through retime_state (and the test above): these are
// all it had when that was written.
TEST(ArenaRetime, KnowsEveryTickCountInTheState) {
  std::ifstream f(std::string(CVC_REPO_DIR) + "/inc/cvc/ariadne/arena.h", std::ios::binary);
  ASSERT_TRUE(f.good());
  const std::string text((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  const std::size_t from = text.find("struct ball {"), to = text.find("lane_of(const state");
  ASSERT_NE(from, std::string::npos);
  ASSERT_NE(to, std::string::npos);
  const std::string structs = text.substr(from, to - from);
  const std::regex field("std::uint(?:32|64)_t (\\w*(?:_left|_until|tick|stamp|_at)\\w*)");
  std::set<std::string> found;
  for (std::sregex_iterator it(structs.begin(), structs.end(), field), end; it != end; ++it)
    found.insert((*it)[1]);
  EXPECT_EQ(found, (std::set<std::string>{"autolaunch_left", "countdown_left", "hold_until",
                                          "next_life_at", // points
                                          "phase_left", "relayout_left", "rescue_left", "stamp",
                                          "tick", "unstick_left"}));
}
#endif

// ── 1. the holon steps it ───────────────────────────────────────────────────────────────────────

// Two players' stamped intents, queued before a 24-tick frame: each is in force from its own tick,
// for both. Without a scene in the room, and with the avatars' physics on or off.
TEST(ArenaHolon, StepsOnceATickWithTheIntentsInForce) {
  for (const bool physics : {false, true}) {
    SCOPED_TRACE(physics);
    table t(120, {}, physics);
    reference want(*t.game);
    t.sits("a");
    t.sits("b");
    t.pump();
    want.step({}, {{event_kind::join, "a"}, {event_kind::join, "b"}});
    ASSERT_EQ(t.tick(), 1u);
    ASSERT_EQ(arena::hash(t.state()), arena::hash(want.s));
    // From ticks 4 and 6, 11 and 9, and 21.
    const auto queue = [&](const char *pid, double steer, bool jump, std::uint64_t tick) {
      ra::avatar_intent in;
      in.steer = steer;
      in.jump = jump;
      t.h->queue_intent(pid, in, tick);
    };
    queue("a", -1.0, false, 4);
    queue("b", 0.5, false, 6);
    queue("b", 0.25, false, 9);
    queue("a", 0.0, false, 11);
    queue("a", 0.0, true, 21);
    const double x0 = t.state().seats[3].x;
    t.pump(24);
    for (std::uint64_t tick = 2; tick <= 25; ++tick) {
      std::vector<arena::player_input> in;
      if (tick == 4)
        in.push_back(input(4, 64, false, 4));
      if (tick == 6)
        in.push_back(input(3, -32, false, 6));
      if (tick == 9)
        in.push_back(input(3, -16, false, 9));
      if (tick == 11)
        in.push_back(input(4, 0, false, 11));
      if (tick == 21)
        in.push_back(input(4, 0, true, 21));
      want.step(in);
    }
    EXPECT_EQ(t.tick(), 25u);
    EXPECT_EQ(t.state().tick, 25u);
    EXPECT_EQ(arena::hash(t.state()), arena::hash(want.s));
    EXPECT_GT(t.state().seats[3].x, x0) << "a negative steer goes right";
    EXPECT_EQ(t.state().seats[3].stamp, 21u) << "the stamp in force";
    EXPECT_TRUE(t.state().seats[3].launch);
    EXPECT_EQ(t.state().seats[2].stamp, 9u);
    for (const char *pid : {"a", "b"}) {
      EXPECT_FALSE(t.h->has_body(pid));
      EXPECT_NO_THROW(t.h->state(pid));
      EXPECT_NO_THROW(t.h->display_pose(pid));
      EXPECT_EQ(leaf(t.app, conf::room_participant_path(t.room, pid) + ".pose.server_tick"),
                "<missing>");
    }
    EXPECT_NO_THROW(t.h->entities());
    EXPECT_FALSE(t.h->set_mass("a", 80.0));
  }
}

// One frame of 24 ticks and 24 frames of one end in the same state.
TEST(ArenaHolon, HowTheTicksFallIntoFramesChangesNothing) {
  std::vector<std::uint64_t> hashes;
  for (const int per_frame : {1, 3, 24}) {
    table t(120, [](auto &o) { o.stalls = false; });
    t.sits("a");
    t.pump();
    ra::avatar_intent in;
    for (int k = 0; k < 20; ++k) {
      in.steer = (k % 5 - 2) / 2.0;
      in.jump = k % 3 == 0;
      t.h->queue_intent("a", in, 3 + 11 * static_cast<std::uint64_t>(k));
    }
    for (int n = 0; n < 240; n += per_frame)
      t.pump(per_frame);
    EXPECT_EQ(t.tick(), 241u);
    hashes.push_back(arena::hash(t.state()));
  }
  EXPECT_EQ(hashes[0], hashes[1]);
  EXPECT_EQ(hashes[0], hashes[2]);
}

// The room's stamps: late, too far ahead, going back, and none.
TEST(ArenaHolon, AStampTakesEffectAsThePumpsDo) {
  table t(120, [](auto &o) { o.stalls = false; });
  t.sits("a");
  t.pump(20);
  const std::uint64_t lead = config_at(120).max_intent_lead_ticks; // not `far`: windows.h has it
  const auto axis = [&] { return static_cast<int>(t.state().seats[3].axis64); };
  const auto stamp = [&] { return t.state().seats[3].stamp; };
  t.propose("a", -1.0, false, 5); // late
  t.pump();
  EXPECT_EQ(axis(), 64);
  EXPECT_EQ(stamp(), 5u) << "acknowledged as it was sent";
  t.propose("a", -0.5, false, t.tick() + 2 + lead); // one past the lead: at once
  t.pump();
  EXPECT_EQ(axis(), 32);
  EXPECT_EQ(stamp(), 21u + 2 + lead);
  t.propose("a", -0.25, false, 9); // a client whose clock went back
  t.pump();
  EXPECT_EQ(axis(), 16);
  EXPECT_EQ(stamp(), 9u);
  t.propose("a", 1.0, true, 0); // untimed
  t.pump();
  EXPECT_EQ(axis(), -64);
  EXPECT_EQ(stamp(), 0u);
  t.propose("a", 0.5, false, t.tick() + 3);
  t.pump(2);
  EXPECT_EQ(axis(), -64) << "not before its tick";
  t.pump();
  EXPECT_EQ(axis(), -32);
}

TEST(ArenaHolon, SaysWhyItWillNotRunAnArena) {
  const std::unique_ptr<ra::arena_world> g = make_game();
  std::string why;
  ra::holon client(ra::holon_role::client, config_at(120));
  EXPECT_FALSE(client.attach_arena(g.get(), &why));
  EXPECT_NE(why, "");
  for (const double hz : {30.0, 100.0}) {
    why.clear();
    ra::holon slow(ra::holon_role::server, config_at(hz));
    EXPECT_FALSE(slow.attach_arena(g.get(), &why));
    EXPECT_NE(why.find("60, 120 or 240"), std::string::npos) << why;
    EXPECT_EQ(slow.attached_arena(), nullptr);
    slow.add_participant("a", false, {});
    slow.advance(0.1); // as a holon without one
    EXPECT_EQ(g->tick(), 0u);
  }
  ra::holon h(ra::holon_role::server, config_at(120));
  EXPECT_TRUE(h.attach_arena(nullptr)) << "none to detach";
  EXPECT_TRUE(h.attach_arena(g.get(), &why)) << why;
  EXPECT_TRUE(h.attach_arena(g.get(), &why)) << "again";
  EXPECT_EQ(h.attached_arena(), g.get());
  EXPECT_TRUE(h.attach_arena(nullptr));
  EXPECT_EQ(h.attached_arena(), nullptr);
}

// Whoever is in the holon when an arena comes loses the body, and has one again when it goes.
TEST(ArenaHolon, TheAvatarsComeBackWhenItGoes) {
  for (const bool physics : {false, true}) {
    SCOPED_TRACE(physics);
    const std::unique_ptr<ra::arena_world> g = make_game();
    ra::holon h(ra::holon_role::server, config_at(120, physics));
    cvc::physics::body_state at;
    at.position = {3.0, -2.0, 0.0};
    h.add_participant("a", false, at);
    const bool body = h.has_body("a");
    EXPECT_EQ(body, h.physics());
    ASSERT_TRUE(h.attach_arena(g.get()));
    EXPECT_FALSE(h.has_body("a"));
    EXPECT_NEAR(h.state("a").position.x, 3.0, 1e-6);
    h.add_participant("b", false, {});
    EXPECT_FALSE(h.has_body("b"));
    EXPECT_TRUE(h.override_state("b", at));
    EXPECT_NEAR(h.state("b").position.y, -2.0, 1e-6);
    h.advance(0.1);
    ASSERT_TRUE(h.attach_arena(nullptr));
    EXPECT_EQ(h.has_body("a"), body);
    EXPECT_EQ(h.has_body("b"), body);
    EXPECT_NO_THROW(h.state("a"));
    const std::uint64_t stood = g->tick();
    h.advance(0.1);
    EXPECT_EQ(g->tick(), stood) << "nobody steps it now";
  }
}

// ── 2. the room's events and leaves ─────────────────────────────────────────────────────────────

TEST(ArenaRoom, ASeatIsAskedForAnsweredAndShown) {
  table t;
  t.join("a");
  t.pump();
  EXPECT_EQ(t.log(), lines{}) << "to be in the room is no request";
  for (int n = 1; n <= 4; ++n)
    EXPECT_EQ(t.seat(n), "bot");
  EXPECT_EQ(t.lanes(), "4,3,2,1");
  EXPECT_EQ(t.answer("a"), "<missing>");
  EXPECT_EQ(conf::read_arena_answer(t.app, t.room, "a").seq, 0u);

  EXPECT_EQ(t.play("a"), 1u);
  t.pump();
  EXPECT_EQ(t.log(), lines{"2 join a 4"}) << "at the tick after the pump";
  EXPECT_EQ(t.answer("a"), "1:s4");
  const conf::arena_answer got = conf::read_arena_answer(t.app, t.room, "a");
  EXPECT_EQ(got.seq, 1u);
  EXPECT_EQ(got.seat, 4);
  EXPECT_EQ(t.seat(4), "a");
  for (int n = 1; n <= 3; ++n)
    EXPECT_EQ(t.seat(n), "");
  EXPECT_EQ(t.lanes(), "4");
  EXPECT_EQ(t.game->seat_of("a"), 4);

  t.sits("b");
  t.play_on({"a", "b"}, 1);
  EXPECT_EQ(t.answer("b"), "1:s3");
  EXPECT_EQ(t.seat(3), "b");
  for (int i = 0; i < 300 && t.lanes() == "4"; ++i)
    t.play_on({"a", "b"}, 1);
  EXPECT_EQ(t.lanes(), "4,3");

  // The same leaf again, sent again, is no new request; a frame without a step answers nothing.
  const std::uint32_t before = t.state().log_count;
  t.ask("a", "seat", "1:play");
  t.app.root()(conf::room_participant_path(t.room, "a") + ".arena.seat").touch();
  t.play_on({"a", "b"}, 3);
  EXPECT_EQ(t.state().log_count, before);
  EXPECT_EQ(t.watch("a"), 2u);
  ra::server_pump(*t.h, t.app, t.room, 0.0, true, 1.0, /*advance=*/false);
  ra::server_pump(*t.h, t.app, t.room, 0.0, true, 1.0, /*advance=*/false);
  EXPECT_EQ(t.answer("a"), "1:s4");
  t.play_on({"a", "b"}, 1);
  EXPECT_EQ(t.state().log_count, before + 1) << "one event";
  EXPECT_EQ(t.answer("a"), "2:watch");
  EXPECT_EQ(t.seat(4), "") << "free at once";

  // Past the largest number there is, another one.
  t.ask("b", "seat", "18446744073709551615:play");
  t.play_on({"a", "b"}, 1);
  EXPECT_EQ(t.answer("b"), "18446744073709551615:s3");
  EXPECT_EQ(t.watch("b"), 1u);
  t.play_on({"a", "b"}, 1);
  EXPECT_EQ(t.answer("b"), "1:watch");
}

// Two who ask in one frame go in pid order, whatever order they asked in; and one who asks for a
// seat and for a pause has the seat first.
TEST(ArenaRoom, RequestsOfOneFrameGoInPidOrder) {
  table t;
  t.join("b");
  t.join("a");
  t.pump();
  t.play("b");
  t.play("a");
  conf::request_arena_pause(t.app, t.room, "b", true);
  t.pump();
  EXPECT_EQ(t.log(), (lines{"2 join a 4", "2 join b 3", "2 pause b 0"}));
  EXPECT_EQ(t.state().pause, arena::pause_mode::paused);
  EXPECT_EQ(t.state().paused_by, 3);
}

TEST(ArenaRoom, APlayerPausesAndGoesOn) {
  table t;
  t.sits("a");
  t.sits("b");
  t.join("eve");
  t.pump();
  EXPECT_EQ(conf::request_arena_pause(t.app, t.room, "eve", true), 1u);
  t.play_on({"a", "b"}, 1);
  EXPECT_EQ(t.state().pause, arena::pause_mode::running) << "a watcher's does not count";
  EXPECT_EQ(conf::request_arena_pause(t.app, t.room, "b", true), 1u);
  t.play_on({"a", "b"}, 1);
  EXPECT_EQ(t.state().pause, arena::pause_mode::paused);
  EXPECT_EQ(t.state().paused_by, 3);
  const arena::state stood = t.state();
  t.play_on({"a", "b"}, 30);
  EXPECT_EQ(t.state().tick, stood.tick + 30);
  EXPECT_EQ(t.state().balls[0].x, stood.balls[0].x);
  EXPECT_EQ(conf::request_arena_pause(t.app, t.room, "a", false), 1u);
  t.play_on({"a", "b"}, 1);
  EXPECT_EQ(t.state().pause, arena::pause_mode::countdown);
  t.play_on({"a", "b"}, 121);
  EXPECT_EQ(t.state().pause, arena::pause_mode::running);
}

// Leave, back within the hold, and back after it.
TEST(ArenaRoom, ALeaversSeatIsHeldForThem) {
  table t(120, [](auto &o) { o.rules.hold_s = 0.5; });
  t.sits("a");
  t.sits("b");
  t.pump();
  t.propose("a", -1.0, true, 2);
  t.propose("b", 0.0, false, 2);
  t.pump();
  ASSERT_EQ(t.state().seats[3].axis64, 64);
  const std::uint32_t before = t.state().log_count;
  t.leave("a");
  t.pump();
  EXPECT_EQ(t.log().back(), "3 leave a 0");
  EXPECT_EQ(t.seat(4), "held:a:63");
  EXPECT_EQ(t.game->seat_of("a"), 4);
  EXPECT_FALSE(t.h->has_participant("a"));
  t.play_on({"b"}, 9);
  t.join("a"); // back, and what it proposed before it left is still in the tree
  t.play_on({"b"}, 1);
  EXPECT_EQ(t.log().back(), "13 join a 4");
  EXPECT_EQ(t.seat(4), "a");
  EXPECT_EQ(t.answer("a"), "1:s4") << "no new answer: it asked for nothing";
  t.play_on({"b"}, 3);
  EXPECT_EQ(t.state().seats[3].axis64, 0) << "not the axis it left with";
  EXPECT_FALSE(t.state().seats[3].launch);
  EXPECT_EQ(t.state().log_count, before + 2);
  t.propose("a", 0.5, false, t.tick() + 1);
  t.pump();
  EXPECT_EQ(t.state().seats[3].axis64, -32) << "its next one counts";

  t.leave("a");
  t.play_on({"b"}, 61);
  EXPECT_EQ(t.seat(4), "") << "after the hold";
  t.join("a");
  t.play_on({"b"}, 5);
  EXPECT_EQ(t.seat(4), "") << "it asks again";
  EXPECT_EQ(t.play("a"), 2u);
  t.play_on({"b"}, 1);
  EXPECT_EQ(t.seat(4), "a");
  EXPECT_EQ(t.answer("a"), "2:s4");
}

// Gone and back between two steps: a request that waits for its tick, a seat, and a watcher.
TEST(ArenaRoom, WhoIsBackBeforeTheNextStepLosesNothing) {
  table t;
  const auto gone_and_back = [&] {
    t.look();
    for (int i = 0; i < 3; ++i) {
      t.leave("a");
      t.look();
      t.join("a");
      t.look();
    }
  };
  t.sits("a");
  gone_and_back();
  t.pump();
  EXPECT_EQ(t.seat(4), "a");
  EXPECT_EQ(t.answer("a"), "1:s4");
  EXPECT_EQ(t.log(), (lines{"1 join a 4"})) << "they never went, as far as the kernel knows";
  gone_and_back();
  t.pump();
  EXPECT_EQ(t.seat(4), "a");
  EXPECT_EQ(t.log(), (lines{"1 join a 4", "2 leave a 0", "2 join a 4"})) << "once, however often";
  t.watch("a");
  gone_and_back();
  t.pump(3);
  EXPECT_EQ(t.game->seat_of("a"), 0) << "it had asked to watch";

  // At the frame that gives up a player for stalling.
  t.play("a");
  t.sits("b");
  t.play_on({"b"}, 1);
  t.play_on({"b"}, static_cast<int>(t.game->rules().stall_ticks));
  ASSERT_EQ(t.seat(4), "a");
  gone_and_back();
  t.play_on({"b"}, 2);
  EXPECT_EQ(t.log().back().substr(t.log().back().find(' ')), " join a 4");
  EXPECT_EQ(t.seat(4), "a");
}

// What a participant's leaves hold when they are back, they wrote before they went, or while they
// were away: with a stamp or without, it does not steer, launch or pause. Their next does.
TEST(ArenaRoom, WhatIsLeftBehindIsNotServed) {
  for (const bool stamped : {true, false}) {
    SCOPED_TRACE(stamped);
    table t(120, [](auto &o) { o.stalls = false; });
    const auto propose = [&](double steer, bool jump) {
      t.propose("a", steer, jump, stamped ? t.tick() + 1 : 0);
    };
    t.sits("a");
    t.sits("b");
    t.pump(2);
    propose(-1.0, true); // these three in one frame
    conf::request_arena_pause(t.app, t.room, "a", true);
    t.leave("a");
    t.pump(3);
    ASSERT_EQ(t.seat(4).substr(0, 7), "held:a:");
    for (int again = 0; again < 2; ++again) {
      t.join("a");
      t.pump(3);
      EXPECT_EQ(t.seat(4), "a");
      EXPECT_EQ(t.state().seats[3].axis64, 0);
      EXPECT_FALSE(t.state().seats[3].launch);
      EXPECT_EQ(t.state().pause, arena::pause_mode::running);
      t.leave("a");
      t.pump(3);
      propose(-0.5, true); // away
      conf::request_arena_pause(t.app, t.room, "a", true);
    }
    t.join("a");
    t.pump();
    propose(-0.25, false);
    conf::request_arena_pause(t.app, t.room, "a", true);
    t.pump();
    EXPECT_EQ(t.state().seats[3].axis64, 16);
    EXPECT_EQ(t.state().paused_by, 4);
  }
  // A stall leaves an intent behind too.
  table t;
  t.sits("a");
  t.sits("b");
  t.pump();
  t.propose("a", -1.0, true, 0);
  t.play_on({"b"}, 260);
  ASSERT_EQ(t.seat(4).substr(0, 7), "held:a:");
  t.play("a");
  t.play_on({"b"}, 3);
  EXPECT_EQ(t.seat(4), "a");
  EXPECT_EQ(t.state().seats[3].axis64, 0);
  EXPECT_FALSE(t.state().seats[3].launch);
}

// An intent arrives a leaf at a time, its stamp last: half of the first one after a return does not
// let what was left behind through.
TEST(ArenaRoom, HalfAnIntentIsNotOne) {
  table t(120, [](auto &o) { o.stalls = false; });
  t.sits("a");
  t.pump();
  t.propose("a", -1.0, true, t.tick() + 1);
  t.leave("a");
  t.pump(2);
  t.join("a");
  t.pump(2);
  ASSERT_EQ(t.seat(4), "a");
  const std::string intent = conf::room_participant_path(t.room, "a") + ".intent.";
  ASSERT_NE(leaf(t.app, intent + "steer"), "<missing>");
  for (int i = 0; i < 2; ++i) {
    t.app.root()(intent + "steer").value(i == 0 ? "0" : "0.5");
    t.pump();
    EXPECT_EQ(t.state().seats[3].axis64, 0);
    EXPECT_FALSE(t.state().seats[3].launch);
  }
  t.propose("a", 0.25, true, t.tick() + 1);
  t.pump();
  EXPECT_EQ(t.state().seats[3].axis64, -16);
  EXPECT_TRUE(t.state().seats[3].launch);
}

// Forty who come and go at every frame: an honest player's request is served in a few ticks all the
// same, however long they have been at it.
TEST(ArenaRoom, WhoComesAndGoesDoesNotHoldUpTheOthers) {
  table t(120, [](auto &o) { o.stalls = false; });
  std::vector<std::string> pids;
  for (int i = 0; i < 40; ++i)
    pids.push_back("p" + std::to_string(10 + i));
  for (const std::string &pid : pids)
    t.sits(pid);
  const auto frame = [&](int i) {
    for (const std::string &pid : pids)
      i % 2 == 0 ? t.leave(pid) : t.join(pid);
    t.pump();
  };
  t.pump();
  for (int i = 0; i < 200; ++i)
    frame(i);
  t.sits("zz");
  int ticks = 0;
  for (; ticks < 200 && t.answer("zz") == "<missing>"; ++ticks)
    frame(ticks);
  EXPECT_LE(ticks, 12);
}

TEST(ArenaRoom, WhoStopsProposingStallsAndComesBack) {
  table t;
  t.sits("a");
  t.sits("b");
  t.pump();
  t.propose("a", -1.0, true, 2);
  t.propose("b", 0.0, false, 2);
  t.pump();
  // `a` last proposed something new at the pump after tick 1.
  while (t.tick() < 1 + t.game->rules().stall_ticks)
    t.play_on({"b"}, 1);
  EXPECT_EQ(t.seat(4), "a") << "stall_s, and not a tick less";
  t.play_on({"b"}, 1);
  EXPECT_EQ(t.log().back(), "242 stall a 0");
  EXPECT_EQ(t.seat(4), "held:a:" + std::to_string(242 + 2400));
  EXPECT_EQ(t.state().seats[3].axis64, 0);
  const std::uint32_t before = t.state().log_count;
  t.play_on({"b"}, 20);
  EXPECT_EQ(t.state().log_count, before) << "present, and still held";
  t.propose("a", -0.5, false, t.tick() + 1);
  t.play_on({"b"}, 1);
  EXPECT_EQ(t.seat(4), "a") << "it proposed again";
  EXPECT_EQ(t.state().seats[3].axis64, 32);
  // The same intent under a new stamp is alive.
  t.play_on({"a", "b"}, 500);
  EXPECT_EQ(t.seat(4), "a");
  EXPECT_EQ(t.seat(3), "b");

  // A stalled player asks to play: its seat, and not the axis it left full.
  t.propose("a", -1.0, true, t.tick() + 1);
  for (int i = 0; i < 260; ++i)
    t.play_on({"b"}, 1);
  ASSERT_EQ(t.seat(4).substr(0, 7), "held:a:");
  t.play("a");
  t.play_on({"b"}, 2);
  EXPECT_EQ(t.seat(4), "a");
  EXPECT_EQ(t.state().seats[3].axis64, 0);
  EXPECT_FALSE(t.state().seats[3].launch);

  // Leaves while stalled, and is back: the room brings it back, no proposal needed.
  for (int i = 0; i < 260; ++i)
    t.play_on({"b"}, 1);
  ASSERT_EQ(t.seat(4).substr(0, 7), "held:a:");
  t.leave("a");
  t.play_on({"b"}, 2);
  t.join("a");
  t.play_on({"b"}, 1);
  EXPECT_EQ(t.seat(4), "a");
}

// A game played alone writes an intent when it changes, with no stamp: nobody stalls.
TEST(ArenaRoom, WithoutStallsNobodyHasToPropose) {
  table t(120, [](auto &o) { o.stalls = false; });
  t.sits("a");
  t.pump(24);
  for (int i = 0; i < 50; ++i)
    t.pump(24);
  EXPECT_EQ(t.seat(4), "a");
  EXPECT_EQ(t.state().log_count, 1u);
}

TEST(ArenaRoom, WhatIsNoRequestDoesNothing) {
  table t;
  t.join("a");
  t.pump();
  for (const std::string &bad :
       {std::string(), std::string("play"), std::string(":play"), std::string("0:play"),
        std::string("1:"), std::string("-1:play"), std::string(10240, '7')}) {
    t.ask("a", "seat", bad);
    t.ask("a", "pause", bad);
    t.pump();
    EXPECT_EQ(t.state().log_count, 0u) << bad.substr(0, 20);
    EXPECT_EQ(t.answer("a"), "<missing>");
  }
  t.ask("a", "seat", "1:dance");
  t.ask("a", "pause", "1:dance");
  t.pump(2);
  EXPECT_EQ(t.answer("a"), "1:refused");
  EXPECT_EQ(t.state().log_count, 0u);
  // Refused, and still served when it asks for something there is: seqs are compared as names.
  t.ask("a", "seat", "1:play");
  t.pump();
  EXPECT_EQ(t.answer("a"), "1:s4");
  // Nor does one cost a player its seat.
  t.ask("a", "seat", "9:dance");
  t.leave("a");
  t.pump();
  t.join("a");
  t.pump();
  EXPECT_EQ(t.answer("a"), "9:refused");
  EXPECT_EQ(t.seat(4), "a");
}

TEST(ArenaRoom, APidTheKernelCannotHoldIsRefused) {
  table t;
  const std::string longest(63, 'p'), longer(64, 'q');
  t.sits(longest);
  t.sits(longer);
  t.pump();
  EXPECT_EQ(t.answer(longest), "1:s4");
  EXPECT_EQ(t.seat(4), longest);
  EXPECT_EQ(t.answer(longer), "1:refused");
  t.watch(longer);
  t.pump();
  EXPECT_EQ(t.answer(longer), "2:watch") << "watching it can";
  EXPECT_EQ(t.state().log_count, 1u);
  EXPECT_EQ(t.game->seat_of(longer), 0);
}

// Eighteen for four seats: twelve wait on the kernel's list, two more after them.
TEST(ArenaRoom, AFullArenaSeatsWhoWaits) {
  table t(120, [](auto &o) {
    o.stalls = false;
    o.rules.hold_s = 0.05; // 6 ticks
  });
  std::vector<std::string> pids;
  for (char c = 'a'; c < 'a' + 18; ++c)
    pids.push_back(std::string("p") + c);
  for (const std::string &pid : pids)
    t.sits(pid);
  t.pump();
  EXPECT_EQ(t.state().log_count, 16u) << "at most the log's length at a tick";
  EXPECT_EQ(t.answer("pq"), "<missing>");
  t.pump();
  EXPECT_EQ(t.state().log_count, 18u);
  for (int i = 0; i < 4; ++i)
    EXPECT_EQ(t.answer(pids[i]), "1:s" + std::to_string(4 - i));
  for (std::size_t i = 4; i < pids.size(); ++i)
    EXPECT_EQ(t.answer(pids[i]), "1:full") << pids[i];
  EXPECT_EQ(t.state().waiting_count, 12);
  t.pump(5);
  EXPECT_EQ(t.state().log_count, 18u) << "no room on the list, no event";

  // One gives its seat up: the first of the list has it, and the thirteenth is on the list.
  t.watch("pa");
  t.pump();
  EXPECT_EQ(t.seat(4), "pe");
  EXPECT_EQ(t.answer("pe"), "1:full") << "a request has one answer";
  t.pump(2);
  EXPECT_EQ(t.state().waiting_count, 12);
  EXPECT_EQ(t.log().back().substr(2), "join pq full");
  // One of those waiting goes: it is never seated.
  t.leave("pf");
  t.pump(3);
  t.watch("pb");
  t.pump();
  EXPECT_EQ(t.seat(3), "pg");
  // Everyone who stays gets a turn, the last one too.
  for (int i = 0; i < 60 && t.game->seat_of("pr") == 0; ++i) {
    t.watch(std::string(arena::pid_view(t.state().seats[3].pid)));
    t.pump(2);
  }
  EXPECT_NE(t.game->seat_of("pr"), 0);
}

// Somebody answered "full" who goes and is back still waits; and who asks at the very frame a seat
// is given up does not go before them.
TEST(ArenaRoom, WhoWaitsKeepsWaiting) {
  for (const bool steps : {true, false}) {
    SCOPED_TRACE(steps);
    table t(120, [](auto &o) { o.stalls = false; });
    for (const char *pid : {"a", "b", "c", "d", "e"})
      t.sits(pid);
    t.pump();
    ASSERT_EQ(t.answer("e"), "1:full");
    t.leave("e");
    steps ? t.pump(2) : t.look();
    t.join("e");
    t.pump(2);
    EXPECT_EQ(t.state().waiting_count, 1);
    t.watch("a");
    t.sits("f");
    t.pump(2);
    EXPECT_EQ(t.seat(4), "e");
    EXPECT_EQ(t.answer("f"), "1:full");
    t.watch("b");
    t.pump();
    EXPECT_EQ(t.seat(3), "f");
    t.watch("e"); // and who asks to watch no longer waits
    t.sits("g");
    t.sits("h");
    t.pump(2);
    ASSERT_EQ(t.answer("h"), "1:full");
    t.watch("h");
    t.pump();
    EXPECT_EQ(t.state().waiting_count, 0);
  }
}

// Back at the last tick of the hold, while somebody else gives a seat up and a newcomer asks for
// one: the seat is still theirs.
TEST(ArenaRoom, WhoIsBackInTimeKeepsTheSeat) {
  for (const bool others : {true, false}) {
    SCOPED_TRACE(others);
    table t(120, [](auto &o) {
      o.stalls = false;
      o.rules.hold_s = 0.05; // 6 ticks
    });
    for (const char *pid : {"a", "b", "c", "d"})
      t.sits(pid);
    if (others)
      for (const char *pid : {"e", "f"})
        t.sits(pid);
    t.pump();
    t.leave("b");
    t.pump();
    ASSERT_EQ(t.seat(3), "held:b:8");
    t.pump(5);
    t.watch("a");
    t.sits("aa"); // between the two in the room's order
    t.join("b");
    t.pump();
    ASSERT_EQ(t.tick(), 8u);
    EXPECT_EQ(t.seat(3), "b");
    EXPECT_EQ(t.seat(4), others ? "e" : "aa");
    EXPECT_EQ(t.answer("aa"), others ? "<missing>" : "1:s4");
    t.pump();
    EXPECT_EQ(t.seat(3), "b");
    EXPECT_EQ(t.answer("aa"), others ? "1:full" : "1:s4");
  }
}

// Who waited and has gone is not given the seat another gives up, though a newcomer's request
// between the two is put off.
TEST(ArenaRoom, WhoHasGoneIsNotSeated) {
  table t(120, [](auto &o) { o.stalls = false; });
  for (const char *pid : {"a", "b", "c", "d", "e", "f"})
    t.sits(pid);
  t.pump();
  t.watch("a");
  t.sits("g");
  t.look(); // no tick yet: those two wait
  t.leave("e");
  t.pump();
  EXPECT_EQ(t.seat(4), "f");
  EXPECT_EQ(t.game->seat_of("e"), 0);
  t.pump();
  EXPECT_EQ(t.answer("g"), "1:full");
  EXPECT_EQ(t.state().waiting_count, 1);

  // Nor who goes while their own request is put off: their leave comes after it.
  t.watch("b");
  t.sits("h");
  t.look();
  t.leave("h");
  t.pump();
  EXPECT_EQ(t.seat(3), "g");
  t.sits("i"); // somebody waits again
  t.pump(3);
  EXPECT_EQ(t.state().waiting_count, 1);
  EXPECT_EQ(arena::pid_view(t.state().waiting[0]), "i");
}

// Somebody on the list who asks again as a seat is given up: their place on it serves them, and
// the request is answered at that tick.
TEST(ArenaRoom, WhoWaitsAsksAgain) {
  table t(120, [](auto &o) { o.stalls = false; });
  for (const char *pid : {"a", "b", "c", "d", "e", "f"})
    t.sits(pid);
  t.pump();
  t.watch("a");
  t.play("e");
  t.play("f");
  t.pump();
  EXPECT_EQ(t.seat(4), "e");
  EXPECT_EQ(t.answer("e"), "2:s4");
  EXPECT_EQ(t.answer("f"), "2:full");
  t.watch("b");
  t.leave("f");
  t.pump();
  EXPECT_EQ(t.game->seat_of("f"), 0);
  EXPECT_EQ(t.state().waiting_count, 0);
}

// Gone and back before the kernel hears of it: their turn is still theirs.
TEST(ArenaRoom, WhoWaitsAndIsBackKeepsTheirTurn) {
  table t(120, [](auto &o) { o.stalls = false; });
  for (const char *pid : {"a", "b", "c", "d", "e", "f"})
    t.sits(pid);
  t.pump();
  t.leave("e");
  t.watch("a");
  t.look();
  t.join("e");
  t.pump();
  EXPECT_EQ(t.seat(4), "e");
  EXPECT_EQ(t.state().waiting_count, 1);
}

// Somebody new under the pid of one who waited and is gone from the room, all before a tick: they
// have asked for nothing, and do not have that one's place, however often they come and go.
TEST(ArenaRoom, WhoComesUnderAPidHasNotItsPlace) {
  const std::unique_ptr<ra::arena_world> g = make_game();
  const auto room = [](std::uint64_t seq, const char *word) {
    std::vector<ra::arena_world::attendee> here;
    for (const char *pid : {"a", "b", "c", "d"})
      here.push_back({pid, {}, {1, "play"}, {}});
    here.front().seat = {seq, word};
    return here;
  };
  const std::vector<ra::arena_world::attendee> four = room(1, "play");
  std::vector<ra::arena_world::attendee> five = four;
  five.push_back({"e", {}, {1, "play"}, {}});
  g->attend(five);
  g->step(1, {});
  ASSERT_EQ(g->state().waiting_count, 1);
  g->attend(four);
  g->forget("e");
  five.back().seat = {};
  g->attend(five);
  g->attend(four);
  g->attend(five);
  five = room(2, "watch");
  five.push_back({"e", {}, {}, {}});
  g->attend(five);
  g->step(2, {});
  EXPECT_EQ(g->seat_of("a"), 0);
  EXPECT_EQ(g->seat_of("e"), 0);
  EXPECT_EQ(g->state().waiting_count, 0);
}

// Two ask in the frame a player gives up a seat, one before it in the room's order and one after:
// the first is on the list by then, and the seat is theirs.
TEST(ArenaRoom, WhoAskedBeforeASeatWasGivenUpHasIt) {
  table t(120, [](auto &o) { o.stalls = false; });
  for (const char *pid : {"b", "d", "e", "f"})
    t.sits(pid);
  t.pump();
  ASSERT_EQ(t.seat(4), "b");
  t.sits("a");
  t.watch("b");
  t.sits("c");
  t.pump();
  EXPECT_EQ(t.seat(4), "a");
  EXPECT_EQ(t.answer("a"), "1:s4");
  t.pump();
  EXPECT_EQ(t.answer("c"), "1:full");
}

// Back after the hold, one asks again: asking to pause, or going and coming, is not that.
TEST(ArenaRoom, NobodyHasASeatTheyDidNotAskFor) {
  table t(120, [](auto &o) {
    o.stalls = false;
    o.rules.hold_s = 0.05;
  });
  t.sits("a");
  t.sits("b");
  t.pump();
  t.leave("a");
  t.pump(8);
  ASSERT_EQ(t.seat(4), "");
  t.join("a");
  t.pump();
  conf::request_arena_pause(t.app, t.room, "a", true);
  t.look();
  t.leave("a");
  t.look();
  t.join("a");
  t.pump(3);
  EXPECT_EQ(t.game->seat_of("a"), 0);
  EXPECT_EQ(t.state().waiting_count, 0);
  EXPECT_EQ(t.state().pause, arena::pause_mode::running);
  t.play("a");
  t.pump();
  EXPECT_EQ(t.seat(4), "a");
}

// Who waited and goes, or no longer wants a seat, holds nobody up: the last player's seat changes
// hands at that tick and the game goes on, where a tick with nobody in it would start another.
TEST(ArenaRoom, WhoWaitedAndGoesHoldsNobodyUp) {
  for (const bool leaves : {true, false}) {
    SCOPED_TRACE(leaves);
    table t(120, [](auto &o) {
      o.stalls = false;
      o.rules.seats = 1;
    });
    t.sits("a");
    t.sits("w");
    t.pump(900);
    ASSERT_EQ(t.seat(4), "a");
    ASSERT_EQ(t.state().waiting_count, 1);
    const std::uint64_t score = t.state().score;
    ASSERT_GT(score, 0u);
    if (leaves)
      t.leave("w");
    else
      t.watch("w");
    t.watch("a");
    t.sits("c");
    t.pump();
    EXPECT_EQ(t.seat(4), "c");
    EXPECT_EQ(t.answer("c"), "1:s4");
    EXPECT_FALSE(t.state().attract);
    EXPECT_GE(t.state().score, score);
    EXPECT_EQ(t.state().waiting_count, 0);
  }
}

// Somebody on the list asks again, and to pause, as a seat is given up: the list seats them after
// the tick's events, so the pause is for the next; and none is left of one who goes first.
TEST(ArenaRoom, APauseComesAfterTheSeatAskedWithIt) {
  for (const bool goes : {false, true}) {
    SCOPED_TRACE(goes);
    table t(120, [](auto &o) { o.stalls = false; });
    for (const char *pid : {"a", "b", "c", "d", "e", "f"})
      t.sits(pid);
    t.pump();
    t.watch("a");
    t.play("e");
    conf::request_arena_pause(t.app, t.room, "e", true);
    t.look();
    if (goes)
      t.leave("e");
    t.pump();
    EXPECT_EQ(t.seat(4), goes ? "f" : "e");
    t.pump();
    EXPECT_EQ(t.state().paused_by, goes ? 0 : 4);
    EXPECT_EQ(t.state().waiting_count, goes ? 0 : 1);
  }
}

// Eight who come, go, ask and give up at random, in frames of 0 to 2 ticks, with holds of 6 ticks.
// After every tick: whoever plays is in the room; whoever was back within their hold has a seat;
// whoever waited still does or plays; and nobody is seated before somebody who waited and comes
// first in the list's order. And once they stop, everyone has their due.
TEST(ArenaRoom, SeatsGoToWhoIsThereInTurn) {
  struct guest {
    bool here = false;
    std::uint64_t seq = 0; // of the last request; 0: none yet
    bool play = false;
    bool gave_up = false; // asked to watch since the last tick
  };
  const auto seated = [](const arena::state &s, const std::string &pid, arena::seat_mode m) {
    return std::any_of(s.seats, s.seats + arena::kSeats, [&](const arena::seat &q) {
      return q.mode == m && arena::pid_view(q.pid) == pid;
    });
  };
  const auto listed = [](const arena::state &s, const std::string &pid) {
    return std::any_of(s.waiting, s.waiting + s.waiting_count,
                       [&](const arena::pid_text &p) { return arena::pid_view(p) == pid; });
  };
  const auto player = arena::seat_mode::player, held = arena::seat_mode::held;
  int kept = 0, in_turn = 0; // how often there was something to check
  for (std::uint32_t seed = 1; seed <= 30 && !HasFailure(); ++seed) {
    std::mt19937 random(seed);
    const auto pick = [&random](std::uint32_t n) {
      return static_cast<std::uint32_t>(random() % n);
    };
    const std::unique_ptr<ra::arena_world> g = make_game(120, [](auto &o) {
      o.stalls = o.snapshots = false;
      o.rules.hold_s = 0.05;
    });
    std::map<std::string, guest> guests;
    for (int i = 0; i < 8; ++i)
      guests["p" + std::to_string(i)];
    const auto attend = [&] {
      std::vector<ra::arena_world::attendee> here;
      for (const auto &[pid, who] : guests)
        if (who.here) {
          here.push_back({pid, {}, {}, {}});
          if (who.seq != 0)
            here.back().seat = {who.seq, who.play ? "play" : "watch"};
        }
      g->attend(here);
    };
    const auto step = [&] {
      const arena::state was = g->state();
      g->step(was.tick + 1, {});
      const arena::state &now = g->state();
      ASSERT_LT(now.log_count - was.log_count, 16u) << "nothing left over for want of room";
      for (const auto &[pid, who] : guests) {
        const std::string at =
            "seed " + std::to_string(seed) + " tick " + std::to_string(now.tick) + " " + pid;
        const bool plays = seated(now, pid, player);
        EXPECT_TRUE(who.here || !plays) << at << " has gone, and plays";
        if (seated(was, pid, held) && who.here && who.play && !who.gave_up) {
          ++kept;
          EXPECT_TRUE(plays) << at << " was back in time";
        }
        if (listed(was, pid) && who.here && who.play && !who.gave_up)
          EXPECT_TRUE(plays || listed(now, pid)) << at << " waited";
        if (!plays || seated(was, pid, player) || seated(was, pid, held))
          continue;
        for (const auto &[other, waits] : guests)
          if (listed(was, other) && !seated(now, other, player) && waits.here && waits.play &&
              !waits.gave_up) {
            ++in_turn;
            EXPECT_LT(pid, other) << at << " went before who waited";
          }
      }
      for (auto &[pid, who] : guests)
        who.gave_up = false;
    };
    for (int frame = 0; frame < 500 && !HasFailure(); ++frame) {
      for (std::uint32_t n = pick(3); n-- > 0;) {
        guest &who = guests["p" + std::to_string(pick(8))];
        if (!who.here || pick(2) == 0) {
          who.here = !who.here;
        } else {
          ++who.seq;
          who.play = pick(3) != 0;
          who.gave_up = who.gave_up || !who.play;
        }
      }
      attend();
      for (std::uint32_t n = frame % 3 == 2 ? 1 + pick(2) : pick(3); n-- > 0;)
        step();
    }
    for (int i = 0; i < 20 && !HasFailure(); ++i) {
      attend();
      step();
    }
    const arena::state &end = g->state();
    int players = 0;
    for (const auto &[pid, who] : guests) {
      const std::string at = "seed " + std::to_string(seed) + " " + pid;
      const bool plays = seated(end, pid, player);
      players += plays;
      if (!who.here || (who.seq != 0 && !who.play))
        EXPECT_FALSE(plays || listed(end, pid)) << at;
      if (who.here && who.seq != 0)
        EXPECT_EQ(g->answers()[pid].substr(0, g->answers()[pid].find(':')), std::to_string(who.seq))
            << at;
    }
    EXPECT_TRUE(players == arena::kSeats || end.waiting_count == 0) << "seed " << seed;
  }
  EXPECT_GT(kept, 100);
  EXPECT_GT(in_turn, 0);
}

// The kernel logs a join as full and seats the pid at the same tick, when a hold ends there.
TEST(ArenaRoom, TheAnswerIsTheStateAfterTheTick) {
  table t(120, [](auto &o) {
    o.stalls = false;
    o.rules.hold_s = 0.05;
  });
  for (const char *pid : {"a", "b", "c", "d", "e"})
    t.join(pid);
  for (const char *pid : {"a", "b", "c", "d"})
    t.play(pid);
  t.pump();
  t.leave("a");
  t.pump(); // held until 2 + 6
  ASSERT_EQ(t.seat(4), "held:a:8");
  t.pump(5);
  ASSERT_EQ(t.tick(), 7u);
  t.play("e");
  t.pump();
  EXPECT_EQ(t.log().back(), "8 join e full");
  EXPECT_EQ(t.answer("e"), "1:s4");
}

// At the tick one gives a seat up another may take it: with nothing of the first one's input.
TEST(ArenaRoom, ASeatChangesHandsWithoutItsInput) {
  table t(120, [](auto &o) { o.stalls = false; });
  for (const char *pid : {"a", "b", "c", "d", "e"})
    t.sits(pid);
  t.pump();
  t.propose("a", -1.0, true, 2);
  t.pump();
  ASSERT_EQ(t.state().seats[3].axis64, 64);
  t.watch("a");
  t.pump();
  ASSERT_EQ(t.seat(4), "e");
  EXPECT_EQ(t.state().seats[3].axis64, 0);
  EXPECT_FALSE(t.state().seats[3].launch);
  EXPECT_EQ(t.state().seats[3].stamp, 0u);
}

// Once a participant's subtree is gone, so is what the arena kept of it: whoever comes under the
// pid is new, and an old pause is not served.
TEST(ArenaRoom, WhoIsGoneFromTheTreeIsForgotten) {
  table t(120, [](auto &o) { o.stalls = false; });
  t.sits("a");
  t.sits("b");
  t.pump();
  t.watch("b");
  t.pump();
  ASSERT_EQ(t.answer("b"), "2:watch");
  t.leave("b");
  t.pump();
  EXPECT_EQ(t.answer("b"), "2:watch") << "away, and may be back";
  EXPECT_EQ(t.game->departed(), std::vector<std::string>{"b"});
  ASSERT_TRUE(conf::room_remove(t.app, t.room, "b"));
  t.pump();
  EXPECT_EQ(t.answer("b"), "<missing>");
  EXPECT_TRUE(t.game->departed().empty());
  t.join("b");
  t.ask("b", "pause", "5:on");
  t.ask("b", "seat", "1:play");
  t.pump();
  EXPECT_EQ(t.answer("b"), "1:s3");
  EXPECT_EQ(t.state().pause, arena::pause_mode::running);
  // Its seat is the kernel's to hold all the same.
  t.leave("b");
  t.pump();
  ASSERT_TRUE(conf::room_remove(t.app, t.room, "b"));
  t.pump();
  t.join("b");
  t.pump();
  EXPECT_EQ(t.seat(3), "b");
}

// Forgotten between a request to watch and the tick that serves it, and back: the seat they gave up
// is not given back to them. One who only went has it again.
TEST(ArenaRoom, WhoGaveUpASeatIsNotPutBack) {
  for (const bool gives_up : {true, false}) {
    SCOPED_TRACE(gives_up);
    const std::unique_ptr<ra::arena_world> g = make_game();
    g->attend({{"a", {}, {1, "play"}, {}}, {"b", {}, {1, "play"}, {}}});
    g->step(1, {});
    ASSERT_EQ(g->seat_of("a"), 4);
    if (gives_up)
      g->attend({{"a", {}, {2, "watch"}, {}}, {"b", {}, {1, "play"}, {}}});
    g->attend({{"b", {}, {1, "play"}, {}}});
    ASSERT_EQ(g->departed(), std::vector<std::string>{"a"});
    g->forget("a");
    g->attend({{"a", {}, {}, {}}, {"b", {}, {1, "play"}, {}}});
    g->step(2, {});
    EXPECT_EQ(g->seat_of("a"), gives_up ? 0 : 4);
    EXPECT_EQ(g->seat_of("b"), 3);
  }
}

// ── 3. the gate ─────────────────────────────────────────────────────────────────────────────────

TEST(ArenaGate, OnlyAParticipantAsksForItself) {
  const conf::room_write_gate gate("r");
  using op = cvc::state_mutation_op;
  const std::string eve = conf::room_participant_path("r", "eve");
  const std::string ann = conf::room_participant_path("r", "ann");
  const std::string own = conf::room_arena_path("r");
  EXPECT_EQ(own, "conf.rooms.r.arena");
  for (const char *name : {".arena.seat", ".arena.pause"}) {
    EXPECT_TRUE(gate.may_write("eve", eve + name, op::set_value)) << name;
    EXPECT_TRUE(gate.may_write("eve", eve + name, op::touch)) << name;
    EXPECT_FALSE(gate.may_write("eve", ann + name, op::set_value)) << name;
    EXPECT_FALSE(gate.may_write("eve", ann + name, op::touch)) << name;
  }
  EXPECT_FALSE(gate.may_write("eve", ann + ".arena", op::delete_subtree));
  EXPECT_TRUE(gate.may_write("eve", eve + ".arena", op::delete_subtree));
  EXPECT_FALSE(gate.may_write("eve", eve + "..arena.seat", op::set_value));
  EXPECT_FALSE(gate.may_write("eve", own, op::delete_subtree));
  for (const char *relays : {".seats.s4", ".lanes", ".answers.eve", ".snap.dyn", ".snap.rev"})
    EXPECT_FALSE(gate.may_write("eve", own + relays, op::set_value)) << relays;

  // In a room: what the gate lets in is written, and the arena hears nothing of ann.
  table t;
  t.join("ann");
  t.join("eve");
  t.pump();
  int let_in = 0;
  const auto from_eve = [&](const std::string &path, const std::string &value) {
    cvc::state_mutation m;
    m.path = path;
    m.op = op::set_value;
    m.string_value = value;
    if (!gate.admit("eve", m))
      return;
    ++let_in;
    t.app.root()(path).value(value);
  };
  from_eve(ann + ".arena.seat", "1:play");
  from_eve(ann + ".arena.pause", "1:on");
  from_eve(own + ".seats.s4", "eve");
  from_eve(eve + ".arena.seat", "1:play");
  t.pump();
  EXPECT_EQ(let_in, 1);
  EXPECT_EQ(t.log(), lines{"2 join eve 4"});
  EXPECT_EQ(t.answer("ann"), "<missing>");
}

// What a client writes again after its relay removed its node does not ask for anything.
TEST(ArenaGate, ARequestIsNotWrittenAgain) {
  table t;
  t.sits("a");
  conf::request_arena_pause(t.app, t.room, "a", true);
  t.app.root()(conf::room_participant_path(t.room, "a") + ".avatar.color").value("teal");
  EXPECT_EQ(conf::room_own_state(t.app, t.room, "a"),
            (conf::room_own_leaves{{"avatar.color", "teal"}}));
}

// ── 4. the snapshot ─────────────────────────────────────────────────────────────────────────────

TEST(ArenaSnapshot, ThirtyASecondAtEveryRateRevisionLast) {
  for (const int hz : {60, 120, 240}) {
    SCOPED_TRACE(hz);
    table t(hz, [](auto &o) { o.stalls = false; });
    cvc::state_cluster_shard shard(t.app, "conf", "server");
    shard.attach();
    t.sits("a");
    t.sits("b");
    t.propose("a", -0.5, true, 3);
    t.pump();
    t.pump(hz / 30); // the leaves are there; what follows is one mutation a change
    shard.drain_local();
    std::uint64_t rev = conf::read_arena_snapshot_stamp(t.app, t.room).rev;
    int snapshots = 0;
    for (int i = 0; i < hz; ++i) {
      t.pump();
      std::vector<std::string> written;
      for (const cvc::state_mutation &m : shard.drain_local())
        if (const std::size_t at = m.path.find(".arena.snap."); at != std::string::npos)
          written.push_back(m.path.substr(at + 12));
      const conf::arena_snapshot_stamp now = conf::read_arena_snapshot_stamp(t.app, t.room);
      EXPECT_NE(now.epoch, 0u);
      if (t.tick() % (hz / 30) != 0) {
        EXPECT_EQ(written, lines{}) << t.tick();
        EXPECT_EQ(now.rev, rev);
        continue;
      }
      ++snapshots;
      ASSERT_GE(written.size(), 3u) << t.tick();
      EXPECT_EQ(written.front(), "tick");
      EXPECT_EQ(written[1], "dyn");
      EXPECT_EQ(written.back(), "rev");
      EXPECT_EQ(now.rev, rev + 1);
      rev = now.rev;
      arena::state got;
      std::string why;
      ASSERT_TRUE(conf::read_arena_snapshot(t.app, t.room, got, &why)) << why;
      EXPECT_TRUE(arena::validate_state(t.game->rules(), got, &why)) << why;
      EXPECT_EQ(arena::hash(got), arena::hash(t.state()));
      EXPECT_EQ(leaf(t.app, "conf.rooms.r.arena.snap.tick"), std::to_string(got.tick));
    }
    EXPECT_EQ(snapshots, 30);
    shard.detach();
  }
}

// A frame that passes several snapshot ticks writes the last of them once, as it was at its tick.
TEST(ArenaSnapshot, AFrameWritesItsNewestOne) {
  table t(120, [](auto &o) { o.stalls = false; });
  reference want(*t.game);
  t.sits("a");
  t.pump(26); // to 26: 24 is the newest
  want.step({}, {{event_kind::join, "a"}});
  while (want.s.tick < 24)
    want.step();
  arena::state got;
  std::string why;
  ASSERT_TRUE(conf::read_arena_snapshot(t.app, t.room, got, &why)) << why;
  EXPECT_EQ(got.tick, 24u);
  EXPECT_EQ(arena::hash(got), arena::hash(want.s));
  EXPECT_EQ(conf::read_arena_snapshot_stamp(t.app, t.room).rev, 1u);
  EXPECT_EQ(got.log[0].tick, 1u) << "with the events before it";
  t.pump(); // 27
  EXPECT_EQ(conf::read_arena_snapshot_stamp(t.app, t.room).rev, 1u);
  t.pump(); // 28
  EXPECT_EQ(conf::read_arena_snapshot_stamp(t.app, t.room).rev, 2u);
}

// Nothing is written twice, empty seats and all; and a frame that steps nothing writes nothing.
TEST(ArenaSnapshot, OnlyWhatChangedIsWritten) {
  table t(120, [](auto &o) {
    o.stalls = false;
    o.snapshots = false;
  });
  cvc::state_cluster_shard shard(t.app, "conf", "server");
  shard.attach();
  t.sits("a");
  t.pump();
  EXPECT_EQ(t.app.root().findDescendant("conf.rooms.r.arena.snap"), nullptr) << "snapshots off";
  shard.drain_local();
  std::map<std::string, int> writes;
  const auto count = [&] {
    for (const cvc::state_mutation &m : shard.drain_local())
      if (m.path.find("rooms.r.arena") != std::string::npos)
        ++writes[m.path];
  };
  for (int i = 0; i < 40; ++i)
    t.pump();
  count();
  EXPECT_TRUE(writes.empty()) << writes.size() << " leaves, first " << writes.begin()->first;
  t.watch("a");
  t.pump();
  count();
  for (const auto &[path, n] : writes)
    EXPECT_EQ(n, 1) << path;
  EXPECT_EQ(writes.size(), 6u) << "four seats, bots again; their lanes; an answer";
  shard.detach();
}

TEST(ArenaSnapshot, APairOfTwoTicksIsNoSnapshot) {
  table t;
  arena::state got;
  std::string why;
  EXPECT_FALSE(conf::read_arena_snapshot(t.app, t.room, got, &why));
  EXPECT_NE(why, "");
  t.pump(4);
  const std::string old = leaf(t.app, "conf.rooms.r.arena.snap.bricks");
  t.pump(4);
  ASSERT_TRUE(conf::read_arena_snapshot(t.app, t.room, got, &why)) << why;
  t.app.root()("conf.rooms.r.arena.snap.bricks").value(old);
  EXPECT_FALSE(conf::read_arena_snapshot(t.app, t.room, got, &why));
  EXPECT_NE(why.find("tick"), std::string::npos) << why;
  EXPECT_EQ(got.tick, 8u) << "as it was";
}

// ── 5. a holon built again ──────────────────────────────────────────────────────────────────────

// As arisrv changes a room's rate: the participants carried, the holon made anew, its clock a tick
// on, the arena attached, the participants back.
TEST(ArenaRebuild, TheGameGoesOnAtAnotherRate) {
  for (const int hz : {120, 60, 240}) {
    SCOPED_TRACE(hz);
    table t(120, [](auto &o) { o.stalls = false; });
    for (const char *pid : {"a", "b", "c"})
      t.sits(pid);
    t.pump();
    t.propose("a", -0.5, true, 2);
    t.pump(600);
    t.leave("c");
    t.pump(121);  // a held seat, 1 s into its hold
    t.watch("b"); // not yet heard
    const arena::state was = t.state();
    ASSERT_EQ(was.seats[1].mode, arena::seat_mode::held);

    const std::vector<ra::carried_participant> carried = ra::carry_participants(*t.h);
    EXPECT_EQ(carried.size(), 2u);
    const std::uint64_t tick = t.tick();
    t.h = std::make_unique<ra::holon>(ra::holon_role::server, config_at(hz));
    t.h->clock().set_mode(cvc::world_clock::mode::lockstep);
    t.h->clock().seek_tick(tick + 1);
    std::string why;
    ASSERT_TRUE(t.h->attach_arena(t.game.get(), &why)) << why;
    ra::restore_participants(*t.h, carried);

    const arena::state now = t.state();
    EXPECT_TRUE(arena::validate_state(t.game->rules(), now, &why)) << why;
    EXPECT_EQ(t.game->rules().hz, hz);
    EXPECT_EQ(now.tick, tick + 1);
    EXPECT_EQ(now.score, was.score);
    EXPECT_EQ(now.level, was.level);
    EXPECT_EQ(now.lives, was.lives);
    EXPECT_EQ(now.log_count, was.log_count);
    ASSERT_EQ(now.ball_count, was.ball_count);
    for (int i = 0; i < now.ball_count; ++i) {
      EXPECT_EQ(now.balls[i].x, was.balls[i].x);
      EXPECT_EQ(now.balls[i].vy, was.balls[i].vy);
    }
    EXPECT_TRUE(std::equal(std::begin(now.cells), std::end(now.cells), std::begin(was.cells)));
    for (int q = 0; q < arena::kSeats; ++q) {
      EXPECT_EQ(now.seats[q].mode, was.seats[q].mode);
      EXPECT_TRUE(arena::pid_equal(now.seats[q].pid, was.seats[q].pid));
    }
    EXPECT_EQ(now.seats[1].hold_until - now.tick,
              (was.seats[1].hold_until - was.tick) * static_cast<std::uint64_t>(hz) / 120);
    EXPECT_EQ(t.seat(4), "a");

    // It steps on: the axis `a` holds is still in force, `b` is heard once, `c` comes back.
    const double x = now.seats[3].x;
    t.join("c");
    t.pump(2);
    EXPECT_EQ(t.tick(), tick + 3);
    EXPECT_EQ(t.state().tick, tick + 3);
    EXPECT_EQ(t.state().seats[3].axis64, 32);
    EXPECT_GE(t.state().seats[3].x, x);
    EXPECT_EQ(t.answer("b"), "2:watch");
    EXPECT_EQ(t.seat(2), "c");
    EXPECT_EQ(t.state().log_count, was.log_count + 2) << "nothing is served twice";
    t.pump(200);
    EXPECT_EQ(t.state().log_count, was.log_count + 2);
  }
}

// Paused, and stalled, over a rebuild: still so.
TEST(ArenaRebuild, APauseAndAStallStand) {
  table t;
  t.sits("a");
  t.sits("b");
  t.pump();
  t.play_on({"b"}, 260); // `a` stalls
  ASSERT_EQ(t.seat(4).substr(0, 7), "held:a:");
  conf::request_arena_pause(t.app, t.room, "b", true);
  t.play_on({"b"}, 1);
  ASSERT_EQ(t.state().paused_by, 3);
  const std::uint64_t tick = t.tick();
  t.h->attach_arena(nullptr);
  t.sit(60);
  t.h->clock().seek_tick(tick + 1); // after it: the arena follows at its next step
  t.play_on({"b"}, 3);
  EXPECT_EQ(t.state().pause, arena::pause_mode::paused);
  EXPECT_EQ(t.state().paused_by, 3);
  EXPECT_EQ(t.seat(4).substr(0, 7), "held:a:") << "present, but it has proposed nothing";
  t.propose("a", 0.0, false, t.tick() + 1);
  t.play_on({"b"}, 1);
  EXPECT_EQ(t.seat(4), "a");
}

// The clock put back or ahead under it: the game goes on from there, and an intent that waited for
// a tick of the old clock does not hold up the new one's.
TEST(ArenaRebuild, FollowsAClockThatWasMoved) {
  table t(120, [](auto &o) { o.stalls = false; });
  t.sits("a");
  t.pump(50);
  const arena::state was = t.state();
  for (const std::uint64_t to : {std::uint64_t{0}, std::uint64_t{100000}}) {
    t.h->clock().seek_tick(to);
    t.pump();
    EXPECT_EQ(t.state().tick, to + 1);
    EXPECT_EQ(t.seat(4), "a");
    EXPECT_EQ(t.state().level, was.level);
    EXPECT_EQ(t.state().log_count, was.log_count);
  }
  t.propose("a", -1.0, false, t.tick() + 30);
  t.look();
  t.h->clock().seek_tick(0);
  t.propose("a", -0.25, false, 1);
  t.pump();
  EXPECT_EQ(t.state().seats[3].axis64, 16);
  t.propose("a", 0.5, true, 3);
  t.pump();
  EXPECT_EQ(t.state().seats[3].axis64, 16);
  t.pump();
  EXPECT_EQ(t.state().seats[3].axis64, -32);

  // The time to stall runs in the new clock's ticks.
  table u;
  u.sits("a");
  u.play_on({"a"}, 100);
  u.h->clock().seek_tick(0);
  u.pump();
  u.pump(10);
  u.pump(10);
  EXPECT_EQ(u.seat(4), "a");
}

// ── 6. world_worker ─────────────────────────────────────────────────────────────────────────────

namespace {
// A host's clock, moved N ticks at a time.
struct leader_clock {
  cvc::world_clock clock;
  explicit leader_clock(double hz = 120.0) : clock(config(hz)) {}
  static cvc::world_clock::config config(double hz) {
    cvc::world_clock::config c;
    c.fixed_dt = cvc::sim_quantum(hz);
    return c;
  }
};
bool in_flight(const arena::state &s) {
  return std::any_of(s.balls, s.balls + s.ball_count,
                     [](const arena::ball &b) { return b.held_by == 0; });
}
} // namespace

// The arena alone, with no body anywhere: any build has it. On the frame and on a thread, the game
// is the one its holon steps itself.
TEST(ArenaWorker, StepsTheGameInAnyBuild) {
  std::uint64_t want = 0;
  {
    table t(120, [](auto &o) { o.stalls = false; });
    t.pump(900); // the first launch comes after 480
    want = arena::hash(t.state());
    ASSERT_TRUE(in_flight(t.state()));
  }
  for (const bool threaded : {false, true}) {
    if (threaded && !ra::world_worker::available())
      continue;
    SCOPED_TRACE(threaded);
    const std::unique_ptr<ra::arena_world> g = make_game(120, [](auto &o) { o.stalls = false; });
    leader_clock host;
    int captured = 0;
    ra::world_worker::options o;
    o.threaded = threaded;
    o.capture = [&captured] { ++captured; };
    {
      ra::world_worker w(*g, host.clock, o);
      EXPECT_EQ(w.arena(), g.get());
      EXPECT_THROW(w.world(), std::logic_error);
      EXPECT_FALSE(w.local_holon().physics());
      EXPECT_EQ(w.local_holon().attached_arena(), g.get());
      for (const std::uint64_t ticks : {600u, 300u}) {
        host.clock.advance_ticks(ticks);
        if (threaded)
          ASSERT_TRUE(w.wait_caught_up(120.0));
        else
          EXPECT_EQ(w.catch_up(), ticks);
      }
      EXPECT_EQ(w.error(), "");
      const ra::world_worker::frame_lock held = w.lock();
      EXPECT_EQ(captured, 900);
      EXPECT_EQ(g->tick(), 900u);
      EXPECT_EQ(arena::hash(g->state()), want);
    }
    // Another worker takes the same game on.
    ra::world_worker::options again;
    again.threaded = false;
    ra::world_worker w(*g, host.clock, again);
    host.clock.advance_ticks(1);
    EXPECT_EQ(w.catch_up(), 1u);
    EXPECT_EQ(g->tick(), 901u);
    EXPECT_TRUE(in_flight(g->state()));
  }
}

TEST(ArenaWorker, SaysWhyItWillNotStepOne) {
  const std::unique_ptr<ra::arena_world> g = make_game();
  const auto refusal = [&](double hz, const std::function<void(ra::world_worker::options &)> &f) {
    leader_clock host(hz);
    ra::world_worker::options o;
    o.threaded = false;
    if (f)
      f(o);
    try {
      ra::world_worker w(*g, host.clock, o);
    } catch (const std::runtime_error &e) {
      return std::string(e.what());
    }
    return std::string();
  };
  EXPECT_NE(refusal(100.0, {}).find("60, 120 or 240"), std::string::npos);
  EXPECT_NE(refusal(120.0, [](auto &o) { o.max_lag = 0.0; }).find("max_lag"), std::string::npos);
  // Near a rate is not at it: the game would run slower than the host's clock says.
  for (const double dt : {0.0167, 0.0083}) {
    cvc::world_clock::config near_it;
    near_it.fixed_dt = dt;
    const cvc::world_clock host(near_it);
    ra::world_worker::options o;
    o.threaded = false;
    EXPECT_THROW(ra::world_worker(*g, host, o), std::runtime_error) << dt;
    EXPECT_EQ(g->rules().hz, 120) << "and the game is as it was";
  }
  EXPECT_EQ(refusal(60.0, {}), "") << "the host's rate, not the document's";
  EXPECT_EQ(g->rules().hz, 60);
  if (!ra::world_worker::available())
    EXPECT_NE(refusal(120.0, [](auto &o) { o.threaded = true; }).find("threads"),
              std::string::npos);
}

// The host restarts its clock: the game goes on from tick 0.
TEST(ArenaWorker, AHostsClockGoesBack) {
  const std::unique_ptr<ra::arena_world> g = make_game(120, [](auto &o) { o.stalls = false; });
  leader_clock host;
  ra::world_worker::options o;
  o.threaded = false;
  ra::world_worker w(*g, host.clock, o);
  host.clock.advance_ticks(900);
  EXPECT_EQ(w.catch_up(), 900u);
  ASSERT_TRUE(in_flight(g->state()));
  reference want(*g);
  arena::retime_state(want.r, want.r, want.s, 0);
  for (int i = 0; i < 3; ++i)
    want.step();
  host.clock.seek_tick(0);
  w.catch_up();
  host.clock.advance_ticks(3);
  EXPECT_EQ(w.catch_up(), 3u);
  EXPECT_EQ(g->tick(), 3u);
  EXPECT_EQ(arena::hash(g->state()), arena::hash(want.s)) << "the same game";
}

// A game played alone (design 6.10): its room is in the host's own tree, its pump leaves the steps
// to the worker, and nobody proposes while no key is pressed.
TEST(ArenaWorker, AGamePlayedAlone) {
  cvc::app app;
  const std::unique_ptr<ra::arena_world> g = make_game(120, [](auto &o) {
    o.stalls = false;
    o.snapshots = false;
  });
  leader_clock host;
  ra::world_worker::options o;
  o.threaded = false;
  ra::world_worker w(*g, host.clock, o);
  const auto frame = [&](int ticks) {
    ra::server_pump(w.local_holon(), app, "local", 0.0, false, 1.0, /*advance=*/false);
    host.clock.advance_ticks(ticks);
    w.catch_up();
  };
  conf::room_join(app, "local", "you");
  frame(2);
  EXPECT_TRUE(g->state().attract) << "until a launch";
  conf::request_arena_seat(app, "local", "you", true);
  frame(2);
  frame(2);
  EXPECT_FALSE(g->state().attract);
  EXPECT_EQ(leaf(app, "conf.rooms.local.arena.answers.you"), "1:s4");
  for (int i = 0; i < 600; ++i) // 10 s
    frame(2);
  EXPECT_EQ(g->seat_of("you"), 4);
  EXPECT_NE(g->state().pause, arena::pause_mode::paused);
  ra::avatar_intent in;
  in.steer = -1.0;
  ra::write_intent(app, "local", "you", in);
  frame(2);
  EXPECT_EQ(g->state().seats[3].axis64, 64);
  EXPECT_EQ(app.root().findDescendant("conf.rooms.local.arena.snap"), nullptr);
}

// ── 7. two apps ─────────────────────────────────────────────────────────────────────────────────

namespace {
// A scripted game in an app of its own: every random choice from SEED, the pids led by NAME.
struct played {
  std::uint64_t hash = 0;
  std::string leaves; // every arena leaf
  bool foreign = false;
  bool operator==(const played &) const = default;
};
played play_script(const std::string &name, std::uint32_t seed, const std::string &other) {
  table t(120, [seed](auto &o) {
    o.rules.seed = seed;
    o.rules.hold_s = 0.25;
  });
  std::uint32_t r = seed;
  const auto pick = [&r](std::uint32_t n) { // a small generator of its own
    r = r * 1664525u + 1013904223u;
    return (r >> 16) % n;
  };
  std::vector<std::string> pids;
  for (int i = 0; i < 6; ++i)
    pids.push_back(name + std::to_string(i));
  for (int frame = 0; frame < 400; ++frame) {
    const std::string &pid = pids[pick(6)];
    switch (pick(8)) {
    case 0:
      t.leave(pid);
      break;
    case 1:
      t.watch(pid);
      break;
    case 2:
      conf::request_arena_pause(t.app, t.room, pid, pick(3) == 0);
      break;
    case 3:
    case 4:
      t.sits(pid);
      break;
    default:
      t.propose(pid, (static_cast<int>(pick(129)) - 64) / 64.0, pick(2) == 0,
                t.tick() + 1 + pick(6));
    }
    t.pump(1 + static_cast<int>(pick(4)));
  }
  played out;
  out.hash = arena::hash(t.state());
  const std::string base = conf::room_arena_path(t.room);
  if (cvc::state *n = t.app.root().findDescendant(base))
    for (const std::string &path : n->children()) {
      if (path.find(".epoch") != std::string::npos)
        continue; // the app's own
      const std::string v = leaf(t.app, path);
      out.leaves += path + "=" + v + "\n";
      out.foreign = out.foreign || (path + v).find(other) != std::string::npos;
    }
  return out;
}
} // namespace

// Two apps, each with its room, its holon and its arena, on two threads, started in both orders:
// each plays the game it plays alone.
TEST(ArenaTwoApps, EachPlaysItsOwnGameOnItsOwnThread) {
  const played alone_a = play_script("ann", 11, "bob"), alone_b = play_script("bob", 77, "ann");
  EXPECT_FALSE(alone_a == alone_b);
  EXPECT_NE(alone_a.leaves.find("ann"), std::string::npos);
  if (!ra::world_worker::available())
    return; // no threads
  for (int order = 0; order < 2; ++order) {
    SCOPED_TRACE(order);
    played a, b;
    const auto run_a = [&a] { a = play_script("ann", 11, "bob"); };
    const auto run_b = [&b] { b = play_script("bob", 77, "ann"); };
    std::thread first = order == 0 ? std::thread(run_a) : std::thread(run_b);
    std::thread second = order == 0 ? std::thread(run_b) : std::thread(run_a);
    first.join();
    second.join();
    EXPECT_TRUE(a == alone_a);
    EXPECT_TRUE(b == alone_b);
    EXPECT_FALSE(a.foreign);
    EXPECT_FALSE(b.foreign);
  }
}

// ── 8. without one ──────────────────────────────────────────────────────────────────────────────

// A holon that had an arena before anyone came, and has it no more, goes as one that never had one;
// and it writes no arena leaf.
TEST(ArenaNone, ARoomWithoutOneIsAsItWas) {
  std::vector<cvc::physics::body_state> ends;
  for (const bool had : {false, true}) {
    cvc::app app;
    ra::holon h(ra::holon_role::server, config_at(120));
    h.clock().set_mode(cvc::world_clock::mode::lockstep);
    const std::unique_ptr<ra::arena_world> g = make_game();
    if (had) {
      ASSERT_TRUE(h.attach_arena(g.get()));
      ASSERT_TRUE(h.attach_arena(nullptr));
    }
    conf::room_join(app, "r", "a");
    conf::request_arena_seat(app, "r", "a", true);
    ra::avatar_intent in;
    in.move = {1.5, 0.5, 0.0};
    ra::write_intent(app, "r", "a", in, 7);
    ra::server_pump(h, app, "r", 0.0);
    const double x0 = h.state("a").position.x;
    for (int i = 0; i < 100; ++i)
      ra::server_pump(h, app, "r", 0.0);
    EXPECT_GT(h.state("a").position.x, x0 + 0.5) << "it walks";
    EXPECT_EQ(app.root().findDescendant(conf::room_arena_path("r")), nullptr);
    EXPECT_NE(leaf(app, conf::room_participant_path("r", "a") + ".pose.server_tick"), "<missing>");
    ends.push_back(h.state("a"));
    EXPECT_EQ(g->tick(), 0u);
  }
  EXPECT_EQ(ends[0].position.x, ends[1].position.x);
  EXPECT_EQ(ends[0].position.y, ends[1].position.y);
}

// A game that is over for good: its leaves stay when it is detached, as a holon built again goes on
// with them, until its host clears them; then nothing brings them back.
TEST(ArenaNone, AHostClearsWhatItsGameLeaves) {
  table t(120, [](auto &o) { o.stalls = false; });
  t.sits("a");
  t.pump(8);
  arena::state s;
  ASSERT_TRUE(conf::read_arena_snapshot(t.app, t.room, s));
  ASSERT_TRUE(t.h->attach_arena(nullptr));
  t.pump(8);
  EXPECT_EQ(t.seat(4), "a");
  EXPECT_TRUE(conf::read_arena_snapshot(t.app, t.room, s));

  EXPECT_TRUE(conf::clear_room_arena(t.app, t.room));
  t.pump(8);
  EXPECT_EQ(t.app.root().findDescendant(conf::room_arena_path(t.room)), nullptr);
  EXPECT_FALSE(conf::read_arena_snapshot(t.app, t.room, s));
  EXPECT_EQ(conf::read_arena_snapshot_stamp(t.app, t.room), conf::arena_snapshot_stamp{});
  EXPECT_EQ(conf::read_arena_seat_request(t.app, t.room, "a").seq, 1u) << "theirs, not the game's";
  EXPECT_FALSE(conf::clear_room_arena(t.app, t.room)) << "none left";
  EXPECT_FALSE(conf::clear_room_arena(t.app, "elsewhere"));

  // Another holon goes on with the game, and the room has it again.
  ASSERT_TRUE(t.h->attach_arena(t.game.get()));
  t.pump(8);
  EXPECT_EQ(t.seat(4), "a");
  EXPECT_TRUE(conf::read_arena_snapshot(t.app, t.room, s));
  EXPECT_EQ(s.tick, t.tick());
  EXPECT_EQ(conf::read_arena_snapshot_stamp(t.app, t.room).rev, 1u);

  // A new game serves what the last one was asked.
  ASSERT_TRUE(t.h->attach_arena(nullptr));
  EXPECT_TRUE(conf::clear_room_arena(t.app, t.room));
  const std::unique_ptr<ra::arena_world> next = make_game(120, [](auto &o) { o.stalls = false; });
  ASSERT_TRUE(t.h->attach_arena(next.get()));
  t.pump(8);
  EXPECT_EQ(t.seat(4), "a");
  EXPECT_EQ(t.answer("a"), "1:s4");
  ASSERT_TRUE(t.h->attach_arena(nullptr));
}

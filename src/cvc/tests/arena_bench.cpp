/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// arena_bench: the Tierwall arena step's time (docs/roadmap/ARIADNE_CANVAS_CV10.md 10.4, BK1).
// Times are printed and recorded in the PRs, never asserted.
//
//   step    microseconds a step with 8 balls in flight, 96 bricks and 4 paddles: bots: [1, 2, 3,
//           4] and serve_balls: 2 at 120 Hz, stepped until the serve's eight balls are all
//           launched, then the grid refilled with 3-hit bricks (a full grid of its own, which no
//           generated level has); the bricks and balls left at the end are printed
//   replay  a client's reconcile: that scene's snapshot decoded (and validated) into a fresh
//           state, then stepped 16 ticks, the decode, the validation and the steps apart; each
//           replay must end on the hash the scene itself reaches 16 ticks on
//
//   arena_bench [--steps N] [--replays N] [--smoke]
//
// --smoke runs each case briefly and fails when the scene is not what it claims (8 balls in
// flight, 4 paddles, 96 bricks at the start, no K-limit stop), so the bench cannot rot between
// real runs.
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/arena.h>
#include <string>
#include <string_view>
#include <vector>

namespace arena = cvc::ariadne::arena;

namespace {

using Clock = std::chrono::steady_clock;

double us_since(Clock::time_point t0) {
  return std::chrono::duration<double, std::micro>(Clock::now() - t0).count();
}

// Times: the first apart, then the least, the median and the mean.
struct Times {
  std::vector<double> us;
  void print(const char *what) const {
    if (us.empty())
      return;
    std::vector<double> rest(us.begin() + 1, us.end());
    if (rest.empty())
      rest = us;
    std::sort(rest.begin(), rest.end());
    double sum = 0.0;
    for (double v : rest)
      sum += v;
    std::printf("  %-9s first %9.3f us; then least %9.3f, median %9.3f, mean %9.3f us\n", what,
                us.front(), rest.front(), rest[rest.size() / 2], sum / rest.size());
  }
};

int fail(const char *what) {
  std::fprintf(stderr, "arena_bench: %s\n", what);
  return 1;
}

int in_flight(const arena::state &s) {
  int n = 0;
  for (int i = 0; i < s.ball_count && i < arena::kMaxBalls; ++i)
    n += s.balls[i].held_by == 0;
  return n;
}

int bricks(const arena::state &s) {
  int n = 0;
  for (std::uint8_t c : s.cells)
    n += c != 0;
  return n;
}

int paddles(const arena::state &s) {
  int n = 0;
  for (std::uint8_t seat : s.lane_seat)
    n += seat != 0;
  return n;
}

void tick(const arena::rules &r, arena::state &s, arena::events &ev) {
  arena::inputs in;
  in.tick = s.tick + 1;
  arena::step(r, s, in, ev);
  ev.clear();
}

// The scene: four bots: seats at 120 Hz, two balls each, stepped until all eight are in flight,
// then a full grid of 3-hit bricks. False with a reason when it is not that.
bool scene(arena::rules &r, arena::state &s, std::string &why) {
  r = arena::rules();
  r.hz = 120;
  r.bots = 0x0F;
  r.serve_balls = 2;
  if (!arena::build_rules(r, &why))
    return false;
  s = arena::initial_state(r, 0);
  arena::events ev;
  const std::uint64_t limit = 4ull * r.autolaunch_ticks + 64;
  while (in_flight(s) < arena::kMaxBalls && s.tick < limit)
    tick(r, s, ev);
  for (std::uint8_t &c : s.cells)
    c = 4; // plain, 3 hits left
  if (in_flight(s) != arena::kMaxBalls) {
    why = "the serve's eight balls are not all in flight (" + std::to_string(in_flight(s)) + ")";
    return false;
  }
  if (paddles(s) != arena::kLanes) {
    why = "not four paddles (" + std::to_string(paddles(s)) + ")";
    return false;
  }
  if (bricks(s) != arena::kCells) {
    why = "not 96 bricks";
    return false;
  }
  return true;
}

int step_case(int steps) {
  arena::rules r;
  arena::state s;
  std::string why;
  if (!scene(r, s, why))
    return fail(("step: " + why).c_str());
  arena::events ev;
  Times t;
  for (int i = 0; i < steps; ++i) {
    arena::inputs in;
    in.tick = s.tick + 1;
    const Clock::time_point t0 = Clock::now();
    arena::step(r, s, in, ev);
    t.us.push_back(us_since(t0));
    ev.clear();
  }
  std::printf("step: %d steps at %d Hz from tick %llu, 8 balls in flight, 4 paddles, 96 bricks; "
              "at the end %d balls, %d bricks\n",
              steps, r.hz, static_cast<unsigned long long>(s.tick - steps), s.ball_count,
              bricks(s));
  t.print("step");
  if (s.k_limit_count != 0)
    return fail("step: a ball was stopped by the K limit");
  return 0;
}

int replay_case(int replays) {
  constexpr int kReplaySteps = 16;
  arena::rules r;
  arena::state s;
  std::string why;
  if (!scene(r, s, why))
    return fail(("replay: " + why).c_str());
  const std::string text = arena::encode(s);
  arena::state ahead = s;
  arena::events ev;
  for (int i = 0; i < kReplaySteps; ++i)
    tick(r, ahead, ev);
  const std::uint64_t want = arena::hash(ahead);
  Times dec, val, run;
  for (int k = 0; k < replays; ++k) {
    arena::state c{};
    Clock::time_point t0 = Clock::now();
    const bool decoded = arena::decode(text, c, &why);
    dec.us.push_back(us_since(t0));
    if (!decoded)
      return fail(("replay: the snapshot does not decode: " + why).c_str());
    t0 = Clock::now();
    const bool valid = arena::validate_state(r, c, &why);
    val.us.push_back(us_since(t0));
    if (!valid)
      return fail(("replay: validate_state refuses the snapshot: " + why).c_str());
    t0 = Clock::now();
    for (int i = 0; i < kReplaySteps; ++i) {
      arena::inputs in;
      in.tick = c.tick + 1;
      arena::step(r, c, in, ev);
      ev.clear();
    }
    run.us.push_back(us_since(t0));
    if (arena::hash(c) != want)
      return fail("replay: a decoded copy steps apart from the scene");
  }
  std::printf("replay: %d replays of %d steps from a %zu-byte snapshot\n", replays, kReplaySteps,
              text.size());
  dec.print("decode");
  val.print("validate");
  run.print("16 steps");
  if (ahead.k_limit_count != 0)
    return fail("replay: a ball was stopped by the K limit");
  return 0;
}

} // namespace

int main(int argc, char **argv) {
  int steps = 2000, replays = 1000;
  bool smoke = false;
  for (int i = 1; i < argc; ++i) {
    const std::string_view a = argv[i];
    if (a == "--smoke")
      smoke = true;
    else if (a == "--steps" && i + 1 < argc)
      steps = std::max(2, std::atoi(argv[++i]));
    else if (a == "--replays" && i + 1 < argc)
      replays = std::max(2, std::atoi(argv[++i]));
    else
      return fail("usage: arena_bench [--steps N] [--replays N] [--smoke]");
  }
  if (smoke) {
    steps = 16;
    replays = 3;
  }
  int bad = 0;
  bad += step_case(steps);
  bad += replay_case(replays);
  return bad == 0 ? 0 : 1;
}

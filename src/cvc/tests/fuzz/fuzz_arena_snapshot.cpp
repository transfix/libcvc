/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// fuzz_arena_snapshot: the Tierwall arena's snapshot decoder (docs/roadmap/ARIADNE_CANVAS_CV10.md
// 6.6, BK1; inc/cvc/ariadne/arena.h), which bytes from a relay reach. The input is the `dyn` and
// `bricks` leaves joined by '\n', as decode reads them.
//
// What it holds, beyond not crashing:
//   - a refusal gives a reason and leaves the target state untouched;
//   - an accepted input is canonical: it re-encodes to the same bytes, and a second decode of
//     those hashes and encodes the same;
//   - a state validate_state accepts survives 16 steps (a replay's length, design 6.8) under the
//     default rules at 120 Hz, its seated players steering, with at most 8 balls and finite
//     doubles after each, and each stepped state decodes again from its own encoding.
#include "fuzz_harness.h"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/arena.h>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace ar = cvc::ariadne::arena;

void require(bool ok) {
  if (!ok)
    std::abort();
}

bool finite(double d) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &d, sizeof bits);
  return ((bits >> 52) & 0x7FF) != 0x7FF;
}

bool all_finite(const ar::state &s) {
  if (!finite(s.level_speed))
    return false;
  for (int i = 0; i < s.ball_count && i < ar::kMaxBalls; ++i) {
    const ar::ball &b = s.balls[i];
    if (!finite(b.x) || !finite(b.y) || !finite(b.vx) || !finite(b.vy) || !finite(b.speed))
      return false;
  }
  for (const ar::seat &t : s.seats)
    if (!finite(t.x))
      return false;
  return true;
}

// The default rules at 120 Hz, built.
ar::rules default_rules() {
  ar::rules r;
  std::string why;
  require(ar::build_rules(r, &why));
  return r;
}

// The inputs for the tick after s's: each seated player's, steering by `salt`, then `events`.
ar::inputs next_inputs(const ar::state &s, std::uint64_t salt,
                       const std::vector<ar::control_event> &events) {
  ar::inputs in;
  in.tick = s.tick + 1;
  for (int n = 1; n <= ar::kSeats; ++n) {
    if (s.seats[n - 1].mode != ar::seat_mode::player)
      continue;
    ar::player_input p;
    p.player = static_cast<std::uint8_t>(n);
    p.axis64 = static_cast<std::int8_t>(static_cast<int>((salt + 37u * n) % 129u) - 64);
    p.launch = ((salt + static_cast<std::uint64_t>(n)) & 3u) == 0;
    p.stamp = in.tick;
    in.players.push_back(p);
  }
  in.events = events;
  for (ar::control_event &e : in.events)
    e.stamp = in.tick;
  return in;
}

void advance(const ar::rules &r, ar::state &s, int ticks,
             const std::vector<ar::control_event> &events = {}) {
  const std::vector<ar::control_event> none;
  ar::events out;
  for (int i = 0; i < ticks; ++i) {
    ar::step(r, s, next_inputs(s, static_cast<std::uint64_t>(i), i == 0 ? events : none), out);
    out.clear();
  }
}

ar::control_event event(ar::control_event::kind k, std::string_view pid) {
  ar::control_event e;
  e.k = k;
  require(ar::make_pid(pid, e.pid));
  return e;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const std::string_view bytes(reinterpret_cast<const char *>(data), size);
  const ar::rules r = default_rules();
  const ar::state before = ar::initial_state(r, 5);
  const std::string before_text = ar::encode(before);
  const std::uint64_t before_hash = ar::hash(before);

  ar::state out = before;
  std::string why;
  if (!ar::decode(bytes, out, &why)) {
    require(!why.empty());
    require(ar::encode(out) == before_text && ar::hash(out) == before_hash);
    return 0;
  }

  const std::string again = ar::encode(out);
  require(again == bytes);
  ar::state second;
  require(ar::decode(again, second, &why));
  require(ar::hash(second) == ar::hash(out) && ar::encode(second) == again);

  if (!ar::validate_state(r, out, &why)) {
    require(!why.empty());
    return 0;
  }
  ar::events events;
  for (int i = 0; i < 16; ++i) {
    const ar::inputs in = next_inputs(out, size + static_cast<std::size_t>(i), {});
    ar::step(r, out, in, events);
    events.clear();
    require(out.tick == in.tick);
    require(out.ball_count <= ar::kMaxBalls);
    require(all_finite(out));
    ar::state copy;
    require(ar::decode(ar::encode(out), copy, &why)); // the step keeps decode's invariants
  }
  return 0;
}

std::vector<std::string> cvc_fuzz_seeds() {
  using kind = ar::control_event::kind;
  const ar::rules r = default_rules();
  std::vector<std::string> seeds;

  ar::state s = ar::initial_state(r, 0);
  seeds.push_back(ar::encode(s)); // attract, served
  advance(r, s, 240);
  seeds.push_back(ar::encode(s)); // attract, in play
  advance(r, s, 1, {event(kind::join, "p1")});
  seeds.push_back(ar::encode(s)); // a player seated: the restart's serve
  advance(r, s, 480);
  seeds.push_back(ar::encode(s)); // mid-play
  advance(r, s, 1, {event(kind::join, "p2"), event(kind::watch, "w1")});
  advance(r, s, 1, {event(kind::pause, "p1")});
  seeds.push_back(ar::encode(s)); // paused
  advance(r, s, 1, {event(kind::resume, "p1")});
  seeds.push_back(ar::encode(s)); // the resume countdown
  advance(r, s, 240, {event(kind::leave, "p2")});
  seeds.push_back(ar::encode(s)); // a held seat
  advance(r, s, 1, {event(kind::stall, "p1")});
  seeds.push_back(ar::encode(s)); // a stall: held, the arena paused

  // Eight balls in flight, added to the mid-play state.
  ar::state full = s;
  for (int i = full.ball_count; i < ar::kMaxBalls; ++i) {
    ar::ball b;
    b.id = full.next_ball_id++;
    b.toucher = 4;
    b.x = 2.0 + 2.5 * i;
    b.y = 12.0;
    b.vx = i % 2 == 0 ? 6.0 : -6.0;
    b.vy = 8.0;
    b.speed = 10.0;
    full.balls[i] = b;
    full.ball_count = static_cast<std::uint8_t>(i + 1);
  }
  seeds.push_back(ar::encode(full));

  // Game over: its banner running, no balls, no lives.
  ar::state over = s;
  over.ph = ar::phase::game_over;
  over.phase_left = r.game_over_ticks;
  over.lives = 0;
  for (ar::ball &b : over.balls)
    b = ar::ball{};
  over.ball_count = 0;
  seeds.push_back(ar::encode(over));

  // Refusals: leaves from two ticks, and a truncated snapshot.
  ar::state later = s;
  advance(r, later, 1);
  seeds.push_back(ar::encode_dyn(s) + '\n' + ar::encode_bricks(later));
  const std::string whole = ar::encode(s);
  seeds.push_back(whole.substr(0, whole.size() / 2));
  return seeds;
}

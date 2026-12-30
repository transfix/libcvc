/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// arena_test: Tierwall's arena kernel, `bricks@1` (docs/roadmap/ARIADNE_CANVAS_CV10.md 7 and 15,
// BK1 tests 1-14, mapped to the rules in the BK1 rules digest's section 21). Black-box against
// <cvc/ariadne/arena.h>: each test builds rules and a state as plain data, drives step with
// inputs and asserts what the design and its accepted readings (A1-A44, with A9 as decided) state.
// Exact values are pinned only where the rules fix the arithmetic; the hash is tested by its
// properties, never by a value.
//
//   1   ArenaSweep.ABallAtMaximumSpeedNeverTunnelsThroughABrick
//   2   ArenaSweep.ACornerHitReflectsAboutTheCornersNormal, ...FaceAndCornerMeetTakesTheFace
//   3   ArenaSweep.OnlyCornersWithBothEdgeNeighboursEmptyAreRounded,
//       ArenaSweep.ABallAlongARowsUndersideReflectsFlatAtTheSeams
//   4   ArenaSweep.OfTwoBallsReachingAOneHitBrickTheLowerIdBreaksItAndTheOtherPasses
//   5   ArenaPaddle.*
//   6   ArenaBounce.*
//   7   ArenaBots.TenMinutesAt{60,120,240}HzKeepTheSpeedRulesAndTheKCounterAtZero
//   8   ArenaServe.*, ArenaLives.*
//   9   ArenaPause.*
//   10  ArenaSeats.*
//   11  ArenaLanes.TheLaneAboveBecomesTheBottomLaneWhenTheGoaliesHoldExpires
//   12  ArenaScore.*, ArenaRescue.*
//   13  ArenaUnstick.*
//   14  ArenaSnapshot.*
//
// Also: the rules' build (ArenaRules), the geometry (ArenaGeometry), participant ids (ArenaPid)
// and the bots' intercept and aim (ArenaBots, A8 and A9 as decided).
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cvc/ariadne/arena.h>
#include <functional>
#include <gtest/gtest.h>
#include <initializer_list>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

namespace arena = cvc::ariadne::arena;
namespace detail = cvc::ariadne::arena::detail;
using ev_kind = arena::control_event::kind;

constexpr int kRates[] = {60, 120, 240};
constexpr double kPi = 3.14159265358979323846;
constexpr double kInf = std::numeric_limits<double>::infinity();

constexpr std::uint8_t kEmpty = 0;
constexpr std::uint8_t kPlain1 = 1;
constexpr std::uint8_t kPlain2_1 = 3; // started 2, 1 left
constexpr std::uint8_t kPlain3 = 4;
constexpr std::uint8_t kSteel = 7;
constexpr std::uint8_t kSplit = 8;

constexpr int cell_at(int row, int col) { return row * arena::kCols + col; }
// A breakable brick out of every test's way, so no level clears by accident: row 0, column 11.
constexpr int kKeeper = cell_at(0, 11);
constexpr int kNoKeeper = -1;

// ── rules ───────────────────────────────────────────────────────────────────────────────────────
template <class Edit> arena::rules make_rules(int hz, Edit edit) {
  arena::rules r;
  r.hz = hz;
  edit(r);
  std::string why;
  const bool ok = arena::build_rules(r, &why);
  EXPECT_TRUE(ok) << "hz " << hz << ": " << why;
  EXPECT_TRUE(r.built);
  return r;
}
arena::rules make_rules(int hz) {
  return make_rules(hz, [](arena::rules &) {});
}

arena::pid_text pid_of(std::string_view text) {
  arena::pid_text p;
  EXPECT_TRUE(arena::make_pid(text, p)) << text;
  return p;
}

// ── states built by hand ────────────────────────────────────────────────────────────────────────
struct seat_spec {
  int number = 0;
  arena::seat_mode mode = arena::seat_mode::empty;
  const char *who = nullptr;
  double x = 12.0;
};
seat_spec player(int number, const char *who, double x = 12.0) {
  return {number, arena::seat_mode::player, who, x};
}
seat_spec held(int number, const char *who, double x = 12.0) {
  return {number, arena::seat_mode::held, who, x};
}
seat_spec bot(int number, double x = 12.0) { return {number, arena::seat_mode::bot, nullptr, x}; }

// Lanes by rank (rules 8.1): the occupied seats, highest number in the bottom slot, contiguous.
void lay_out(arena::state &s) {
  int k = 0;
  for (std::uint8_t &l : s.lane_seat)
    l = 0;
  for (int n = arena::kSeats; n >= 1; --n)
    if (s.seats[n - 1].mode != arena::seat_mode::empty)
      s.lane_seat[k++] = static_cast<std::uint8_t>(n);
}

// A level in play, running, at tick 1000: the given seats laid out by rank, lives and the first
// extra-life threshold from the rules, no ball, and only the keeper brick (or none).
arena::state play_state(const arena::rules &r, std::initializer_list<seat_spec> seats,
                        int keeper = kKeeper) {
  arena::state s;
  s.tick = 1000;
  s.level = 1;
  s.level_speed = r.ball_speed;
  s.lives = r.lives;
  s.next_life_at = r.extra_life_every;
  if (keeper >= 0)
    s.cells[keeper] = kPlain3;
  for (const seat_spec &spec : seats) {
    arena::seat &t = s.seats[spec.number - 1];
    t.mode = spec.mode;
    if (spec.who)
      t.pid = pid_of(spec.who);
    t.x = spec.x;
    if (spec.mode == arena::seat_mode::held)
      t.hold_until = s.tick + r.hold_ticks;
  }
  lay_out(s);
  return s;
}

std::uint8_t seat_bit(int seat_number) {
  return static_cast<std::uint8_t>(1u << (seat_number - 1));
}

// A ball in flight at (x, y) with velocity (vx, vy); its speed is |v|, its unstick clock full.
arena::ball &add_ball(arena::state &s, const arena::rules &r, double x, double y, double vx,
                      double vy, std::uint8_t toucher = 4) {
  arena::ball &b = s.balls[s.ball_count++];
  b = arena::ball{};
  b.id = s.next_ball_id++;
  b.toucher = toucher;
  b.x = x;
  b.y = y;
  b.vx = vx;
  b.vy = vy;
  b.speed = std::sqrt(vx * vx + vy * vy);
  b.unstick_left = r.unstick_ticks;
  return b;
}

// One ball held on a laid-out seat's paddle, as a serve puts it (rules 9.1, A19).
arena::ball &add_held_ball(arena::state &s, const arena::rules &r, int seat_number) {
  const int slot = arena::lane_of(s, seat_number);
  EXPECT_GE(slot, 0) << "seat " << seat_number << " is not laid out";
  arena::ball &b = s.balls[s.ball_count++];
  b = arena::ball{};
  b.id = s.next_ball_id++;
  b.held_by = static_cast<std::uint8_t>(seat_number);
  b.toucher = b.held_by;
  if (s.seats[seat_number - 1].mode == arena::seat_mode::player)
    b.mask = seat_bit(seat_number);
  b.x = s.seats[seat_number - 1].x;
  b.y = r.lane_y[slot < 0 ? 0 : slot] + r.ball_r;
  b.speed = s.level_speed;
  b.unstick_left = r.unstick_ticks;
  s.seats[seat_number - 1].autolaunch_left = r.autolaunch_ticks;
  return b;
}

const arena::ball *find_ball(const arena::state &s, std::uint32_t id) {
  for (int i = 0; i < s.ball_count && i < arena::kMaxBalls; ++i)
    if (s.balls[i].id == id)
      return &s.balls[i];
  return nullptr;
}
int held_by_seat(const arena::state &s, int seat_number) {
  int n = 0;
  for (int i = 0; i < s.ball_count; ++i)
    n += s.balls[i].held_by == seat_number ? 1 : 0;
  return n;
}
int in_flight(const arena::state &s) { return held_by_seat(s, 0); }

std::vector<int> lanes(const arena::state &s) {
  return {s.lane_seat[0], s.lane_seat[1], s.lane_seat[2], s.lane_seat[3]};
}
const arena::log_entry &last_log(const arena::state &s) {
  return s.log[(s.log_count - 1) % arena::kLogSize];
}

// ── inputs ──────────────────────────────────────────────────────────────────────────────────────
arena::player_input input(int seat_number, int axis64, bool launch, std::uint64_t stamp) {
  arena::player_input p;
  p.player = static_cast<std::uint8_t>(seat_number);
  p.axis64 = static_cast<std::int8_t>(axis64);
  p.launch = launch;
  p.stamp = stamp;
  return p;
}
arena::control_event control(ev_kind k, const char *who, std::uint64_t stamp = 0) {
  arena::control_event e;
  e.k = k;
  e.pid = pid_of(who);
  e.stamp = stamp;
  return e;
}

// One tick: in.tick is the state's tick + 1 (A39); events stamped 0 take that tick.
arena::events advance(const arena::rules &r, arena::state &s,
                      std::vector<arena::player_input> players = {},
                      std::vector<arena::control_event> evs = {}) {
  arena::inputs in;
  in.tick = s.tick + 1;
  for (arena::control_event &e : evs)
    if (e.stamp == 0)
      e.stamp = in.tick;
  in.players = std::move(players);
  in.events = std::move(evs);
  arena::events out;
  arena::step(r, s, in, out);
  EXPECT_EQ(s.tick, in.tick);
  return out;
}
// The same input for one seat, every tick, stamped with the tick.
arena::events advance_with(const arena::rules &r, arena::state &s, int seat_number, int axis64,
                           bool launch) {
  return advance(r, s, {input(seat_number, axis64, launch, s.tick + 1)});
}

bool has_change(const arena::events &ev, arena::change k, std::uint32_t value) {
  for (const arena::change_event &c : ev.changes)
    if (c.kind == k && c.value == value)
      return true;
  return false;
}
int count_changes(const arena::events &ev, arena::change k) {
  int n = 0;
  for (const arena::change_event &c : ev.changes)
    n += c.kind == k ? 1 : 0;
  return n;
}
bool hit_wall(const arena::events &ev, int wall) {
  for (const arena::hit_event &h : ev.hits)
    if (h.kind == arena::hit_kind::wall && h.id == wall)
      return true;
  return false;
}

// ── geometry, from the rules alone ──────────────────────────────────────────────────────────────
struct rect {
  double x0 = 0.0;
  double y0 = 0.0;
  double x1 = 0.0;
  double y1 = 0.0;
};
// Cell i's box (A28): the grid centred in x, its top at grid_top, row 0 the top row.
rect cell_rect(const arena::rules &r, int i) {
  const int row = i / arena::kCols;
  const int col = i % arena::kCols;
  const double x0 = r.field_w / 2 - r.cols * r.brick_w / 2 + col * r.brick_w;
  const double y1 = r.grid_top - row * r.brick_h;
  return {x0, y1 - r.brick_h, x0 + r.brick_w, y1};
}
double distance_to(const rect &b, double x, double y) {
  const double dx = std::max({b.x0 - x, 0.0, x - b.x1});
  const double dy = std::max({b.y0 - y, 0.0, y - b.y1});
  return std::sqrt(dx * dx + dy * dy);
}

// The speed rules' clamp, rescale and shallow limit (rules 13), for expected values.
void speed_rules(const arena::rules &r, double speed, double &vx, double &vy) {
  const double s = std::clamp(speed, r.ball_min, r.ball_max);
  const double len = std::sqrt(vx * vx + vy * vy);
  vx = vx * (s / len);
  vy = vy * (s / len);
  if (std::abs(vy) < r.min_vy_share * s) {
    vy = (vy < 0 ? -1.0 : 1.0) * r.min_vy_share * s;
    vx = (vx < 0 ? -1.0 : 1.0) * std::sqrt(s * s - vy * vy);
  }
}
// Design 7.5: the direction for offset u and paddle velocity vp at speed s.
void bounce_expected(const arena::rules &r, double u, double vp, double s, double &vx, double &vy) {
  double dx = u * r.angle_k;
  double dy = 1.0;
  double n = std::sqrt(dx * dx + dy * dy);
  dx /= n;
  dy /= n;
  dx += r.english * vp / s;
  n = std::sqrt(dx * dx + dy * dy);
  dx /= n;
  dy /= n;
  vx = s * dx;
  vy = s * dy;
  speed_rules(r, s, vx, vy);
}

// ── a field-by-field dump through the visitor, doubles by their bits ────────────────────────────
std::string hex_bits(double v) {
  std::uint64_t bits = 0;
  std::memcpy(&bits, &v, sizeof bits);
  char buf[24];
  std::snprintf(buf, sizeof buf, "%016llx", static_cast<unsigned long long>(bits));
  return buf;
}

class field_dump {
public:
  std::map<std::string, std::string> fields;

  template <class T> void field(const char *name, const T &value) {
    fields[path(name)] = text(value);
  }
  template <class P> void pid(const char *name, const P &p) {
    fields[path(name)] = std::to_string(p.len) + ":" + std::string(arena::pid_view(p));
  }
  template <class C> void cells(const char *name, const C &codes) {
    std::string t;
    for (const auto code : codes)
      t += std::to_string(static_cast<int>(code)) + ",";
    fields[path(name)] = t;
  }
  void enter(const char *name, int index) {
    stack_.push_back(std::string(name) + "." + std::to_string(index));
  }
  void leave() { stack_.pop_back(); }

private:
  std::vector<std::string> stack_;

  std::string path(const char *name) const {
    std::string p;
    for (const std::string &part : stack_)
      p += part + ".";
    return p + name;
  }
  template <class T> static std::string text(const T &v) {
    if constexpr (std::is_same_v<T, double>)
      return hex_bits(v);
    else if constexpr (std::is_enum_v<T>)
      return std::to_string(static_cast<int>(v));
    else if constexpr (std::is_same_v<T, bool>)
      return v ? "true" : "false";
    else if constexpr (std::is_signed_v<T>)
      return std::to_string(static_cast<long long>(v));
    else
      return std::to_string(static_cast<unsigned long long>(v));
  }
};

std::map<std::string, std::string> dump(const arena::state &s) {
  field_dump d;
  arena::visit_state(d, s);
  return d.fields;
}
// The paths whose values differ, or that only one dump holds.
std::vector<std::string> differing(const std::map<std::string, std::string> &a,
                                   const std::map<std::string, std::string> &b) {
  std::set<std::string> keys;
  for (const auto &kv : a)
    keys.insert(kv.first);
  for (const auto &kv : b)
    keys.insert(kv.first);
  std::vector<std::string> out;
  for (const std::string &k : keys) {
    const auto ia = a.find(k);
    const auto ib = b.find(k);
    if (ia == a.end() || ib == b.end() || ia->second != ib->second)
      out.push_back(k);
  }
  return out;
}
bool starts_with(const std::string &s, std::string_view prefix) {
  return s.compare(0, prefix.size(), prefix) == 0;
}
bool ends_with(const std::string &s, std::string_view suffix) {
  return s.size() >= suffix.size() &&
         s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

} // namespace

// ═════ the rules ═══════════════════════════════════════════════════════════════════════════════

// Rules 2.1 (A30): every timing in ticks at each rate; the derived geometry (A28).
TEST(ArenaRules, BuildTurnsEveryTimingIntoTicksAtTheRate) {
  for (int hz : kRates) {
    SCOPED_TRACE(hz);
    const arena::rules r = make_rules(hz);
    const std::uint32_t m = static_cast<std::uint32_t>(hz / 60);
    EXPECT_EQ(r.dt, 1.0 / hz);
    EXPECT_EQ(r.autolaunch_ticks, 240 * m);
    EXPECT_EQ(r.hold_ticks, 1200 * m);
    EXPECT_EQ(r.stall_ticks, 120 * m);
    EXPECT_EQ(r.unstick_ticks, 600 * m);
    EXPECT_EQ(r.countdown_ticks, 60 * m);
    EXPECT_EQ(r.level_banner_ticks, 120 * m);
    EXPECT_EQ(r.game_over_ticks, 180 * m);
    EXPECT_EQ(r.rescue_ticks, 120 * m);
    EXPECT_EQ(r.relayout_max_ticks, 120 * m);
    EXPECT_EQ(r.grid_x0, 0.0);
    EXPECT_EQ(r.grid_bottom, 22.0);
  }
  // autolaunch_s 0 turns automatic launch off; it is the one timing that may be 0 ticks.
  const arena::rules off = make_rules(120, [](arena::rules &r) { r.autolaunch_s = 0.0; });
  EXPECT_EQ(off.autolaunch_ticks, 0u);
}

// Rules 2.2: a refusal names its reason and leaves the rules unbuilt.
TEST(ArenaRules, BuildRefusesRulesOutsideTheirRangesWithAReason) {
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const std::vector<std::pair<const char *, std::function<void(arena::rules &)>>> cases = {
      {"hz 100", [](arena::rules &r) { r.hz = 100; }},
      {"serve_balls 0", [](arena::rules &r) { r.serve_balls = 0; }},
      {"serve_balls 3", [](arena::rules &r) { r.serve_balls = 3; }},
      {"seats 0", [](arena::rules &r) { r.seats = 0; }},
      {"seats 5", [](arena::rules &r) { r.seats = 5; }},
      {"bots: a seat seats: 2 leaves off",
       [](arena::rules &r) {
         r.seats = 2;
         r.bots = 0x01;
       }},
      {"ball_min 0", [](arena::rules &r) { r.ball_min = 0.0; }},
      {"ball_min above ball_speed", [](arena::rules &r) { r.ball_min = 12.0; }},
      {"ball_speed above ball_max", [](arena::rules &r) { r.ball_speed = 25.0; }},
      {"paddle_speed 0", [](arena::rules &r) { r.paddle_speed = 0.0; }},
      {"angle_k 0", [](arena::rules &r) { r.angle_k = 0.0; }},
      {"min_vy_share 0", [](arena::rules &r) { r.min_vy_share = 0.0; }},
      {"min_vy_share 1", [](arena::rules &r) { r.min_vy_share = 1.0; }},
      {"split_cos 0", [](arena::rules &r) { r.split_cos = 0.0; }},
      {"unstick_sin negative", [](arena::rules &r) { r.unstick_sin = -0.25881904510252074; }},
      {"ball_r 0", [](arena::rules &r) { r.ball_r = 0.0; }},
      {"the grid wider than the field", [](arena::rules &r) { r.brick_w = 2.5; }},
      {"the grid down in the lane band", [](arena::rules &r) { r.brick_h = 2.5; }},
      {"the goalie as wide as the field", [](arena::rules &r) { r.paddle_w = 20.0; }},
      // A split's balls start at the cell's centre: a brick is at least 2 ball_r each way.
      {"brick_h 0.4 below 2 ball_r", [](arena::rules &r) { r.brick_h = 0.4; }},
      {"brick_w 0.45 below 2 ball_r", [](arena::rules &r) { r.brick_w = 0.45; }},
      {"brick_w 2 below 2 ball_r at ball_r 1.1",
       [](arena::rules &r) {
         r.ball_r = 1.1;
         r.brick_h = 2.25; // so only brick_w is short
       }},
      // A held ball sits within its paddle's half-width: ball_r, or 2 ball_r with two.
      {"goalie half-width 0.15 below ball_r", [](arena::rules &r) { r.goalie_scale = 0.1; }},
      {"serve_balls 2, goalie half-width 0.45 below 2 ball_r",
       [](arena::rules &r) {
         r.serve_balls = 2;
         r.goalie_scale = 0.3;
       }},
      {"serve_balls 2, upper half-width 0.45 below 2 ball_r",
       [](arena::rules &r) {
         r.serve_balls = 2;
         r.paddle_w = 0.9; // the goalie's half-width 0.5625 still holds two
       }},
      {"serve_balls 2, upper half-width 1.5 below 2 ball_r at ball_r 1",
       [](arena::rules &r) {
         r.serve_balls = 2;
         r.ball_r = 1.0;
         r.brick_h = 2.0;      // the bricks still hold the ball
         r.goalie_scale = 1.5; // the goalie's half-width 2.25 still holds two
       }},
      {"level_cap_share 1.01", [](arena::rules &r) { r.level_cap_share = 1.01; }},
      {"lives 0", [](arena::rules &r) { r.lives = 0; }},
      {"hold_s negative", [](arena::rules &r) { r.hold_s = -1.0; }},
      {"unstick_s NaN", [nan](arena::rules &r) { r.unstick_s = nan; }},
      {"autolaunch_s infinite", [](arena::rules &r) { r.autolaunch_s = kInf; }},
  };
  for (const auto &c : cases) {
    arena::rules r;
    c.second(r);
    std::string why;
    EXPECT_FALSE(arena::build_rules(r, &why)) << c.first;
    EXPECT_FALSE(r.built) << c.first;
    EXPECT_FALSE(why.empty()) << c.first;
  }
  arena::rules r;
  r.hz = 100;
  EXPECT_FALSE(arena::build_rules(r, nullptr));
}

// Rules 2.2: the bounds are inclusive, and each refused case's twin with only the named rule met
// builds, so each refusal above is for the reason it names.
TEST(ArenaRules, BuildAcceptsEachBoundAtItsEdge) {
  const std::vector<std::pair<const char *, std::function<void(arena::rules &)>>> cases = {
      {"brick_h exactly 2 ball_r", [](arena::rules &r) { r.brick_h = 0.5; }},
      {"brick_w exactly 2 ball_r", [](arena::rules &r) { r.brick_w = 0.5; }},
      {"upper half-width exactly ball_r", [](arena::rules &r) { r.paddle_w = 0.5; }},
      {"goalie half-width exactly ball_r",
       [](arena::rules &r) {
         r.paddle_w = 4.0;
         r.goalie_scale = 0.125;
       }},
      {"serve_balls 2, upper half-width exactly 2 ball_r",
       [](arena::rules &r) {
         r.serve_balls = 2;
         r.paddle_w = 1.0;
       }},
      {"serve_balls 1, goalie half-width 0.45", [](arena::rules &r) { r.goalie_scale = 0.3; }},
      {"serve_balls 1, upper half-width 0.45", [](arena::rules &r) { r.paddle_w = 0.9; }},
      {"serve_balls 1, upper half-width 1.5 at ball_r 1",
       [](arena::rules &r) {
         r.ball_r = 1.0;
         r.brick_h = 2.0;
         r.goalie_scale = 1.5;
       }},
      {"level_cap_share exactly 1", [](arena::rules &r) { r.level_cap_share = 1.0; }},
  };
  for (const auto &c : cases) {
    SCOPED_TRACE(c.first);
    for (int hz : kRates)
      make_rules(hz, c.second);
  }
}

// A30: llround(seconds * hz), at least 1; 0 kept only where it may be (autolaunch).
TEST(ArenaRules, SecondsRoundToTheNearestTickAndAtLeastOne) {
  std::uint32_t t = 7;
  EXPECT_TRUE(detail::seconds_to_ticks(4.0, 120, false, t));
  EXPECT_EQ(t, 480u);
  EXPECT_TRUE(detail::seconds_to_ticks(0.0125, 120, false, t)); // 1.5 ticks: away from zero
  EXPECT_EQ(t, 2u);
  EXPECT_TRUE(detail::seconds_to_ticks(0.001, 120, false, t)); // 0.12 ticks
  EXPECT_EQ(t, 1u);
  EXPECT_TRUE(detail::seconds_to_ticks(0.0, 120, true, t));
  EXPECT_EQ(t, 0u);
  EXPECT_TRUE(detail::seconds_to_ticks(0.0, 120, false, t));
  EXPECT_EQ(t, 1u);
  EXPECT_FALSE(detail::seconds_to_ticks(-1.0, 120, true, t));
  EXPECT_FALSE(detail::seconds_to_ticks(kInf, 120, true, t));
  EXPECT_FALSE(detail::seconds_to_ticks(std::numeric_limits<double>::quiet_NaN(), 120, true, t));
  EXPECT_FALSE(detail::seconds_to_ticks(1e9, 240, false, t)); // past 32 bits
}

TEST(ArenaPid, APidIsNonEmptyPrintableTextOfAtMost63BytesWithoutADot) {
  arena::pid_text p;
  ASSERT_TRUE(arena::make_pid("alice", p));
  EXPECT_EQ(arena::pid_view(p), "alice");
  EXPECT_EQ(p.len, 5);
  EXPECT_EQ(p.bytes[5], 0);
  const std::string longest(arena::kPidBytes, 'x');
  ASSERT_TRUE(arena::make_pid(longest, p));
  EXPECT_EQ(arena::pid_view(p), longest);
  arena::pid_text untouched = pid_of("keep");
  for (const std::string &bad :
       {std::string(), std::string(arena::kPidBytes + 1, 'x'), std::string("a.b"),
        std::string("tab\there"), std::string("nul\0x", 5), std::string("del\x7f")}) {
    EXPECT_FALSE(arena::make_pid(bad, untouched)) << bad;
    EXPECT_EQ(arena::pid_view(untouched), "keep");
  }
  EXPECT_TRUE(arena::pid_less(pid_of("aaron"), pid_of("dave")));
  EXPECT_TRUE(arena::pid_equal(pid_of("dave"), pid_of("dave")));
}

// A28, rules 1: cells, paddles and half-widths where the rules put them.
TEST(ArenaGeometry, CellsAndPaddlesSitWhereTheRulesPutThem) {
  const arena::rules r = make_rules(120);
  for (int i = 0; i < arena::kCells; ++i) {
    const detail::box b = detail::cell_box(r, i);
    const rect want = cell_rect(r, i);
    EXPECT_DOUBLE_EQ(b.x0, want.x0) << i;
    EXPECT_DOUBLE_EQ(b.y0, want.y0) << i;
    EXPECT_DOUBLE_EQ(b.x1, want.x1) << i;
    EXPECT_DOUBLE_EQ(b.y1, want.y1) << i;
  }
  const detail::box top_left = detail::cell_box(r, 0);
  EXPECT_EQ(top_left.x0, 0.0);
  EXPECT_EQ(top_left.y0, 27.25);
  EXPECT_EQ(top_left.y1, 28.0);
  const detail::box bottom_right = detail::cell_box(r, arena::kCells - 1);
  EXPECT_EQ(bottom_right.x1, 24.0);
  EXPECT_EQ(bottom_right.y0, 22.0);

  EXPECT_EQ(detail::half_width(r, 0), 1.875);
  for (int k = 1; k < arena::kLanes; ++k)
    EXPECT_EQ(detail::half_width(r, k), 1.5);
  const detail::box goalie = detail::paddle_box(r, 0, 12.0);
  EXPECT_DOUBLE_EQ(goalie.x0, 10.125);
  EXPECT_DOUBLE_EQ(goalie.x1, 13.875);
  EXPECT_DOUBLE_EQ(goalie.y0, 1.1);
  EXPECT_DOUBLE_EQ(goalie.y1, 1.5);
  const detail::box top = detail::paddle_box(r, 3, 6.0);
  EXPECT_DOUBLE_EQ(top.x0, 4.5);
  EXPECT_DOUBLE_EQ(top.x1, 7.5);
  EXPECT_DOUBLE_EQ(top.y0, 7.1);
  EXPECT_DOUBLE_EQ(top.y1, 7.5);
}

// ═════ tests 1-4: the swept collision ══════════════════════════════════════════════════════════

// Test 1 (design 7.4): a ball at the maximum speed aimed at the centre of a lone 0.75-high brick
// from 64 directions meets it once, on its grown surface, and never overlaps it, at every rate.
TEST(ArenaSweep, ABallAtMaximumSpeedNeverTunnelsThroughABrick) {
  const int target = cell_at(4, 5);
  for (int hz : kRates) {
    const arena::rules r = make_rules(hz);
    const rect box = cell_rect(r, target);
    const double cx = (box.x0 + box.x1) / 2;
    const double cy = (box.y0 + box.y1) / 2;
    for (int i = 0; i < 64; ++i) {
      SCOPED_TRACE(::testing::Message() << hz << " Hz, direction " << i);
      const double a = 2.0 * kPi * i / 64;
      const double ux = std::cos(a);
      const double uy = std::sin(a);
      arena::state s = play_state(r, {player(4, "a")});
      s.cells[target] = kPlain3;
      const std::uint32_t id =
          add_ball(s, r, cx + 3.0 * ux, cy + 3.0 * uy, -r.ball_max * ux, -r.ball_max * uy).id;
      int hits = 0;
      double nearest = kInf;
      // 0.25 s: 5 units of travel; the brick's grown surface is at most 3 away.
      for (int t = 0; t < hz / 4; ++t) {
        const arena::events ev = advance(r, s);
        for (const arena::hit_event &h : ev.hits) {
          if (h.kind != arena::hit_kind::brick || h.id != target)
            continue;
          ++hits;
          EXPECT_NEAR(distance_to(box, h.x, h.y), r.ball_r, 1e-9);
        }
        const arena::ball *b = find_ball(s, id);
        ASSERT_NE(b, nullptr);
        nearest = std::min(nearest, distance_to(box, b->x, b->y));
      }
      EXPECT_EQ(hits, 1);
      EXPECT_GE(nearest, r.ball_r - 1e-9);
      EXPECT_EQ(s.cells[target], arena::cell_after_hit(kPlain3));
      EXPECT_EQ(s.k_limit_count, 0u);
    }
  }
}

// Test 2 (design 7.4 step 2): sweep_box against a corner circle, then a corner hit in the step.
TEST(ArenaSweep, ACornerHitReflectsAboutTheCornersNormal) {
  const detail::box b{0.0, 0.0, 2.0, 0.75};
  const double h = std::sqrt(0.5);
  // Aimed straight at the corner (0, 0): the corner circle, its normal along -(1, 1).
  const detail::contact c = detail::sweep_box(-1.0, -1.0, 1.5, 1.5, b, 0.25, detail::kAllCorners);
  ASSERT_TRUE(c.hit);
  EXPECT_EQ(c.feature, detail::corner_x0y0);
  EXPECT_NEAR(c.t, (1.0 - 0.25 * h) / 1.5, 1e-12);
  EXPECT_NEAR(c.nx, -h, 1e-12);
  EXPECT_NEAR(c.ny, -h, 1e-12);
  // Passing 0.07 off the corner: still the corner, the normal from the corner to the centre.
  const detail::contact off = detail::sweep_box(-1.0, -0.9, 1.5, 1.5, b, 0.25, detail::kAllCorners);
  ASSERT_TRUE(off.hit);
  EXPECT_EQ(off.feature, detail::corner_x0y0);
  const double hx = -1.0 + 1.5 * off.t;
  const double hy = -0.9 + 1.5 * off.t;
  EXPECT_NEAR(std::sqrt(hx * hx + hy * hy), 0.25, 1e-12);
  EXPECT_NEAR(off.nx, hx / 0.25, 1e-12);
  EXPECT_NEAR(off.ny, hy / 0.25, 1e-12);

  // In the step: a lone brick (all four corners rounded); the ball's line passes 0.1 to the
  // lower right of the corner (x0, y0), so it meets the corner circle between the two faces.
  const arena::rules r = make_rules(120);
  const int target = cell_at(4, 5);
  const rect box = cell_rect(r, target);
  arena::state s = play_state(r, {player(4, "a")});
  s.cells[target] = kPlain3;
  const double kx = box.x0;
  const double ky = box.y0;
  const std::uint32_t id = add_ball(s, r, kx + 0.08 - 1.2, ky - 0.06 - 1.6, 9.0, 12.0).id;
  bool seen = false;
  for (int t = 0; t < r.hz / 4 && !seen; ++t) {
    const arena::events ev = advance(r, s);
    for (const arena::hit_event &e : ev.hits) {
      if (e.kind != arena::hit_kind::brick || e.id != target)
        continue;
      seen = true;
      const double nx = (e.x - kx) / r.ball_r;
      const double ny = (e.y - ky) / r.ball_r;
      EXPECT_NEAR(std::sqrt(nx * nx + ny * ny), 1.0, 1e-9); // on the corner's circle
      EXPECT_LT(nx, 0.0);
      EXPECT_LT(ny, 0.0);
      const double dot = 9.0 * nx + 12.0 * ny;
      double vx = 9.0 - 2.0 * dot * nx;
      double vy = 12.0 - 2.0 * dot * ny;
      speed_rules(r, 15.0, vx, vy);
      const arena::ball *ball = find_ball(s, id);
      ASSERT_NE(ball, nullptr);
      EXPECT_NEAR(ball->vx, vx, 1e-9);
      EXPECT_NEAR(ball->vy, vy, 1e-9);
    }
  }
  EXPECT_TRUE(seen);
}

// Test 2 (A32): where a face slab's end meets a corner circle at the same t, the face wins.
TEST(ArenaSweep, AHitWhereFaceAndCornerMeetTakesTheFace) {
  const detail::box b{0.0, 0.0, 2.0, 0.75};
  for (double x : {0.0, 2.0}) {
    const detail::contact c = detail::sweep_box(x, -1.0, 0.0, 2.0, b, 0.25, detail::kAllCorners);
    ASSERT_TRUE(c.hit) << x;
    EXPECT_EQ(c.feature, detail::face_bottom) << x;
    EXPECT_EQ(c.t, 0.375) << x;
    EXPECT_EQ(c.nx, 0.0) << x;
    EXPECT_EQ(c.ny, -1.0) << x;
  }
  const detail::contact top = detail::sweep_box(2.0, 2.0, 0.0, -2.0, b, 0.25, detail::kAllCorners);
  ASSERT_TRUE(top.hit);
  EXPECT_EQ(top.feature, detail::face_top);
  EXPECT_EQ(top.t, 0.5);
  EXPECT_EQ(top.ny, 1.0);
  const detail::contact side = detail::sweep_box(-1.0, 0.0, 2.0, 0.0, b, 0.25, detail::kAllCorners);
  ASSERT_TRUE(side.hit);
  EXPECT_EQ(side.feature, detail::face_left);
  EXPECT_EQ(side.t, 0.375);
  EXPECT_EQ(side.nx, -1.0);
}

// Rules 11.2-11.4: only the corners asked for are round; approach only; a ball inside passes out.
TEST(ArenaSweep, SweepBoxCountsApproachOnlyAndRoundsOnlyTheCornersItIsGiven) {
  const detail::box b{0.0, 0.0, 2.0, 0.75};
  // 0.2 left of the box, straight up: only the corner circle at (0, 0) can catch it.
  EXPECT_FALSE(detail::sweep_box(-0.2, -1.0, 0.0, 2.0, b, 0.25, 0).hit);
  EXPECT_FALSE(detail::sweep_box(-0.2, -1.0, 0.0, 2.0, b, 0.25, 0x0A).hit); // right corners
  const detail::contact round = detail::sweep_box(-0.2, -1.0, 0.0, 2.0, b, 0.25, 0x01);
  ASSERT_TRUE(round.hit);
  EXPECT_EQ(round.feature, detail::corner_x0y0);
  // Moving away, missing, too short, and starting inside the grown box: no contact.
  EXPECT_FALSE(detail::sweep_box(1.0, -1.0, 0.0, -2.0, b, 0.25, detail::kAllCorners).hit);
  EXPECT_FALSE(detail::sweep_box(5.0, -1.0, 0.0, 2.0, b, 0.25, detail::kAllCorners).hit);
  EXPECT_FALSE(detail::sweep_box(1.0, -1.0, 0.0, 0.5, b, 0.25, detail::kAllCorners).hit);
  EXPECT_FALSE(detail::sweep_box(1.0, -0.1, 0.0, 0.5, b, 0.25, detail::kAllCorners).hit);
  // Reaching the face exactly at the end of the motion counts: t is in [0, 1].
  const detail::contact end = detail::sweep_box(1.0, -1.0, 0.0, 0.75, b, 0.25, 0);
  ASSERT_TRUE(end.hit);
  EXPECT_EQ(end.t, 1.0);
  // Starting on the plane, moving in: t = 0.
  const detail::contact start = detail::sweep_box(1.0, -0.25, 0.0, 0.5, b, 0.25, 0);
  ASSERT_TRUE(start.hit);
  EXPECT_EQ(start.t, 0.0);
}

// Test 3 (rules 11.3): a corner is rounded only where both edge neighbours sharing it are empty;
// steel is occupied, off the grid is empty, the diagonal does not count.
TEST(ArenaSweep, OnlyCornersWithBothEdgeNeighboursEmptyAreRounded) {
  const arena::rules r = make_rules(120);
  arena::state s = play_state(r, {player(4, "a")}, kNoKeeper);
  // corner bits: 1 (x0, y0) bottom left, 2 (x1, y0), 4 (x0, y1) top left, 8 (x1, y1)
  s.cells[cell_at(4, 5)] = kPlain1;
  EXPECT_EQ(detail::rounded_corners(s, cell_at(4, 5)), 0x0F);
  s.cells[cell_at(3, 4)] = kPlain1; // diagonal to (4, 5): no effect
  EXPECT_EQ(detail::rounded_corners(s, cell_at(4, 5)), 0x0F);
  s.cells[cell_at(4, 4)] = kSteel; // left neighbour: the left corners go square
  EXPECT_EQ(detail::rounded_corners(s, cell_at(4, 5)), 0x0A);
  s.cells[cell_at(3, 5)] = kPlain1; // above: the top right corner goes square too
  EXPECT_EQ(detail::rounded_corners(s, cell_at(4, 5)), 0x02);
  // A row along the bottom: the ends keep their outer corners, the middle none.
  arena::state row = play_state(r, {player(4, "a")}, kNoKeeper);
  for (int c = 4; c <= 6; ++c)
    row.cells[cell_at(7, c)] = kPlain3;
  EXPECT_EQ(detail::rounded_corners(row, cell_at(7, 4)), 0x05);
  EXPECT_EQ(detail::rounded_corners(row, cell_at(7, 5)), 0x00);
  EXPECT_EQ(detail::rounded_corners(row, cell_at(7, 6)), 0x0A);
  // Off the grid counts as empty: a lone corner cell is round all round.
  arena::state corner = play_state(r, {player(4, "a")}, kNoKeeper);
  corner.cells[0] = kPlain1;
  EXPECT_EQ(detail::rounded_corners(corner, 0), 0x0F);
}

// Test 3 (design 7.4 step 3): a ball meeting a row's underside at or near the seam between two
// bricks reflects off one flat face; it never catches a phantom corner.
TEST(ArenaSweep, ABallAlongARowsUndersideReflectsFlatAtTheSeams) {
  const arena::rules r = make_rules(120);
  arena::state base = play_state(r, {player(4, "a")});
  for (int c = 2; c <= 9; ++c)
    base.cells[cell_at(7, c)] = kPlain3; // x 4..20, y 22..22.75; the seam of 89 and 90 at x 12
  const double plane = 22.0 - r.ball_r;
  {
    // Exactly on the seam, on the plane: both faces at t = 0; the lower cell id takes the hit.
    arena::state s = base;
    add_ball(s, r, 12.0, plane, 9.0, 12.0);
    const arena::events ev = advance(r, s);
    ASSERT_EQ(ev.bricks.size(), 1u);
    EXPECT_EQ(ev.bricks[0].cell, cell_at(7, 5));
    EXPECT_NEAR(s.balls[0].vx, 9.0, 1e-9);
    EXPECT_NEAR(s.balls[0].vy, -12.0, 1e-9);
  }
  const double share = r.min_vy_share;
  const double slow = 11.0;
  const std::pair<double, double> directions[] = {
      {9.0, 12.0},
      {-9.0, 12.0},
      {std::sqrt(slow * slow - share * slow * share * slow), share * slow}, // the shallowest
  };
  for (const auto &v : directions) {
    for (double dx : {-0.3, -1e-9, 0.0, 1e-9, 0.3}) {
      SCOPED_TRACE(::testing::Message()
                   << "v (" << v.first << ", " << v.second << "), seam " << dx);
      arena::state s = base;
      const double rise = 0.6;
      const std::uint32_t id =
          add_ball(s, r, 12.0 + dx - v.first / v.second * rise, plane - rise, v.first, v.second).id;
      int bricks = 0;
      for (int t = 0; t < r.hz / 2 && bricks == 0; ++t)
        bricks += static_cast<int>(advance(r, s).bricks.size());
      ASSERT_EQ(bricks, 1);
      const arena::ball *b = find_ball(s, id);
      ASSERT_NE(b, nullptr);
      EXPECT_NEAR(b->vx, v.first, 1e-9);
      EXPECT_NEAR(b->vy, -v.second, 1e-9);
    }
  }
}

// Test 4 (design 7.6): balls step in id order, cells are read live. Ball 2 reaches the brick
// earlier in the step than ball 1, but ball 1 is swept first, breaks it, and ball 2 passes.
TEST(ArenaSweep, OfTwoBallsReachingAOneHitBrickTheLowerIdBreaksItAndTheOtherPasses) {
  const arena::rules r = make_rules(60);
  const int target = cell_at(7, 5); // x 10..12, y 22..22.75
  arena::state s = play_state(r, {player(4, "a")});
  s.cells[target] = kPlain1;
  const double plane = 22.0 - r.ball_r;
  const double step = 12.0 * r.dt; // 0.2
  const std::uint32_t first = add_ball(s, r, 10.5, plane - 0.8 * step, 0.0, 12.0).id;
  const std::uint32_t second = add_ball(s, r, 11.5, plane - 0.2 * step, 0.0, 12.0).id;
  ASSERT_LT(first, second);
  const arena::events ev = advance(r, s);
  ASSERT_EQ(ev.bricks.size(), 1u);
  EXPECT_EQ(ev.bricks[0].ball, first);
  EXPECT_EQ(ev.bricks[0].cell, target);
  EXPECT_EQ(ev.bricks[0].after, kEmpty);
  EXPECT_EQ(s.cells[target], kEmpty);
  const arena::ball *a = find_ball(s, first);
  const arena::ball *b = find_ball(s, second);
  ASSERT_NE(a, nullptr);
  ASSERT_NE(b, nullptr);
  EXPECT_LT(a->vy, 0.0);
  EXPECT_EQ(b->vy, 12.0);
  EXPECT_NEAR(b->y, plane - 0.2 * step + step, 1e-12);
  for (const arena::hit_event &h : ev.hits)
    EXPECT_NE(h.ball, second);
}

// ═════ test 5: paddles accept only from above ═════════════════════════════════════════════════

TEST(ArenaPaddle, ARisingBallPassesAnUpperPaddle) {
  const arena::rules r = make_rules(120);
  arena::state s = play_state(r, {player(4, "a"), player(3, "b")}); // seat 3 in slot 1, y 3.1..3.5
  const std::uint32_t id = add_ball(s, r, 12.0, 2.5, 0.0, 12.0).id;
  bool inside = false;
  for (int t = 0; t < r.hz / 5; ++t) {
    const arena::events ev = advance(r, s);
    EXPECT_TRUE(ev.paddles.empty());
    const arena::ball *b = find_ball(s, id);
    ASSERT_NE(b, nullptr);
    EXPECT_EQ(b->vy, 12.0);
    inside = inside || (b->y > 3.1 - r.ball_r && b->y < 3.5 + r.ball_r);
  }
  EXPECT_TRUE(inside); // it went through the paddle's band
  EXPECT_GT(find_ball(s, id)->y, r.lane_y[1] + r.ball_r);
}

TEST(ArenaPaddle, AFallingBallBouncesOffAnUpperPaddle) {
  const arena::rules r = make_rules(120);
  arena::state s = play_state(r, {player(4, "a"), player(3, "b")});
  const std::uint32_t id = add_ball(s, r, 12.0, 5.0, 0.0, -12.0).id;
  arena::events ev;
  for (int t = 0; t < r.hz / 5 && ev.paddles.empty(); ++t)
    ev = advance(r, s);
  ASSERT_EQ(ev.paddles.size(), 1u);
  EXPECT_EQ(ev.paddles[0].seat, 3);
  EXPECT_EQ(ev.paddles[0].ball, id);
  EXPECT_FALSE(ev.paddles[0].save);
  const arena::ball *b = find_ball(s, id);
  ASSERT_NE(b, nullptr);
  EXPECT_EQ(b->vx, 0.0); // the centre of a still paddle: straight up
  EXPECT_EQ(b->vy, 12.0);
  EXPECT_GE(b->y, r.lane_y[1] + r.ball_r - 1e-9);
  EXPECT_EQ(b->toucher, 3);
}

// Test 5: a paddle moving right catches a ball falling past its start-of-step edge, meeting it in
// the paddle's frame, and the offset uses the paddle's x at the hit (rules 11.1, 11.7).
TEST(ArenaPaddle, AMovingPaddleMeetsTheBallInItsOwnFrame) {
  const arena::rules r = make_rules(60);
  arena::state s = play_state(r, {player(4, "a"), player(3, "b")});
  const double line = r.lane_y[1] + r.ball_r; // 3.75
  const double fall = 12.0;
  const double t = 0.95;
  // x 13.75 is tangent to the start-of-step paddle's corner circle: a still paddle misses it.
  const double bx = 13.75;
  const std::uint32_t id = add_ball(s, r, bx, line + t * fall * r.dt, 0.0, -fall).id;
  const double x0 = s.seats[2].x;
  const arena::events ev = advance_with(r, s, 3, 64, false);
  ASSERT_EQ(ev.paddles.size(), 1u);
  EXPECT_EQ(ev.paddles[0].seat, 3);
  const double x1 = s.seats[2].x;
  const double vp = (x1 - x0) / r.dt;
  EXPECT_NEAR(vp, r.paddle_speed, 1e-9);
  const double reach = detail::half_width(r, 1) + r.ball_r;
  const double u = std::clamp((bx - (x0 + vp * t * r.dt)) / reach, -1.0, 1.0);
  double vx = 0.0;
  double vy = 0.0;
  bounce_expected(r, u, vp, fall, vx, vy);
  const arena::ball *b = find_ball(s, id);
  ASSERT_NE(b, nullptr);
  EXPECT_NEAR(b->vx, vx, 1e-9);
  EXPECT_NEAR(b->vy, vy, 1e-9);
  // Neither the start-of-step nor the end-of-step paddle's offset would give that.
  EXPECT_GT(std::abs(u - (bx - x0) / reach), 1e-3);
  EXPECT_GT(std::abs(u - (bx - x1) / reach), 1e-3);
}

// ═════ test 6: angle control and english ══════════════════════════════════════════════════════

TEST(ArenaBounce, OffsetsMinusOneZeroAndOneGiveThePinnedDirections) {
  const arena::rules r = make_rules(120);
  const double s = r.ball_speed;
  double vx = 1.0;
  double vy = 1.0;
  detail::bounce_velocity(r, 0.0, 0.0, s, vx, vy);
  EXPECT_EQ(vx, 0.0); // straight up
  EXPECT_EQ(vy, s);
  detail::bounce_velocity(r, 1.0, 0.0, s, vx, vy);
  EXPECT_NEAR(vx, s * 0.86602540378443865, 1e-12); // 30 degrees above the horizontal
  EXPECT_NEAR(vy, s * 0.5, 1e-12);
  double wx = 0.0;
  double wy = 0.0;
  detail::bounce_velocity(r, -1.0, 0.0, s, wx, wy);
  EXPECT_EQ(wx, -vx); // the mirror image, bit for bit
  EXPECT_EQ(wy, vy);
}

TEST(ArenaBounce, EnglishKeepsTheSpeed) {
  const arena::rules r = make_rules(120);
  for (double s : {r.ball_min, r.ball_speed, r.ball_max}) {
    for (double u : {-1.0, -0.5, 0.0, 0.5, 1.0}) {
      double previous = -kInf;
      for (double vp : {-16.0, -8.0, 0.0, 8.0, 16.0}) {
        SCOPED_TRACE(::testing::Message() << "s " << s << ", u " << u << ", vp " << vp);
        double vx = 0.0;
        double vy = 0.0;
        detail::bounce_velocity(r, u, vp, s, vx, vy);
        EXPECT_NEAR(std::sqrt(vx * vx + vy * vy), s, 1e-12 * s);
        EXPECT_GT(vy, 0.0);
        EXPECT_GE(vy, r.min_vy_share * s);
        EXPECT_GT(vx, previous); // the paddle's motion pushes the ball its way
        previous = vx;
        double ex = 0.0;
        double ey = 0.0;
        bounce_expected(r, u, vp, s, ex, ey);
        EXPECT_NEAR(vx, ex, 1e-12 * s);
        EXPECT_NEAR(vy, ey, 1e-12 * s);
      }
    }
  }
}

// Rules 13: english strong enough to flatten the ball meets the shallow limit, exactly.
TEST(ArenaBounce, TheShallowLimitHoldsAfterStrongEnglish) {
  const arena::rules r = make_rules(120, [](arena::rules &x) { x.english = 4.0; });
  const double s = r.ball_speed;
  for (double sign : {1.0, -1.0}) {
    double vx = 0.0;
    double vy = 0.0;
    detail::bounce_velocity(r, sign, sign * 16.0, s, vx, vy);
    EXPECT_EQ(vy, r.min_vy_share * s);
    EXPECT_EQ(sign * vx, std::sqrt(s * s - vy * vy));
  }
}

// ═════ test 7: ten minutes of bots at each rate ═══════════════════════════════════════════════

namespace {

// Four bots with two balls each (the bench's scene, rules 16): every ball in flight keeps its
// speed within [ball_min, ball_max] and |vy| >= min_vy_share * speed after every tick, stays in
// the field and out of every brick, and no ball ever meets the K limit.
void run_bots_for_ten_minutes(int hz) {
  const arena::rules r = make_rules(hz, [](arena::rules &x) {
    x.bots = 0x0F;
    x.serve_balls = 2;
  });
  arena::state s = arena::initial_state(r, 0);
  arena::inputs in;
  arena::events ev;
  const std::uint64_t ticks = 600ull * static_cast<std::uint64_t>(hz);
  std::uint64_t bad_speed = 0;
  std::uint64_t bad_shallow = 0;
  std::uint64_t bad_field = 0;
  std::uint64_t bad_overlap = 0;
  std::uint64_t bad_paddle = 0;
  std::string first;
  std::uint64_t returns = 0;
  std::uint64_t broken = 0;
  std::uint32_t top_level = s.level;
  auto note = [&](std::uint64_t &counter, const std::string &what) {
    if (counter++ == 0 && first.empty())
      first = "tick " + std::to_string(s.tick) + ": " + what;
  };
  for (std::uint64_t t = 0; t < ticks; ++t) {
    in.tick = s.tick + 1;
    ev.clear();
    arena::step(r, s, in, ev);
    returns += ev.paddles.size();
    for (const arena::brick_event &b : ev.bricks)
      broken += b.after == kEmpty ? 1 : 0;
    top_level = std::max(top_level, s.level);
    for (int k = 0; k < arena::kLanes; ++k) {
      const int n = s.lane_seat[k];
      if (n == 0)
        continue;
      const double hw = detail::half_width(r, k);
      const double x = s.seats[n - 1].x;
      if (x < hw || x > r.field_w - hw)
        note(bad_paddle, "paddle " + std::to_string(n) + " at " + std::to_string(x));
    }
    for (int i = 0; i < s.ball_count && i < arena::kMaxBalls; ++i) {
      const arena::ball &b = s.balls[i];
      if (b.held_by != 0)
        continue;
      const std::string who = "ball " + std::to_string(b.id);
      const double v = std::sqrt(b.vx * b.vx + b.vy * b.vy);
      if (b.speed < r.ball_min || b.speed > r.ball_max || std::abs(v - b.speed) > 1e-9 * b.speed)
        note(bad_speed, who + " speed " + std::to_string(b.speed) + " |v| " + std::to_string(v));
      if (std::abs(b.vy) < r.min_vy_share * b.speed * (1.0 - 1e-12))
        note(bad_shallow, who + " vy " + std::to_string(b.vy));
      if (b.x < r.ball_r - 1e-9 || b.x > r.field_w - r.ball_r + 1e-9 ||
          b.y > r.field_h - r.ball_r + 1e-9)
        note(bad_field, who + " at " + std::to_string(b.x) + ", " + std::to_string(b.y));
      if (b.y < r.grid_bottom - r.ball_r || b.y > r.grid_top + r.ball_r)
        continue;
      const int c0 = std::max(0, static_cast<int>(std::floor((b.x - r.ball_r) / r.brick_w)));
      const int c1 =
          std::min(arena::kCols - 1, static_cast<int>(std::floor((b.x + r.ball_r) / r.brick_w)));
      for (int row = 0; row < arena::kRows; ++row) {
        for (int c = c0; c <= c1; ++c) {
          const int cell = cell_at(row, c);
          if (s.cells[cell] == kEmpty)
            continue;
          if (distance_to(cell_rect(r, cell), b.x, b.y) < r.ball_r - 1e-9)
            note(bad_overlap, who + " inside cell " + std::to_string(cell));
        }
      }
    }
  }
  EXPECT_EQ(s.k_limit_count, 0u);
  EXPECT_EQ(bad_speed, 0u) << first;
  EXPECT_EQ(bad_shallow, 0u) << first;
  EXPECT_EQ(bad_field, 0u) << first;
  EXPECT_EQ(bad_overlap, 0u) << first;
  EXPECT_EQ(bad_paddle, 0u) << first;
  EXPECT_GT(returns, 0u);
  EXPECT_GT(broken, 0u);
  ::testing::Test::RecordProperty("top_level", static_cast<int>(top_level));
  ::testing::Test::RecordProperty("bricks_broken", static_cast<int>(broken));
}

} // namespace

TEST(ArenaBots, TenMinutesAt60HzKeepTheSpeedRulesAndTheKCounterAtZero) {
  run_bots_for_ten_minutes(60);
}
TEST(ArenaBots, TenMinutesAt120HzKeepTheSpeedRulesAndTheKCounterAtZero) {
  run_bots_for_ten_minutes(120);
}
TEST(ArenaBots, TenMinutesAt240HzKeepTheSpeedRulesAndTheKCounterAtZero) {
  run_bots_for_ten_minutes(240);
}

// ═════ the bots' drive (rules 16, A8, A9 as decided) ══════════════════════════════════════════

TEST(ArenaBots, TheTargetIsWhereTheSoonestFallingBallMeetsTheLineWithTheWallsFoldedIn) {
  const arena::rules r = make_rules(120);
  const arena::state empty = play_state(r, {player(4, "a")});
  double target = -1.0;
  EXPECT_FALSE(detail::bot_intercept(r, empty, 0, target));
  {
    arena::state s = empty;
    add_ball(s, r, 20.0, 11.75, 10.0, -10.0); // at slot 0's line (1.75) after 1 s, x 30
    ASSERT_TRUE(detail::bot_intercept(r, s, 0, target));
    // Folded off the right wall at 23.75.
    EXPECT_NEAR(target, 17.5, 1e-12);
    // Slot 3's line, 7.75: after 0.4 s, at x 24.
    ASSERT_TRUE(detail::bot_intercept(r, s, 3, target));
    EXPECT_NEAR(target, 23.5, 1e-12);
  }
  {
    arena::state s = empty;
    add_ball(s, r, 2.0, 11.75, -10.0, -10.0); // x -8, folded off the left wall at 0.25
    ASSERT_TRUE(detail::bot_intercept(r, s, 0, target));
    EXPECT_NEAR(target, 8.5, 1e-12);
  }
  {
    arena::state s = empty; // the soonest wins
    add_ball(s, r, 5.0, 20.0, 0.0, -10.0);
    add_ball(s, r, 15.0, 10.0, 0.0, -10.0);
    ASSERT_TRUE(detail::bot_intercept(r, s, 0, target));
    EXPECT_NEAR(target, 15.0, 1e-12);
  }
  {
    arena::state s = empty; // a tie goes to the lower id
    add_ball(s, r, 5.0, 11.75, 0.0, -10.0);
    add_ball(s, r, 15.0, 11.75, 0.0, -10.0);
    ASSERT_TRUE(detail::bot_intercept(r, s, 0, target));
    EXPECT_NEAR(target, 5.0, 1e-12);
  }
  {
    arena::state s = empty; // rising, below the line, or held: none comes down
    add_ball(s, r, 5.0, 11.75, 0.0, 10.0);
    add_ball(s, r, 9.0, 1.0, 0.0, -10.0);
    add_held_ball(s, r, 4);
    EXPECT_FALSE(detail::bot_intercept(r, s, 0, target));
  }
}

TEST(ArenaBots, TheAimPicksTheColumnWithTheMostBreakableBricks) {
  const arena::rules r = make_rules(120);
  const double k = r.angle_k;
  arena::state s = play_state(r, {player(4, "a")}, kNoKeeper);
  for (int row = 0; row < 6; ++row)
    s.cells[cell_at(row, 0)] = kSteel; // steel never counts
  EXPECT_EQ(detail::bot_aim(r, s, 0, 12.0), 0.0);
  s.cells[cell_at(2, 3)] = kPlain1;
  s.cells[cell_at(3, 3)] = kPlain3;
  s.cells[cell_at(4, 3)] = kSplit; // column 3: three
  s.cells[cell_at(0, 8)] = kPlain1;
  s.cells[cell_at(1, 8)] = kPlain2_1; // column 8: two
  const rect low = cell_rect(r, cell_at(4, 3));
  // Column 3's centre x, 7, and its lowest breakable cell's bottom over slot 0's line.
  const double cx = (low.x0 + low.x1) / 2;
  const double dy = low.y0 - (r.lane_y[0] + r.ball_r);
  EXPECT_NEAR(detail::bot_aim(r, s, 0, 23.0), (cx - 23.0) / (dy * k), 1e-12);
  EXPECT_NEAR(detail::bot_aim(r, s, 0, 0.25), (cx - 0.25) / (dy * k), 1e-12);
  EXPECT_EQ(detail::bot_aim(r, s, 0, cx), 0.15); // sign(0) = +1, at least 0.15
  EXPECT_EQ(detail::bot_aim(r, s, 0, 6.0), 0.15);
  EXPECT_EQ(detail::bot_aim(r, s, 0, 8.0), -0.15);

  // At most 0.75: column 11 nearly over slot 3, the target at the far wall.
  arena::state wide = play_state(r, {player(4, "a")}, kNoKeeper);
  for (int row = 5; row < 8; ++row)
    wide.cells[cell_at(row, 11)] = kPlain1;
  EXPECT_EQ(detail::bot_aim(r, wide, 3, 0.25), 0.75);

  // Equal counts: the centre nearest the target, then the lower column.
  arena::state tie = play_state(r, {player(4, "a")}, kNoKeeper);
  for (int row = 6; row < 8; ++row) {
    // Columns 2 and 9, centres 5 and 19.
    tie.cells[cell_at(row, 2)] = kPlain1;
    tie.cells[cell_at(row, 9)] = kPlain1;
  }
  const double tdy = 22.0 - (r.lane_y[0] + r.ball_r);
  // Nearer column 2; equally near both, so column 2; nearer column 9.
  EXPECT_EQ(detail::bot_aim(r, tie, 0, 10.0), -0.15);
  EXPECT_NEAR(detail::bot_aim(r, tie, 0, 12.0), (5.0 - 12.0) / (tdy * k), 1e-12);
  EXPECT_EQ(detail::bot_aim(r, tie, 0, 14.0), 0.15);
}

TEST(ArenaBots, ABotDrivesItsPaddleToReturnTheBallTowardItsAim) {
  const arena::rules r = make_rules(120, [](arena::rules &x) { x.bots = 0x08; });
  arena::state s = play_state(r, {bot(4, 17.9)}, kNoKeeper);
  s.attract = true;
  for (int row = 2; row <= 4; ++row)
    s.cells[cell_at(row, 3)] = kPlain1;
  // No ball coming down; then one whose target is 17.5.
  EXPECT_EQ(detail::bot_drive(r, s, 4).axis64, 0);
  add_ball(s, r, 20.0, 11.75, 10.0, -10.0);
  double target = 0.0;
  ASSERT_TRUE(detail::bot_intercept(r, s, 0, target));
  const double u = detail::bot_aim(r, s, 0, target);
  const double hw = detail::half_width(r, 0);
  const double px = std::clamp(target - u * (hw + r.ball_r), hw, r.field_w - hw);
  const double axis = std::clamp((px - s.seats[3].x) * r.bot_gain, -1.0, 1.0);
  const detail::bot_input in = detail::bot_drive(r, s, 4);
  EXPECT_EQ(in.axis64, static_cast<int>(std::lround(axis * 64)));
  EXPECT_GT(in.axis64, 0);
  EXPECT_LT(in.axis64, 64);
  EXPECT_FALSE(in.launch);
  s.seats[3].x = 3.0; // far off: full speed
  EXPECT_EQ(detail::bot_drive(r, s, 4).axis64, 64);
  const detail::bot_input none = detail::bot_drive(r, s, 3); // seat 3 is not laid out
  EXPECT_EQ(none.axis64, 0);
  EXPECT_FALSE(none.launch);
}

// Rules 16: the goalie bot presses launch for the rescue when a ball falls below its face.
TEST(ArenaBots, AGoalieBotSpendsTheChargeOnABallFallingBelowItsFace) {
  const arena::rules r = make_rules(120, [](arena::rules &x) { x.bots = 0x0C; });
  arena::state s = play_state(r, {bot(4), bot(3)});
  s.attract = true;
  add_ball(s, r, 3.0, 1.0, 0.0, -10.0); // below lane_y[0] (1.5), falling
  s.charge = 1;
  EXPECT_TRUE(detail::bot_drive(r, s, 4).launch);
  EXPECT_FALSE(detail::bot_drive(r, s, 3).launch); // not the goalie
  arena::state no_charge = s;
  no_charge.charge = 0;
  EXPECT_FALSE(detail::bot_drive(r, no_charge, 4).launch);
  arena::state running = s;
  running.rescue_left = 5;
  EXPECT_FALSE(detail::bot_drive(r, running, 4).launch);
  arena::state holding = s;
  add_held_ball(holding, r, 4);
  EXPECT_FALSE(detail::bot_drive(r, holding, 4).launch);
}

// ═════ test 8: serve, launch, lives, levels, game over ════════════════════════════════════════

// A2, A3: the initial state is attract with every enabled seat a bot; a join restarts at level 1
// with the joiner in seat 4, the attract bots gone and the `bots:` seats kept, and serves.
TEST(ArenaServe, EachLaidOutPaddleHoldsServeBallsBalls) {
  for (std::uint32_t n : {1u, 2u}) {
    SCOPED_TRACE(n);
    const arena::rules r = make_rules(120, [n](arena::rules &x) {
      x.serve_balls = n;
      x.bots = 0x01;
    });
    arena::state s = arena::initial_state(r, 0);
    EXPECT_TRUE(s.attract);
    EXPECT_EQ(s.level, 1u);
    EXPECT_EQ(lanes(s), (std::vector<int>{4, 3, 2, 1}));
    EXPECT_EQ(s.ball_count, 4 * n);
    const std::uint32_t first_id = s.next_ball_id;
    const arena::events ev = advance(r, s, {}, {control(ev_kind::join, "a")});
    EXPECT_EQ(count_changes(ev, arena::change::served), 1);
    EXPECT_FALSE(s.attract);
    EXPECT_EQ(s.ph, arena::phase::play);
    EXPECT_EQ(s.lives, r.lives);
    EXPECT_EQ(s.score, 0u);
    EXPECT_EQ(s.seats[3].mode, arena::seat_mode::player);
    EXPECT_EQ(s.seats[2].mode, arena::seat_mode::empty);
    EXPECT_EQ(s.seats[1].mode, arena::seat_mode::empty);
    EXPECT_EQ(s.seats[0].mode, arena::seat_mode::bot);
    EXPECT_EQ(lanes(s), (std::vector<int>{4, 1, 0, 0}));
    EXPECT_EQ(s.seats[3].x, r.field_w / 2);
    const arena::level one = arena::level_for(r, 1);
    EXPECT_TRUE(std::equal(std::begin(s.cells), std::end(s.cells), std::begin(one.cells)));
    EXPECT_EQ(s.level_speed, r.ball_speed);
    ASSERT_EQ(s.ball_count, 2 * n);
    for (int i = 0; i < s.ball_count; ++i) {
      SCOPED_TRACE(i);
      const arena::ball &b = s.balls[i];
      const int seat = i < static_cast<int>(n) ? 1 : 4; // ascending seat order (A19)
      const int index = i % static_cast<int>(n);
      EXPECT_EQ(b.id, first_id + static_cast<std::uint32_t>(i));
      EXPECT_EQ(b.held_by, seat);
      EXPECT_EQ(b.held_index, index);
      EXPECT_EQ(b.toucher, seat);
      EXPECT_EQ(b.mask, seat == 4 ? seat_bit(4) : 0); // a `bots:` seat adds no bit (A12)
      EXPECT_EQ(b.brick_hits, 0u);
      EXPECT_EQ(b.vx, 0.0);
      EXPECT_EQ(b.vy, 0.0);
      EXPECT_EQ(b.speed, r.ball_speed);
      const double px = s.seats[seat - 1].x;
      const double x = n == 1 ? px : (index == 0 ? px - r.ball_r : px + r.ball_r);
      EXPECT_DOUBLE_EQ(b.x, x);
      EXPECT_DOUBLE_EQ(b.y, r.lane_y[arena::lane_of(s, seat)] + r.ball_r);
    }
    EXPECT_EQ(s.seats[3].autolaunch_left, r.autolaunch_ticks);
  }
}

// Rules 9.2 and A43: launch is held, not an edge; the tick that serves launches nothing.
TEST(ArenaServe, ALaunchHeldOnAnyTickReleasesTheHeldBalls) {
  const arena::rules r = make_rules(120);
  {
    // Held from the serve's own tick: the next tick launches.
    arena::state s = arena::initial_state(r, 0);
    advance(r, s, {input(4, 0, true, 1)}, {control(ev_kind::join, "a")});
    ASSERT_EQ(s.ball_count, 1);
    EXPECT_EQ(s.balls[0].held_by, 4);
    const arena::events ev = advance_with(r, s, 4, 0, true);
    ASSERT_EQ(ev.launches.size(), 1u);
    EXPECT_EQ(ev.launches[0].seat, 4);
    EXPECT_FALSE(ev.launches[0].automatic);
    EXPECT_EQ(ev.launches[0].balls, 1);
    const arena::ball &b = s.balls[0];
    EXPECT_EQ(b.held_by, 0);
    EXPECT_EQ(b.vx, 0.0); // axis 0, a still paddle: straight up
    EXPECT_EQ(b.vy, r.ball_speed);
    EXPECT_EQ(b.unstick_left, r.unstick_ticks - 1);
    // Swept in the tick it launched (A20).
    EXPECT_NEAR(b.y, r.lane_y[0] + r.ball_r + r.ball_speed * r.dt, 1e-12);
  }
  {
    // First held 100 ticks after the serve.
    arena::state s = arena::initial_state(r, 0);
    advance(r, s, {}, {control(ev_kind::join, "a")});
    for (int t = 0; t < 100; ++t)
      EXPECT_TRUE(advance_with(r, s, 4, 0, false).launches.empty());
    EXPECT_EQ(s.balls[0].held_by, 4);
    EXPECT_EQ(advance_with(r, s, 4, 0, true).launches.size(), 1u);
    EXPECT_EQ(s.balls[0].held_by, 0);
  }
  {
    // Two held balls go together, turned by the split angle either way (A19).
    const arena::rules two = make_rules(120, [](arena::rules &x) { x.serve_balls = 2; });
    arena::state s = arena::initial_state(two, 0);
    advance(two, s, {}, {control(ev_kind::join, "a")});
    ASSERT_EQ(s.ball_count, 2);
    const arena::events ev = advance_with(two, s, 4, 0, true);
    ASSERT_EQ(ev.launches.size(), 1u);
    EXPECT_EQ(ev.launches[0].balls, 2);
    const double sp = two.ball_speed;
    EXPECT_NEAR(s.balls[0].vx, -sp * two.split_sin, 1e-12); // index 0, the left: CCW
    EXPECT_NEAR(s.balls[0].vy, sp * two.split_cos, 1e-12);
    EXPECT_NEAR(s.balls[1].vx, sp * two.split_sin, 1e-12);
    EXPECT_NEAR(s.balls[1].vy, sp * two.split_cos, 1e-12);
  }
}

// Design 7.5: a launch aims by u = axis / 2, with english from the paddle's motion that tick.
TEST(ArenaServe, ALaunchAimsByTheAxisWithTheEnglishOfThePaddlesMotion) {
  const arena::rules r = make_rules(120);
  arena::state s = arena::initial_state(r, 0);
  advance(r, s, {}, {control(ev_kind::join, "a")});
  ASSERT_EQ(s.ball_count, 1);
  const double x0 = s.seats[3].x;
  advance_with(r, s, 4, 32, true);
  const arena::ball &b = s.balls[0];
  ASSERT_EQ(b.held_by, 0);
  const double x1 = s.seats[3].x;
  const double vp = (x1 - x0) / r.dt;
  EXPECT_NEAR(vp, r.paddle_speed / 2, 1e-9);
  double vx = 0.0;
  double vy = 0.0;
  bounce_expected(r, 0.25, vp, r.ball_speed, vx, vy);
  EXPECT_NEAR(b.vx, vx, 1e-9);
  EXPECT_NEAR(b.vy, vy, 1e-9);
  // From the moved paddle, swept the same tick (A20).
  EXPECT_NEAR(b.x, x1 + b.vx * r.dt, 1e-9);
  EXPECT_NEAR(b.y, r.lane_y[0] + r.ball_r + b.vy * r.dt, 1e-9);
}

// Rules 9.3 with A7 and A43: served on tick T, the balls launch by themselves on T + autolaunch.
TEST(ArenaServe, AutomaticLaunchReleasesTheBallsAutolaunchSAfterTheServe) {
  for (int hz : kRates) {
    SCOPED_TRACE(hz);
    const arena::rules r = make_rules(hz);
    arena::state s = arena::initial_state(r, 0);
    advance(r, s, {}, {control(ev_kind::join, "a")});
    const std::uint64_t served = s.tick;
    for (std::uint32_t t = 1; t < r.autolaunch_ticks; ++t)
      ASSERT_TRUE(advance(r, s).launches.empty()) << "tick " << s.tick;
    EXPECT_EQ(s.balls[0].held_by, 4);
    const arena::events ev = advance(r, s);
    EXPECT_EQ(s.tick, served + r.autolaunch_ticks);
    ASSERT_EQ(ev.launches.size(), 1u);
    EXPECT_TRUE(ev.launches[0].automatic);
    EXPECT_EQ(s.balls[0].held_by, 0);
    EXPECT_GT(s.balls[0].vy, 0.0);
  }
  // Off: the ball stays held until a launch.
  const arena::rules off = make_rules(120, [](arena::rules &x) { x.autolaunch_s = 0.0; });
  arena::state s = arena::initial_state(off, 0);
  advance(off, s, {}, {control(ev_kind::join, "a")});
  for (int t = 0; t < 3 * 480; ++t)
    ASSERT_TRUE(advance(off, s).launches.empty());
  EXPECT_EQ(s.balls[0].held_by, 4);
  EXPECT_EQ(advance_with(off, s, 4, 0, true).launches.size(), 1u);
}

// Rules 14.7 (A42): the last ball in flight lost costs a life, and the serve follows at once.
TEST(ArenaLives, LosingTheLastBallCostsALifeAndServesAtOnce) {
  const arena::rules r = make_rules(120);
  arena::state s = play_state(r, {player(4, "a")});
  const std::uint32_t id = add_ball(s, r, 3.0, 0.0, 0.0, -12.0).id;
  arena::events ev;
  for (int t = 0; t < 10 && ev.losses.empty(); ++t)
    ev = advance(r, s);
  ASSERT_EQ(ev.losses.size(), 1u);
  EXPECT_EQ(ev.losses[0].ball, id);
  EXPECT_EQ(ev.losses[0].toucher, 4);
  EXPECT_EQ(s.lives, r.lives - 1);
  EXPECT_TRUE(has_change(ev, arena::change::life_lost, r.lives - 1));
  EXPECT_EQ(s.ph, arena::phase::play);
  ASSERT_EQ(s.ball_count, 1);
  EXPECT_EQ(s.balls[0].held_by, 4);
  EXPECT_EQ(s.balls[0].id, id + 1); // ids are never reused (A41)
}

// Design 3.6: a held ball that launches by itself holds off the loss; with automatic launch off
// it does not.
TEST(ArenaLives, AHeldBallHoldsOffTheLossOnlyWithAutomaticLaunchOn) {
  for (bool autolaunch : {true, false}) {
    SCOPED_TRACE(autolaunch);
    const arena::rules r =
        make_rules(120, [autolaunch](arena::rules &x) { x.autolaunch_s = autolaunch ? 4.0 : 0.0; });
    arena::state s = play_state(r, {player(4, "a"), player(3, "b")});
    const std::uint32_t kept = add_held_ball(s, r, 3).id;
    add_ball(s, r, 3.0, 0.0, 0.0, -12.0);
    arena::events ev;
    for (int t = 0; t < 10 && ev.losses.empty(); ++t)
      ev = advance(r, s);
    ASSERT_EQ(ev.losses.size(), 1u);
    if (autolaunch) {
      EXPECT_EQ(s.lives, r.lives);
      ASSERT_EQ(s.ball_count, 1);
      EXPECT_EQ(s.balls[0].id, kept);
      EXPECT_EQ(s.balls[0].held_by, 3);
    } else {
      EXPECT_EQ(s.lives, r.lives - 1);
      ASSERT_EQ(s.ball_count, 2); // a new serve: one ball on each paddle
      EXPECT_EQ(held_by_seat(s, 3), 1);
      EXPECT_EQ(held_by_seat(s, 4), 1);
      EXPECT_GT(s.balls[0].id, kept);
    }
  }
}

// Rules 14.6: the last breakable brick broken clears the level: the level bonus, the balls
// removed, the banner, then the next level's cells and speed, served.
TEST(ArenaLives, ClearingALevelScoresTheLevelBonusAndServesTheNextLevel) {
  const arena::rules r = make_rules(120);
  arena::state s = play_state(r, {player(4, "a")}, kNoKeeper);
  s.cells[cell_at(7, 5)] = kPlain1;
  s.cells[cell_at(3, 3)] = kSteel; // steel is not needed to clear
  add_ball(s, r, 11.0, 21.5, 0.0, 12.0);
  arena::events ev;
  for (int t = 0; t < 20 && ev.bricks.empty(); ++t)
    ev = advance(r, s);
  ASSERT_EQ(ev.bricks.size(), 1u);
  EXPECT_EQ(ev.bricks[0].points, r.points_per_hit);
  EXPECT_EQ(s.ph, arena::phase::level_clear);
  EXPECT_TRUE(has_change(ev, arena::change::level_cleared, 1));
  EXPECT_EQ(s.score, r.points_per_hit + r.points_level_per_player);
  EXPECT_EQ(s.ball_count, 0);
  EXPECT_EQ(s.phase_left, r.level_banner_ticks);
  const std::uint64_t cleared = s.tick;
  for (std::uint32_t t = 1; t < r.level_banner_ticks; ++t)
    advance(r, s);
  EXPECT_EQ(s.ph, arena::phase::level_clear);
  EXPECT_EQ(s.level, 1u);
  ev = advance(r, s);
  EXPECT_EQ(s.tick, cleared + r.level_banner_ticks);
  EXPECT_EQ(s.ph, arena::phase::play);
  EXPECT_EQ(s.level, 2u);
  EXPECT_TRUE(has_change(ev, arena::change::next_level, 2));
  const arena::level two = arena::level_for(r, 2);
  EXPECT_TRUE(std::equal(std::begin(s.cells), std::end(s.cells), std::begin(two.cells)));
  EXPECT_EQ(s.level_speed, arena::level_start_speed(r, 2));
  ASSERT_EQ(s.ball_count, 1);
  EXPECT_EQ(s.balls[0].held_by, 4);
  EXPECT_EQ(s.balls[0].speed, s.level_speed);
  EXPECT_EQ(s.lives, r.lives);
}

// A15: a tick that breaks the last brick and loses the last ball clears the level, no life lost.
TEST(ArenaLives, ALevelClearOnTheTickTheLastBallIsLostCostsNoLife) {
  const arena::rules r = make_rules(120);
  arena::state s = play_state(r, {player(4, "a")}, kNoKeeper);
  s.cells[cell_at(7, 5)] = kPlain1;
  // One ball meets the brick this tick; the other is lost this tick.
  add_ball(s, r, 11.0, 22.0 - r.ball_r - 0.05, 0.0, 12.0);
  add_ball(s, r, 3.0, -0.2, 0.0, -12.0);
  const arena::events ev = advance(r, s);
  EXPECT_EQ(ev.bricks.size(), 1u);
  EXPECT_EQ(ev.losses.size(), 1u);
  EXPECT_EQ(s.ph, arena::phase::level_clear);
  EXPECT_EQ(s.lives, r.lives);
  EXPECT_EQ(count_changes(ev, arena::change::life_lost), 0);
}

// Rules 14.8: the last life lost is game over; after its banner a player's launch restarts.
TEST(ArenaLives, TheLastLifeLostIsGameOverAndALaunchAfterTheBannerRestarts) {
  const arena::rules r = make_rules(120);
  for (bool hold_launch : {true, false}) {
    SCOPED_TRACE(hold_launch);
    arena::state s = play_state(r, {player(4, "a")});
    s.lives = 1;
    s.score = 500;
    s.level = 3;
    s.charge_progress = 7;
    s.seats[3].bricks = 9;
    const std::uint32_t id = add_ball(s, r, 3.0, 0.0, 0.0, -12.0).id;
    arena::events ev;
    for (int t = 0; t < 10 && ev.losses.empty(); ++t)
      ev = advance_with(r, s, 4, 0, hold_launch);
    ASSERT_EQ(ev.losses.size(), 1u);
    EXPECT_EQ(s.lives, 0u);
    EXPECT_EQ(s.ph, arena::phase::game_over);
    EXPECT_EQ(count_changes(ev, arena::change::game_over), 1);
    EXPECT_EQ(s.ball_count, 0);
    EXPECT_EQ(s.phase_left, r.game_over_ticks);
    const std::uint64_t over = s.tick;
    for (std::uint32_t t = 1; t < r.game_over_ticks; ++t)
      advance_with(r, s, 4, 0, hold_launch);
    EXPECT_EQ(s.ph, arena::phase::game_over); // a launch during the banner does nothing
    if (!hold_launch) {
      for (int t = 0; t < 1000; ++t)
        advance_with(r, s, 4, 0, false);
      EXPECT_EQ(s.ph, arena::phase::game_over); // waits for a player's launch
    }
    ev = advance_with(r, s, 4, 0, true);
    if (hold_launch) {
      EXPECT_EQ(s.tick, over + r.game_over_ticks);
    }
    EXPECT_EQ(count_changes(ev, arena::change::restarted), 1);
    EXPECT_EQ(s.ph, arena::phase::play);
    EXPECT_EQ(s.level, 1u);
    EXPECT_EQ(s.score, 0u);
    EXPECT_EQ(s.lives, r.lives);
    EXPECT_EQ(s.next_life_at, r.extra_life_every);
    EXPECT_EQ(s.charge_progress, 0u);
    EXPECT_EQ(s.seats[3].bricks, 0u);
    EXPECT_EQ(s.seats[3].mode, arena::seat_mode::player); // the same seats
    EXPECT_EQ(s.level_speed, r.ball_speed);
    const arena::level one = arena::level_for(r, 1);
    EXPECT_TRUE(std::equal(std::begin(s.cells), std::end(s.cells), std::begin(one.cells)));
    ASSERT_EQ(s.ball_count, 1);
    EXPECT_EQ(s.balls[0].held_by, 4);
    EXPECT_GT(s.balls[0].id, id); // the counter keeps counting (A41)
  }
}

// A4: with no player seat, a game over restarts as soon as its banner ends.
TEST(ArenaLives, AGameOverWithNoPlayerRestartsWhenTheBannerEnds) {
  const arena::rules r = make_rules(120, [](arena::rules &x) { x.bots = 0x0F; });
  arena::state s = play_state(r, {bot(4), bot(3), bot(2), bot(1)});
  s.attract = true;
  s.ph = arena::phase::game_over;
  s.lives = 0;
  s.phase_left = 5;
  for (int t = 0; t < 4; ++t)
    advance(r, s);
  EXPECT_EQ(s.ph, arena::phase::game_over);
  advance(r, s);
  EXPECT_EQ(s.ph, arena::phase::play);
  EXPECT_EQ(s.lives, r.lives);
  EXPECT_EQ(s.ball_count, 4);
}

// Design 7.7 and A16: each level 5% faster, by repeated multiplication, capped at 80% of the top.
TEST(ArenaLives, EachLevelServesFasterUpToTheCap) {
  const arena::rules r = make_rules(120);
  // 11 * 1.05^(n - 1) for levels 1 to 8, then the cap, 0.8 * 20.
  const double want[] = {
      11.0,          11.55,           12.1275,           12.733875, 13.37056875,
      14.0390971875, 14.741052046875, 15.47810464921875, 16.0,      16.0,
  };
  double previous = 0.0;
  for (std::uint32_t n = 1; n <= 10; ++n) {
    const double v = arena::level_start_speed(r, n);
    EXPECT_NEAR(v, want[n - 1], 1e-6) << n;
    EXPECT_GE(v, previous) << n;
    previous = v;
  }
  EXPECT_EQ(arena::level_start_speed(r, 1), r.ball_speed);
  EXPECT_EQ(arena::level_start_speed(r, 1000), r.level_cap_share * r.ball_max);
  // A serve speed set above the cap never slows down.
  const arena::rules fast = make_rules(120, [](arena::rules &x) { x.ball_speed = 18.0; });
  EXPECT_EQ(arena::level_start_speed(fast, 2), 18.0);
  EXPECT_EQ(arena::level_start_speed(fast, 50), 18.0);
}

// ═════ test 9: pause ══════════════════════════════════════════════════════════════════════════

// Over 1000 paused ticks only the tick, the holds and the seats the holds free change (the
// re-layout a freed seat marks pending is part of that change); holds expire while paused.
TEST(ArenaPause, OnlyTheTickHoldsAndTheSeatsTheyFreeChangeOver1000PausedTicks) {
  const arena::rules r = make_rules(120);
  arena::state s = play_state(r, {player(4, "a"), held(3, "b", 15.0)});
  s.seats[2].hold_until = s.tick + 300;
  s.score = 120;
  add_ball(s, r, 6.0, 12.0, 9.0, 12.0);
  add_ball(s, r, 18.0, 15.0, -9.0, -12.0);
  const arena::events ev = advance(r, s, {}, {control(ev_kind::pause, "a")});
  EXPECT_EQ(s.pause, arena::pause_mode::paused);
  EXPECT_EQ(s.paused_by, 4);
  EXPECT_TRUE(has_change(ev, arena::change::paused, 4));
  EXPECT_STREQ(arena::status_phase(s), "paused");
  const std::map<std::string, std::string> before = dump(s);
  const std::uint64_t expiry = s.seats[2].hold_until;
  std::uint64_t freed = 0;
  for (int t = 0; t < 1000; ++t) {
    advance(r, s);
    if (freed == 0 && s.seats[2].mode == arena::seat_mode::empty)
      freed = s.tick;
  }
  EXPECT_EQ(freed, expiry);
  EXPECT_EQ(s.pause, arena::pause_mode::paused);
  for (const std::string &path : differing(before, dump(s))) {
    const bool allowed = path == "tick" || starts_with(path, "seat.3.") ||
                         path == "relayout_pending" || path == "relayout_left";
    EXPECT_TRUE(allowed) << path << " changed while paused";
  }
}

// A33: held inputs do nothing while paused. An axis and a launch pressed only after the pause's
// tick are recorded (axis64, launch, stamp) but over 1000 paused ticks they move no paddle,
// launch no held ball, count down no automatic launch and spend no rescue charge.
TEST(ArenaPause, HeldInputsAreRecordedButMoveAndLaunchNothingOver1000PausedTicks) {
  const arena::rules r = make_rules(120);
  arena::state s = play_state(r, {player(4, "a"), player(3, "b", 15.0)});
  s.charge = 1;
  add_held_ball(s, r, 3);
  add_ball(s, r, 6.0, 12.0, 9.0, 12.0);
  advance(r, s, {}, {control(ev_kind::pause, "a")}); // no input in force on the pause's tick
  ASSERT_EQ(s.pause, arena::pause_mode::paused);
  const std::map<std::string, std::string> before = dump(s);
  const std::uint64_t stamp = s.tick + 1;
  for (int t = 0; t < 1000; ++t)
    advance(r, s, {input(4, 64, true, stamp), input(3, -64, true, stamp)});
  EXPECT_EQ(s.pause, arena::pause_mode::paused);
  EXPECT_EQ(held_by_seat(s, 3), 1);
  for (const std::string &path : differing(before, dump(s))) {
    const bool input_field =
        ends_with(path, ".axis64") || ends_with(path, ".launch") || ends_with(path, ".stamp");
    const bool allowed =
        path == "tick" ||
        ((starts_with(path, "seat.3.") || starts_with(path, "seat.4.")) && input_field);
    EXPECT_TRUE(allowed) << path << " changed while paused";
  }
}

// Design 3.8 and A7: any seated player resumes; the countdown lasts 1 s, paddles move during it,
// and the balls move first on the resume's tick + countdown.
TEST(ArenaPause, AResumeCountsDownOneSecondWhilePaddlesMove) {
  for (int hz : kRates) {
    SCOPED_TRACE(hz);
    const arena::rules r = make_rules(hz);
    arena::state s = play_state(r, {player(4, "a"), player(3, "b", 6.0)});
    add_ball(s, r, 6.0, 12.0, 9.0, 12.0);
    advance(r, s, {}, {control(ev_kind::pause, "a")});
    for (int t = 0; t < 10; ++t)
      advance(r, s);
    const arena::ball frozen = s.balls[0];
    const double paddle = s.seats[3].x;
    const arena::events ev =
        advance(r, s, {input(4, 64, false, s.tick + 1)}, {control(ev_kind::resume, "b")});
    EXPECT_EQ(s.pause, arena::pause_mode::countdown);
    EXPECT_TRUE(has_change(ev, arena::change::countdown, 3));
    for (std::uint32_t t = 1; t < r.countdown_ticks; ++t) {
      advance_with(r, s, 4, 64, false);
      ASSERT_EQ(s.balls[0].x, frozen.x) << "tick " << s.tick;
      ASSERT_EQ(s.balls[0].y, frozen.y) << "tick " << s.tick;
      ASSERT_EQ(s.balls[0].unstick_left, frozen.unstick_left);
    }
    EXPECT_GT(s.seats[3].x, paddle);
    advance_with(r, s, 4, 64, false);
    EXPECT_EQ(s.pause, arena::pause_mode::running);
    EXPECT_NE(s.balls[0].y, frozen.y);
  }
}

// Rules 7.5: only a seated player pauses or resumes; a pause cancels a countdown (A7).
TEST(ArenaPause, OnlyASeatedPlayerPausesAndAPauseCancelsTheCountdown) {
  const arena::rules r = make_rules(120);
  arena::state s = play_state(r, {player(4, "a"), held(3, "b")});
  add_ball(s, r, 6.0, 12.0, 9.0, 12.0);
  // From a held seat's pid, and from nobody's.
  advance(r, s, {}, {control(ev_kind::pause, "b")});
  advance(r, s, {}, {control(ev_kind::pause, "zed")});
  EXPECT_EQ(s.pause, arena::pause_mode::running);
  advance(r, s, {}, {control(ev_kind::pause, "a")});
  EXPECT_EQ(s.pause, arena::pause_mode::paused);
  advance(r, s, {}, {control(ev_kind::resume, "zed")});
  EXPECT_EQ(s.pause, arena::pause_mode::paused);
  advance(r, s, {}, {control(ev_kind::resume, "a")});
  EXPECT_EQ(s.pause, arena::pause_mode::countdown);
  advance(r, s, {}, {control(ev_kind::pause, "a")});
  EXPECT_EQ(s.pause, arena::pause_mode::paused);
}

// ═════ test 10: seats and lanes ═══════════════════════════════════════════════════════════════

// Rules 7.1-7.6, 8.1: seats fill 4, 3, 2, 1, lanes by rank; a full room's joiner waits in pid
// order and takes the next seat that frees; a watch frees a seat at once.
TEST(ArenaSeats, JoinsFillSeatsFourThreeTwoOneAndLanesFollowRank) {
  const arena::rules r = make_rules(120);
  arena::state s = arena::initial_state(r, 0);
  ASSERT_TRUE(s.attract);
  for (int n = 1; n <= 4; ++n)
    EXPECT_EQ(s.seats[n - 1].mode, arena::seat_mode::bot);
  const char *who[] = {"a", "b", "c", "d"};
  for (int i = 0; i < 4; ++i) {
    SCOPED_TRACE(who[i]);
    advance(r, s, {}, {control(ev_kind::join, who[i])});
    const int seat = 4 - i;
    EXPECT_EQ(last_log(s).result, seat);
    EXPECT_EQ(last_log(s).k, ev_kind::join);
    EXPECT_EQ(arena::pid_view(last_log(s).pid), who[i]);
    EXPECT_EQ(s.seats[seat - 1].mode, arena::seat_mode::player);
    EXPECT_EQ(arena::pid_view(s.seats[seat - 1].pid), who[i]);
    EXPECT_EQ(arena::lane_of(s, seat), i); // nothing in flight: laid out at once
    EXPECT_FALSE(s.attract);
  }
  EXPECT_EQ(lanes(s), (std::vector<int>{4, 3, 2, 1}));
  EXPECT_EQ(s.log_count, 4u);
  advance(r, s, {}, {control(ev_kind::join, "e")});
  EXPECT_EQ(last_log(s).result, arena::kResultFull);
  advance(r, s, {}, {control(ev_kind::join, "aa")});
  EXPECT_EQ(last_log(s).result, arena::kResultFull);
  ASSERT_EQ(s.waiting_count, 2);
  EXPECT_EQ(arena::pid_view(s.waiting[0]), "aa"); // pid order, not arrival order
  EXPECT_EQ(arena::pid_view(s.waiting[1]), "e");
  advance(r, s, {}, {control(ev_kind::watch, "d")});
  EXPECT_EQ(last_log(s).result, arena::kResultNone);
  EXPECT_EQ(s.seats[0].mode, arena::seat_mode::player);
  EXPECT_EQ(arena::pid_view(s.seats[0].pid), "aa");
  ASSERT_EQ(s.waiting_count, 1);
  EXPECT_EQ(arena::pid_view(s.waiting[0]), "e");
  advance(r, s);
  EXPECT_EQ(lanes(s), (std::vector<int>{4, 3, 2, 1}));
}

// Design 4.3: a join's lane appears at the next safe point (no ball in flight below the lane
// band) and its ball at the next serve.
TEST(ArenaSeats, AJoinsLaneAppearsAtTheNextSafePointAndItsBallAtTheNextServe) {
  const arena::rules r = make_rules(120);
  arena::state s = arena::initial_state(r, 0);
  advance(r, s, {}, {control(ev_kind::join, "a")});
  advance_with(r, s, 4, 0, true); // launched: straight up from 1.75
  ASSERT_EQ(in_flight(s), 1);
  advance_with(r, s, 4, 0, false);
  advance(r, s, {}, {control(ev_kind::join, "b")});
  const std::uint64_t joined = s.tick;
  EXPECT_EQ(s.seats[2].mode, arena::seat_mode::player);
  EXPECT_EQ(arena::lane_of(s, 3), -1);
  std::uint64_t appeared = 0;
  for (std::uint32_t t = 0; t <= r.relayout_max_ticks && appeared == 0; ++t) {
    const double y = s.balls[0].y;
    advance(r, s);
    if (arena::lane_of(s, 3) == 1) {
      appeared = s.tick;
      EXPECT_GE(s.balls[0].y, r.lane_band_top);
    } else {
      EXPECT_LT(s.balls[0].y, r.lane_band_top);
      EXPECT_GE(s.balls[0].y, y); // still rising
    }
  }
  ASSERT_NE(appeared, 0u);
  EXPECT_LE(appeared - joined, r.relayout_max_ticks);
  EXPECT_EQ(s.seats[2].x, r.field_w / 2); // a fresh seat's paddle at the centre
  EXPECT_EQ(held_by_seat(s, 3), 0);
  // Send the ball to the floor, away from both paddles: the next serve gives seat 3 its ball.
  arena::ball &b = s.balls[0];
  b.x = 0.5;
  b.y = 0.0;
  b.vx = 0.0;
  b.vy = -b.speed;
  arena::events ev;
  for (int t = 0; t < 10 && ev.losses.empty(); ++t)
    ev = advance(r, s);
  ASSERT_EQ(ev.losses.size(), 1u);
  EXPECT_EQ(held_by_seat(s, 3), 1);
  EXPECT_EQ(held_by_seat(s, 4), 1);
}

// Design 4.4: a leave holds the seat for hold_s with a bot in the lane, the input zeroed; the
// hold expires on its deadline and the lane goes at the next safe point.
TEST(ArenaSeats, ALeavePutsABotInTheLaneForHoldS) {
  const arena::rules r = make_rules(120, [](arena::rules &x) { x.hold_s = 2.0; });
  arena::state s = play_state(r, {player(4, "a"), player(3, "b")});
  add_ball(s, r, 18.0, 20.0, 0.0, -11.0);
  for (int t = 0; t < 10; ++t)
    advance_with(r, s, 3, -64, false);
  const double x_left = s.seats[2].x;
  EXPECT_LT(x_left, 12.0);
  advance(r, s, {}, {control(ev_kind::leave, "b")});
  const std::uint64_t left = s.tick;
  const arena::seat &t = s.seats[2];
  EXPECT_EQ(t.mode, arena::seat_mode::held);
  EXPECT_EQ(arena::pid_view(t.pid), "b");
  EXPECT_EQ(t.hold_until, left + r.hold_ticks);
  EXPECT_EQ(t.axis64, 0);
  EXPECT_FALSE(t.launch);
  EXPECT_EQ(arena::lane_of(s, 3), 1);
  for (int i = 0; i < 30; ++i)
    advance(r, s);
  // The bot goes for the ball at x 18; the player's paddle, axis 0, stays.
  EXPECT_GT(s.seats[2].x, x_left + 1.0);
  EXPECT_EQ(s.seats[3].x, 12.0);
  while (s.tick + 1 < left + r.hold_ticks)
    advance(r, s);
  EXPECT_EQ(s.seats[2].mode, arena::seat_mode::held);
  advance(r, s);
  EXPECT_EQ(s.seats[2].mode, arena::seat_mode::empty);
  const std::uint64_t freed = s.tick;
  while (arena::lane_of(s, 3) != -1 && s.tick < freed + r.relayout_max_ticks + 1)
    advance(r, s);
  EXPECT_EQ(lanes(s), (std::vector<int>{4, 0, 0, 0}));
}

// Design 4.4: a rejoin within the hold takes the seat, lane and paddle back.
TEST(ArenaSeats, ARejoinWithinTheHoldTakesTheLaneBack) {
  const arena::rules r = make_rules(120);
  arena::state s = play_state(r, {player(4, "a"), player(3, "b")});
  add_ball(s, r, 18.0, 20.0, 0.0, -11.0);
  advance(r, s, {}, {control(ev_kind::leave, "b")});
  for (int t = 0; t < 100; ++t)
    advance(r, s);
  const double x = s.seats[2].x;
  advance(r, s, {}, {control(ev_kind::join, "b")});
  EXPECT_EQ(last_log(s).result, 3);
  EXPECT_EQ(s.seats[2].mode, arena::seat_mode::player);
  EXPECT_EQ(arena::pid_view(s.seats[2].pid), "b");
  EXPECT_EQ(lanes(s), (std::vector<int>{4, 3, 0, 0}));
  EXPECT_EQ(s.seats[2].x, x);
}

// Design 4.4: a stall does exactly what a leave does.
TEST(ArenaSeats, AStallDoesWhatALeaveDoes) {
  const arena::rules r = make_rules(120, [](arena::rules &x) { x.hold_s = 2.0; });
  arena::state base = play_state(r, {player(4, "a"), player(3, "b")});
  add_ball(base, r, 18.0, 20.0, 0.0, -11.0);
  arena::state by_leave = base;
  arena::state by_stall = base;
  advance(r, by_leave, {}, {control(ev_kind::leave, "b")});
  advance(r, by_stall, {}, {control(ev_kind::stall, "b")});
  EXPECT_EQ(by_stall.seats[2].mode, arena::seat_mode::held);
  for (int t = 0; t < 400; ++t) {
    advance(r, by_leave);
    advance(r, by_stall);
  }
  for (const std::string &path : differing(dump(by_leave), dump(by_stall)))
    EXPECT_TRUE(starts_with(path, "log.") && ends_with(path, ".k")) << path;
}

// The codec's rule (make_pid) holds at the step: a control event whose pid is empty or holds '.',
// a NUL, 0x1F or 0x7F, or whose len is past kPidBytes, is not applied and not logged, so every
// stored pid still decodes. Its pid is filled byte by byte, as a hostile relay could, past
// make_pid.
TEST(ArenaSeats, AnEventWhosePidNoRelayHoldsIsNotAppliedAndNotLogged) {
  const arena::rules r = make_rules(120);
  const auto raw_pid = [](const std::string &bytes) {
    arena::pid_text p;
    p.len = static_cast<std::uint8_t>(bytes.size());
    std::memcpy(p.bytes, bytes.data(), bytes.size());
    return p;
  };
  // Two seats free (a join would take one), and a full room with one waiting (a join would wait).
  arena::state open = play_state(r, {player(4, "a"), player(3, "b")});
  arena::state full =
      play_state(r, {player(4, "a"), player(3, "b"), player(2, "c"), player(1, "d")});
  full.waiting[0] = pid_of("w");
  full.waiting_count = 1;
  const std::vector<std::string> bad = {
      ".",    "b.",    "x.y",  std::string("b\0", 2), std::string("\0", 1), "b\x1f",
      "\x1f", "b\x7f", "\x7f", std::string()};
  std::vector<arena::pid_text> bad_pids;
  for (const std::string &pid : bad)
    bad_pids.push_back(raw_pid(pid));
  // 63 printable bytes under a len past kPidBytes: refused, not taken as their 63-byte prefix.
  for (const int len : {arena::kPidBytes + 1, 255}) {
    arena::pid_text p;
    std::memset(p.bytes, 'z', sizeof p.bytes);
    p.len = static_cast<std::uint8_t>(len);
    bad_pids.push_back(p);
  }
  const ev_kind kinds[] = {ev_kind::join,  ev_kind::watch, ev_kind::leave,
                           ev_kind::stall, ev_kind::pause, ev_kind::resume};
  for (const arena::state *room : {&open, &full}) {
    std::string why;
    ASSERT_TRUE(arena::validate_state(r, *room, &why)) << why;
    ASSERT_EQ(room->log_count, 0u);
    for (const arena::pid_text &pid : bad_pids) {
      for (const ev_kind k : kinds) {
        SCOPED_TRACE(testing::Message()
                     << (room == &open ? "open" : "full") << ", kind " << static_cast<int>(k)
                     << ", pid len " << static_cast<int>(pid.len) << " "
                     << testing::PrintToString(std::string(arena::pid_view(pid))));
        arena::state quiet = *room;
        advance(r, quiet);
        arena::state s = *room;
        arena::control_event e;
        e.k = k;
        e.pid = pid;
        advance(r, s, {}, {e});
        EXPECT_EQ(s.log_count, 0u);
        ASSERT_EQ(s.waiting_count, room->waiting_count);
        for (int i = 0; i < s.waiting_count; ++i)
          EXPECT_EQ(arena::pid_view(s.waiting[i]), arena::pid_view(room->waiting[i]));
        for (int n = 1; n <= arena::kSeats; ++n) {
          EXPECT_EQ(s.seats[n - 1].mode, room->seats[n - 1].mode) << "seat " << n;
          EXPECT_EQ(arena::pid_view(s.seats[n - 1].pid), arena::pid_view(room->seats[n - 1].pid))
              << "seat " << n;
        }
        // Nothing the step keeps differs from the same tick with no event.
        for (const std::string &path : differing(dump(quiet), dump(s)))
          ADD_FAILURE() << path;
        EXPECT_EQ(arena::hash(s), arena::hash(quiet));
        // The state still validates and round-trips.
        EXPECT_TRUE(arena::validate_state(r, s, &why)) << why;
        const std::string text = arena::encode(s);
        arena::state t;
        ASSERT_TRUE(arena::decode(text, t, &why)) << why;
        EXPECT_EQ(arena::encode(t), text);
        EXPECT_TRUE(arena::validate_state(r, t, &why)) << why;
      }
    }
  }
  // A good event after a refused one in the same tick is still applied, and logged alone.
  arena::control_event refused;
  refused.k = ev_kind::join;
  refused.pid = raw_pid("e.");
  arena::state s = open;
  advance(r, s, {}, {refused, control(ev_kind::join, "e")});
  EXPECT_EQ(s.log_count, 1u);
  EXPECT_EQ(arena::pid_view(last_log(s).pid), "e");
  EXPECT_EQ(last_log(s).result, 2);
  EXPECT_EQ(s.seats[1].mode, arena::seat_mode::player);
  EXPECT_EQ(arena::pid_view(s.seats[1].pid), "e");
}

// ═════ test 11: the goalie's lane passes up ═══════════════════════════════════════════════════

// Design 4.3, 4.4: the goalie leaves mid-level and its hold expires while a ball stays in flight
// below the lane band: within relayout_max_s the lane above becomes the bottom lane, its paddle
// keeping its x.
TEST(ArenaLanes, TheLaneAboveBecomesTheBottomLaneWhenTheGoaliesHoldExpires) {
  const arena::rules r = make_rules(120, [](arena::rules &x) { x.hold_s = 0.5; });
  arena::state s = play_state(r, {player(4, "a"), player(3, "b", 7.25)});
  // Rising as slowly as the rules allow, from below the goalie's line, bouncing between the
  // walls: it passes the paddles from below and stays under 8.5 for well over 2.5 s.
  const double vy = r.min_vy_share * r.ball_min;
  add_ball(s, r, 5.0, 0.6, std::sqrt(r.ball_min * r.ball_min - vy * vy), vy);
  advance(r, s, {}, {control(ev_kind::leave, "a")});
  EXPECT_EQ(s.seats[3].mode, arena::seat_mode::held);
  const std::uint64_t expiry = s.seats[3].hold_until;
  while (s.tick < expiry)
    advance(r, s);
  EXPECT_EQ(s.seats[3].mode, arena::seat_mode::empty);
  std::uint64_t relaid = 0;
  for (std::uint32_t t = 0; t <= r.relayout_max_ticks + 1 && relaid == 0; ++t) {
    if (arena::lane_of(s, 3) == 0) {
      relaid = s.tick;
      break;
    }
    advance(r, s);
  }
  ASSERT_NE(relaid, 0u);
  EXPECT_LE(relaid - expiry, r.relayout_max_ticks);
  EXPECT_EQ(lanes(s), (std::vector<int>{3, 0, 0, 0}));
  EXPECT_EQ(s.seats[2].x, 7.25);
  ASSERT_EQ(in_flight(s), 1);
  EXPECT_LT(s.balls[0].y, r.lane_band_top); // forced while the ball was in the band
  EXPECT_FALSE(s.relayout_pending);
}

// ═════ test 12: score, the pass bonus, saves and the rescue ═══════════════════════════════════

// Design 3.6: a broken brick scores its points times the player seats that touched the ball, at
// least once; the set then starts again from the last toucher.
TEST(ArenaScore, ThePassBonusMultipliesByThePlayerSeatsThatTouchedTheBall) {
  const arena::rules r = make_rules(120);
  struct pass {
    std::uint8_t mask;
    std::uint8_t toucher;
    std::uint8_t code;
    std::uint32_t points;
    std::uint8_t mask_after;
  };
  const pass cases[] = {
      {0x08, 4, kPlain2_1, 20, 0x08}, {0x0C, 4, kPlain2_1, 40, 0x08},
      {0x0F, 2, kPlain2_1, 80, 0x02}, {0x00, 4, kPlain2_1, 20, 0x08},
      {0x0C, 3, kSplit, 60, 0x04},
  };
  for (const pass &c : cases) {
    SCOPED_TRACE(::testing::Message() << "mask " << int(c.mask) << ", code " << int(c.code));
    arena::state s =
        play_state(r, {player(4, "a"), player(3, "b"), player(2, "c"), player(1, "d")});
    const int target = cell_at(7, 5);
    s.cells[target] = c.code;
    arena::ball &b = add_ball(s, r, 11.0, 21.5, 0.0, 12.0, c.toucher);
    b.mask = c.mask;
    const std::uint32_t id = b.id;
    arena::events ev;
    for (int t = 0; t < 20 && ev.bricks.empty(); ++t)
      ev = advance(r, s);
    ASSERT_EQ(ev.bricks.size(), 1u);
    EXPECT_EQ(ev.bricks[0].after, kEmpty);
    EXPECT_EQ(ev.bricks[0].points, c.points);
    EXPECT_EQ(s.score, c.points);
    EXPECT_EQ(s.seats[c.toucher - 1].bricks, 1u);
    const arena::ball *after = find_ball(s, id);
    ASSERT_NE(after, nullptr);
    EXPECT_EQ(after->mask, c.mask_after);
    if (c.code == kSplit) {
      // Two balls at the brick's centre, the breaker's direction turned 20 degrees either way,
      // CCW first; its colour, mask and speed; not swept in the tick they appear.
      ASSERT_EQ(ev.spawns.size(), 2u);
      ASSERT_EQ(s.ball_count, 3);
      const rect box = cell_rect(r, target);
      const double sp = after->speed;
      const double dx = after->vx / sp;
      const double dy = after->vy / sp;
      const double cs = r.split_cos;
      const double sn = r.split_sin;
      for (int i = 1; i <= 2; ++i) {
        const arena::ball &n = s.balls[i];
        EXPECT_EQ(n.id, id + static_cast<std::uint32_t>(i));
        EXPECT_EQ(ev.spawns[i - 1].ball, n.id);
        EXPECT_EQ(ev.spawns[i - 1].parent, id);
        EXPECT_EQ(n.toucher, c.toucher);
        EXPECT_EQ(n.mask, c.mask_after);
        EXPECT_EQ(n.brick_hits, 0u);
        EXPECT_EQ(n.speed, sp);
        EXPECT_DOUBLE_EQ(n.x, (box.x0 + box.x1) / 2);
        EXPECT_DOUBLE_EQ(n.y, (box.y0 + box.y1) / 2);
        const double ex = i == 1 ? cs * dx - sn * dy : cs * dx + sn * dy;
        const double ey = i == 1 ? sn * dx + cs * dy : -sn * dx + cs * dy;
        EXPECT_NEAR(n.vx, sp * ex, 1e-9);
        EXPECT_NEAR(n.vy, sp * ey, 1e-9);
      }
    }
  }
}

// Design 3.6: a bot's touch adds nothing to the pass bonus; a player's adds its seat.
TEST(ArenaScore, ABotsTouchAddsNothingToThePassBonus) {
  const arena::rules r = make_rules(120, [](arena::rules &x) { x.bots = 0x04; });
  {
    arena::state s = play_state(r, {player(4, "a"), bot(3)});
    arena::ball &b = add_ball(s, r, 12.0, 6.0, 0.0, -12.0, 4);
    b.mask = 0x08;
    const std::uint32_t id = b.id;
    arena::events ev;
    for (int t = 0; t < r.hz / 2 && ev.paddles.empty(); ++t)
      ev = advance(r, s);
    ASSERT_EQ(ev.paddles.size(), 1u);
    EXPECT_EQ(ev.paddles[0].seat, 3);
    EXPECT_EQ(find_ball(s, id)->toucher, 3);
    EXPECT_EQ(find_ball(s, id)->mask, 0x08);
    EXPECT_EQ(s.seats[2].returns, 1u);
  }
  {
    arena::state s = play_state(r, {player(4, "a"), bot(3, 20.0)});
    const std::uint32_t id = add_ball(s, r, 12.0, 3.0, 0.0, -12.0, 3).id; // below slot 1
    arena::events ev;
    for (int t = 0; t < r.hz / 2 && ev.paddles.empty(); ++t)
      ev = advance(r, s);
    ASSERT_EQ(ev.paddles.size(), 1u);
    EXPECT_EQ(ev.paddles[0].seat, 4);
    EXPECT_FALSE(ev.paddles[0].save); // it passed no upper lane
    EXPECT_EQ(find_ball(s, id)->toucher, 4);
    EXPECT_EQ(find_ball(s, id)->mask, 0x08);
  }
}

// Design 3.6 and A15: the level bonus counts seats held by players, not bots or holds.
TEST(ArenaScore, TheLevelBonusCountsOnlyPlayerSeats) {
  const arena::rules r = make_rules(120, [](arena::rules &x) { x.bots = 0x04; });
  arena::state s = play_state(r, {player(4, "a"), bot(3), held(2, "c")}, kNoKeeper);
  s.cells[cell_at(7, 5)] = kPlain1;
  add_ball(s, r, 11.0, 21.5, 0.0, 12.0, 4);
  arena::events ev;
  for (int t = 0; t < 20 && ev.bricks.empty(); ++t)
    ev = advance(r, s);
  EXPECT_EQ(s.ph, arena::phase::level_clear);
  EXPECT_EQ(s.score, r.points_per_hit + r.points_level_per_player);
}

// Design 4.5: the goalie's return of a ball that passed an occupied upper lane is a save.
TEST(ArenaScore, AGoalieReturnAfterAnUpperLaneIsASave) {
  const arena::rules r = make_rules(120);
  struct save_case {
    bool upper;
    double y;
    bool save;
  };
  for (const save_case &c :
       {save_case{true, 6.0, true}, save_case{false, 6.0, false}, save_case{true, 3.0, false}}) {
    SCOPED_TRACE(::testing::Message() << "upper " << c.upper << ", from " << c.y);
    arena::state s = c.upper ? play_state(r, {player(4, "a"), player(3, "b", 20.0)})
                             : play_state(r, {player(4, "a")});
    add_ball(s, r, 12.0, c.y, 0.0, -12.0);
    arena::events ev;
    for (int t = 0; t < r.hz / 2 && ev.paddles.empty(); ++t)
      ev = advance(r, s);
    ASSERT_EQ(ev.paddles.size(), 1u);
    EXPECT_EQ(ev.paddles[0].seat, 4);
    EXPECT_EQ(ev.paddles[0].save, c.save);
    EXPECT_EQ(s.seats[3].saves, c.save ? 1u : 0u);
    EXPECT_EQ(s.seats[3].returns, 1u);
    EXPECT_EQ(s.score, c.save ? r.points_save : 0u);
  }
}

// Design 3.6 (A14): every 1000 points a life, up to lives_max; an award at the cap is lost.
TEST(ArenaScore, EveryThousandPointsGiveALifeUpToTheMaximum) {
  const arena::rules r = make_rules(120);
  for (std::uint32_t lives : {3u, 5u}) {
    SCOPED_TRACE(lives);
    arena::state s = play_state(r, {player(4, "a")});
    s.lives = lives;
    s.score = 995;
    s.cells[cell_at(7, 5)] = kPlain1;
    add_ball(s, r, 11.0, 21.5, 0.0, 12.0);
    arena::events ev;
    for (int t = 0; t < 20 && ev.bricks.empty(); ++t)
      ev = advance(r, s);
    ASSERT_EQ(ev.bricks.size(), 1u);
    EXPECT_EQ(s.score, 1005u);
    EXPECT_EQ(s.next_life_at, 2 * r.extra_life_every);
    EXPECT_EQ(s.lives, std::min(lives + 1, r.lives_max));
    EXPECT_EQ(count_changes(ev, arena::change::extra_life), lives < r.lives_max ? 1 : 0);
  }
}

// Design 4.5 (A17): 20 bricks broken earn a rescue charge; the bottom lane holds one at most.
TEST(ArenaScore, TwentyBricksBrokenEarnTheGoalieARescueCharge) {
  const arena::rules r = make_rules(120);
  for (std::uint8_t charge : {std::uint8_t{0}, std::uint8_t{1}}) {
    arena::state s = play_state(r, {player(4, "a")});
    s.charge = charge;
    s.charge_progress = r.charge_every - 1;
    s.cells[cell_at(7, 5)] = kPlain1;
    add_ball(s, r, 11.0, 21.5, 0.0, 12.0);
    arena::events ev;
    for (int t = 0; t < 20 && ev.bricks.empty(); ++t)
      ev = advance(r, s);
    ASSERT_EQ(ev.bricks.size(), 1u);
    EXPECT_EQ(s.charge, 1);
    EXPECT_EQ(s.charge_progress, 0u);
  }
}

// Design 4.5 and A18: the goalie holding launch with no ball spends the charge; the floor then
// bounces balls for rescue_s.
TEST(ArenaRescue, TheGoalieSpendsTheChargeAndTheFloorBounces) {
  const arena::rules r = make_rules(120);
  arena::state s = play_state(r, {player(4, "a")});
  s.charge = 1;
  const std::uint32_t id = add_ball(s, r, 3.0, 1.0, 0.0, -12.0).id;
  arena::events ev = advance_with(r, s, 4, 0, true);
  EXPECT_TRUE(has_change(ev, arena::change::rescue_spent, 4));
  EXPECT_EQ(s.charge, 0);
  EXPECT_GT(s.rescue_left, 0u);
  EXPECT_LE(s.rescue_left, r.rescue_ticks);
  bool bounced = false;
  int ended = 0;
  for (std::uint32_t t = 1; t < r.rescue_ticks + 2; ++t) {
    ev = advance_with(r, s, 4, 0, false);
    EXPECT_TRUE(ev.losses.empty()) << "tick " << s.tick;
    if (hit_wall(ev, 3)) {
      bounced = true;
      const arena::ball *b = find_ball(s, id);
      ASSERT_NE(b, nullptr);
      EXPECT_GT(b->vy, 0.0);
      EXPECT_GE(b->y, r.ball_r - 1e-9);
    }
    ended += count_changes(ev, arena::change::rescue_ended);
  }
  EXPECT_TRUE(bounced);
  EXPECT_EQ(s.rescue_left, 0u);
  EXPECT_EQ(ended, 1);
}

// A6: a launch that served does not spend the charge while it stays held; a fresh press does.
TEST(ArenaRescue, ALaunchThatServedDoesNotSpendTheChargeButAFreshPressDoes) {
  const arena::rules r = make_rules(120);
  arena::state s = play_state(r, {player(4, "a")});
  s.charge = 1;
  add_held_ball(s, r, 4);
  arena::events ev = advance_with(r, s, 4, 0, true);
  EXPECT_EQ(ev.launches.size(), 1u);
  for (int t = 0; t < 12; ++t)
    advance_with(r, s, 4, 0, true);
  EXPECT_EQ(s.charge, 1);
  advance_with(r, s, 4, 0, false);
  EXPECT_EQ(s.charge, 1);
  ev = advance_with(r, s, 4, 0, true);
  EXPECT_TRUE(has_change(ev, arena::change::rescue_spent, 4));
  EXPECT_EQ(s.charge, 0);
}

// ═════ test 13: unstick ═══════════════════════════════════════════════════════════════════════

// Design 3.11: a ball bouncing straight up and down between the ceiling and steel touches nothing
// breakable; once its clock runs out, its next ceiling bounce turns it by the unstick angle
// (counter-clockwise, A22) and it leaves the loop.
TEST(ArenaUnstick, AVerticalLoopBetweenTheCeilingAndSteelTurnsAtTheNextCeilingBounce) {
  for (int hz : kRates) {
    SCOPED_TRACE(hz);
    const arena::rules r = make_rules(hz);
    arena::state s = play_state(r, {player(4, "a")}, cell_at(7, 11));
    s.cells[cell_at(0, 5)] = kSteel; // x 10..12, its top at 28
    add_ball(s, r, 11.0, 30.0, 0.0, 12.0);
    const std::uint64_t start = s.tick;
    // One round trip between 28.25 and 31.75 at the starting speed, the slowest it goes.
    const std::uint64_t trip = static_cast<std::uint64_t>(std::ceil(hz * 7.0 / 12.0)) + 2;
    std::uint64_t turned = 0;
    for (std::uint64_t i = 0; i < r.unstick_ticks + 3 * trip && turned == 0; ++i) {
      const arena::events ev = advance(r, s);
      ASSERT_EQ(s.ball_count, 1);
      const arena::ball &b = s.balls[0];
      if (b.vx == 0.0)
        continue;
      turned = s.tick;
      EXPECT_TRUE(hit_wall(ev, 2)); // at a ceiling bounce
      EXPECT_NEAR(b.vx, b.speed * r.unstick_sin, 1e-9);
      EXPECT_NEAR(b.vy, -b.speed * r.unstick_cos, 1e-9);
    }
    ASSERT_NE(turned, 0u);
    EXPECT_GT(turned - start, static_cast<std::uint64_t>(r.unstick_ticks));
    EXPECT_LE(turned - start, r.unstick_ticks + trip);
    bool left = false;
    for (int i = 0; i < 4 * hz && !left; ++i) {
      advance(r, s);
      left = s.ball_count > 0 && s.balls[0].y < 27.0;
    }
    EXPECT_TRUE(left);
  }
}

// Design 3.11: a ball shut in among the ceiling, the walls and a row of steel keeps its angle
// until its clock runs out; then its next wall or ceiling bounce turns it, and its clock starts
// again: it keeps the new angle until the clock runs out once more, and turns again at the next
// wall or ceiling bounce.
TEST(ArenaUnstick, ALoopAmongTheCeilingTheWallsAndSteelTurnsWithinUnstickSPlusOneBounce) {
  for (int hz : kRates) {
    SCOPED_TRACE(hz);
    const arena::rules r = make_rules(hz);
    arena::state s = play_state(r, {player(4, "a")}, cell_at(7, 11));
    for (int c = 0; c < arena::kCols; ++c)
      s.cells[cell_at(0, c)] = kSteel;
    add_ball(s, r, 5.0, 30.0, 9.0, 12.0);
    const std::uint64_t start = s.tick;
    const std::uint64_t trip = static_cast<std::uint64_t>(std::ceil(hz * 7.0 / 12.0)) + 2;
    std::uint64_t turned = 0;
    for (std::uint64_t i = 0; i < r.unstick_ticks + 3 * trip && turned == 0; ++i) {
      const arena::events ev = advance(r, s);
      ASSERT_EQ(s.ball_count, 1);
      const arena::ball &b = s.balls[0];
      if (std::abs(std::abs(b.vx) / std::abs(b.vy) - 0.75) < 1e-6)
        continue;
      turned = s.tick;
      EXPECT_TRUE(hit_wall(ev, 0) || hit_wall(ev, 1) || hit_wall(ev, 2));
      EXPECT_GE(std::abs(b.vy), r.min_vy_share * b.speed * (1.0 - 1e-12));
    }
    ASSERT_NE(turned, 0u);
    EXPECT_GT(turned - start, static_cast<std::uint64_t>(r.unstick_ticks));
    EXPECT_LE(turned - start, r.unstick_ticks + trip);
    // The restarted clock counts the turn's own tick down, so the earliest second turn is
    // unstick_ticks after the first. Reflections and the speed rules keep |vx| / |vy|, and the
    // speed never falls, so one round trip at the turned |vy| bounds the next ceiling bounce.
    const double ratio = std::abs(s.balls[0].vx) / std::abs(s.balls[0].vy);
    const std::uint64_t trip2 =
        static_cast<std::uint64_t>(std::ceil(hz * 7.0 / std::abs(s.balls[0].vy))) + 2;
    std::uint64_t again = 0;
    for (std::uint64_t i = 0; i < r.unstick_ticks + 3 * trip2 && again == 0; ++i) {
      const arena::events ev = advance(r, s);
      ASSERT_EQ(s.ball_count, 1);
      const arena::ball &b = s.balls[0];
      if (std::abs(std::abs(b.vx) / std::abs(b.vy) / ratio - 1.0) < 1e-6)
        continue;
      again = s.tick;
      EXPECT_TRUE(hit_wall(ev, 0) || hit_wall(ev, 1) || hit_wall(ev, 2));
    }
    ASSERT_NE(again, 0u);
    EXPECT_GE(again - turned, static_cast<std::uint64_t>(r.unstick_ticks));
    EXPECT_LE(again - turned, r.unstick_ticks + trip2);
  }
}

// ═════ test 14: the snapshot ══════════════════════════════════════════════════════════════════

namespace {

// The snapshot tests' script: a `bots:` seat 1, three players, two joiners queued in a full room,
// a leave, a watch that seats the first waiting pid, a pause and a resume; every seat's input
// stamped with its tick.
arena::rules snapshot_rules() {
  return make_rules(120, [](arena::rules &x) {
    x.bots = 0x01;
    x.serve_balls = 2;
  });
}

arena::inputs scripted(std::uint64_t tick) {
  struct timed {
    std::uint64_t tick;
    ev_kind k;
    const char *who;
  };
  constexpr timed kScript[] = {
      {1, ev_kind::join, "alice"},     {2, ev_kind::join, "bob"},
      {3, ev_kind::join, "carol"},     {4, ev_kind::join, "dave"},
      {5, ev_kind::join, "aaron"},     {610, ev_kind::leave, "bob"},
      {620, ev_kind::watch, "carol"},  {640, ev_kind::pause, "alice"},
      {700, ev_kind::resume, "alice"},
  };
  arena::inputs in;
  in.tick = tick;
  for (const timed &e : kScript)
    if (e.tick == tick)
      in.events.push_back(control(e.k, e.who, tick));
  for (int seat = 2; seat <= 4; ++seat) {
    const int axis = static_cast<int>((tick / 37 + static_cast<std::uint64_t>(seat)) % 5) * 32 - 64;
    in.players.push_back(input(seat, axis, tick % 200 < 3, tick));
  }
  return in;
}

void run_script(const arena::rules &r, arena::state &s, std::uint64_t through) {
  arena::events ev;
  while (s.tick < through) {
    ev.clear();
    arena::step(r, s, scripted(s.tick + 1), ev);
  }
}

// Decode must refuse with a reason and leave `out` as it was.
arena::state refusal_target() {
  arena::state out;
  out.tick = 77;
  out.cells[5] = kSteel;
  return out;
}
void expect_refused(std::string_view text, const char *what) {
  arena::state out = refusal_target();
  const std::string before = arena::encode(out);
  std::string why;
  EXPECT_FALSE(arena::decode(text, out, &why)) << what;
  EXPECT_FALSE(why.empty()) << what;
  EXPECT_EQ(arena::encode(out), before) << what;
}

} // namespace

// Design 6.6: encode and decode round-trip bit for bit, control events and acknowledged stamps
// included, at every point of the script; a decoded copy steps to the same hashes.
TEST(ArenaSnapshot, EncodeAndDecodeRoundTripBitForBit) {
  const arena::rules r = snapshot_rules();
  arena::state s = arena::initial_state(r, 0);
  for (std::uint64_t through = 0; through <= 1000; through += 25) {
    run_script(r, s, through);
    SCOPED_TRACE(s.tick);
    const std::string text = arena::encode(s);
    EXPECT_LE(text.size(), arena::kMaxSnapshotBytes);
    EXPECT_EQ(text, arena::encode_dyn(s) + "\n" + arena::encode_bricks(s));
    arena::state t;
    std::string why;
    ASSERT_TRUE(arena::decode(text, t, &why)) << why;
    EXPECT_EQ(arena::encode(t), text);
    EXPECT_EQ(arena::hash(t), arena::hash(s));
    EXPECT_TRUE(differing(dump(s), dump(t)).empty());
    EXPECT_TRUE(arena::validate_state(r, t, &why)) << why;
  }
}

TEST(ArenaSnapshot, ADecodedCopyStepsToTheSameHashes) {
  const arena::rules r = snapshot_rules();
  arena::state s = arena::initial_state(r, 0);
  run_script(r, s, 650);
  // The script's state at 650: paused, a seat held, a watcher seated from the queue, a pid still
  // queued, the event log and every seat's stamp.
  ASSERT_EQ(s.pause, arena::pause_mode::paused);
  ASSERT_EQ(s.seats[2].mode, arena::seat_mode::held);
  ASSERT_EQ(arena::pid_view(s.seats[1].pid), "aaron");
  ASSERT_EQ(s.waiting_count, 1);
  ASSERT_EQ(s.log_count, 8u);
  ASSERT_EQ(s.seats[3].stamp, 650u);
  arena::state t;
  std::string why;
  ASSERT_TRUE(arena::decode(arena::encode(s), t, &why)) << why;
  ASSERT_TRUE(arena::validate_state(r, t, &why)) << why;
  EXPECT_EQ(t.log_count, s.log_count);
  for (std::uint32_t j = 0; j < s.log_count; ++j) {
    const arena::log_entry &a = s.log[j % arena::kLogSize];
    const arena::log_entry &b = t.log[j % arena::kLogSize];
    EXPECT_EQ(a.tick, b.tick);
    EXPECT_EQ(a.k, b.k);
    EXPECT_TRUE(arena::pid_equal(a.pid, b.pid));
    EXPECT_EQ(a.result, b.result);
  }
  for (int n = 0; n < arena::kSeats; ++n)
    EXPECT_EQ(t.seats[n].stamp, s.seats[n].stamp);
  arena::events ea;
  arena::events eb;
  while (s.tick < 1500) {
    const arena::inputs in = scripted(s.tick + 1);
    arena::step(r, s, in, ea);
    arena::step(r, t, in, eb);
    ASSERT_EQ(arena::hash(s), arena::hash(t)) << "tick " << s.tick;
  }
  EXPECT_EQ(arena::encode(s), arena::encode(t));
}

// Design 6.6: the leaves each carry the tick; a pair from two ticks is refused.
TEST(ArenaSnapshot, TheTwoLeavesRoundTripAndAPairFromTwoTicksIsRefused) {
  const arena::rules r = snapshot_rules();
  arena::state s = arena::initial_state(r, 0);
  run_script(r, s, 300);
  arena::state next = s;
  run_script(r, next, 301);
  arena::state t;
  std::string why;
  ASSERT_TRUE(arena::decode_leaves(arena::encode_dyn(s), arena::encode_bricks(s), t, &why)) << why;
  EXPECT_EQ(arena::encode(t), arena::encode(s));
  arena::state untouched = t;
  why.clear();
  EXPECT_FALSE(arena::decode_leaves(arena::encode_dyn(s), arena::encode_bricks(next), t, &why));
  EXPECT_FALSE(why.empty());
  EXPECT_EQ(arena::encode(t), arena::encode(untouched));
  expect_refused(arena::encode_dyn(next) + "\n" + arena::encode_bricks(s), "ticks differ");
  expect_refused(arena::encode_bricks(s) + "\n" + arena::encode_dyn(s), "leaves swapped");
}

// Design 6.6 and rules 19: hostile text is refused with a reason, `out` untouched; text that is
// accepted re-encodes to itself.
TEST(ArenaSnapshot, HostileStringsAreRefusedWithAReason) {
  const arena::rules r = snapshot_rules();
  arena::state s = arena::initial_state(r, 0);
  run_script(r, s, 650);
  // A probe double, unique in the text, and a split brick at a known cell.
  s.seats[3].x = 12.345678901234567;
  s.cells[37] = kSplit;
  const std::string text = arena::encode(s);
  const std::string dyn = arena::encode_dyn(s);
  const std::string probe = hex_bits(s.seats[3].x);
  const std::size_t at = text.find(probe);
  ASSERT_NE(at, std::string::npos) << "doubles travel as the 16 lowercase hex digits of their bits";
  ASSERT_EQ(text.find(probe, at + 1), std::string::npos);

  expect_refused("", "empty");
  expect_refused("\n", "a lone newline");
  expect_refused("bricks@1", "a word");
  expect_refused(std::string(arena::kMaxSnapshotBytes + 1, '0'), "too long");
  for (const char *tail : {"x", "0", "\n", " "})
    expect_refused(text + tail, "trailing bytes");
  for (std::size_t n = 0; n < text.size(); ++n)
    expect_refused(std::string_view(text).substr(0, n), "truncated");

  auto with = [&](std::size_t pos, std::string_view bytes) {
    std::string m = text;
    m.replace(pos, bytes.size(), bytes);
    return m;
  };
  expect_refused(with(at, "7ff8000000000000"), "NaN");
  expect_refused(with(at, "7ff0000000000000"), "+Inf");
  expect_refused(with(at, "fff0000000000000"), "-Inf");
  std::string upper = probe;
  for (char &ch : upper)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  ASSERT_NE(upper, probe);
  expect_refused(with(at, upper), "uppercase hex");
  for (const char *fine : {"8000000000000000", "0000000000000001"}) {
    arena::state out;
    std::string why;
    const std::string m = with(at, fine);
    ASSERT_TRUE(arena::decode(m, out, &why)) << fine << ": " << why; // -0.0 and a subnormal
    EXPECT_EQ(arena::encode(out), m);
  }

  // The cell's nibble: where the bricks leaf changes when the cell does.
  arena::state other = s;
  other.cells[37] = kEmpty;
  const std::string a = arena::encode_bricks(s);
  const std::string b = arena::encode_bricks(other);
  ASSERT_EQ(a.size(), b.size());
  std::size_t nibble = std::string::npos;
  int changed = 0;
  for (std::size_t i = 0; i < a.size(); ++i)
    if (a[i] != b[i]) {
      nibble = i;
      ++changed;
    }
  ASSERT_EQ(changed, 1);
  for (const char *code : {"9", "a", "f", "F"})
    expect_refused(with(dyn.size() + 1 + nibble, code), "a cell code past 8");

  // Every byte replaced: refused with a reason and `out` untouched, or accepted canonically.
  const arena::state sentinel = refusal_target();
  const std::string sentinel_text = arena::encode(sentinel);
  int accepted = 0;
  for (std::size_t i = 0; i < text.size(); ++i) {
    for (char ch : {'0', '7', 'f', 'g', 'F', ' ', '\n', '\0', '\xff'}) {
      if (text[i] == ch)
        continue;
      std::string m = text;
      m[i] = ch;
      arena::state out = sentinel;
      std::string why;
      if (arena::decode(m, out, &why)) {
        ++accepted;
        ASSERT_EQ(arena::encode(out), m) << "byte " << i;
      } else {
        ASSERT_FALSE(why.empty()) << "byte " << i;
        ASSERT_EQ(arena::encode(out), sentinel_text) << "byte " << i;
      }
    }
  }
  ::testing::Test::RecordProperty("mutations_accepted", accepted);
}

// Rules 19 and spec_infra A2: validate_state refuses what only the rules bound.
TEST(ArenaSnapshot, ValidateStateRefusesWhatOnlyTheRulesBound) {
  const arena::rules r = snapshot_rules();
  arena::state s = arena::initial_state(r, 0);
  run_script(r, s, 300);
  std::string why;
  ASSERT_TRUE(arena::validate_state(r, s, &why)) << why;
  int flying = -1;
  for (int i = 0; i < s.ball_count; ++i)
    if (s.balls[i].held_by == 0)
      flying = i;
  ASSERT_GE(flying, 0);
  const std::vector<std::pair<const char *, std::function<void(arena::state &)>>> cases = {
      {"a ball far outside the field", [flying](arena::state &x) { x.balls[flying].x = 1e300; }},
      {"a ball faster than ball_max",
       [flying](arena::state &x) {
         x.balls[flying].speed *= 4;
         x.balls[flying].vx *= 4;
         x.balls[flying].vy *= 4;
       }},
      {"lives past lives_max", [](arena::state &x) { x.lives = 99; }},
      {"a paddle out of its lane", [](arena::state &x) { x.seats[3].x = -50.0; }},
      {"a countdown longer than the rules'",
       [](arena::state &x) {
         x.pause = arena::pause_mode::countdown;
         x.countdown_left = 100000;
       }},
  };
  for (const auto &c : cases) {
    arena::state bad = s;
    c.second(bad);
    std::string reason;
    EXPECT_FALSE(arena::validate_state(r, bad, &reason)) << c.first;
    EXPECT_FALSE(reason.empty()) << c.first;
  }
  // Seat 1 is occupied, but `seats: 3` does not enable it.
  const arena::rules three = make_rules(120, [](arena::rules &x) {
    x.seats = 3;
    x.serve_balls = 2;
  });
  std::string reason;
  EXPECT_FALSE(arena::validate_state(three, s, &reason));
  EXPECT_FALSE(reason.empty());
}

// Rules 19: the hash covers every field, doubles by their bits, and nothing past the counts.
TEST(ArenaSnapshot, TheHashCoversEveryFieldAndNothingPastTheCounts) {
  const arena::rules r = snapshot_rules();
  arena::state s = arena::initial_state(r, 0);
  run_script(r, s, 650);
  ASSERT_GT(s.ball_count, 0);
  ASSERT_GT(s.waiting_count, 0);
  const std::uint64_t h = arena::hash(s);
  EXPECT_EQ(arena::hash(s), h);
  const std::vector<std::pair<const char *, std::function<void(arena::state &)>>> tweaks = {
      {"tick", [](arena::state &x) { ++x.tick; }},
      {"a stamp", [](arena::state &x) { ++x.seats[3].stamp; }},
      {"an input in force", [](arena::state &x) { x.seats[3].axis64 ^= 1; }},
      {"a cell", [](arena::state &x) { x.cells[40] ^= 1; }},
      {"a ball's x by one ulp",
       [](arena::state &x) { x.balls[0].x = std::nextafter(x.balls[0].x, kInf); }},
      {"a ball's mask", [](arena::state &x) { x.balls[0].mask ^= 1; }},
      {"the level speed by one ulp",
       [](arena::state &x) { x.level_speed = std::nextafter(x.level_speed, kInf); }},
      {"a log entry's result", [](arena::state &x) { x.log[0].result ^= 1; }},
      {"a waiting pid", [](arena::state &x) { x.waiting[0].bytes[0] ^= 1; }},
      {"a hold", [](arena::state &x) { ++x.seats[2].hold_until; }},
      {"the K counter", [](arena::state &x) { ++x.k_limit_count; }},
      {"a lane", [](arena::state &x) { std::swap(x.lane_seat[0], x.lane_seat[1]); }},
      {"the charge", [](arena::state &x) { x.charge ^= 1; }},
  };
  for (const auto &t : tweaks) {
    arena::state x = s;
    t.second(x);
    EXPECT_NE(arena::hash(x), h) << t.first;
  }
  // +0.0 and -0.0 differ by their bits, and the sign survives the round trip.
  arena::state plus = s;
  plus.balls[0].vx = 0.0;
  arena::state minus = s;
  minus.balls[0].vx = -0.0;
  EXPECT_NE(arena::hash(plus), arena::hash(minus));
  arena::state out;
  std::string why;
  ASSERT_TRUE(arena::decode(arena::encode(minus), out, &why)) << why;
  EXPECT_TRUE(std::signbit(out.balls[0].vx));
  // Slots past a count are not state.
  arena::state stale = play_state(r, {player(4, "a")});
  add_ball(stale, r, 6.0, 12.0, 9.0, 12.0);
  add_ball(stale, r, 18.0, 15.0, -9.0, -12.0);
  stale.waiting[0] = pid_of("zed");
  stale.waiting_count = 1;
  arena::state clean = stale;
  stale.ball_count = 1;
  stale.waiting_count = 0;
  clean.ball_count = 1;
  clean.balls[1] = arena::ball{};
  clean.waiting_count = 0;
  clean.waiting[0] = arena::pid_text{};
  EXPECT_EQ(arena::hash(stale), arena::hash(clean));
  EXPECT_EQ(arena::encode(stale), arena::encode(clean));
}

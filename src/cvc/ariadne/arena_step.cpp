/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The arena kernel's rules and step (docs/roadmap/ARIADNE_CANVAS_CV10.md 7.1-7.9, BK1): the rules
// built at a rate, the initial state, one fixed step in the canonical order of the BK1 rules
// digest (section 6), the swept collision, the speed rules and the bots. On the library's
// exact-math list: + - * / and sqrt alone, no libm transcendental, no FMA contraction (floor,
// fmod, fabs and the rounding conversions are exact). Nothing is held between calls: the step's
// working values live in a stepper on the caller's stack.
#include "arena_internal.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cvc/ariadne/arena.h>
#include <initializer_list>
#include <limits>
#include <string>

namespace cvc::ariadne::arena {

namespace {

using internal::seat_bit;

constexpr std::uint64_t kU64Max = std::numeric_limits<std::uint64_t>::max();

bool valid_seat(int q) { return q >= 1 && q <= kSeats; }

// v clamped to [lo, hi]; a NaN goes to lo, so nothing downstream sees one.
double clampd(double v, double lo, double hi) {
  if (!(v >= lo))
    return lo;
  return v > hi ? hi : v;
}

int clamp_axis(int a) { return a < -64 ? -64 : (a > 64 ? 64 : a); }

int popcount4(std::uint8_t m) {
  int n = 0;
  for (int i = 0; i < kSeats; ++i)
    n += (m >> i) & 1;
  return n;
}

// v - 2 (v . n) n.
void reflect(double &vx, double &vy, double nx, double ny) {
  const double d = vx * nx + vy * ny;
  vx = vx - 2.0 * d * nx;
  vy = vy - 2.0 * d * ny;
}

// One collision candidate of a sub-step (rules 11.1): its time, its kind and id for the tie order
// (rules 11.5), the box's contact, and the box itself (cells and paddles) for the response.
struct candidate {
  bool hit = false;
  double t = 0.0;
  hit_kind kind = hit_kind::wall;
  int id = 0;    // a wall 0..3, a cell, a seat
  int slot = -1; // a paddle's lane slot
  double nx = 0.0;
  double ny = 0.0;
  std::uint8_t feature = 0;
  double plane = 0.0; // a face's or a wall's plane, along its normal's axis
};

// The total order (rules 11.5): t, then the kind, then the id; one object's features were ordered
// by sweep_box.
bool earlier(const candidate &a, const candidate &b) {
  if (!b.hit)
    return true;
  if (a.t != b.t)
    return a.t < b.t;
  if (a.kind != b.kind)
    return a.kind < b.kind;
  return a.id < b.id;
}

// A face's plane, along its normal's axis, for a box grown by r (detail::feature 0..3).
double face_plane(const detail::box &b, std::uint8_t feature, double r) {
  switch (feature) {
  case detail::face_bottom:
    return b.y0 - r;
  case detail::face_top:
    return b.y1 + r;
  case detail::face_left:
    return b.x0 - r;
  default:
    return b.x1 + r;
  }
}

// The step, one tick of it, over the caller's state (rules 6). Its members are this call's
// working values: the drivers' inputs, the paddles' motion and the balls lost.
class stepper {
public:
  stepper(const rules &r, state &s, events &out) : r_(r), s_(s), out_(out) {}

  void run(const inputs &in);
  void make_initial();

private:
  const rules &r_;
  state &s_;
  events &out_;
  detail::bot_input drive_[kSeats] = {};
  double pad_x0_[kLanes] = {};
  double pad_vp_[kLanes] = {};
  std::uint32_t lost_ = 0;
  bool restarted_ = false;

  int nballs() const { return s_.ball_count < kMaxBalls ? s_.ball_count : kMaxBalls; }
  std::uint8_t cap() const {
    return static_cast<std::uint8_t>(r_.max_balls < static_cast<std::uint32_t>(kMaxBalls)
                                         ? r_.max_balls
                                         : static_cast<std::uint32_t>(kMaxBalls));
  }
  seat &seat_of(int q) { return s_.seats[q - 1]; }
  bool player_driven(int q) const {
    return s_.seats[q - 1].mode == seat_mode::player && !s_.seats[q - 1].fresh;
  }
  bool is_player(int q) const { return valid_seat(q) && s_.seats[q - 1].mode == seat_mode::player; }
  bool free_seat(int q) const {
    return seat_enabled(r_, q) && !seat_is_bots(r_, q) && s_.seats[q - 1].mode == seat_mode::empty;
  }
  int held_count(int q) const;
  bool any_mode(seat_mode m) const;
  bool any_breakable() const;

  void note(change k, std::uint32_t value) { out_.changes.push_back({s_.tick, k, value}); }
  void mark_relayout();

  // seats and control events (rules 7)
  void apply_event(const control_event &e);
  std::uint8_t do_join(const pid_text &pid);
  void do_watch(const pid_text &pid);
  void do_leave(const pid_text &pid);
  void do_pause(const pid_text &pid);
  void do_resume(const pid_text &pid);
  int find_seat(const pid_text &pid, seat_mode m) const;
  int highest_free_seat() const;
  void clear_seat(int q);
  void take_seat(int q, const pid_text &pid);
  void waiting_insert(const pid_text &pid);
  void waiting_remove(const pid_text &pid);
  void expire_holds();
  void assign_waiting();
  void seat_rules();
  void enter_attract();
  void record_inputs(const inputs &in);

  // the game
  void compute_drives();
  void move_paddles();
  void place_held(int q);
  void launches();
  void launch(int q, int slot, bool automatic);
  void sweep_all();
  void sweep_ball(int idx);
  void respond(ball &b, const candidate &c, double tau, double sigma);
  void break_brick(ball &b, std::uint8_t before, std::uint32_t &points);
  void check_pass(ball &b, double y_start, double y_end, double vy);
  void relayout_check();
  void apply_relayout();
  void serve();
  void restart();
  void next_level();
  void clear_level();
  void life_check();
  void add_score(std::uint64_t points);
  void remove_ball(int idx);
  void remove_all_balls();
};

int stepper::held_count(int q) const {
  int n = 0;
  for (int i = 0; i < nballs(); ++i)
    if (s_.balls[i].held_by == q)
      ++n;
  return n;
}

bool stepper::any_mode(seat_mode m) const {
  for (int q = 1; q <= kSeats; ++q)
    if (s_.seats[q - 1].mode == m)
      return true;
  return false;
}

bool stepper::any_breakable() const {
  for (int i = 0; i < kCells; ++i)
    if (cell_breakable(s_.cells[i]))
      return true;
  return false;
}

// A seat change (rules 8.3): the re-layout is pending, at most relayout_max_ticks from the first.
void stepper::mark_relayout() {
  if (!s_.relayout_pending) {
    s_.relayout_pending = true;
    s_.relayout_left = r_.relayout_max_ticks;
  }
}

// ── seats and control events ──────────────────────────────────────────────────────────────────

void stepper::apply_event(const control_event &e) {
  // The codec's own rule (pid_ok, make_pid): an empty or over-long pid, or one holding a byte no
  // pid on a relay holds, is not applied and not logged, so every stored pid decodes. make_pid
  // zeroes the bytes past len.
  pid_text pid;
  if (e.pid.len > kPidBytes || !make_pid(pid_view(e.pid), pid))
    return;
  std::uint8_t result = kResultNone;
  switch (e.k) {
  case control_event::kind::join:
    result = do_join(pid);
    break;
  case control_event::kind::watch:
    do_watch(pid);
    break;
  case control_event::kind::leave:
  case control_event::kind::stall: // a stall is a leave (rules 7.4)
    do_leave(pid);
    break;
  case control_event::kind::pause:
    do_pause(pid);
    break;
  case control_event::kind::resume:
    do_resume(pid);
    break;
  default: // an out-of-range kind: not applied, not logged
    return;
  }
  log_entry &entry = s_.log[s_.log_count % kLogSize];
  entry = log_entry{};
  entry.tick = s_.tick;
  entry.k = e.k;
  entry.pid = pid;
  entry.result = result;
  ++s_.log_count;
}

int stepper::find_seat(const pid_text &pid, seat_mode m) const {
  for (int q = 1; q <= kSeats; ++q)
    if (s_.seats[q - 1].mode == m && pid_equal(s_.seats[q - 1].pid, pid))
      return q;
  return 0;
}

// Seats fill 4, 3, 2, 1 (rules 7.1).
int stepper::highest_free_seat() const {
  for (int q = kSeats; q >= 1; --q)
    if (free_seat(q))
      return q;
  return 0;
}

// The seat becomes empty: no pid, no hold, no input. Its x stays: a seat still laid out keeps its
// paddle, bot-driven, until the re-layout (A24).
void stepper::clear_seat(int q) {
  seat &t = seat_of(q);
  t.mode = seat_mode::empty;
  t.pid = pid_text{};
  t.hold_until = 0;
  t.fresh = false;
  t.axis64 = 0;
  t.launch = false;
  t.launch_used = false;
}

// Join step 4 (rules 7.2): the pid takes seat q, fresh, its input, stamp and statistics zeroed.
void stepper::take_seat(int q, const pid_text &pid) {
  waiting_remove(pid);
  seat &t = seat_of(q);
  t.mode = seat_mode::player;
  t.pid = pid;
  t.hold_until = 0;
  t.fresh = true;
  t.axis64 = 0;
  t.launch = false;
  t.launch_used = false;
  t.stamp = 0;
  t.bricks = 0;
  t.returns = 0;
  t.saves = 0;
  mark_relayout();
  note(change::seats_changed, static_cast<std::uint32_t>(q));
}

// Sorted by byte order, unique, at most kMaxWaiting; a joiner past that is not queued (A26).
void stepper::waiting_insert(const pid_text &pid) {
  const int n = s_.waiting_count < kMaxWaiting ? s_.waiting_count : kMaxWaiting;
  for (int i = 0; i < n; ++i)
    if (pid_equal(s_.waiting[i], pid))
      return;
  if (n >= kMaxWaiting)
    return;
  int at = n;
  for (int i = 0; i < n; ++i)
    if (pid_less(pid, s_.waiting[i])) {
      at = i;
      break;
    }
  for (int i = n; i > at; --i)
    s_.waiting[i] = s_.waiting[i - 1];
  s_.waiting[at] = pid;
  s_.waiting_count = static_cast<std::uint8_t>(n + 1);
}

void stepper::waiting_remove(const pid_text &pid) {
  const int n = s_.waiting_count < kMaxWaiting ? s_.waiting_count : kMaxWaiting;
  for (int i = 0; i < n; ++i)
    if (pid_equal(s_.waiting[i], pid)) {
      for (int j = i; j + 1 < n; ++j)
        s_.waiting[j] = s_.waiting[j + 1];
      s_.waiting[n - 1] = pid_text{};
      s_.waiting_count = static_cast<std::uint8_t>(n - 1);
      return;
    }
}

// rules 7.2.
std::uint8_t stepper::do_join(const pid_text &pid) {
  if (const int q = find_seat(pid, seat_mode::held)) { // a rejoin: the seat is unchanged
    seat &t = seat_of(q);
    t.mode = seat_mode::player;
    t.hold_until = 0;
    note(change::seats_changed, static_cast<std::uint32_t>(q));
    return static_cast<std::uint8_t>(q);
  }
  if (const int q = find_seat(pid, seat_mode::player))
    return static_cast<std::uint8_t>(q);
  if (s_.attract) { // a restart at level 1 with the joiner seated; every attract bot leaves (A3)
    for (int q = 1; q <= kSeats; ++q)
      if (seat_enabled(r_, q) && !seat_is_bots(r_, q) && s_.seats[q - 1].mode == seat_mode::bot) {
        clear_seat(q);
        mark_relayout();
      }
    const int q = highest_free_seat();
    if (q == 0) { // every enabled seat is a bots: seat
      waiting_insert(pid);
      return kResultFull;
    }
    take_seat(q, pid);
    s_.attract = false;
    note(change::attract_ended, 0);
    restart();
    return static_cast<std::uint8_t>(q);
  }
  if (const int q = highest_free_seat()) {
    take_seat(q, pid);
    return static_cast<std::uint8_t>(q);
  }
  waiting_insert(pid);
  return kResultFull;
}

// rules 7.3: a seated or held pid's seat frees at once, with no hold.
void stepper::do_watch(const pid_text &pid) {
  for (int q = 1; q <= kSeats; ++q) {
    const seat &t = s_.seats[q - 1];
    if ((t.mode == seat_mode::player || t.mode == seat_mode::held) && pid_equal(t.pid, pid)) {
      clear_seat(q);
      mark_relayout();
      note(change::seats_changed, static_cast<std::uint32_t>(q));
    }
  }
  waiting_remove(pid);
}

// rules 7.4: a seated player's seat is held for hold_ticks and its input zeroed; a held seat keeps
// its deadline; a waiting pid leaves the list.
void stepper::do_leave(const pid_text &pid) {
  if (const int q = find_seat(pid, seat_mode::player)) {
    seat &t = seat_of(q);
    t.mode = seat_mode::held;
    t.hold_until = s_.tick > kU64Max - r_.hold_ticks ? kU64Max : s_.tick + r_.hold_ticks;
    t.axis64 = 0;
    t.launch = false;
    note(change::seats_changed, static_cast<std::uint32_t>(q));
    return;
  }
  waiting_remove(pid);
}

// rules 7.5: only a seated player pauses or resumes.
void stepper::do_pause(const pid_text &pid) {
  const int q = find_seat(pid, seat_mode::player);
  if (q == 0 || s_.pause == pause_mode::paused)
    return;
  s_.pause = pause_mode::paused; // a countdown is cancelled (A7)
  s_.paused_by = static_cast<std::uint8_t>(q);
  s_.countdown_left = 0;
  note(change::paused, static_cast<std::uint32_t>(q));
}

void stepper::do_resume(const pid_text &pid) {
  const int q = find_seat(pid, seat_mode::player);
  if (q == 0 || s_.pause != pause_mode::paused)
    return;
  s_.pause = pause_mode::countdown;
  s_.countdown_left = r_.countdown_ticks;
  note(change::countdown, static_cast<std::uint32_t>(q));
}

// Step C (rules 7.6): holds expire on the first tick at or past their deadline, after the events.
void stepper::expire_holds() {
  for (int q = 1; q <= kSeats; ++q) {
    const seat &t = s_.seats[q - 1];
    if (t.mode == seat_mode::held && s_.tick >= t.hold_until) {
      clear_seat(q);
      mark_relayout();
      note(change::seats_changed, static_cast<std::uint32_t>(q));
    }
  }
}

// Step C: waiting pids, in byte order, take the highest free seats.
void stepper::assign_waiting() {
  if (s_.attract)
    return;
  while (s_.waiting_count > 0) {
    const int q = highest_free_seat();
    if (q == 0)
      return;
    const pid_text pid = s_.waiting[0];
    waiting_remove(pid);
    take_seat(q, pid);
  }
}

// Step D (rules 7.7).
void stepper::seat_rules() {
  const bool player = any_mode(seat_mode::player);
  const bool held = any_mode(seat_mode::held);
  if (!s_.attract && !player && !held) {
    enter_attract();
    return;
  }
  if (!s_.attract && !player && held && s_.pause != pause_mode::paused) {
    s_.pause = pause_mode::paused; // nobody seated: the arena pauses itself
    s_.paused_by = 0;
    s_.countdown_left = 0;
    note(change::paused, 0);
  }
  if (s_.pause == pause_mode::paused && s_.paused_by == 0 && player) {
    s_.pause = pause_mode::countdown;
    s_.countdown_left = r_.countdown_ticks;
    note(change::countdown, 0);
  }
}

// Every enabled seat that is not a bots: seat becomes an attract bot, and the game restarts.
void stepper::enter_attract() {
  for (int q = 1; q <= kSeats; ++q)
    if (seat_enabled(r_, q) && !seat_is_bots(r_, q)) {
      clear_seat(q);
      seat &t = seat_of(q);
      t.mode = seat_mode::bot;
      t.fresh = true;
    }
  s_.attract = true;
  mark_relayout();
  note(change::attract_started, 0);
  restart();
}

// Step E: a player's last input entry wins (A44); with none, the previous input holds; every other
// seat's input is zero. A player-driven seat whose launch is released may launch or rescue again.
void stepper::record_inputs(const inputs &in) {
  for (int q = 1; q <= kSeats; ++q) {
    seat &t = seat_of(q);
    if (t.mode != seat_mode::player) {
      t.axis64 = 0;
      t.launch = false;
      continue;
    }
    const player_input *last = nullptr;
    for (const player_input &p : in.players)
      if (p.player == q)
        last = &p;
    if (last) {
      t.axis64 = static_cast<std::int8_t>(clamp_axis(last->axis64));
      t.launch = last->launch;
      t.stamp = last->stamp;
    }
    if (player_driven(q) && !t.launch)
      t.launch_used = false;
  }
}

// ── the game ───────────────────────────────────────────────────────────────────────────────────

// Step G: each seat's driving input, its player's or its bot's (rules 10, 16).
void stepper::compute_drives() {
  for (int q = 1; q <= kSeats; ++q) {
    seat &t = seat_of(q);
    if (player_driven(q)) {
      drive_[q - 1] = detail::bot_input{t.axis64, t.launch};
      continue;
    }
    drive_[q - 1] = detail::bot_drive(r_, s_, q); // {0, false} when not laid out
    if (!drive_[q - 1].launch)
      t.launch_used = false;
  }
}

// Step J (rules 10): each laid-out paddle moves by its driver's axis, clamped to its lane; its
// velocity for english is the displacement over dt. Held balls ride it.
void stepper::move_paddles() {
  for (int k = 0; k < kLanes; ++k) {
    pad_x0_[k] = 0.0;
    pad_vp_[k] = 0.0;
    const int q = s_.lane_seat[k];
    if (!valid_seat(q))
      continue;
    seat &t = seat_of(q);
    const double hw = detail::half_width(r_, k);
    const double axis = clamp_axis(drive_[q - 1].axis64) / 64.0;
    const double x0 = t.x;
    const double x1 = clampd(x0 + axis * r_.paddle_speed * r_.dt, hw, r_.field_w - hw);
    pad_x0_[k] = x0;
    pad_vp_[k] = (x1 - x0) / r_.dt;
    t.x = x1;
    place_held(q);
  }
}

// A held ball sits on its paddle's top face: one at the centre, two at x -/+ r (A19).
void stepper::place_held(int q) {
  const int k = lane_of(s_, q);
  if (k < 0)
    return;
  const double px = s_.seats[q - 1].x;
  const double y = r_.lane_y[k] + r_.ball_r;
  const int n = held_count(q);
  for (int i = 0; i < nballs(); ++i) {
    ball &b = s_.balls[i];
    if (b.held_by != q)
      continue;
    b.y = y;
    if (n < 2)
      b.x = px;
    else
      b.x = b.held_index == 0 ? px - r_.ball_r : px + r_.ball_r;
  }
}

// Step K (rules 9): seats 1..4 launch by a held launch or by automatic launch; then the goalie's
// rescue.
void stepper::launches() {
  for (int q = 1; q <= kSeats; ++q) {
    const int k = lane_of(s_, q);
    if (k < 0 || held_count(q) == 0)
      continue;
    seat &t = seat_of(q);
    if (player_driven(q) && drive_[q - 1].launch) { // bots launch only automatically
      launch(q, k, false);
      t.launch_used = true;
      continue;
    }
    if (r_.autolaunch_ticks == 0)
      continue;
    if (t.autolaunch_left > 0)
      --t.autolaunch_left;
    if (t.autolaunch_left == 0)
      launch(q, k, true);
  }
  const int g = s_.lane_seat[0];
  if (!valid_seat(g))
    return;
  seat &t = seat_of(g);
  if (drive_[g - 1].launch && !t.launch_used && held_count(g) == 0 && s_.charge >= 1 &&
      s_.rescue_left == 0) {
    s_.charge = 0;
    s_.rescue_left = r_.rescue_ticks;
    t.launch_used = true;
    note(change::rescue_spent, static_cast<std::uint32_t>(g));
  }
}

// rules 9.2: d by 7.5 with u = axis / 2 and this tick's paddle velocity; two balls turn by the
// split angle, index 0 counter-clockwise and index 1 clockwise; then the speed rules.
void stepper::launch(int q, int slot, bool automatic) {
  const double axis = clamp_axis(drive_[q - 1].axis64) / 64.0;
  const double u = axis / 2.0;
  const double vp = pad_vp_[slot];
  const int n = held_count(q);
  for (int i = 0; i < nballs(); ++i) {
    ball &b = s_.balls[i];
    if (b.held_by != q)
      continue;
    double vx = 0.0;
    double vy = 0.0;
    detail::bounce_velocity(r_, u, vp, b.speed, vx, vy);
    if (n >= 2) {
      const internal::vec3 v = internal::v2(vx, vy);
      const internal::vec3 w = b.held_index == 0 ? internal::turn_ccw(v, r_.split_cos, r_.split_sin)
                                                 : internal::turn_cw(v, r_.split_cos, r_.split_sin);
      vx = w.x;
      vy = w.y;
    }
    b.vx = vx;
    b.vy = vy;
    b.held_by = 0;
    b.held_index = 0;
    b.unstick_left = r_.unstick_ticks;
    detail::apply_speed_rules(r_, b, false);
  }
  seat_of(q).autolaunch_left = 0;
  launch_event e;
  e.tick = s_.tick;
  e.seat = static_cast<std::uint8_t>(q);
  e.automatic = automatic;
  e.balls = static_cast<std::uint8_t>(n);
  out_.launches.push_back(e);
}

// Step L: every ball in flight at its start, in id order; split spawns wait for the next tick.
void stepper::sweep_all() {
  std::uint32_t ids[kMaxBalls] = {};
  int n = 0;
  for (int i = 0; i < nballs(); ++i)
    if (s_.balls[i].held_by == 0)
      ids[n++] = s_.balls[i].id;
  for (int j = 0; j < n; ++j) {
    int idx = -1;
    for (int i = 0; i < nballs(); ++i)
      if (s_.balls[i].id == ids[j] && s_.balls[i].held_by == 0) {
        idx = i;
        break;
      }
    if (idx < 0)
      continue;
    sweep_ball(idx);
    ball &b = s_.balls[idx];
    if (b.unstick_left > 0)
      --b.unstick_left;
    if (b.y < -r_.ball_r) { // lost (rules 11.9)
      out_.losses.push_back({s_.tick, b.id, b.toucher});
      ++lost_;
      remove_ball(idx);
    }
  }
}

// A sub-segment moving down that crosses below an occupied upper lane's line (A36).
void stepper::check_pass(ball &b, double y_start, double y_end, double vy) {
  if (!(vy < 0.0))
    return;
  for (int k = 1; k < kLanes; ++k)
    if (valid_seat(s_.lane_seat[k]) && y_start >= r_.lane_y[k] && y_end < r_.lane_y[k])
      b.passed_upper = 1;
}

// rules 11: the swept collision of one ball over the step.
void stepper::sweep_ball(int idx) {
  ball &b = s_.balls[idx];
  const double rad = r_.ball_r;
  double tau = r_.dt;
  std::uint32_t hits = 0;
  for (;;) {
    const double sigma = r_.dt - tau;
    const double px = b.x;
    const double py = b.y;
    const double wx = b.vx * tau;
    const double wy = b.vy * tau;
    candidate best;

    // The walls and the ceiling, and the rescue floor: planes of unlimited extent (rules 11.1).
    const auto wall = [&](int id, double p, double w, double c, double sign, double nx, double ny) {
      if (!(w * sign < 0.0) || !((p - c) * sign >= 0.0))
        return;
      const double t = (c - p) / w;
      if (!(t >= 0.0 && t <= 1.0))
        return;
      candidate k;
      k.hit = true;
      k.t = t;
      k.kind = hit_kind::wall;
      k.id = id;
      k.nx = nx;
      k.ny = ny;
      k.plane = c;
      if (earlier(k, best))
        best = k;
    };
    wall(0, px, wx, rad, 1.0, 1.0, 0.0);
    wall(1, px, wx, r_.field_w - rad, -1.0, -1.0, 0.0);
    wall(2, py, wy, r_.field_h - rad, -1.0, 0.0, -1.0);
    if (s_.rescue_left > 0)
      wall(3, py, wy, rad, 1.0, 0.0, 1.0);

    // The occupied cells within reach: every cell overlapping the segment's box grown by r, and one
    // more on each side; the exact times of impact filter them (rules 11.1).
    {
      const double ex = px + wx;
      const double ey = py + wy;
      const double xmin = (px < ex ? px : ex) - rad;
      const double xmax = (px < ex ? ex : px) + rad;
      const double ymin = (py < ey ? py : ey) - rad;
      const double ymax = (py < ey ? ey : py) + rad;
      const double c0 = clampd(std::floor((xmin - r_.grid_x0) / r_.brick_w) - 1.0, 0.0, kCols);
      const double c1 = clampd(std::floor((xmax - r_.grid_x0) / r_.brick_w) + 1.0, -1.0, kCols - 1);
      const double r0 = clampd(std::floor((r_.grid_top - ymax) / r_.brick_h) - 1.0, 0.0, kRows);
      const double r1 =
          clampd(std::floor((r_.grid_top - ymin) / r_.brick_h) + 1.0, -1.0, kRows - 1);
      for (int row = static_cast<int>(r0); row <= static_cast<int>(r1); ++row)
        for (int col = static_cast<int>(c0); col <= static_cast<int>(c1); ++col) {
          const int i = row * kCols + col;
          const std::uint8_t code = s_.cells[i];
          if (code == 0)
            continue;
          const detail::box bx = detail::cell_box(r_, i);
          const detail::contact c =
              detail::sweep_box(px, py, wx, wy, bx, rad, detail::rounded_corners(s_, i));
          if (!c.hit)
            continue;
          candidate k;
          k.hit = true;
          k.t = c.t;
          k.kind =
              code == static_cast<std::uint8_t>(cell::steel) ? hit_kind::steel : hit_kind::brick;
          k.id = i;
          k.nx = c.nx;
          k.ny = c.ny;
          k.feature = c.feature;
          k.plane = c.feature < detail::corner_x0y0 ? face_plane(bx, c.feature, rad) : 0.0;
          if (earlier(k, best))
            best = k;
        }
    }

    // Each laid-out paddle in its own frame, from above only (rules 11.1, 11.6).
    if (b.vy < 0.0)
      for (int k = 0; k < kLanes; ++k) {
        const int q = s_.lane_seat[k];
        if (!valid_seat(q))
          continue;
        const double x = pad_x0_[k] + pad_vp_[k] * sigma;
        const detail::box bx = detail::paddle_box(r_, k, x);
        const double rx = (b.vx - pad_vp_[k]) * tau;
        const detail::contact c = detail::sweep_box(px, py, rx, wy, bx, rad, detail::kAllCorners);
        if (!c.hit || !(c.ny > 0.0))
          continue;
        candidate h;
        h.hit = true;
        h.t = c.t;
        h.kind = hit_kind::paddle;
        h.id = q;
        h.slot = k;
        h.nx = c.nx;
        h.ny = c.ny;
        h.feature = c.feature;
        h.plane = c.feature < detail::corner_x0y0 ? face_plane(bx, c.feature, rad) : 0.0;
        if (earlier(h, best))
          best = h;
      }

    if (!best.hit) {
      b.x = px + wx;
      b.y = py + wy;
      check_pass(b, py, b.y, b.vy);
      return;
    }

    // Move to the hit (absolute velocity); a face's or a wall's coordinate along its normal is put
    // on its plane exactly, so rounding never leaves the centre past a surface it met.
    const double moved = tau * best.t;
    b.x = px + b.vx * moved;
    b.y = py + b.vy * moved;
    const bool face = best.kind == hit_kind::wall || best.feature < detail::corner_x0y0;
    if (face) {
      if (best.nx != 0.0)
        b.x = best.plane;
      else
        b.y = best.plane;
    }
    check_pass(b, py, b.y, b.vy);
    ++hits;
    respond(b, best, tau, sigma);
    tau = tau * (1.0 - best.t);
    if (hits >= r_.hits_per_step) { // the K limit (rules 11.8): it stops for the rest of the step
      ++s_.k_limit_count;
      note(change::k_limit, b.id);
      return;
    }
  }
}

// rules 11.7.
void stepper::respond(ball &b, const candidate &c, double tau, double sigma) {
  hit_event h;
  h.tick = s_.tick;
  h.ball = b.id;
  h.kind = c.kind;
  h.id = static_cast<std::uint8_t>(c.id);
  h.x = b.x;
  h.y = b.y;
  switch (c.kind) {
  case hit_kind::wall: {
    reflect(b.vx, b.vy, c.nx, c.ny);
    if (b.unstick_left == 0 && c.id <= 2) { // the unstick turn (rules 15, A22)
      const internal::vec3 v =
          internal::turn_ccw(internal::v2(b.vx, b.vy), r_.unstick_cos, r_.unstick_sin);
      b.vx = v.x;
      b.vy = v.y;
      b.unstick_left = r_.unstick_ticks;
    }
    detail::apply_speed_rules(r_, b, false);
    out_.hits.push_back(h);
    return;
  }
  case hit_kind::steel:
    reflect(b.vx, b.vy, c.nx, c.ny);
    detail::apply_speed_rules(r_, b, true); // a brick hit for the gain (A11), never damaged
    out_.hits.push_back(h);
    return;
  case hit_kind::brick: {
    reflect(b.vx, b.vy, c.nx, c.ny);
    const std::uint8_t before = s_.cells[c.id];
    const std::uint8_t after = cell_after_hit(before);
    s_.cells[c.id] = after;
    detail::apply_speed_rules(r_, b, true);
    b.unstick_left = r_.unstick_ticks;
    std::uint32_t points = 0;
    if (after == 0)
      break_brick(b, before, points);
    out_.hits.push_back(h);
    brick_event e;
    e.tick = s_.tick;
    e.ball = b.id;
    e.cell = static_cast<std::uint8_t>(c.id);
    e.before = before;
    e.after = after;
    e.points = points;
    out_.bricks.push_back(e);
    if (after == 0 && before == static_cast<std::uint8_t>(cell::split))
      for (int turn = 0; turn < 2; ++turn) {
        if (s_.ball_count >= cap())
          break; // past the cap a spawn is dropped and takes no id (rules 14.3)
        ball &nb = s_.balls[s_.ball_count];
        nb = ball{};
        nb.id = s_.next_ball_id++;
        nb.toucher = b.toucher;
        nb.mask = b.mask;
        nb.speed = b.speed;
        nb.unstick_left = r_.unstick_ticks;
        const detail::box bx = detail::cell_box(r_, c.id);
        nb.x = (bx.x0 + bx.x1) / 2.0;
        nb.y = (bx.y0 + bx.y1) / 2.0;
        const internal::vec3 v = internal::v2(b.vx, b.vy);
        const internal::vec3 w = turn == 0 ? internal::turn_ccw(v, r_.split_cos, r_.split_sin)
                                           : internal::turn_cw(v, r_.split_cos, r_.split_sin);
        nb.vx = w.x;
        nb.vy = w.y;
        detail::apply_speed_rules(r_, nb, false);
        ++s_.ball_count;
        out_.spawns.push_back({s_.tick, nb.id, b.id, static_cast<std::uint8_t>(c.id)});
      }
    return;
  }
  case hit_kind::paddle: {
    const int q = c.id;
    const int k = c.slot;
    const double hw = detail::half_width(r_, k);
    const double x_hit = pad_x0_[k] + pad_vp_[k] * (sigma + tau * c.t);
    const double u = clampd((b.x - x_hit) / (hw + r_.ball_r), -1.0, 1.0);
    detail::bounce_velocity(r_, u, pad_vp_[k], b.speed, b.vx, b.vy);
    detail::apply_speed_rules(r_, b, false);
    b.unstick_left = r_.unstick_ticks;
    b.toucher = static_cast<std::uint8_t>(q);
    if (is_player(q))
      b.mask = static_cast<std::uint8_t>(b.mask | seat_bit(q)); // a bot's touch adds nothing
    seat &t = seat_of(q);
    ++t.returns;
    const bool save = k == 0 && b.passed_upper != 0;
    if (save) {
      ++t.saves;
      add_score(r_.points_save);
    }
    b.passed_upper = 0;
    out_.hits.push_back(h);
    out_.paddles.push_back({s_.tick, b.id, static_cast<std::uint8_t>(q), save});
    return;
  }
  }
}

// A broken brick (rules 14.2-14.4, 14.9): points times the pass bonus, the set restarting from the
// last toucher; the toucher's statistics; the charge; the extra-life check.
void stepper::break_brick(ball &b, std::uint8_t before, std::uint32_t &points) {
  const std::uint32_t base =
      before == static_cast<std::uint8_t>(cell::split)
          ? r_.points_split
          : r_.points_per_hit * static_cast<std::uint32_t>(cell_start_hits(before));
  const int bonus = popcount4(b.mask);
  points = base * static_cast<std::uint32_t>(bonus > 1 ? bonus : 1);
  b.mask = is_player(b.toucher) ? seat_bit(b.toucher) : 0;
  if (valid_seat(b.toucher))
    ++s_.seats[b.toucher - 1].bricks;
  if (++s_.charge_progress >= r_.charge_every) {
    s_.charge_progress = 0;
    s_.charge = 1;
  }
  add_score(points);
}

// rules 14.5: the score saturates; each extra-life threshold crossed gives a life below lives_max.
void stepper::add_score(std::uint64_t points) {
  s_.score = s_.score > kU64Max - points ? kU64Max : s_.score + points;
  if (s_.score < s_.next_life_at)
    return;
  const std::uint64_t every = r_.extra_life_every > 0 ? r_.extra_life_every : 1;
  const std::uint64_t crossed = (s_.score - s_.next_life_at) / every + 1;
  if (crossed > (kU64Max - s_.next_life_at) / every)
    s_.next_life_at = kU64Max;
  else
    s_.next_life_at += crossed * every;
  for (std::uint64_t i = 0; i < crossed && s_.lives < r_.lives_max; ++i) {
    ++s_.lives;
    note(change::extra_life, s_.lives);
  }
}

void stepper::remove_ball(int idx) {
  const int n = nballs();
  if (idx < 0 || idx >= n)
    return;
  for (int i = idx; i + 1 < n; ++i)
    s_.balls[i] = s_.balls[i + 1];
  s_.balls[n - 1] = ball{};
  s_.ball_count = static_cast<std::uint8_t>(n - 1);
}

void stepper::remove_all_balls() {
  for (int i = 0; i < kMaxBalls; ++i)
    s_.balls[i] = ball{};
  s_.ball_count = 0;
  for (int q = 1; q <= kSeats; ++q)
    s_.seats[q - 1].autolaunch_left = 0;
}

// Step P (rules 8.3): apply at a safe point, no ball in flight below the band's top, or when the
// timer has run out; else the timer runs down.
void stepper::relayout_check() {
  if (!s_.relayout_pending)
    return;
  bool in_band = false;
  for (int i = 0; i < nballs(); ++i)
    if (s_.balls[i].held_by == 0 && s_.balls[i].y < r_.lane_band_top)
      in_band = true;
  if (!in_band || s_.relayout_left == 0)
    apply_relayout();
  else
    --s_.relayout_left;
}

// The occupied seats by rank, highest number at the bottom; moved paddles keep their x, clamped to
// their new width; a fresh seat starts at the centre; held balls move with their paddle, and a
// seat that loses its lane loses them (not a loss) (rules 8.1, 8.3, A24).
void stepper::apply_relayout() {
  std::uint8_t lanes[kLanes] = {};
  int n = 0;
  for (int q = kSeats; q >= 1 && n < kLanes; --q)
    if (s_.seats[q - 1].mode != seat_mode::empty)
      lanes[n++] = static_cast<std::uint8_t>(q);
  std::uint32_t layout = 0;
  for (int k = 0; k < kLanes; ++k) {
    s_.lane_seat[k] = lanes[k];
    layout |= static_cast<std::uint32_t>(lanes[k]) << (4 * k);
  }
  for (int q = 1; q <= kSeats; ++q) {
    seat &t = seat_of(q);
    const int k = lane_of(s_, q);
    if (k < 0) {
      t.fresh = false;
      for (int i = nballs() - 1; i >= 0; --i)
        if (s_.balls[i].held_by == q)
          remove_ball(i);
      t.autolaunch_left = 0;
      continue;
    }
    const double hw = detail::half_width(r_, k);
    if (t.fresh) {
      t.x = r_.field_w / 2.0;
      t.fresh = false;
    }
    t.x = clampd(t.x, hw, r_.field_w - hw);
    place_held(q);
  }
  s_.relayout_pending = false;
  s_.relayout_left = 0;
  note(change::relaid, layout);
}

// rules 9.1: any pending re-layout first; every ball removed; serve_balls held on each laid-out
// seat's paddle, seats in ascending order, at the level's speed.
void stepper::serve() {
  if (s_.relayout_pending)
    apply_relayout();
  remove_all_balls();
  std::uint32_t served = 0;
  for (int q = 1; q <= kSeats; ++q) {
    seat &t = seat_of(q);
    const int k = lane_of(s_, q);
    if (k < 0 || t.mode == seat_mode::empty)
      continue;
    int made = 0;
    for (std::uint32_t i = 0; i < r_.serve_balls && i < 2 && s_.ball_count < cap(); ++i) {
      ball &b = s_.balls[s_.ball_count++];
      b = ball{};
      b.id = s_.next_ball_id++;
      b.held_by = static_cast<std::uint8_t>(q);
      b.held_index = static_cast<std::uint8_t>(i);
      b.toucher = static_cast<std::uint8_t>(q);
      b.mask = t.mode == seat_mode::player ? seat_bit(q) : 0;
      b.speed = s_.level_speed;
      b.unstick_left = r_.unstick_ticks;
      ++made;
    }
    if (made > 0) {
      t.autolaunch_left = r_.autolaunch_ticks;
      place_held(q);
      served += static_cast<std::uint32_t>(made);
    }
  }
  note(change::served, served);
}

// rules 14.8: level 1, score 0, the rules' lives, the same seats and holds, then a serve.
void stepper::restart() {
  const level l = level_for(r_, 1);
  for (int i = 0; i < kCells; ++i)
    s_.cells[i] = l.cells[i];
  s_.level = 1;
  s_.level_speed = level_start_speed(r_, 1);
  s_.score = 0;
  s_.lives = r_.lives;
  s_.next_life_at = r_.extra_life_every;
  s_.charge = 0;
  s_.charge_progress = 0;
  s_.rescue_left = 0;
  for (int q = 1; q <= kSeats; ++q) {
    seat &t = seat_of(q);
    t.bricks = 0;
    t.returns = 0;
    t.saves = 0;
  }
  s_.ph = phase::play;
  s_.phase_left = 0;
  s_.pause = pause_mode::running;
  s_.paused_by = 0;
  s_.countdown_left = 0;
  restarted_ = true;
  note(change::restarted, 0);
  serve();
}

// The banner ran out (rules 14.6): the next level's cells and speed, then a serve.
void stepper::next_level() {
  if (s_.level < std::numeric_limits<std::uint32_t>::max())
    ++s_.level;
  const level l = level_for(r_, s_.level);
  for (int i = 0; i < kCells; ++i)
    s_.cells[i] = l.cells[i];
  s_.level_speed = level_start_speed(r_, s_.level);
  s_.ph = phase::play;
  s_.phase_left = 0;
  note(change::next_level, s_.level);
  serve();
}

// Step N (rules 14.6): the level bonus for the player seats, every ball removed, the banner.
void stepper::clear_level() {
  std::uint64_t players = 0;
  for (int q = 1; q <= kSeats; ++q)
    if (s_.seats[q - 1].mode == seat_mode::player)
      ++players;
  add_score(static_cast<std::uint64_t>(r_.points_level_per_player) * players);
  remove_all_balls();
  s_.ph = phase::level_clear;
  s_.phase_left = r_.level_banner_ticks;
  note(change::level_cleared, s_.level);
}

// Step O (rules 14.7).
void stepper::life_check() {
  if (s_.ph != phase::play)
    return;
  int in_flight = 0;
  int held = 0;
  for (int i = 0; i < nballs(); ++i)
    (s_.balls[i].held_by == 0 ? in_flight : held) += 1;
  if (in_flight != 0 || (held != 0 && !(r_.autolaunch_ticks == 0 && lost_ > 0)))
    return;
  if (s_.lives > 0)
    --s_.lives;
  note(change::life_lost, s_.lives);
  if (s_.lives == 0) {
    remove_all_balls();
    s_.ph = phase::game_over;
    s_.phase_left = r_.game_over_ticks;
    note(change::game_over, 0);
    return;
  }
  serve(); // at once, in the same tick (A42)
}

// rules 6, steps A to O.
void stepper::run(const inputs &in) {
  ++s_.tick; // A
  assert(in.tick == s_.tick && "inputs.tick must be the state's tick + 1 (rules A39)");
  for (const control_event &e : in.events) // B
    apply_event(e);
  expire_holds(); // C
  assign_waiting();
  seat_rules();                       // D
  record_inputs(in);                  // E
  if (s_.pause == pause_mode::paused) // F
    return;
  if (restarted_) // a tick that restarts launches and moves nothing (A43)
    return;
  compute_drives();                        // G
  if (s_.pause == pause_mode::countdown) { // H
    if (s_.countdown_left > 0)
      --s_.countdown_left;
    move_paddles();
    if (s_.countdown_left == 0) {
      s_.pause = pause_mode::running;
      s_.paused_by = 0;
      note(change::resumed, 0);
    }
    return;
  }
  if (s_.ph == phase::level_clear) { // I
    move_paddles();
    if (s_.phase_left > 0)
      --s_.phase_left;
    relayout_check();
    if (s_.phase_left == 0)
      next_level();
    return;
  }
  if (s_.ph == phase::game_over) {
    move_paddles();
    if (s_.phase_left > 0)
      --s_.phase_left;
    if (s_.phase_left == 0) {
      bool player = false;
      bool pressed = false;
      for (int q = 1; q <= kSeats; ++q)
        if (s_.seats[q - 1].mode == seat_mode::player) {
          player = true;
          pressed = pressed || s_.seats[q - 1].launch;
        }
      if (pressed || !player) { // A4: with no player the game restarts by itself
        restart();
        return;
      }
    }
    relayout_check();
    return;
  }
  move_paddles();           // J
  launches();               // K
  sweep_all();              // L
  if (s_.rescue_left > 0) { // M
    --s_.rescue_left;
    if (s_.rescue_left == 0)
      note(change::rescue_ended, 0);
  }
  if (!any_breakable()) { // N, then P; a cleared level costs no life (A15)
    clear_level();
    relayout_check();
    return;
  }
  relayout_check(); // P
  life_check();     // O
}

// A2: attract at level 1, every enabled seat a bot, laid out by rank and served.
void stepper::make_initial() {
  for (int q = 1; q <= kSeats; ++q)
    if (seat_enabled(r_, q)) {
      seat &t = seat_of(q);
      t.mode = seat_mode::bot;
      t.fresh = true;
    }
  s_.attract = true;
  mark_relayout();
  restart();
}

bool refuse(std::string *why, const char *reason) {
  if (why)
    *why = reason;
  return false;
}

bool finite_all(std::initializer_list<double> values) {
  for (double v : values)
    if (!std::isfinite(v))
      return false;
  return true;
}

// retime_state's tick count: `left` ticks at from_hz as ticks at to_hz.
std::uint32_t retimed(std::uint32_t left, int from_hz, int to_hz, std::uint32_t most) {
  if (left == 0)
    return 0;
  const auto from = static_cast<std::uint64_t>(from_hz);
  std::uint64_t n =
      (static_cast<std::uint64_t>(left) * static_cast<std::uint64_t>(to_hz) + from / 2) / from;
  if (n < 1)
    n = 1;
  return n < most ? static_cast<std::uint32_t>(n) : most;
}

// The cos and sin pair of a turn: c > 0, s >= 0, of unit length within 1e-12 (rules 2.2).
bool unit_pair(double c, double s) {
  if (!(c > 0.0) || !(s >= 0.0))
    return false;
  const double e = c * c + s * s - 1.0;
  return e <= 1e-12 && e >= -1e-12;
}

} // namespace

bool build_rules(rules &r, std::string *why) {
  r.built = false;
  if (r.hz != 60 && r.hz != 120 && r.hz != 240)
    return refuse(why, "hz: must be 60, 120 or 240");
  if (r.cols != kCols || r.rows != kRows)
    return refuse(why, "cols, rows: must be 12 and 8");
  if (!finite_all({r.field_w,    r.field_h,      r.brick_w,         r.brick_h,     r.grid_top,
                   r.lane_y[0],  r.lane_y[1],    r.lane_y[2],       r.lane_y[3],   r.lane_band_top,
                   r.paddle_w,   r.goalie_scale, r.paddle_h,        r.ball_r,      r.ball_speed,
                   r.ball_min,   r.ball_max,     r.paddle_speed,    r.angle_k,     r.min_vy_share,
                   r.split_cos,  r.split_sin,    r.unstick_cos,     r.unstick_sin, r.english,
                   r.ball_gain,  r.level_gain,   r.level_cap_share, r.bot_gain,    r.bot_aim_min,
                   r.bot_aim_max}))
    return refuse(why, "rules: every number must be finite");
  if (!(r.field_w > 0.0) || !(r.field_h > 0.0))
    return refuse(why, "field: must be positive");
  if (!(r.ball_r > 0.0) || !(2.0 * r.ball_r < r.field_w))
    return refuse(why, "ball_r: must be positive and fit the field");
  if (!(r.brick_w > 0.0) || !(r.brick_h > 0.0) || !(kCols * r.brick_w <= r.field_w))
    return refuse(why, "brick_w, brick_h: must be positive, 12 bricks within the field's width");
  // A split's balls start at the broken cell's centre: at least ball_r from every neighbour's face
  // and from the walls, so none starts inside a box it would then pass through.
  if (!(r.brick_w >= 2.0 * r.ball_r) || !(r.brick_h >= 2.0 * r.ball_r))
    return refuse(why, "brick_w, brick_h: must be at least twice ball_r");
  if (!(r.grid_top <= r.field_h) || !(r.grid_top - kRows * r.brick_h > r.lane_band_top + r.ball_r))
    return refuse(why, "brick_h: the grid's bottom must be above the lane band plus ball_r");
  for (int k = 0; k < kLanes; ++k)
    if (!(r.lane_y[k] > 0.0) || !(r.lane_y[k] <= r.lane_band_top) ||
        (k > 0 && !(r.lane_y[k] > r.lane_y[k - 1])))
      return refuse(why, "lane_y: must rise from the bottom slot, within the lane band");
  if (!(r.paddle_w > 0.0) || !(r.goalie_scale > 0.0) || !(r.paddle_h > 0.0) ||
      !(r.paddle_w * r.goalie_scale < r.field_w) || !(r.paddle_w < r.field_w))
    return refuse(why, "paddle_w, goalie_scale: paddles must be narrower than the field");
  {
    // A held ball sits at the paddle's x, or r either side of it with two, and a paddle's x may be
    // its half-width from a wall: the ball must still be inside the walls' contact planes.
    const double held = r.serve_balls == 2 ? 2.0 * r.ball_r : r.ball_r;
    if (!(0.5 * r.paddle_w * r.goalie_scale >= held) || !(0.5 * r.paddle_w >= held))
      return refuse(why, "paddle_w, goalie_scale, ball_r: a held ball must sit inside the walls");
  }
  if (!(r.ball_min > 0.0) || !(r.ball_min <= r.ball_speed) || !(r.ball_speed <= r.ball_max))
    return refuse(why, "ball_speed: must satisfy 0 < ball_min <= ball_speed <= ball_max");
  if (!(r.paddle_speed > 0.0))
    return refuse(why, "paddle_speed: must be positive");
  if (!(r.angle_k > 0.0))
    return refuse(why, "angle_k: must be positive");
  if (!(r.min_vy_share > 0.0) || !(r.min_vy_share < 1.0))
    return refuse(why, "min_vy_share: must be within (0, 1)");
  if (!unit_pair(r.split_cos, r.split_sin))
    return refuse(why, "split_cos, split_sin: must be a turn's cosine (> 0) and sine (>= 0)");
  if (!unit_pair(r.unstick_cos, r.unstick_sin))
    return refuse(why, "unstick_cos, unstick_sin: must be a turn's cosine (> 0) and sine (>= 0)");
  if (!(r.ball_gain > 0.0) || !(r.level_gain > 0.0) || !(r.level_cap_share > 0.0))
    return refuse(why, "ball_gain, level_gain, level_cap_share: must be positive");
  if (!(r.level_cap_share <= 1.0)) // a level's speed stays within ball_max
    return refuse(why, "level_cap_share: must be at most 1");
  if (!(r.bot_gain > 0.0) || !(r.bot_aim_min >= 0.0) || !(r.bot_aim_min <= r.bot_aim_max))
    return refuse(why, "bot_gain, bot_aim_min, bot_aim_max: must be positive and ordered");
  if (r.hits_per_step < 1 || r.ball_gain_every < 1 || r.charge_every < 1 || r.extra_life_every < 1)
    return refuse(why, "hits_per_step, ball_gain_every, charge_every, extra_life_every: >= 1");
  if (r.serve_balls != 1 && r.serve_balls != 2)
    return refuse(why, "serve_balls: must be 1 or 2");
  if (r.max_balls < 1 || r.max_balls > static_cast<std::uint32_t>(kMaxBalls))
    return refuse(why, "max_balls: must be 1 to 8");
  if (r.lives < 1 || r.lives > r.lives_max)
    return refuse(why, "lives: must be at least 1 and at most lives_max");
  if (r.seats < 1 || r.seats > static_cast<std::uint32_t>(kSeats))
    return refuse(why, "seats: must be 1 to 4");
  for (int bit = 0; bit < 8; ++bit)
    if (((r.bots >> bit) & 1) != 0 && !seat_enabled(r, bit + 1))
      return refuse(why, "bots: every bots: seat must be an enabled seat");
  for (const level &l : r.hand_levels) {
    bool breakable = false;
    for (int i = 0; i < kCells; ++i) {
      if (l.cells[i] >= kCellCodes)
        return refuse(why, "levels: a hand-made level holds a cell code past 8");
      breakable = breakable || cell_breakable(l.cells[i]);
    }
    if (!breakable)
      return refuse(why, "levels: a hand-made level holds no breakable brick");
  }

  struct timing {
    double seconds;
    bool zero_ok;
    std::uint32_t *ticks;
    const char *reason;
  };
  std::uint32_t t[9] = {};
  const timing timings[] = {
      {r.autolaunch_s, true, &t[0], "autolaunch_s: must be 0 or a positive time within 32 bits"},
      {r.hold_s, false, &t[1], "hold_s: must be a non-negative time within 32 bits of ticks"},
      {r.stall_s, false, &t[2], "stall_s: must be a non-negative time within 32 bits of ticks"},
      {r.unstick_s, false, &t[3], "unstick_s: must be a non-negative time within 32 bits"},
      {r.countdown_s, false, &t[4], "countdown_s: must be a non-negative time within 32 bits"},
      {r.level_banner_s, false, &t[5], "level_banner_s: must be a non-negative time"},
      {r.game_over_s, false, &t[6], "game_over_s: must be a non-negative time"},
      {r.rescue_s, false, &t[7], "rescue_s: must be a non-negative time"},
      {r.relayout_max_s, false, &t[8], "relayout_max_s: must be a non-negative time"}};
  for (const timing &g : timings)
    if (!detail::seconds_to_ticks(g.seconds, r.hz, g.zero_ok, *g.ticks))
      return refuse(why, g.reason);

  r.dt = 1.0 / r.hz;
  r.grid_x0 = r.field_w / 2.0 - kCols * r.brick_w / 2.0;
  r.grid_bottom = r.grid_top - kRows * r.brick_h;
  r.autolaunch_ticks = t[0];
  r.hold_ticks = t[1];
  r.stall_ticks = t[2];
  r.unstick_ticks = t[3];
  r.countdown_ticks = t[4];
  r.level_banner_ticks = t[5];
  r.game_over_ticks = t[6];
  r.rescue_ticks = t[7];
  r.relayout_max_ticks = t[8];
  r.built = true;
  return true;
}

state initial_state(const rules &r, std::uint64_t tick) {
  state s;
  s.tick = tick;
  events discarded;
  stepper(r, s, discarded).make_initial();
  return s;
}

void retime_state(const rules &from, const rules &to, state &s, std::uint64_t tick) {
  if (!from.built || !to.built)
    return;
  const auto left = [&](std::uint32_t n, std::uint32_t most) {
    return retimed(n, from.hz, to.hz, most);
  };
  for (int q = 1; q <= kSeats; ++q) {
    seat &t = s.seats[q - 1];
    if (t.mode == seat_mode::held) {
      const std::uint64_t held = t.hold_until > s.tick ? t.hold_until - s.tick : 0;
      const std::uint32_t kept =
          held < from.hold_ticks ? static_cast<std::uint32_t>(held) : from.hold_ticks;
      const std::uint32_t n = left(kept, to.hold_ticks);
      t.hold_until = tick > kU64Max - n ? kU64Max : tick + n;
    }
    if (t.stamp > tick)
      t.stamp = tick;
    t.autolaunch_left = left(t.autolaunch_left, to.autolaunch_ticks);
  }
  for (int i = 0; i < kMaxBalls; ++i)
    s.balls[i].unstick_left = left(s.balls[i].unstick_left, to.unstick_ticks);
  s.phase_left =
      left(s.phase_left, s.ph == phase::game_over ? to.game_over_ticks : to.level_banner_ticks);
  s.countdown_left = left(s.countdown_left, to.countdown_ticks);
  s.rescue_left = left(s.rescue_left, to.rescue_ticks);
  s.relayout_left = left(s.relayout_left, to.relayout_max_ticks);
  for (log_entry &e : s.log)
    if (e.tick > tick)
      e.tick = tick;
  s.tick = tick;
}

// max(prev, min(prev * level_gain, level_cap_share * ball_max)) from ball_speed, by repeated
// multiplication; once a level's speed equals the last, every later one does.
double level_start_speed(const rules &r, std::uint32_t level_index) {
  const double cap = r.level_cap_share * r.ball_max;
  double v = r.ball_speed;
  for (std::uint32_t n = 2; n <= level_index && n != 0; ++n) {
    double next = v * r.level_gain;
    if (next > cap)
      next = cap;
    if (!(next > v))
      break;
    v = next;
  }
  return v;
}

void step(const rules &r, state &s, const inputs &in, events &out) {
  if (!r.built)
    return;
  stepper(r, s, out).run(in);
}

namespace detail {

bool seconds_to_ticks(double seconds, int hz, bool zero_ok, std::uint32_t &ticks) {
  if (hz <= 0 || !std::isfinite(seconds) || seconds < 0.0)
    return false;
  if (seconds == 0.0) {
    ticks = zero_ok ? 0u : 1u;
    return true;
  }
  const double x = seconds * hz;
  if (!(x < 4294967295.5))
    return false;
  const long long n = std::llround(x);
  ticks = n < 1 ? 1u : static_cast<std::uint32_t>(n);
  return true;
}

contact sweep_box(double px, double py, double wx, double wy, const box &b, double r,
                  std::uint8_t rounded) {
  contact best;
  const auto take = [&best](double t, double nx, double ny, std::uint8_t f) {
    if (best.hit && !(t < best.t))
      return; // equal t: the earlier feature in the order stays
    best.hit = true;
    best.t = t;
    best.nx = nx;
    best.ny = ny;
    best.feature = f;
  };
  // A face slab: approach (w . n < 0), the start on or outside its plane, t in [0, 1], and the
  // crossing within the box's own extent along the other axis.
  if (wy > 0.0) { // bottom, n (0, -1)
    const double c = b.y0 - r;
    if (py <= c) {
      const double t = (c - py) / wy;
      const double x = px + wx * t;
      if (t >= 0.0 && t <= 1.0 && x >= b.x0 && x <= b.x1)
        take(t, 0.0, -1.0, face_bottom);
    }
  }
  if (wy < 0.0) { // top, n (0, +1)
    const double c = b.y1 + r;
    if (py >= c) {
      const double t = (c - py) / wy;
      const double x = px + wx * t;
      if (t >= 0.0 && t <= 1.0 && x >= b.x0 && x <= b.x1)
        take(t, 0.0, 1.0, face_top);
    }
  }
  if (wx > 0.0) { // left, n (-1, 0)
    const double c = b.x0 - r;
    if (px <= c) {
      const double t = (c - px) / wx;
      const double y = py + wy * t;
      if (t >= 0.0 && t <= 1.0 && y >= b.y0 && y <= b.y1)
        take(t, -1.0, 0.0, face_left);
    }
  }
  if (wx < 0.0) { // right, n (+1, 0)
    const double c = b.x1 + r;
    if (px >= c) {
      const double t = (c - px) / wx;
      const double y = py + wy * t;
      if (t >= 0.0 && t <= 1.0 && y >= b.y0 && y <= b.y1)
        take(t, 1.0, 0.0, face_right);
    }
  }
  // The rounded corners' circles: from outside or touching, approaching, a real crossing.
  const double kx[4] = {b.x0, b.x1, b.x0, b.x1};
  const double ky[4] = {b.y0, b.y0, b.y1, b.y1};
  const double a = wx * wx + wy * wy;
  for (int i = 0; i < 4; ++i) {
    if (((rounded >> i) & 1) == 0)
      continue;
    const double fx = px - kx[i];
    const double fy = py - ky[i];
    const double bb = fx * wx + fy * wy;
    const double cc = fx * fx + fy * fy - r * r;
    if (!(a > 0.0) || !(cc >= 0.0) || !(bb < 0.0))
      continue;
    const double disc = bb * bb - a * cc;
    if (!(disc > 0.0))
      continue;
    const double t = (-bb - std::sqrt(disc)) / a;
    if (!(t >= 0.0 && t <= 1.0))
      continue;
    const double nx = (px + wx * t - kx[i]) / r;
    const double ny = (py + wy * t - ky[i]) / r;
    take(t, nx, ny, static_cast<std::uint8_t>(corner_x0y0 + i));
  }
  return best;
}

box cell_box(const rules &r, int cell_index) {
  box b;
  if (cell_index < 0 || cell_index >= kCells)
    return b;
  const int row = cell_index / kCols;
  const int col = cell_index % kCols;
  b.x0 = r.grid_x0 + col * r.brick_w;
  b.x1 = r.grid_x0 + (col + 1) * r.brick_w;
  b.y0 = r.grid_top - (row + 1) * r.brick_h;
  b.y1 = r.grid_top - row * r.brick_h;
  return b;
}

box paddle_box(const rules &r, int slot, double x) {
  box b;
  if (slot < 0 || slot >= kLanes)
    return b;
  const double hw = half_width(r, slot);
  b.x0 = x - hw;
  b.x1 = x + hw;
  b.y0 = r.lane_y[slot] - r.paddle_h;
  b.y1 = r.lane_y[slot];
  return b;
}

double half_width(const rules &r, int slot) {
  return slot == 0 ? r.paddle_w * r.goalie_scale / 2.0 : r.paddle_w / 2.0;
}

std::uint8_t rounded_corners(const state &s, int cell_index) {
  if (cell_index < 0 || cell_index >= kCells)
    return 0;
  const int row = cell_index / kCols;
  const int col = cell_index % kCols;
  const auto empty = [&s](int rr, int cc) {
    if (rr < 0 || rr >= kRows || cc < 0 || cc >= kCols)
      return true; // off the grid
    return s.cells[rr * kCols + cc] == 0;
  };
  const bool left = empty(row, col - 1);
  const bool right = empty(row, col + 1);
  const bool below = empty(row + 1, col); // row 0 is the top
  const bool above = empty(row - 1, col);
  std::uint8_t bits = 0;
  if (left && below)
    bits |= 1; // (x0, y0)
  if (right && below)
    bits |= 2; // (x1, y0)
  if (left && above)
    bits |= 4; // (x0, y1)
  if (right && above)
    bits |= 8; // (x1, y1)
  return bits;
}

void apply_speed_rules(const rules &r, ball &b, bool brick_hit) {
  if (brick_hit) {
    ++b.brick_hits;
    if (r.ball_gain_every > 0 && b.brick_hits % r.ball_gain_every == 0)
      b.speed = b.speed * r.ball_gain;
  }
  b.speed = clampd(b.speed, r.ball_min, r.ball_max);
  const double s = b.speed;
  const double len = std::sqrt(b.vx * b.vx + b.vy * b.vy);
  if (len > 0.0 && std::isfinite(len)) {
    const double f = s / len;
    b.vx = b.vx * f;
    b.vy = b.vy * f;
  } else { // no direction left: straight up
    b.vx = 0.0;
    b.vy = s;
  }
  const double share = r.min_vy_share * s;
  if (std::fabs(b.vy) < share) { // the shallow limit, sign(0) = +1
    b.vy = b.vy < 0.0 ? -share : share;
    const double ax = std::sqrt(s * s - share * share);
    b.vx = b.vx < 0.0 ? -ax : ax;
  }
}

void bounce_velocity(const rules &r, double u, double paddle_vx, double speed, double &vx,
                     double &vy) {
  internal::vec3 d = internal::normalized(internal::v2(u * r.angle_k, 1.0));
  if (speed > 0.0) { // english
    d.x = d.x + r.english * paddle_vx / speed;
    d = internal::normalized(d);
  }
  const double m = r.min_vy_share;
  if (std::fabs(d.y) < m) {
    d.y = d.y < 0.0 ? -m : m;
    const double ax = std::sqrt(1.0 - m * m);
    d.x = d.x < 0.0 ? -ax : ax;
  }
  vx = speed * d.x;
  vy = speed * d.y;
}

bool bot_intercept(const rules &r, const state &s, int slot, double &target) {
  target = 0.0;
  if (slot < 0 || slot >= kLanes)
    return false;
  const double line = r.lane_y[slot] + r.ball_r;
  const int n = s.ball_count < kMaxBalls ? s.ball_count : kMaxBalls;
  int best = -1;
  double best_t = 0.0;
  for (int i = 0; i < n; ++i) {
    const ball &b = s.balls[i];
    if (b.held_by != 0 || !(b.vy < 0.0) || !(b.y > line))
      continue;
    const double t = (b.y - line) / -b.vy;
    if (best < 0 || t < best_t) { // balls are in id order: ties keep the lower id
      best = i;
      best_t = t;
    }
  }
  if (best < 0)
    return false;
  const ball &b = s.balls[best];
  double x = b.x + b.vx * best_t;
  if (!std::isfinite(x))
    x = b.x;
  const double w = r.field_w - 2.0 * r.ball_r;
  double m = std::fmod(x - r.ball_r, 2.0 * w); // the side walls folded in
  if (m < 0.0)
    m += 2.0 * w;
  if (m > w)
    m = 2.0 * w - m;
  target = r.ball_r + m;
  return true;
}

double bot_aim(const rules &r, const state &s, int slot, double target) {
  if (slot < 0 || slot >= kLanes)
    return 0.0;
  int best_c = -1;
  int best_n = 0;
  double best_d = 0.0;
  for (int c = 0; c < kCols; ++c) {
    int n = 0;
    for (int row = 0; row < kRows; ++row)
      if (cell_breakable(s.cells[row * kCols + c]))
        ++n;
    if (n == 0)
      continue;
    const box bx = cell_box(r, c);
    const double d = std::fabs((bx.x0 + bx.x1) / 2.0 - target);
    if (best_c < 0 || n > best_n || (n == best_n && d < best_d)) {
      best_c = c;
      best_n = n;
      best_d = d;
    }
  }
  if (best_c < 0)
    return 0.0;
  int lowest = 0;
  for (int row = 0; row < kRows; ++row)
    if (cell_breakable(s.cells[row * kCols + best_c]))
      lowest = row;
  const box bx = cell_box(r, lowest * kCols + best_c);
  const double dx = (bx.x0 + bx.x1) / 2.0 - target;
  const double dy = bx.y0 - (r.lane_y[slot] + r.ball_r);
  double mag = std::fabs(dx / (dy * r.angle_k));
  if (!(mag >= r.bot_aim_min))
    mag = r.bot_aim_min;
  if (mag > r.bot_aim_max)
    mag = r.bot_aim_max;
  return dx < 0.0 ? -mag : mag;
}

bot_input bot_drive(const rules &r, const state &s, int seat_number) {
  bot_input out;
  if (!valid_seat(seat_number))
    return out;
  const int slot = lane_of(s, seat_number);
  if (slot < 0)
    return out;
  const double hw = half_width(r, slot);
  const double x = s.seats[seat_number - 1].x;
  double target = 0.0;
  if (bot_intercept(r, s, slot, target)) {
    const double u = bot_aim(r, s, slot, target);
    const double px = clampd(target - u * (hw + r.ball_r), hw, r.field_w - hw);
    const double axis = clampd((px - x) * r.bot_gain, -1.0, 1.0);
    out.axis64 = static_cast<std::int8_t>(std::lround(axis * 64.0));
  }
  if (slot == 0 && s.charge >= 1 && s.rescue_left == 0) { // the goalie's rescue press
    const int n = s.ball_count < kMaxBalls ? s.ball_count : kMaxBalls;
    bool holds = false;
    bool falling = false;
    for (int i = 0; i < n; ++i) {
      const ball &b = s.balls[i];
      if (b.held_by == seat_number)
        holds = true;
      if (b.held_by == 0 && b.vy < 0.0 && b.y < r.lane_y[0])
        falling = true;
    }
    out.launch = !holds && falling;
  }
  return out;
}

} // namespace detail

} // namespace cvc::ariadne::arena

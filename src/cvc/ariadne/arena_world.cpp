/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cvc/ariadne/arena_world.h>
#include <cvc/ariadne/avatar_sim.h> // avatar_intent
#include <limits>
#include <utility>

namespace cvc::ariadne {

namespace {

using event_kind = arena::control_event::kind;

bool refuse(std::string *why, std::string reason) {
  if (why)
    *why = std::move(reason);
  return false;
}

std::string joined(const std::vector<std::string> &names) {
  std::string out;
  for (const std::string &n : names) {
    if (!out.empty())
      out += ", ";
    out += n;
  }
  return out;
}

bool holds(const std::vector<std::string> &names, const std::string &name) {
  return std::find(names.begin(), names.end(), name) != names.end();
}

// Whether NOW is still LEFT, what somebody proposed before they went. An intent's stamp is written
// last (write_intent), so until it changes the rest may be half of the next one; an untimed intent
// has only itself to go by.
bool still_left(const arena_world::proposal &left, const arena_world::proposal &now) {
  return left.stamp != 0 ? left.stamp == now.stamp : left == now;
}

// Whether one of EVENTS (each with a `pid`) is PID's.
template <class Events> bool any_of_pid(const Events &events, const arena::pid_text &pid) {
  return std::any_of(events.begin(), events.end(),
                     [&](const auto &e) { return arena::pid_equal(e.pid, pid); });
}

} // namespace

arena_request parse_arena_request(std::string_view text) {
  constexpr std::size_t kDigits = 20, kWord = 16; // a 64-bit number's most digits
  const std::size_t colon = text.substr(0, kDigits + 1).find(':');
  if (colon == std::string_view::npos || colon == 0 || text.front() == '0')
    return {};
  const std::string_view word = text.substr(colon + 1);
  if (word.empty() || word.size() > kWord)
    return {};
  constexpr std::uint64_t most = std::numeric_limits<std::uint64_t>::max();
  std::uint64_t seq = 0;
  for (const char ch : text.substr(0, colon)) {
    if (ch < '0' || ch > '9')
      return {};
    const auto digit = static_cast<std::uint64_t>(ch - '0');
    if (seq > (most - digit) / 10)
      return {};
    seq = seq * 10 + digit;
  }
  return {seq, std::string(word)};
}

std::vector<std::string> arena_world::kernels() { return {"bricks@1"}; }

std::vector<std::string> arena_world::plants() { return {"kinematic"}; }

bool arena_world::rate_runs(double hz) noexcept { return hz == 60.0 || hz == 120.0 || hz == 240.0; }

std::int8_t arena_world::axis64(double steer) noexcept {
  if (!std::isfinite(steer))
    return 0;
  return static_cast<std::int8_t>(std::lround(std::clamp(-64.0 * steer, -64.0, 64.0)));
}

arena_world::proposal arena_world::proposal_of(const avatar_intent &in,
                                               std::uint64_t stamp) noexcept {
  return {stamp, axis64(in.steer), in.jump};
}

std::unique_ptr<arena_world> arena_world::make(options opt, std::string *why) {
  if (!holds(kernels(), opt.kernel)) {
    refuse(why, "no arena kernel '" + opt.kernel + "' (this build runs " + joined(kernels()) + ")");
    return nullptr;
  }
  if (!holds(plants(), opt.plant)) {
    refuse(why, "no arena plant '" + opt.plant + "' (this build runs " + joined(plants()) + ")");
    return nullptr;
  }
  std::unique_ptr<arena_world> w(new arena_world(std::move(opt)));
  if (!arena::build_rules(w->_rules, why))
    return nullptr;
  w->_state = arena::initial_state(w->_rules, 0);
  w->_previous = w->_state;
  return w;
}

arena_world::arena_world(options opt) : _opt(std::move(opt)), _rules(_opt.rules) {}

// ── the clock ───────────────────────────────────────────────────────────────────────────────────

bool arena_world::take_clock(std::uint64_t tick, double fixed_dt, std::string *why) {
  const double hz = fixed_dt > 0.0 ? std::round(1.0 / fixed_dt) : 0.0;
  if (!rate_runs(hz) || std::fabs(fixed_dt - 1.0 / hz) > 1e-12)
    return refuse(why, "an arena runs at 60, 120 or 240 Hz; this clock's tick is " +
                           std::to_string(fixed_dt) + " s");
  if (static_cast<int>(hz) == _rules.hz) {
    if (tick != _state.tick)
      move_to(tick);
    return true;
  }
  arena::rules next = _opt.rules;
  next.hz = static_cast<int>(hz);
  if (!arena::build_rules(next, why))
    return false;
  arena::state s = _state;
  if (_stepped) {
    arena::retime_state(_rules, next, s, tick);
    if (!arena::validate_state(next, s, why))
      return false;
  } else {
    s = arena::initial_state(next, tick); // nothing has run: as if made at this rate
  }
  _rules = std::move(next);
  _state = s;
  clock_moved();
  return true;
}

void arena_world::move_to(std::uint64_t tick) {
  if (_stepped)
    arena::retime_state(_rules, _rules, _state, tick);
  else
    _state = arena::initial_state(_rules, tick);
  clock_moved();
}

// What is counted in the old clock's ticks starts again: whoever is seated has the whole of stall_s
// to propose, and a snapshot nobody took is of a tick that is gone.
void arena_world::clock_moved() {
  _previous = _state;
  _snapshot_due = false;
  for (auto &[pid, p] : _people)
    p.since = _state.tick;
}

// ── the room ────────────────────────────────────────────────────────────────────────────────────

int arena_world::find_seat(const arena::pid_text &pid, arena::seat_mode mode) const {
  for (int n = 1; n <= arena::kSeats; ++n)
    if (_state.seats[n - 1].mode == mode && arena::pid_equal(_state.seats[n - 1].pid, pid))
      return n;
  return 0;
}

int arena_world::seat_of(const std::string &pid) const {
  arena::pid_text id;
  if (!arena::make_pid(pid, id))
    return 0;
  const int n = find_seat(id, arena::seat_mode::player);
  return n != 0 ? n : find_seat(id, arena::seat_mode::held);
}

bool arena_world::on_waiting_list(const arena::pid_text &pid) const {
  for (int i = 0; i < _state.waiting_count; ++i)
    if (arena::pid_equal(_state.waiting[i], pid))
      return true;
  return false;
}

bool arena_world::queued(const arena::pid_text &pid) const { return any_of_pid(_waiting, pid); }

// Whether the kernel will have `pid` as a player, or on its list, once the events that wait are
// applied (a seat held for it does not count).
bool arena_world::will_count(const arena::pid_text &pid) const {
  bool in = find_seat(pid, arena::seat_mode::player) != 0 || on_waiting_list(pid);
  for (const waiting_event &e : _waiting) {
    if (!arena::pid_equal(e.pid, pid))
      continue;
    if (e.kind == event_kind::join)
      in = true;
    else if (e.kind == event_kind::watch || e.kind == event_kind::leave ||
             e.kind == event_kind::stall)
      in = false;
  }
  return in;
}

// Drop the last event waiting for `pid`, if it is a `kind` nobody asked for: a join, when they went
// again before it was applied; a leave, when they are back. So however often somebody comes and
// goes between two ticks, no more than one of each of theirs waits.
void arena_world::drop_last(event_kind kind, const arena::pid_text &pid) {
  for (std::size_t i = _waiting.size(); i-- > 0;)
    if (arena::pid_equal(_waiting[i].pid, pid)) {
      if (_waiting[i].kind == kind && _waiting[i].seq == 0)
        _waiting.erase(_waiting.begin() + static_cast<std::ptrdiff_t>(i));
      return;
    }
}

void arena_world::queue(event_kind kind, const person &p, std::uint64_t seq) {
  _waiting.push_back({kind, p.id, seq});
}

void arena_world::serve_seat_request(person &p, const arena_request &ask) {
  p.seat = ask;
  const bool play = ask.word == "play", watch = ask.word == "watch";
  if (play || watch) {
    p.stalled = p.waits = false;
    p.plays = play;
  }
  if (p.fits && (play || watch))
    queue(play ? event_kind::join : event_kind::watch, p, ask.seq);
  else // no such request, or no room in the kernel for its name
    p.answer = std::to_string(ask.seq) + (watch ? ":watch" : ":refused");
}

void arena_world::attend(const std::vector<attendee> &here, std::vector<std::string> *stalled) {
  using arena::seat_mode;
  const std::uint64_t now = _state.tick;

  // Who left. Only somebody the kernel knows, or is about to, needs an event. Somebody who waited
  // for a seat still wants one when they are back.
  for (auto &[pid, p] : _people) {
    if (!p.present || std::any_of(here.begin(), here.end(),
                                  [&id = pid](const attendee &a) { return a.pid == id; }))
      continue;
    p.present = p.seated = p.stalled = false;
    if (!p.fits)
      continue;
    if (find_seat(p.id, seat_mode::player) != 0)
      p.waits = false;
    drop_last(event_kind::join, p.id);
    if (will_count(p.id))
      queue(event_kind::leave, p);
  }

  for (const attendee &a : here) {
    const auto [it, fresh] = _people.try_emplace(a.pid);
    person &p = it->second;
    if (fresh)
      p.fits = arena::make_pid(a.pid, p.id);
    const bool arrived = !p.present;
    const bool proposes = !arrived && !(a.proposed == p.proposed);
    if (arrived) { // what their leaves hold, they wrote before they went
      p.pause = a.pause;
      p.left_behind = !fresh;
    } else if (!still_left(p.proposed, a.proposed)) {
      p.left_behind = false;
    }
    if (arrived || proposes)
      p.since = now;
    p.present = true;
    p.proposed = a.proposed;

    const int plays = p.fits ? find_seat(p.id, seat_mode::player) : 0;
    const bool kept = plays != 0 || (p.fits && find_seat(p.id, seat_mode::held) != 0);
    // Back before the kernel heard that they went: it need not hear, and their place on its list
    // stands. A player's leave does go to it, as that drops the input they left in force.
    if (arrived && !fresh && plays == 0 && p.plays)
      drop_last(event_kind::leave, p.id);
    const bool pending = p.fits && queued(p.id);
    if (fresh) // forgotten since, but not by the kernel; or it is about to
      p.plays = kept && std::none_of(_waiting.begin(), _waiting.end(), [&p](const auto &e) {
                  return e.kind == event_kind::watch && arena::pid_equal(e.pid, p.id);
                });
    if (plays != 0 && !p.seated)
      p.since = now;
    p.seated = plays != 0;
    if (p.seated)
      p.waits = false;

    // Back in the room, or proposing again after a stall: the seat, if the kernel still has it (or
    // is still to hear that they went).
    bool joins = arrived && p.plays && kept && !will_count(p.id);
    if (p.stalled && proposes) {
      p.stalled = false;
      joins = joins || kept;
    }

    // Their requests, one at a time: the next waits until the kernel has had the last.
    if (!pending) {
      if (a.seat.seq != 0 && a.seat != p.seat) {
        if (joins && a.seat.word != "play" && a.seat.word != "watch")
          queue(event_kind::join, p); // a request nobody serves does not cost them the seat
        joins = false;
        serve_seat_request(p, a.seat);
        p.since = now;
      }
      if (a.pause.seq != 0 && a.pause != p.pause) {
        p.pause = a.pause;
        p.since = now;
        if (joins)
          queue(event_kind::join, p); // only a player's pause counts: the seat first
        joins = false;
        if (p.fits && (a.pause.word == "on" || a.pause.word == "off"))
          queue(a.pause.word == "on" ? event_kind::pause : event_kind::resume, p);
      }
    }
    if (joins)
      queue(event_kind::join, p);

    if (_opt.stalls && p.seated && !p.stalled && !queued(p.id) &&
        now - p.since >= _rules.stall_ticks) {
      queue(event_kind::stall, p);
      p.stalled = p.left_behind = true;
      if (stalled)
        stalled->push_back(a.pid);
    }
  }

  // Whoever the kernel's list had no room for, while it has some.
  int room = arena::kMaxWaiting - _state.waiting_count;
  for (auto &[pid, p] : _people) {
    if (room <= 0)
      break;
    if (!p.present || !p.waits || on_waiting_list(p.id) || queued(p.id))
      continue;
    queue(event_kind::join, p);
    --room;
  }
}

bool arena_world::leftover(const std::string &pid, const proposal &now) const {
  const auto it = _people.find(pid);
  if (it == _people.end())
    return false;
  const person &p = it->second;
  return !p.present || (p.left_behind && still_left(p.proposed, now));
}

std::vector<std::string> arena_world::departed() const {
  std::vector<std::string> out;
  for (const auto &[pid, p] : _people)
    if (!p.present)
      out.push_back(pid);
  return out;
}

void arena_world::forget(const std::string &pid) {
  const auto it = _people.find(pid);
  if (it != _people.end() && !it->second.present)
    _people.erase(it);
}

// ── the step ────────────────────────────────────────────────────────────────────────────────────

void arena_world::step(std::uint64_t tick, const input_fn &in_force) {
  if (_state.tick + 1 != tick)
    move_to(tick - 1);
  _in.tick = tick;
  _in.players.clear();
  _in.events.clear();
  // At most the log's length at a tick. And a seat given up goes to whoever waits: the kernel
  // serves its list after the events, so a join behind the watch that frees it would go before them
  // all. That join is put off to the next tick, with whatever its participant did after it, and
  // nothing else is: a seat held until this very tick is still taken back, and who has gone is off
  // the list before it is served.
  std::vector<waiting_event> taken;
  std::vector<waiting_event> put_off;
  std::vector<waiting_event> by_list; // joins that somebody's place on the list serves
  const auto goes = [this](const arena::pid_text &pid, std::size_t from) {
    return std::any_of(_waiting.begin() + static_cast<std::ptrdiff_t>(from), _waiting.end(),
                       [&pid](const waiting_event &e) {
                         return (e.kind == event_kind::leave || e.kind == event_kind::watch) &&
                                arena::pid_equal(e.pid, pid);
                       });
  };
  bool others_wait = false, freed = false;
  for (int i = 0; i < _state.waiting_count && !_waiting.empty(); ++i)
    others_wait = others_wait || !goes(_state.waiting[i], 0);
  std::size_t left = 0;
  for (std::size_t i = 0; i < _waiting.size(); ++i) {
    const waiting_event e = _waiting[i];
    if (_in.events.size() >= static_cast<std::size_t>(arena::kLogSize) ||
        any_of_pid(put_off, e.pid) ||
        // The list is served after the events: a pause asked with the seat is for the next tick.
        // (One asked before the watch is a watcher's, and does not count.)
        (e.kind != event_kind::leave && any_of_pid(by_list, e.pid))) {
      _waiting[left++] = e;
      continue;
    }
    // Whether the join takes back a seat that is theirs still. (None follows their own watch: who
    // gave up a seat asks again once that is served.)
    const bool returns = find_seat(e.pid, arena::seat_mode::held) != 0 ||
                         find_seat(e.pid, arena::seat_mode::player) != 0;
    if (e.kind == event_kind::join && !returns) {
      if (freed && others_wait) {
        if (on_waiting_list(e.pid) && !any_of_pid(_in.events, e.pid)) {
          taken.push_back(e); // on the list as it is: that serves them at this tick
          by_list.push_back(e);
        } else {
          put_off.push_back(e);
          _waiting[left++] = e;
        }
        continue;
      }
      others_wait = others_wait || !goes(e.pid, i + 1);
    }
    freed = freed || e.kind == event_kind::watch;
    _in.events.push_back({e.kind, e.pid, tick});
    taken.push_back(e);
  }
  _waiting.erase(_waiting.begin() + static_cast<std::ptrdiff_t>(left), _waiting.end());

  // The kernel matches an input to its seat after the events, so an input goes in only for a seat
  // that is still its participant's then: not one they give up at this tick, which another may
  // take; but one held for them that they take back, or a press they still hold would launch again.
  for (int q = 1; q <= arena::kSeats; ++q) {
    const arena::seat &t = _state.seats[q - 1];
    if (t.mode != arena::seat_mode::player && t.mode != arena::seat_mode::held)
      continue;
    bool theirs = t.mode == arena::seat_mode::player;
    for (const arena::control_event &e : _in.events) {
      if (!arena::pid_equal(e.pid, t.pid))
        continue;
      if (e.k == event_kind::watch) { // free at once: what they join after it is another seat
        theirs = false;
        break;
      }
      if (e.k == event_kind::leave || e.k == event_kind::stall)
        theirs = false; // held
      else if (e.k == event_kind::join)
        theirs = true;
    }
    avatar_intent in;
    std::uint64_t stamp = 0;
    if (!theirs || !in_force || !in_force(std::string(arena::pid_view(t.pid)), in, stamp))
      continue;
    _in.players.push_back({static_cast<std::uint8_t>(q), axis64(in.steer), in.jump, stamp});
  }

  _previous = _state;
  if (!_opt.events)
    _events.clear();
  arena::step(_rules, _state, _in, _events);
  _stepped = true;

  // Each request's answer, from the seats as the tick left them: a join the kernel logged as full
  // may have got a seat whose hold ended at this very tick.
  for (const waiting_event &e : taken) {
    if (e.kind != event_kind::join && e.seq == 0)
      continue;
    const auto it = _people.find(std::string(arena::pid_view(e.pid)));
    if (it == _people.end())
      continue; // gone, and forgotten
    person &p = it->second;
    const int seat = seat_of(it->first);
    if (e.kind == event_kind::join)
      p.waits = seat == 0 && p.plays;
    if (e.seq == 0)
      continue;
    p.answer = std::to_string(e.seq);
    if (e.kind == event_kind::watch)
      p.answer += ":watch";
    else
      p.answer += seat != 0 ? ":s" + std::to_string(seat) : std::string(":full");
  }

  const auto period = static_cast<std::uint64_t>(_rules.hz / 30);
  if (_opt.snapshots && tick % period == 0) {
    _snapshot = _state;
    _snapshot_due = true;
  }
}

void arena_world::take_events(arena::events &out) {
  out.clear();
  std::swap(out, _events);
}

// ── what the room reads ─────────────────────────────────────────────────────────────────────────

std::string arena_world::seat_text(int n) const {
  if (n < 1 || n > arena::kSeats)
    return {};
  const arena::seat &t = _state.seats[n - 1];
  switch (t.mode) {
  case arena::seat_mode::player:
    return std::string(arena::pid_view(t.pid));
  case arena::seat_mode::bot:
    return "bot";
  case arena::seat_mode::held:
    return "held:" + std::string(arena::pid_view(t.pid)) + ":" + std::to_string(t.hold_until);
  case arena::seat_mode::empty:
    break;
  }
  return {};
}

std::string arena_world::lanes_text() const {
  std::string out;
  for (const std::uint8_t seat : _state.lane_seat) {
    if (seat == 0)
      break;
    if (!out.empty())
      out += ',';
    out += std::to_string(static_cast<int>(seat));
  }
  return out;
}

std::map<std::string, std::string> arena_world::answers() const {
  std::map<std::string, std::string> out;
  for (const auto &[pid, p] : _people)
    if (!p.answer.empty())
      out.emplace(pid, p.answer);
  return out;
}

bool arena_world::take_snapshot(arena::state &out) {
  if (!_snapshot_due)
    return false;
  _snapshot_due = false;
  out = _snapshot;
  return true;
}

} // namespace cvc::ariadne

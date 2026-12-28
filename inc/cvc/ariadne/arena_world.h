/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef CVC_ARIADNE_ARENA_WORLD_H
#define CVC_ARIADNE_ARENA_WORLD_H

// One arena game for one holon (docs/roadmap/ARIADNE_CANVAS_CV10.md 6.3, BK3a): the kernel's state,
// its rules at the holon's rate, and what turns a room's participants into the kernel's inputs and
// control events. The holon steps it (holon::attach_arena) and knows nothing of bricks; server_pump
// tells it who is in the room (attend) and writes its leaves (conference/room_arena.h). It reads
// and writes no state tree itself.
//
// This is the SERVER role: the relay's holon, or the holon of a game played alone. Seats, holds,
// lanes, pause and the bots are the kernel's (arena.h); this class decides only when somebody
// joined, left or stalled.
//
// Its host owns it. It outlives the holon it is attached to, so a holon built again (a new rate,
// arisrv's server.sim-hz) goes on with the same game: attaching it takes it to the new holon's tick
// and rate. It has no lock: the thread that steps its holon and the one that pumps the room are the
// same, or share a lock (world_worker::lock). Two of them share nothing.

#include <cstdint>
#include <cvc/ariadne/arena.h>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace cvc::ariadne {

struct avatar_intent;

// A participant's request leaf, "<seq>:<word>" (design 6.4). seq 0: none.
struct arena_request {
  std::uint64_t seq = 0;
  std::string word;
  bool operator==(const arena_request &) const = default;
};
// Reads one: a decimal seq from 1 with no sign, space or leading zero, a colon, and a word of 1 to
// 16 bytes. Anything else is no request (seq 0): the leaf is a client's, and may hold anything.
arena_request parse_arena_request(std::string_view text);

class arena_world {
public:
  struct options {
    std::string kernel = "bricks@1"; // name@version, one of kernels()
    std::string plant = "kinematic"; // one of plants()
    // As the document sets them; make() builds them. `hz` is the rate the game asks for, and the
    // holon it is attached to has the last word.
    arena::rules rules;
    // Keep a copy of the state at each snapshot tick for take_snapshot (30 a second). Off where
    // nobody else watches: a game played alone.
    bool snapshots = true;
    // Give up a seated participant who proposes nothing new and asks for nothing for the rules'
    // stall_s. Off where intents carry no stamp: a game played alone writes them only when they
    // change.
    bool stalls = true;
    // Keep what the steps did for take_events. Off where nobody takes them: they would pile up.
    bool events = false;
  };

  // The kernels and plants this build runs, by name.
  static std::vector<std::string> kernels();
  static std::vector<std::string> plants();
  // Whether an arena runs at `hz`: 60, 120 or 240 (design 6.7).
  static bool rate_runs(double hz) noexcept;
  // A game in attract mode at tick 0. Null, saying why, for an unknown kernel or plant or for rules
  // the kernel refuses.
  static std::unique_ptr<arena_world> make(options opt, std::string *why = nullptr);

  // The kernel's axis for an intent's steer, a share from -1 (right) to 1 (left): 64ths, positive
  // to the right; no steer (not finite) is 0. Exact for a host's whole 64ths (design 5.3).
  static std::int8_t axis64(double steer) noexcept;

  // ── the clock ─────────────────────────────────────────────────────────────────────────────────
  // Go on from `tick` on a clock of `fixed_dt` s a tick (holon::attach_arena calls it). At another
  // rate the rules are built again and every running time keeps the seconds it has left
  // (arena::retime_state). False, saying why and changing nothing, for a rate no arena runs at.
  bool take_clock(std::uint64_t tick, double fixed_dt, std::string *why = nullptr);
  // Go on from `tick` at the same rate: the holon's clock was put there. The game stays as it is.
  void move_to(std::uint64_t tick);
  // The tick stepped through last.
  std::uint64_t tick() const noexcept { return _state.tick; }

  // ── the room ──────────────────────────────────────────────────────────────────────────────────
  // What a participant proposes: its intent as the kernel takes it, and the intent's stamp (0:
  // untimed, or no intent yet).
  struct proposal {
    std::uint64_t stamp = 0;
    std::int8_t axis = 0; // axis64 of its steer
    bool launch = false;
    bool operator==(const proposal &) const = default;
  };
  static proposal proposal_of(const avatar_intent &in, std::uint64_t stamp) noexcept;
  struct attendee {
    std::string pid;
    proposal proposed;
    arena_request seat;  // "play" or "watch"
    arena_request pause; // "on" or "off"
  };
  // Who is in the room now, in pid order (room_roster's). What changed since the last call becomes
  // control events, applied at the next ticks stepped:
  //
  // - Somebody new has no seat until they ask. Each request is served once, and answered from the
  //   kernel's state after its tick (answers).
  // - Somebody gone leaves: the kernel holds the seat for hold_s. Back within the hold they get it
  //   back; back later, they ask again.
  // - Somebody seated who proposes nothing new, a new stamp included, and asks for nothing for
  //   stall_s stalls, which is a leave (options::stalls). Another proposal within the hold takes
  //   the seat back; later, they ask again.
  // - Somebody answered "full" waits for a seat until they have one or ask to watch. The kernel's
  //   list holds 12 and is served in pid order; whoever does not fit, or was away, goes on it when
  //   there is room, at their pid's place.
  // - What a participant's leaves hold as it comes back is old: its pause request is not served,
  //   and its proposal is ignored until it proposes another (leftover).
  //
  // `stalled` gets who stalled in this call: the holon still has the intent they left in force.
  void attend(const std::vector<attendee> &here, std::vector<std::string> *stalled = nullptr);
  // Whether what `pid` proposes, read before attend is told of it, is what it left behind when it
  // went or stalled: not to be given to the holon.
  bool leftover(const std::string &pid, const proposal &now) const;
  // Who attended before and is not here now, in pid order; and forget one of them, once the room
  // has (a seat the kernel holds for it stays held).
  std::vector<std::string> departed() const;
  void forget(const std::string &pid);

  // ── the step ──────────────────────────────────────────────────────────────────────────────────
  // Participant `pid`'s intent in force at the tick being stepped, and its stamp; false when it has
  // none, and then the seat's last input holds.
  using input_fn =
      std::function<bool(const std::string &pid, avatar_intent &in, std::uint64_t &stamp)>;
  // Step to `tick`, the last one's next (else it moves there first): the events waiting, at most
  // arena::kLogSize of them, then every seated participant's input. While others wait, somebody new
  // who asks for a seat at the tick another gives one up asks at the next.
  void step(std::uint64_t tick, const input_fn &in_force);

  // ── the game ──────────────────────────────────────────────────────────────────────────────────
  const arena::rules &rules() const noexcept { return _rules; } // built, at the holon's rate
  const arena::state &state() const noexcept { return _state; }
  // The state before the last step, to draw between the two; the state itself before any step and
  // after the clock moved.
  const arena::state &previous() const noexcept { return _previous; }
  // The seat `pid` plays in, or that is held for it: 1..4; 0 for none.
  int seat_of(const std::string &pid) const;
  // What the steps since the last call did (options::events), oldest first.
  void take_events(arena::events &out);

  // ── what the room reads (conference/room_arena.h writes it) ───────────────────────────────────
  // Seat n's (1..4): the pid seated, "bot", "held:<pid>:<tick>", or empty. (Someone may be called
  // "bot": a program asks the snapshot for the seat's mode.)
  std::string seat_text(int n) const;
  // The seat in each lane slot, bottom first: "4,3".
  std::string lanes_text() const;
  // Each participant's last answer, by pid: "<seq>:s<n>", "<seq>:watch", "<seq>:full", or
  // "<seq>:refused" for a request that is neither play nor watch, or from a pid the kernel cannot
  // hold (over 63 bytes).
  std::map<std::string, std::string> answers() const;
  // The state at the newest snapshot tick stepped and not yet taken (options::snapshots): every
  // round(hz / 30) ticks. An advance that passes several leaves one.
  bool take_snapshot(arena::state &out);

private:
  explicit arena_world(options opt);

  // One participant this game has seen.
  struct person {
    arena::pid_text id;
    bool fits = false;         // the kernel can hold its pid
    bool present = false;      // in the room at the last attend
    bool seated = false;       // in a seat then (the kernel's player)
    bool stalled = false;      // given up, until it proposes or asks again
    bool left_behind = false;  // `proposed` is from before it went or stalled
    bool plays = false;        // its last "play" or "watch" was "play"
    bool waits = false;        // answered "full", and still wants a seat
    proposal proposed;         // at the last attend
    std::uint64_t since = 0;   // the tick it last proposed or asked anew, or was seated
    arena_request seat, pause; // served last
    std::string answer;
  };
  // A control event waiting for a tick; seq: the seat request it answers, 0 for none.
  struct waiting_event {
    arena::control_event::kind kind = arena::control_event::kind::join;
    arena::pid_text pid;
    std::uint64_t seq = 0;
  };

  int find_seat(const arena::pid_text &pid, arena::seat_mode mode) const;
  bool on_waiting_list(const arena::pid_text &pid) const;
  bool queued(const arena::pid_text &pid) const;
  bool will_count(const arena::pid_text &pid) const;
  void drop_last(arena::control_event::kind kind, const arena::pid_text &pid);
  void queue(arena::control_event::kind kind, const person &p, std::uint64_t seq = 0);
  void serve_seat_request(person &p, const arena_request &ask);
  void clock_moved();

  options _opt;        // its rules as given, never built
  arena::rules _rules; // built
  arena::state _state;
  arena::state _previous;
  bool _stepped = false;
  arena::events _events;
  std::map<std::string, person> _people;
  std::deque<waiting_event> _waiting;
  arena::state _snapshot;
  bool _snapshot_due = false;
  arena::inputs _in; // step's, kept for its storage
};

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_ARENA_WORLD_H

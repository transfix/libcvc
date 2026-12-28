/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A room's arena in the state tree (docs/roadmap/ARIADNE_CANVAS_CV10.md 6.4 and 6.6, BK3a): what a
// participant asks of the game its relay runs (arena_world.h), and what the relay says of it.
//
// A participant writes, in its own subtree, and only it may (room_write_gate):
//
//   conf.rooms.<room>.participants.<pid>.arena.seat     "<seq>:play" or "<seq>:watch"
//   conf.rooms.<room>.participants.<pid>.arena.pause    "<seq>:on" or "<seq>:off"
//
// Each ask has the next seq, so asking the same again is a new ask. Nobody has a seat until they
// ask; only a seated participant's pause counts. Its steering is its intent (holon_sync.h's
// write_intent): `steer`, positive to the left, and `jump` to launch.
//
// The relay writes, from the game's state after each pump (server_pump), what changed:
//
//   conf.rooms.<room>.arena.seats.s1 .. s4    who has it: a pid, "bot", "held:<pid>:<tick>", or ""
//   conf.rooms.<room>.arena.lanes             the seat in each lane, bottom first: "4,3"
//   conf.rooms.<room>.arena.answers.<pid>     to its last seat ask: "<seq>:s<n>", "<seq>:watch",
//                                             "<seq>:full" (it waits for a seat, and says so no
//                                             more: seats.* tell when it has one), "<seq>:refused"
//   conf.rooms.<room>.arena.snap.{epoch, tick, dyn, bricks, rev}
//
// The snapshot is the whole state, 30 times a second (every round(hz / 30) ticks), in the kernel's
// two leaves (arena::encode_dyn, encode_bricks), each with the tick, so both are written every
// time. `rev` is written last, and goes up each time, from 1 again once the relay has cleared the
// room of a game (clear_room_arena); `epoch` is the relay's run (section_epoch). A
// reader that joins late gets the leaves in another order, so it pairs the two by the ticks inside
// them, which read_arena_snapshot does, and not by `tick`.

#ifndef CVC_ARIADNE_CONFERENCE_ROOM_ARENA_H
#define CVC_ARIADNE_CONFERENCE_ROOM_ARENA_H

#include <cstdint>
#include <cvc/ariadne/arena_world.h> // arena_request, arena::state
#include <string>

namespace cvc {
class app;
namespace ariadne {
namespace conference {

// conf.rooms.<room>.arena.
std::string room_arena_path(const std::string &room_id);

// ── a participant ───────────────────────────────────────────────────────────────────────────────
// Ask for a seat (PLAY), or to give it up and watch, as our own PID. Returns the ask's seq.
std::uint64_t request_arena_seat(cvc::app &app, const std::string &room_id, const std::string &pid,
                                 bool play);
// Ask to pause the game, or to go on, as our own PID. Returns the ask's seq.
std::uint64_t request_arena_pause(cvc::app &app, const std::string &room_id, const std::string &pid,
                                  bool on);
// What PID asked for last (seq 0: nothing, or nothing that reads as an ask).
arena_request read_arena_seat_request(cvc::app &app, const std::string &room_id,
                                      const std::string &pid);
arena_request read_arena_pause_request(cvc::app &app, const std::string &room_id,
                                       const std::string &pid);

// The relay's answer to PID's last seat ask.
struct arena_answer {
  std::uint64_t seq = 0; // the ask it answers; 0: none yet
  int seat = 0;          // 1..4 when it plays
  std::string word;      // "s4", "watch", "full" or "refused"
};
arena_answer read_arena_answer(cvc::app &app, const std::string &room_id, const std::string &pid);

// ── the relay ───────────────────────────────────────────────────────────────────────────────────
// GAME's leaves, those that changed, and its newest snapshot, when one fell due since the last
// call. What the game keeps of a participant whose subtree is gone from the room goes with its
// answer. server_pump calls it after each frame.
void write_room_arena(cvc::app &app, const std::string &room_id, arena_world &game);
// Take the arena's leaves out of the room. holon::attach_arena(nullptr) leaves them as they are,
// for a holon built again to go on with; a host whose game is over for good calls this, or whoever
// joins later is shown a game that nobody steps. What participants asked for stays, in their own
// subtrees: another game in the room serves it, so who asked last to play is seated there. Whether
// there were any leaves.
bool clear_room_arena(cvc::app &app, const std::string &room_id);

// ── anyone ──────────────────────────────────────────────────────────────────────────────────────
// Seat N's leaf (1..4), and the lanes', as written; "" for none.
std::string read_arena_seat(cvc::app &app, const std::string &room_id, int n);
std::string read_arena_lanes(cvc::app &app, const std::string &room_id);
// The last snapshot's run and revision, to tell when to read it again: at any other stamp, not only
// at a higher rev (rev 0: there is none).
struct arena_snapshot_stamp {
  std::uint64_t epoch = 0;
  std::uint64_t rev = 0;
  bool operator==(const arena_snapshot_stamp &) const = default;
};
arena_snapshot_stamp read_arena_snapshot_stamp(cvc::app &app, const std::string &room_id);
// The snapshot. False, saying why and leaving OUT as it was, when there is none, when the two
// leaves are of different ticks (one is on its way: read again at the next change), or when they
// are no state of this build's kernel.
bool read_arena_snapshot(cvc::app &app, const std::string &room_id, arena::state &out,
                         std::string *why = nullptr);

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_CONFERENCE_ROOM_ARENA_H

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cstdlib>
#include <cvc/ariadne/conference/room_arena.h>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_participant_path
#include <cvc/ariadne/section.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <initializer_list>
#include <vector>

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

std::string join(std::string base, std::initializer_list<const char *> segs) {
  for (const char *seg : segs) {
    base += cvc::state::SEPARATOR;
    base += seg;
  }
  return base;
}

// Pinned: another thread, a connection's, may delete a leaf while we read it: a participant its own
// on the relay, the relay its game's (clear_room_arena) on a client.
std::string text_at(cvc::app &app, const std::string &path) {
  const cvc::state::state_ptr n = app.root().findDescendantShared(path);
  return n ? n->value() : std::string();
}

std::string own_leaf(const std::string &room_id, const std::string &pid, const char *name) {
  return join(room_participant_path(room_id, pid), {"arena", name});
}

// An ask, one past LAST: touched first, as a new leaf's first write has to be (the distributed
// state adapter's attach race), and so sent again when the relay missed the last. Pinned with its
// ancestors, which the write signals: a client asks for its own participant while its connection's
// thread may be applying the relay's delete of it.
std::uint64_t ask(cvc::app &app, const std::string &path, std::uint64_t last, const char *word) {
  std::uint64_t seq = std::max(last, parse_arena_request(text_at(app, path)).seq) + 1;
  if (seq == 0) // past the largest there is: any other number is a new ask, and 0 is none
    seq = 1;
  cvc::pin_vector chain;
  const cvc::state::state_ptr n = app.root().sharedChild(path, &chain);
  n->touch();
  n->value(std::to_string(static_cast<unsigned long long>(seq)) + ":" + word);
  return seq;
}

// A leaf that may be empty: section_writer::set touches an empty one before it writes it, even with
// nothing to write, and a touch is a mutation too.
void set_text(section_writer &w, cvc::app &app, std::initializer_list<std::string> rel,
              const std::string &value) {
  cvc::state *n = app.root().findDescendant(w.path(rel));
  if (!n)
    w.set(rel, value);
  else if (n->value() != value)
    n->value(value);
}

} // namespace

std::string room_arena_path(const std::string &room_id) {
  return join("conf", {"rooms", room_id.c_str(), "arena"});
}

std::uint64_t request_arena_seat(cvc::app &app, const std::string &room_id, const std::string &pid,
                                 bool play) {
  // Past the answered one too: what we asked in an earlier run may be gone from our subtree.
  return ask(app, own_leaf(room_id, pid, "seat"), read_arena_answer(app, room_id, pid).seq,
             play ? "play" : "watch");
}

std::uint64_t request_arena_pause(cvc::app &app, const std::string &room_id, const std::string &pid,
                                  bool on) {
  return ask(app, own_leaf(room_id, pid, "pause"), 0, on ? "on" : "off");
}

arena_request read_arena_seat_request(cvc::app &app, const std::string &room_id,
                                      const std::string &pid) {
  return parse_arena_request(text_at(app, own_leaf(room_id, pid, "seat")));
}

arena_request read_arena_pause_request(cvc::app &app, const std::string &room_id,
                                       const std::string &pid) {
  return parse_arena_request(text_at(app, own_leaf(room_id, pid, "pause")));
}

arena_answer read_arena_answer(cvc::app &app, const std::string &room_id, const std::string &pid) {
  const arena_request r =
      parse_arena_request(text_at(app, join(room_arena_path(room_id), {"answers", pid.c_str()})));
  arena_answer out;
  out.seq = r.seq;
  out.word = r.word;
  if (r.word.size() == 2 && r.word[0] == 's' && r.word[1] >= '1' && r.word[1] <= '4')
    out.seat = r.word[1] - '0';
  return out;
}

void write_room_arena(cvc::app &app, const std::string &room_id, arena_world &game) {
  section_writer w(app, room_arena_path(room_id));
  for (int n = 1; n <= arena::kSeats; ++n)
    set_text(w, app, {"seats", "s" + std::to_string(n)}, game.seat_text(n));
  set_text(w, app, {"lanes"}, game.lanes_text());

  // Whoever has left the tree has left the game: another participant may come under that pid. The
  // walk is pinned (text_at): a connection's thread may delete a participant under it.
  for (const std::string &pid : game.departed()) {
    if (app.root().findDescendantShared(room_participant_path(room_id, pid)))
      continue; // away, and may be back
    w.remove({"answers", pid});
    game.forget(pid);
  }
  for (const auto &[pid, answer] : game.answers())
    set_text(w, app, {"answers", pid}, answer);

  arena::state s;
  if (!game.take_snapshot(s))
    return;
  w.set_uint({"snap", "epoch"}, section_epoch(app));
  w.set_uint({"snap", "tick"}, s.tick);
  w.set({"snap", "dyn"}, arena::encode_dyn(s));
  w.set({"snap", "bricks"}, arena::encode_bricks(s));
  w.set_uint({"snap", "rev"}, read_arena_snapshot_stamp(app, room_id).rev + 1);
}

bool clear_room_arena(cvc::app &app, const std::string &room_id) {
  return section_writer(app, join("conf", {"rooms", room_id.c_str()})).remove({"arena"});
}

std::string read_arena_seat(cvc::app &app, const std::string &room_id, int n) {
  return text_at(app, join(room_arena_path(room_id), {"seats", ("s" + std::to_string(n)).c_str()}));
}

std::string read_arena_lanes(cvc::app &app, const std::string &room_id) {
  return text_at(app, join(room_arena_path(room_id), {"lanes"}));
}

arena_snapshot_stamp read_arena_snapshot_stamp(cvc::app &app, const std::string &room_id) {
  const auto number = [&](const char *name) -> std::uint64_t {
    const std::string v = text_at(app, join(room_arena_path(room_id), {"snap", name}));
    return std::strtoull(v.c_str(), nullptr, 10);
  };
  return {number("epoch"), number("rev")};
}

bool read_arena_snapshot(cvc::app &app, const std::string &room_id, arena::state &out,
                         std::string *why) {
  const std::string dyn = text_at(app, join(room_arena_path(room_id), {"snap", "dyn"}));
  const std::string bricks = text_at(app, join(room_arena_path(room_id), {"snap", "bricks"}));
  if (dyn.empty() || bricks.empty()) {
    if (why)
      *why = "no snapshot yet";
    return false;
  }
  return arena::decode_leaves(dyn, bricks, out, why);
}

} // namespace conference
} // namespace ariadne
} // namespace cvc

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

#ifndef __CVC_ARIADNE_CONFERENCE_ROOM_WRITE_GATE_H__
#define __CVC_ARIADNE_CONFERENCE_ROOM_WRITE_GATE_H__

#include <cvc/state/state_change_journal.h>
#include <cvc/state/state_inbound_gate.h>
#include <functional>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {
namespace conference {

// ----------------
// room_write_gate
// ----------------
// The room's write rule for a relay's clients (ARIADNE_CONFERENCE_ROADMAP §5d/§5e item 1): install
// one gate on every transport of the relay (state_transport::set_inbound_gate), which binds each
// connection to the pid of its Hello. A participant (whose pid is one identifier, no '.', and does
// not begin with '_', the form of a bridged user's pid, room_intrinsics.h) may then write only
// inside its own participant subtree, conf.rooms.<room>.participants.<pid>, and there only:
//   - a value, a touch or a data() payload, or a delete of a node below the participant's own
//     (state_sync_adapter journals a removal) that takes no key of the relay's with it: not the
//     participant itself, nor `profile`, `net`, `streams` or a `streams.<kind>` (no reset,
//     delegation, read-only or hidden flag: no client uses them, and each could take a key from
//     the relay);
//   - outside the keys the relay owns there: `pose` (the server holon's authoritative pose),
//     `net.relay` (the relay's view of the link), `device` (its device tag), `profile.name` (its
//     username, client_registry.h) and each `streams.<kind>.ready` (SFU mode);
//   - on a canonical path (no empty or whitespace-padded segment, which the state tree would
//     trim or skip onto another key) at most 16 segments and 512 bytes long.
// Everything else is the relay's to write: the scene, the area of interest, the server's own
// leaves, and every other participant. A message is admitted on the same paths. What the rule
// refuses is dropped and counted (state_transport::total_inbound_rejected), and the relay's own
// writes are unaffected. A chat request (room_chat.h, a message on participants.<pid>.chat) is
// admitted only with ttl_hops 0, which the relay takes without forwarding it to anyone.
//
// A call room's member (docs/roadmap/ARIADNE_CALLS.md §2.4, set_call_rooms) writes in its call's
// room instead, conf.rooms.call-<call>.participants.<pid>, under the same rule, where the relay
// also owns `call.sub`, `call.guest`, `call.token`, `presence` and all of `net` (call_rooms.h). It
// writes its own `voice.talking`, `video.off`, `call.hello`, `call.keys.*` and `call.acks.*` there,
// and nothing in the relay's main room.
class room_write_gate final : public cvc::state_inbound_gate {
public:
  explicit room_write_gate(std::string room);

  const std::string &room() const noexcept { return _room; }

  // Whether participant `pid` may write `path` with `op` (the rule above, without the binding).
  bool may_write(const std::string &pid, const std::string &path, cvc::state_mutation_op op) const;

  // A client's own write of its participant's profile.name is refused (the name is the relay's,
  // client_registry.h), and its value handed to `fn` as a rename the relay may grant, so a client
  // that predates server.set keeps its name. `fn` runs on transport reader threads. Set it before
  // the relay listens; null (the default) hands nothing on.
  using name_request_fn = std::function<void(const std::string &pid, const std::string &name)>;
  void set_name_requests(name_request_fn fn) { _name_requests = std::move(fn); }

  // The call room PID is a member of ("call-<call>"), or "" for none (call_rooms::room_of): `fn`
  // runs on transport reader threads, for each write. Set it before the relay listens; null (the
  // default) has no call rooms.
  using call_room_fn = std::function<std::string(const std::string &pid)>;
  void set_call_rooms(call_room_fn fn) { _call_room = std::move(fn); }

  bool admit(const std::string &node_id, const cvc::state_mutation &m) const override;
  bool admit(const std::string &node_id, const cvc::state_message &m) const override;
  // A participant is the source of every value it may write (its participant subtree minus the
  // relay's keys), so the relay's re-broadcast never sends those back to it.
  bool sources(const std::string &node_id, const std::string &path) const override;

private:
  // PATH's segments below PID's participant node in ROOM (none for the node itself) in REST; false
  // when PATH is not at or below it, or is not canonical.
  bool below_participant(const std::string &room, const std::string &pid, const std::string &path,
                         std::vector<std::string> &rest) const;
  // PID's call room, or "" (the main room).
  std::string call_room_of(const std::string &pid) const;
  bool own_path(const std::string &pid, const std::string &path) const;

  std::string _room;

  name_request_fn _name_requests;
  call_room_fn _call_room;
};

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_CONFERENCE_ROOM_WRITE_GATE_H__

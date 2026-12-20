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

#include <cctype>
#include <cvc/ariadne/conference/room_calls.h> // call_request_path
#include <cvc/ariadne/conference/room_chat.h>  // chat_request_path
#include <cvc/ariadne/conference/room_intrinsics.h>
#include <cvc/ariadne/conference/room_write_gate.h>
#include <cvc/state/state.h> // isValidStateName
#include <cvc/state/state_message.h>
#include <utility>
#include <vector>

namespace cvc {
namespace ariadne {
namespace conference {

namespace {

// How deep and long a client's path may be. The deepest key a client writes is
// conf.rooms.<room>.participants.<pid>.streams.<kind>.endpoint (8 segments), and the relay walks a
// participant's whole subtree every tick (the roster), so an unbounded one is a denial of service.
constexpr std::size_t kMaxDepth = 16;
constexpr std::size_t kMaxPathBytes = 512;

bool op_allowed(cvc::state_mutation_op op) {
  switch (op) {
  case cvc::state_mutation_op::set_value:
  case cvc::state_mutation_op::touch:
  case cvc::state_mutation_op::set_data:
    return true;
  default:
    return false;
  }
}

bool padded(const std::string &s) {
  return std::isspace(static_cast<unsigned char>(s.front())) ||
         std::isspace(static_cast<unsigned char>(s.back()));
}

// PATH's segments, or none when it is not canonical. The state tree trims each segment and skips
// empty ones, so "bob..pose" or "bob.pose " would land on bob.pose: every segment must be
// non-empty and unpadded, and there must be at most kMaxDepth of them.
std::vector<std::string> canonical_segments(const std::string &path) {
  std::vector<std::string> out;
  if (path.empty() || path.size() > kMaxPathBytes)
    return {};
  std::size_t start = 0;
  for (;;) {
    const std::size_t dot = path.find(cvc::state::SEPARATOR[0], start);
    std::string seg =
        path.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
    if (seg.empty() || padded(seg) || out.size() == kMaxDepth)
      return {};
    out.push_back(std::move(seg));
    if (dot == std::string::npos)
      return out;
    start = dot + 1;
  }
}

// Whether REST (the path below a participant) names a key the relay writes there: the server
// holon's `pose` (holon_sync.h) and `energy` reserve (room_avatar.h), the relay's link sample
// `net.relay` and the participant's `device` tag (room_net.h), what it drives and the answer to
// its ask to (`driving`, `drive_status`; holon_sync.h), the archetype it was given
// (`archetype_status`), its username `profile.name`
// (client_registry.h: a client asks for one with server.set), and in SFU mode each stream's
// `streams.<kind>.ready` (room_relay_tick).
bool relay_owned(const std::vector<std::string> &rest) {
  if (rest.empty())
    return false;
  if (rest[0] == "pose" || rest[0] == "device" || rest[0] == "energy" || rest[0] == "driving" ||
      rest[0] == "drive_status" || rest[0] == "archetype_status")
    return true;
  if (rest[0] == "profile" && rest.size() >= 2 && rest[1] == "name")
    return true;
  if (rest[0] == "net" && rest.size() >= 2 && rest[1] == "relay")
    return true;
  return rest[0] == "streams" && rest.size() >= 3 && rest[2] == "ready";
}

// Whether deleting REST (a path below a participant) would take a key the relay writes there with
// it: an ancestor of profile.name, net.relay or a stream's ready flag.
bool holds_relay_key(const std::vector<std::string> &rest) {
  if (rest.size() == 1)
    return rest[0] == "profile" || rest[0] == "net" || rest[0] == "streams";
  return rest.size() == 2 && rest[0] == "streams";
}

// What a call member writes in its own participant in its call's room (ARIADNE_CALLS.md §2.4):
// voice.talking, video.off, call.hello, and one entry of call.keys or call.acks. Everything else
// there is the relay's (call_rooms.h). A delete may also take all of call.keys or call.acks.
bool call_member_key(const std::vector<std::string> &rest) {
  if (rest.size() == 2)
    return (rest[0] == "voice" && rest[1] == "talking") ||
           (rest[0] == "video" && rest[1] == "off") || (rest[0] == "call" && rest[1] == "hello");
  return rest.size() == 3 && rest[0] == "call" && (rest[1] == "keys" || rest[1] == "acks");
}
bool call_member_delete(const std::vector<std::string> &rest) {
  return call_member_key(rest) ||
         (rest.size() == 2 && rest[0] == "call" && (rest[1] == "keys" || rest[1] == "acks"));
}

} // namespace

room_write_gate::room_write_gate(std::string room) : _room(std::move(room)) {}

bool room_write_gate::below_participant(const std::string &room, const std::string &pid,
                                        const std::string &path,
                                        std::vector<std::string> &rest) const {
  // One identifier segment: a node id like "bob.pose" would otherwise own bob's pose. And not a
  // bridged user's ('_' first, room_intrinsics.h): the relay writes those, for its program.
  if (!cvc::state::isValidStateName(pid) || pid[0] == '_')
    return false;
  const std::vector<std::string> segs = canonical_segments(path);
  const std::vector<std::string> own = canonical_segments(room_participant_path(room, pid));
  if (segs.empty() || own.empty() || segs.size() < own.size())
    return false;
  for (std::size_t i = 0; i < own.size(); ++i)
    if (segs[i] != own[i])
      return false;
  rest.assign(segs.begin() + own.size(), segs.end());
  return true;
}

std::string room_write_gate::call_room_of(const std::string &pid) const {
  return _call_room ? _call_room(pid) : std::string();
}

bool room_write_gate::own_path(const std::string &pid, const std::string &path) const {
  std::vector<std::string> rest;
  const std::string call = call_room_of(pid);
  if (!call.empty())
    return below_participant(call, pid, path, rest) && call_member_key(rest);
  return below_participant(_room, pid, path, rest) && !relay_owned(rest);
}

bool room_write_gate::may_write(const std::string &pid, const std::string &path,
                                cvc::state_mutation_op op) const {
  if (op == cvc::state_mutation_op::delete_subtree) {
    std::vector<std::string> rest;
    const std::string call = call_room_of(pid);
    if (!call.empty())
      return below_participant(call, pid, path, rest) && call_member_delete(rest);
    return below_participant(_room, pid, path, rest) && !rest.empty() && !relay_owned(rest) &&
           !holds_relay_key(rest);
  }
  return op_allowed(op) && own_path(pid, path);
}

bool room_write_gate::admit(const std::string &node_id, const cvc::state_mutation &m) const {
  // Its own profile.name, exactly (a non-canonical spelling is only refused): a rename request.
  if (_name_requests && m.op == cvc::state_mutation_op::set_value &&
      cvc::state::isValidStateName(node_id) &&
      m.path == room_participant_path(_room, node_id) + cvc::state::SEPARATOR + "profile" +
                    cvc::state::SEPARATOR + "name")
    _name_requests(node_id, m.string_value);
  return may_write(node_id, m.path, m.op);
}

bool room_write_gate::admit(const std::string &node_id, const cvc::state_message &m) const {
  if (!own_path(node_id, m.path))
    return false;
  // A chat request (room_chat.h) and a call (room_calls.h) are for the relay alone: one it would
  // fan out never gets in.
  if (m.path == chat_request_path(_room, node_id) || m.path == call_request_path(_room, node_id))
    return m.ttl_hops == 0;
  return true;
}

bool room_write_gate::sources(const std::string &node_id, const std::string &path) const {
  return may_write(node_id, path, cvc::state_mutation_op::set_value);
}

} // namespace conference
} // namespace ariadne
} // namespace cvc

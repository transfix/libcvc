/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_STATE_CALL_GATE_H__
#define __CVC_STATE_CALL_GATE_H__

#include <cstddef>
#include <cstdint>
#include <cvc/core/namespace.h>
#include <memory>
#include <string>

namespace cvc {

class state_delivery_filter;

// ----------------
// Call connections (docs/roadmap/ARIADNE_CALLS.md §2, CR1)
// ----------------
// A relay with call rooms admits a connection whose bearer is a call token, "cvc-call.<jwt>"
// (gRPC's authorization: Bearer cvc-call.<jwt>, or the WebSocket subprotocol cvc-call.<jwt>), into
// the room call-<call> and no other. Its transports ask the relay's call gate
// (state_transport::set_call_gate) in three steps:
//   1. check(), at the WebSocket upgrade or the gRPC stream's start, before anything is sent: the
//      token itself (its form, signature, issuer, audience, times and jti). A refusal closes it
//      there, with the reason.
//   2. join(), once its Hello named its pid and its device proof verified with the token's `dk`:
//      the pid is bound at the inbound gate first, then the room takes it or not (full, or too
//      many rooms). Until then it is sent nothing but the Hello and pings, and what it sends is
//      dropped; a call connection that has not joined within kCallJoinS is closed.
//   3. leave(), when a joined connection closes.
// A joined connection reads its room's subtree only (state_call_room_scope); every other
// connection of the relay reads nothing of any call room (state_call_rooms_hidden). Its media
// reaches the other connections of its room only, and only mic, and camera when its token allows
// video, within the gate's kbps_max (state_call_meter).

// "cvc-call." -- the bearer's prefix -- and "call-", that of a call's room.
constexpr const char *kCallBearerPrefix = "cvc-call.";
constexpr const char *kCallRoomPrefix = "call-";
// How long a call connection has to join (its Hello and device proof) after it opens.
constexpr std::int64_t kCallJoinS = 10;

// What a call connection's token said, as the call gate admitted it. Constant once made.
struct state_call_member {
  std::string call; // the call id
  std::string room; // its room: "call-<call>"
  std::string sub;  // its TX.WTF identity: a user id, or guest:<id>
  std::string name; // the name to show
  bool guest = false;
  bool video = false;     // its token's media: video (else audio only)
  int max = 8;            // its token's cap on the call's members
  std::string device_key; // the token's dk: 32 raw bytes
  std::string token;      // the token itself (the room tree's call.token)
  std::string principal;  // what its pid is bound with at the inbound gate: "call:<call>/<sub>"
};

class state_call_gate {
public:
  virtual ~state_call_gate() = default;
  // Step 1. JWT: the bearer without its kCallBearerPrefix; TRANSPORT and PEER: the connection's,
  // for the log. The member, or nullptr with REASON: "expired" or "refused".
  virtual std::shared_ptr<const state_call_member> check(const std::string &jwt,
                                                         const std::string &transport,
                                                         const std::string &peer,
                                                         std::string &reason) = 0;
  // Step 2. Whether member M's connection WHO, whose Hello named PID, joins its room now; false,
  // with REASON ("full" or "refused"), when it does not.
  virtual bool join(const state_call_member &m, const std::string &pid, const void *who,
                    std::string &reason) = 0;
  // Step 3. A joined connection WHO closed.
  virtual void leave(const state_call_member &m, const std::string &pid, const void *who) = 0;
  // A connection refused after check() (its proof, its pid, or join), as it is closed: REASON is
  // what it is told, WHY is for the log ("" when join() refused it, which logs its own).
  virtual void refused(const state_call_member &m, const std::string &pid,
                       const std::string &reason, const std::string &why) {
    (void)m;
    (void)pid;
    (void)reason;
    (void)why;
  }
  // The most a member may send, kbit/s (its media in); 0 is no limit.
  virtual double kbps_max() const { return 0.0; }
};

// Whether PATH is in a call's room: at or below conf.rooms.call-<call>.
bool state_is_call_room_path(const std::string &path) noexcept;
// The read scope of a call connection in ROOM: conf.rooms.<room> and what is below it.
std::shared_ptr<const state_delivery_filter> state_call_room_scope(const std::string &room);
// What any other connection of a relay with call rooms reads: what INNER delivers (nullptr: every
// path) outside the call rooms.
std::shared_ptr<const state_delivery_filter>
state_call_rooms_hidden(std::shared_ptr<const state_delivery_filter> inner);

// Whether call member M may send media of STREAM_ID: "mic", and "camera" when its token says
// video.
bool state_call_media_allowed(const state_call_member &m, const std::string &stream_id) noexcept;

// A member's media budget: a bucket of one second's bytes at KBPS kbit/s, filled as time passes.
// Used on its connection's reader thread only.
class state_call_meter {
public:
  // Whether BYTES more may go at NOW_NS (a steady clock), taking them if so. KBPS 0: always.
  bool take(std::size_t bytes, double kbps, std::int64_t now_ns) noexcept;
  std::uint64_t dropped() const noexcept { return _dropped; }

private:
  double _tokens = -1.0; // bytes; negative until the first frame (a full bucket)
  std::int64_t _last_ns = 0;
  std::uint64_t _dropped = 0;
};

} // namespace cvc

#endif // __CVC_STATE_CALL_GATE_H__

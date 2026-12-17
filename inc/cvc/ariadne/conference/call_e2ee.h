/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_CONFERENCE_CALL_E2EE_H__
#define __CVC_ARIADNE_CONFERENCE_CALL_E2EE_H__

// A call link's end-to-end encrypted media (docs/roadmap/ARIADNE_CALLS.md §4, CR3): one per call
// link, owned by its relay_session, which runs this member's media through it. The relay carries
// the frames and the room's tree and never holds a key that opens them.
//
//   - The hello: this member's ephemeral X25519 key, signed with its device key, at
//     participants.<pid>.call.hello. A peer's is used only once the peer's call.token verifies
//     under TX.WTF's keys (the app's, never the relay's), its dk is the relay's device.key for it,
//     and the hello is that key's and signed by it.
//   - Sender keys: 32 random bytes and a kid, new whenever a member joins or leaves, wrapped for
//     each other member B at participants.<pid>.call.keys.<B> under the pair's crypto_kx key. B
//     acknowledges at participants.<B>.call.acks.<pid>. After a join this member sends under its
//     new key once every member holds it (or 1 s has passed); after a leave, at once.
//   - Frames: call_frame.h's, one counter per sender key across every stream and layer. A peer's
//     previous key opens for 2 s after the first frame under its next.
//
// State, under the link's base (BASE, `<scope>.relays.<h>`):
//   call.e2ee                          "waiting" (no verified peer yet) or "on"
//   call.members.<pid>.{name, sub, guest, verified}   from each peer's verified token
//   call.safety, call.safety_members   the safety code and how many members it covers
//   media.<pid>.e2ee.{ok, failed, nokey}              that peer's frames opened, failed, unkeyed
//
// step() runs on the frame's thread; seal() on whichever thread sends (the mic's sender, the
// frame's); open() on the transport's reader. Each is safe with the others.

#include <cstdint>
#include <cvc/media/media_frame.h>
#include <cvc/net/call_token.h>
#include <memory>
#include <string>

namespace cvc {

class app;
class state_device_signer;

namespace ariadne {
namespace conference {

class call_e2ee {
public:
  struct options {
    std::string call;            // the call id
    std::string room;            // the call's room, call-<call>
    std::string pid;             // this member's
    std::string base;            // the link's state, <scope>.relays.<h>
    std::string token;           // this member's call token: its audience is the peers' too
    std::string issuer;          // TX.WTF's base URL, the one iss taken
    cvc::net::call_key_set keys; // TX.WTF's call keys (its GET /calls/keys)
    std::shared_ptr<const cvc::state_device_signer> signer; // this device's key for the relay
  };

  // Null, with WHY, when this build cannot encrypt (no libsodium or device keys), the signer is
  // missing, or this member's own token does not verify under OPTS' keys.
  static std::unique_ptr<call_e2ee> make(cvc::app &app, options opts, std::string &why);
  ~call_e2ee();
  call_e2ee(const call_e2ee &) = delete;
  call_e2ee &operator=(const call_e2ee &) = delete;

  // Once a frame, joined: read the room's tree (who is present, their tokens, hellos, keys and
  // acks), write this member's hello, keys and acks, rekey after a join or a leave, switch keys,
  // and show the state. NOW_S: the steady clock's seconds.
  void step(double now_s);

  // Seal F, this member's frame about to be sent; false: send nothing (no key yet, or F's layer
  // above 255).
  bool seal(cvc::media_frame &f);
  // Open F, a peer's frame from the relay; false: drop it (no key for it, a replay, or it does not
  // authenticate), counted in media.<pid>.e2ee.
  bool open(cvc::media_frame &f);

  // Wipe every secret: nothing seals or opens after.
  void stop();

  // For tests: this member's current sending kid (-1 before its first key).
  std::int64_t sending_kid() const;
  // For tests: how many replay windows are kept, over every peer, epoch and key.
  std::size_t windows_for_test() const;
  // For tests: how many keys' records are kept, over every peer and epoch (one gone is erased).
  std::size_t records_for_test() const;
  // For tests: move the current key's counter forward to CTR (its exhaustion at UINT64_MAX); never
  // back.
  void set_counter_for_test(std::uint64_t ctr);

private:
  call_e2ee();
  struct impl;
  std::unique_ptr<impl> _impl;
};

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_CONFERENCE_CALL_E2EE_H__

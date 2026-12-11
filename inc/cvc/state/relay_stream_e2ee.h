/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_STATE_RELAY_STREAM_E2EE_H__
#define __CVC_STATE_RELAY_STREAM_E2EE_H__

#include <cstddef>
#include <cvc/core/namespace.h>
#include <memory>
#include <string>
#include <string_view>

namespace cvc {

class state_device_signer;

// ----------------
// End-to-end encryption of a relay byte stream (docs/roadmap/RELAY_STREAMS.md §2.2, X9)
// ----------------
// The relay carries a stream's bytes and never holds a key that opens them:
//   - Each end makes an ephemeral X25519 key and signs it with its device key (state_device_key.h),
//     over "cvc-x9-v1", the stream id, its role, its own pid and the peer's, its device key, the
//     ephemeral key and the stream's plain admission tag. That is its HELLO: the opener's rides in
//     StreamOpen.meta, the receiver's in its first StreamCredit. Both sign the tag, so a relay
//     that changes it fails the handshake.
//   - Each end checks the other's hello against the device key the relay published for that pid
//     (conf.rooms.<room>.participants.<pid>.device.key, room_net.h): a hello that names another
//     key, or is not signed by it, fails, and the stream closes `error`.
//   - crypto_kx gives each direction a key; the opener's (its "tx", the receiver's "rx") keys a
//     crypto_secretstream_xchacha20poly1305 stream. Its 24-byte header starts StreamData seq 0,
//     each StreamData holds one message, and the opener's last carries TAG_FINAL, so a stream cut
//     short is never taken for a whole one.
//   - The ephemeral secret key is wiped once the session key is made, the session key once the
//     secretstream holds it, and the secretstream's state when the stream ends (wipe()): forward
//     secrecy per stream.
// The hello carries the device key it is signed by, so a key directory that vouches for device
// keys (ARIADNE_WORLDS.md §13) can check it later without a change to the stream.
//
// Built on libsodium for the key exchange and the stream, and on device keys (OpenSSL) for the
// signatures; relay_stream_e2ee_available() says whether this build has both (a browser build
// does).

// Whether this build can encrypt a stream end to end: libsodium and device keys.
bool relay_stream_e2ee_available() noexcept;

constexpr std::size_t kX9DeviceKeyBytes = 32;
constexpr std::size_t kX9HelloBytes = 1 + 32 + 32 + 64; // version, device key, ephemeral, signature
constexpr std::size_t kX9HeaderBytes = 24;              // the secretstream's header
constexpr std::size_t kX9ChunkOverhead = 17;            // what one message adds to its plaintext

// The bytes an end signs: "cvc-x9-v1", then each of the stream id, its role ("opener" or
// "receiver"), its own pid, the peer's pid, its device key, its ephemeral key and the stream's
// admission tag ("" for none), each prefixed with its length (4 bytes, big-endian).
std::string x9_signed_message(const std::string &stream_id, bool opener, const std::string &own_pid,
                              const std::string &peer_pid, const std::string &device_key,
                              const std::string &ephemeral, const std::string &tag);

// One end of one stream's encryption: its half of the handshake, then the secretstream.
class x9_session {
public:
  // This end's half: an ephemeral key and its hello, signed with SIGNER, over TAG too (the stream's
  // plain admission tag, as this end has it). Null when the build cannot encrypt
  // (relay_stream_e2ee_available) or the signature could not be made.
  static std::unique_ptr<x9_session> start(const state_device_signer &signer,
                                           const std::string &stream_id, bool opener,
                                           const std::string &own_pid, const std::string &peer_pid,
                                           const std::string &tag = std::string());
  ~x9_session();
  x9_session(const x9_session &) = delete;
  x9_session &operator=(const x9_session &) = delete;

  const std::string &hello() const;
  const std::string &device_key() const; // this end's
  bool opener() const;

  // The peer's half: its HELLO, checked against PEER_KEY, the device key the relay published for
  // the peer. "" once the session keys are made (and the ephemeral secret key wiped), else why not:
  // the hello is malformed, names another device key than PEER_KEY, or is not signed by it (over
  // this stream, the peer's role and both pids, and the tag this end has).
  std::string finish(const std::string &peer_hello, const std::string &peer_key);
  bool ready() const;
  const std::string &peer_key() const; // the device key finish() checked the peer's hello against

  // The opener's: the stream's header (made once; it starts StreamData seq 0), then each message.
  // "" before finish() or on a second header().
  std::string header();
  // PLAINTEXT as one message (kX9ChunkOverhead bytes more); FINAL marks the stream's last. "" if
  // the stream has no header yet.
  std::string seal(std::string_view plaintext, bool final);

  // The receiver's: the header from seq 0 (false when it is not one), then each message: false when
  // it fails, which the stream cannot survive (it was altered, dropped, reordered or replayed, or
  // is not this stream's). FINAL says it was the opener's last.
  bool take_header(std::string_view header);
  bool open(std::string_view message, std::string &plaintext, bool &final);

  // The stream has ended: wipe every secret it held (the ephemeral key, the session key, the
  // secretstream's state). Nothing seals or opens after; device_key() and peer_key() stay, for the
  // fingerprint.
  void wipe();

private:
  x9_session();
  struct impl;
  std::unique_ptr<impl> _impl;
};

// What two users compare to know no relay sits between their devices (RELAY_STREAMS.md §2.3): a
// hash of both device keys, in either order, as 40 hex digits in groups of 5 ("" without libsodium,
// or when a key is not 32 bytes). A relay that published its own key for either end shows each end
// a different one.
std::string x9_fingerprint(const std::string &key_a, const std::string &key_b);

} // namespace cvc

#endif // __CVC_STATE_RELAY_STREAM_E2EE_H__

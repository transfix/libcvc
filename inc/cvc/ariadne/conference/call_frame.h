/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_ARIADNE_CONFERENCE_CALL_FRAME_H__
#define __CVC_ARIADNE_CONFERENCE_CALL_FRAME_H__

// A call's end-to-end encryption, its byte formats (docs/roadmap/ARIADNE_CALLS.md §4, CR3): the
// hello's signed bytes, a sender key's wrap for one member, the SFrame-shaped media frame, and its
// replay window. Each is a function of its inputs, with no state of the call's: call_e2ee (the
// session) holds the keys and calls these.
//
// Built on libsodium alone: crypto_kx's session keys (the caller's) for the wraps,
// XChaCha20-Poly1305 for a wrap, ChaCha20-Poly1305 (IETF) for a frame, crypto_kdf for a frame's key
// and salt. call_frame_available() says whether this build has it (a browser build does).

#include <array>
#include <cstddef>
#include <cstdint>
#include <cvc/media/media_frame.h>
#include <string>
#include <string_view>
#include <vector>

namespace cvc {
namespace ariadne {
namespace conference {

// Whether this build has libsodium (and its initialisation succeeded).
bool call_frame_available() noexcept;

constexpr std::size_t kCallKeyBytes = 32;      // a sender key, and a pairwise key
constexpr std::size_t kCallHelloBytes = 129;   // version, device key, ephemeral key, signature
constexpr std::size_t kCallWrapBytes = 76;     // kid (4), nonce (24), sealed sender key (32 + 16)
constexpr std::size_t kCallFrameTagBytes = 16; // what ChaCha20-Poly1305 adds
constexpr std::size_t kCallSframeHeaderMax =
    17;                                      // the config byte, then KID and CTR at 8 bytes each
constexpr std::uint32_t kCallLayerMax = 255; // a layer is one byte in the associated data

// The bytes a member's hello signs: "cvc-call-v1", then the call id, the member's pid, the digest
// of its call token (call_token_digest), its device key and its ephemeral key, each prefixed with
// its length (4 bytes, big-endian), as x9_signed_message frames its parts. The digest binds the
// hello to the token: a receiver hashes the call.token the relay shows at that pid, so another
// token naming the same device key does not verify. The hello itself stays kCallHelloBytes.
std::string call_hello_message(const std::string &call, const std::string &pid,
                               const std::string &token_digest, const std::string &device_key,
                               const std::string &ephemeral);
// BLAKE2b-256 (crypto_generichash, no key) of TOKEN's bytes, as the hello signs it; "" without
// libsodium.
std::string call_token_digest(const std::string &token);

// The wrap of sender key KEY (kCallKeyBytes) under KID, from member FROM to member TO, sealed with
// PAIRWISE (FROM's crypto_kx key for TO: its tx): kid (4 bytes, big-endian), a random nonce (24),
// and the key sealed with XChaCha20-Poly1305 (48), over "cvc-call-keys-v1", the call id, FROM's
// pid, TO's pid (each length-prefixed) and the kid (4, big-endian). "" when it cannot be made.
std::string call_wrap_key(const std::string &pairwise, std::uint32_t kid, const std::string &key,
                          const std::string &call, const std::string &from, const std::string &to);
// Open WRAPPED with PAIRWISE (TO's crypto_kx key for FROM: its rx): its kid and key, false when it
// is not FROM's wrap to TO in this call (or was altered).
bool call_unwrap_key(const std::string &pairwise, std::string_view wrapped, const std::string &call,
                     const std::string &from, const std::string &to, std::uint32_t &kid,
                     std::string &key);

// RFC 9605 §4.3's header: a config byte |X|K K K|Y|C C C|, then the KID and the CTR, each
// big-endian in as few bytes as hold it. A value up to 7 sits in K (C) with X (Y) 0; a larger one
// follows in K+1 (C+1) bytes, with X (Y) 1, the KID first.
std::string call_sframe_header(std::uint64_t kid, std::uint64_t ctr);
// The header at the start of PAYLOAD: its KID, CTR and length; false when PAYLOAD is too short
// for the header it announces.
bool call_sframe_parse(std::string_view payload, std::uint64_t &kid, std::uint64_t &ctr,
                       std::size_t &header_bytes);

// A sender key's frame key and salt (§4.4): key = crypto_kdf_derive_from_key(32, 1, "cvccall1",
// sender key), salt = the first 12 bytes of crypto_kdf_derive_from_key(16, 2, "cvccall1", sender
// key). Wiped when it goes.
struct call_frame_key {
  std::array<unsigned char, 32> key{};
  std::array<unsigned char, 12> salt{};
  bool ok = false; // derived
  call_frame_key() = default;
  explicit call_frame_key(const std::string &sender_key);
  ~call_frame_key();
  call_frame_key(const call_frame_key &) = default;
  call_frame_key &operator=(const call_frame_key &) = default;
};

// The nonce for CTR: the salt XOR CTR as a 12-byte big-endian number.
std::array<unsigned char, 12> call_frame_nonce(const call_frame_key &k, std::uint64_t ctr);

// The frame's associated data: HEADER, then the call id and every clear field of F, each
// length-prefixed: origin_node_id (the sender's pid), stream_id, codec, width (4 bytes,
// big-endian), height (4), layer (1), seq (8, big-endian two's complement), pts_seconds (its
// IEEE-754 binary64 bits, 8, big-endian), sample_rate (4) and channels (4).
std::string call_frame_ad(std::string_view header, const std::string &call, const media_frame &f);

// Seal F's payload in place, under K at KID and CTR: the header, the ciphertext and the tag. False
// (F untouched) when F's layer is above kCallLayerMax or K is not derived.
bool call_frame_seal(const call_frame_key &k, std::uint64_t kid, std::uint64_t ctr,
                     const std::string &call, media_frame &f);
// Open F's payload in place under K: the plaintext. False (F untouched) when F's layer is above
// kCallLayerMax (before anything is decrypted), the header is malformed, or the frame does not
// authenticate (another key, or anything in it or its clear fields altered).
bool call_frame_open(const call_frame_key &k, const std::string &call, media_frame &f);

// The call's safety code (§4.5): what members compare aloud to know no one sits between their
// devices. BLAKE2b (64 bytes, no key) over "cvc-call-safety-v1", the call id (length-prefixed) and
// DEVICE_KEYS (each 32 bytes: every present verified member's, this one's included), sorted and
// without repeats. The 64 bytes as eight 8-byte big-endian numbers: the first two below
// floor(2^64 / 10^10) * 10^10, each mod 10^10, are its 20 digits, shown in 4 groups of 5 ("01234
// 56789 01234 56789"); fewer than two such (about 10^-67) hashes again with a counter byte after
// the domain string. It changes only when the set of devices does, not when a member reconnects.
// "" without libsodium, or when a key is not 32 bytes.
std::string call_safety_code(const std::string &call, std::vector<std::string> device_keys);

// A sender key's replay window (§4.4): the highest counter taken and the 64 before it. A counter
// is fresh when it is above the highest, or within the 64 and not taken; accept() takes it, and is
// called only once the frame has authenticated.
class call_replay_window {
public:
  bool fresh(std::uint64_t ctr) const noexcept;
  void accept(std::uint64_t ctr) noexcept;

private:
  bool _any = false;
  std::uint64_t _top = 0;
  std::uint64_t _seen = 0; // bit i: _top - i was taken (bit 0 is _top)
};

} // namespace conference
} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_CONFERENCE_CALL_FRAME_H__

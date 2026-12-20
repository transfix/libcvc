/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// call_frame (call_frame.h, docs/roadmap/ARIADNE_CALLS.md §4): a call's byte formats. The frame's
// known answers were computed apart from libcvc, with Python's hashlib (BLAKE2b, as libsodium's
// crypto_kdf) and the cryptography package's ChaCha20-Poly1305 (IETF).

#include <cstdint>
#include <cstdlib>
#include <cvc/ariadne/conference/call_frame.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

namespace cf = cvc::ariadne::conference;

std::string hex(const void *p, std::size_t n) {
  static const char d[] = "0123456789abcdef";
  const auto *b = static_cast<const unsigned char *>(p);
  std::string s;
  for (std::size_t i = 0; i < n; ++i) {
    s.push_back(d[b[i] >> 4]);
    s.push_back(d[b[i] & 15]);
  }
  return s;
}
std::string hex(const std::string &s) { return hex(s.data(), s.size()); }
std::string hex(const std::vector<std::uint8_t> &v) { return hex(v.data(), v.size()); }

std::string bytes_0_to_31() {
  std::string s;
  for (int i = 0; i < 32; ++i)
    s.push_back(static_cast<char>(i));
  return s;
}

// The known answer's frame: a mic chunk from alice_1 in call c1.
cvc::media_frame kat_frame() {
  cvc::media_frame f;
  f.origin_node_id = "alice_1";
  f.stream_id = "mic";
  f.codec = "opus";
  f.seq = 42;
  f.pts_seconds = 1.25;
  f.sample_rate = 48000;
  f.channels = 1;
  const std::string plain = "one opus frame";
  f.payload.assign(plain.begin(), plain.end());
  return f;
}

// A build with libsodium must run these, not skip them (CVC_REQUIRE_E2EE).
#define REQUIRE_SODIUM()                                                                           \
  do {                                                                                             \
    if (!cf::call_frame_available()) {                                                             \
      if (std::getenv("CVC_REQUIRE_E2EE"))                                                         \
        FAIL() << "this build has no libsodium";                                                   \
      GTEST_SKIP() << "no libsodium";                                                              \
    }                                                                                              \
  } while (0)

TEST(CallFrame, TheHelloSignsItsPartsLengthPrefixed) {
  const std::string m = cf::call_hello_message("c1", "alice_1", "TD", "DK", "EPH");
  EXPECT_EQ(m, std::string("cvc-call-v1") + std::string("\0\0\0\x02", 4) + "c1" +
                   std::string("\0\0\0\x07", 4) + "alice_1" + std::string("\0\0\0\x02", 4) + "TD" +
                   std::string("\0\0\0\x02", 4) + "DK" + std::string("\0\0\0\x03", 4) + "EPH");
}

TEST(CallFrame, TheTokenDigestIsBlake2b256) {
  REQUIRE_SODIUM();
  // Computed apart from libcvc: Python's hashlib.blake2b(b"abc", digest_size=32).
  EXPECT_EQ(hex(cf::call_token_digest("abc")),
            "bddd813c634239723171ef3fee98579b94964e3bb1cb3e427262c8c068d52319");
}

TEST(CallFrame, TheSframeHeaderIsRfc9605s) {
  const struct {
    std::uint64_t kid, ctr;
    const char *hex;
  } cases[] = {
      {0, 0, "00"},
      {7, 7, "77"},
      {8, 8, "880808"},
      {255, 255, "88ffff"},
      {256, 256, "9901000100"},
      {3, 300, "39012c"},
      {3, UINT64_MAX, "3fffffffffffffffff"},
      {UINT64_MAX, 0, "f0ffffffffffffffff"},
  };
  for (const auto &c : cases) {
    const std::string h = cf::call_sframe_header(c.kid, c.ctr);
    EXPECT_EQ(hex(h), c.hex) << c.kid << " " << c.ctr;
    std::uint64_t kid = 1, ctr = 1;
    std::size_t n = 0;
    ASSERT_TRUE(cf::call_sframe_parse(h + "rest", kid, ctr, n));
    EXPECT_EQ(kid, c.kid);
    EXPECT_EQ(ctr, c.ctr);
    EXPECT_EQ(n, h.size());
    EXPECT_FALSE(cf::call_sframe_parse(h.substr(0, h.size() - 1), kid, ctr, n))
        << "a header cut short does not parse";
  }
}

TEST(CallFrame, TheFrameKeyAndNonceAreTheKnownAnswer) {
  REQUIRE_SODIUM();
  const cf::call_frame_key k(bytes_0_to_31());
  ASSERT_TRUE(k.ok);
  EXPECT_EQ(hex(k.key.data(), k.key.size()),
            "955ad61ee4499aad92047615a01a914e9145dfd660e9bbb50045bd5d3fc66f8c");
  EXPECT_EQ(hex(k.salt.data(), k.salt.size()), "a8481c05a769e0dc53d1fdaa");
  const auto n = cf::call_frame_nonce(k, 300);
  EXPECT_EQ(hex(n.data(), n.size()), "a8481c05a769e0dc53d1fc86");
  EXPECT_NE(cf::call_frame_nonce(k, 1), cf::call_frame_nonce(k, 2)) << "every counter its nonce";
}

TEST(CallFrame, AFrameSealsToTheKnownAnswerAndOpens) {
  REQUIRE_SODIUM();
  const cf::call_frame_key k(bytes_0_to_31());
  cvc::media_frame f = kat_frame();
  ASSERT_TRUE(cf::call_frame_seal(k, 3, 300, "c1", f));
  EXPECT_EQ(hex(f.payload), "39012cc60abbf4264f935335063b5187b1212e893d2e32e48364325f72af6a3904");
  ASSERT_TRUE(cf::call_frame_open(k, "c1", f));
  EXPECT_EQ(std::string(f.payload.begin(), f.payload.end()), "one opus frame");
}

TEST(CallFrame, ATamperedClearFieldFailsToOpen) {
  REQUIRE_SODIUM();
  const cf::call_frame_key k(bytes_0_to_31());
  cvc::media_frame sealed = kat_frame();
  ASSERT_TRUE(cf::call_frame_seal(k, 3, 300, "c1", sealed));
  const std::vector<std::pair<const char *, void (*)(cvc::media_frame &)>> tampers = {
      {"origin_node_id", [](cvc::media_frame &f) { f.origin_node_id = "mallory"; }},
      {"stream_id", [](cvc::media_frame &f) { f.stream_id = "camera"; }},
      {"codec", [](cvc::media_frame &f) { f.codec = "f32"; }},
      {"width", [](cvc::media_frame &f) { f.width = 1; }},
      {"height", [](cvc::media_frame &f) { f.height = 1; }},
      {"layer", [](cvc::media_frame &f) { f.layer = 1; }},
      {"seq", [](cvc::media_frame &f) { f.seq = 43; }},
      {"pts_seconds", [](cvc::media_frame &f) { f.pts_seconds = 1.2500001; }},
      {"sample_rate", [](cvc::media_frame &f) { f.sample_rate = 44100; }},
      {"channels", [](cvc::media_frame &f) { f.channels = 2; }},
      {"the header", [](cvc::media_frame &f) { f.payload[1] ^= 1; }},
      {"the ciphertext", [](cvc::media_frame &f) { f.payload[5] ^= 1; }},
      {"the tag", [](cvc::media_frame &f) { f.payload.back() ^= 1; }},
  };
  for (const auto &t : tampers) {
    cvc::media_frame f = sealed;
    t.second(f);
    EXPECT_FALSE(cf::call_frame_open(k, "c1", f)) << t.first;
    EXPECT_EQ(f.payload.size(), sealed.payload.size()) << t.first << ": left as it came";
  }
  cvc::media_frame other_call = sealed;
  EXPECT_FALSE(cf::call_frame_open(k, "c2", other_call)) << "another call's";
  std::string other_key = bytes_0_to_31();
  other_key[0] = 9;
  cvc::media_frame f = sealed;
  EXPECT_FALSE(cf::call_frame_open(cf::call_frame_key(other_key), "c1", f)) << "another key's";
  f = sealed;
  EXPECT_TRUE(cf::call_frame_open(k, "c1", f)) << "and untouched it opens";
}

TEST(CallFrame, ALayerAbove255IsNeitherSealedNorOpened) {
  REQUIRE_SODIUM();
  const cf::call_frame_key k(bytes_0_to_31());
  cvc::media_frame f = kat_frame();
  f.layer = 256;
  const std::vector<std::uint8_t> before = f.payload;
  EXPECT_FALSE(cf::call_frame_seal(k, 3, 300, "c1", f));
  EXPECT_EQ(f.payload, before);
  // A frame sealed at layer 0 whose layer reads 256 on the wire (the low byte the same): dropped
  // before anything is decrypted, so 256 and 0 never share the one byte.
  cvc::media_frame g = kat_frame();
  ASSERT_TRUE(cf::call_frame_seal(k, 3, 300, "c1", g));
  g.layer = 256;
  EXPECT_FALSE(cf::call_frame_open(k, "c1", g));
  g.layer = 0;
  EXPECT_TRUE(cf::call_frame_open(k, "c1", g));
}

TEST(CallFrame, AWrapOpensOnlyForItsMemberAndCall) {
  REQUIRE_SODIUM();
  const std::string pairwise(32, '\x11'), other(32, '\x22');
  const std::string key = bytes_0_to_31();
  const std::string w = cf::call_wrap_key(pairwise, 7, key, "c1", "alice_1", "bob_2");
  ASSERT_EQ(w.size(), cf::kCallWrapBytes);
  EXPECT_EQ(hex(w.substr(0, 4)), "00000007") << "the kid leads, in the clear";
  std::uint32_t kid = 0;
  std::string got;
  ASSERT_TRUE(cf::call_unwrap_key(pairwise, w, "c1", "alice_1", "bob_2", kid, got));
  EXPECT_EQ(kid, 7u);
  EXPECT_EQ(got, key);
  EXPECT_NE(cf::call_wrap_key(pairwise, 7, key, "c1", "alice_1", "bob_2"), w) << "a fresh nonce";
  // Moved to another member's slot, another call, the other way round, or under another key.
  EXPECT_FALSE(cf::call_unwrap_key(pairwise, w, "c1", "alice_1", "carol_3", kid, got));
  EXPECT_FALSE(cf::call_unwrap_key(pairwise, w, "c2", "alice_1", "bob_2", kid, got));
  EXPECT_FALSE(cf::call_unwrap_key(pairwise, w, "c1", "bob_2", "alice_1", kid, got));
  EXPECT_FALSE(cf::call_unwrap_key(other, w, "c1", "alice_1", "bob_2", kid, got));
  std::string changed_kid = w;
  changed_kid[3] = 8; // the clear kid is in the associated data
  EXPECT_FALSE(cf::call_unwrap_key(pairwise, changed_kid, "c1", "alice_1", "bob_2", kid, got));
  EXPECT_FALSE(cf::call_unwrap_key(pairwise, w.substr(1), "c1", "alice_1", "bob_2", kid, got));
}

TEST(CallFrame, TheSafetyCodeIsTheKnownAnswerOverTheDevicesAlone) {
  REQUIRE_SODIUM();
  const std::string a(32, '\x01'), b(32, '\x02'), c(32, '\x03');
  // Computed apart from libcvc (Python's BLAKE2b-512 and the same rejection sampling).
  EXPECT_EQ(cf::call_safety_code("c1", {a, b}), "56267 19962 56742 80154");
  EXPECT_EQ(cf::call_safety_code("c1", {b, a, a}), "56267 19962 56742 80154")
      << "in any order, a device once";
  EXPECT_EQ(cf::call_safety_code("c1", {a, b, c}), "49206 19918 10041 16392") << "a device joins";
  EXPECT_EQ(cf::call_safety_code("c2", {a, b}), "83601 57371 30118 48654") << "another call";
  EXPECT_EQ(cf::call_safety_code("c1", {a, std::string(31, '\x02')}), "") << "not a key";
}

TEST(CallFrame, TheReplayWindowTakesEachCounterOnce) {
  cf::call_replay_window w;
  EXPECT_TRUE(w.fresh(0));
  w.accept(5);
  EXPECT_FALSE(w.fresh(5)) << "a repeat";
  EXPECT_TRUE(w.fresh(4)) << "an earlier one not yet taken";
  w.accept(4);
  EXPECT_FALSE(w.fresh(4));
  w.accept(100);
  EXPECT_TRUE(w.fresh(37)) << "within the 64 before the highest";
  EXPECT_FALSE(w.fresh(36)) << "older than the window";
  EXPECT_FALSE(w.fresh(5)) << "long gone";
  w.accept(37);
  EXPECT_FALSE(w.fresh(37));
  EXPECT_TRUE(w.fresh(101));
  w.accept(UINT64_MAX);
  EXPECT_FALSE(w.fresh(100)) << "the window moved past it";
}

} // namespace

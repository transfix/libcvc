/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// call_e2ee (call_e2ee.h, docs/roadmap/ARIADNE_CALLS.md §4): a call's members, each its own
// session over one room's tree, as each member's mirror of it would hold it. The test writes what
// the relay would (presence, each member's call.token and device.key); the members write their
// hellos, keys and acks, and seal and open each other's frames.

#include <cstdlib>
#include <ctime>
#include <cvc/ariadne/conference/call_e2ee.h>
#include <cvc/ariadne/conference/call_frame.h>
#include <cvc/ariadne/conference/room_intrinsics.h>
#include <cvc/ariadne/conference/room_net.h>
#include <cvc/core/app.h>
#include <cvc/net/call_token.h>
#include <cvc/net/oidc.h>
#include <cvc/state/state.h>
#include <cvc/state/state_device_key.h>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <string>

namespace {

namespace cf = cvc::ariadne::conference;
namespace cn = cvc::net;

const char *kIssuer = "https://txwtf.test";
const char *kAudience = "wss://relay.test";
const char *kCall = "c1";
const char *kRoom = "call-c1";

std::string b64url(const std::string &b) { return cn::oidc::base64url_encode(b); }

std::string seed(char c) { return std::string(32, c); }

// TX.WTF: its call key, and the tokens it signs.
struct txwtf {
  std::shared_ptr<const cvc::state_device_signer> key =
      cvc::state_device_signer::derive(seed('T'), "txwtf");
  cn::call_key_set keys() const {
    cn::call_key_set k;
    k.keys.push_back({"k1", key->public_key()});
    return k;
  }
  std::string token(const std::string &call, const std::string &sub, const std::string &name,
                    const std::string &dk) const {
    const std::int64_t now = static_cast<std::int64_t>(std::time(nullptr));
    const std::string header = R"({"alg":"EdDSA","typ":"cvc-call+jwt","kid":"k1"})";
    const std::string claims =
        std::string(R"({"iss":")") + kIssuer + R"(","aud":")" + kAudience + R"(","call":")" + call +
        R"(","sub":")" + sub + R"(","name":")" + name + R"(","guest":false,"dk":")" + b64url(dk) +
        R"(","max":8,"media":"video","iat":)" + std::to_string(now) + R"(,"exp":)" +
        std::to_string(now + 120) + R"(,"jti":")" + sub + R"("})";
    const std::string signing = b64url(header) + "." + b64url(claims);
    return signing + "." + b64url(key->sign(signing));
  }
};

// One member: its device key, its token, its session.
struct member {
  std::string pid;
  std::shared_ptr<const cvc::state_device_signer> device;
  std::string token;
  std::unique_ptr<cf::call_e2ee> e2ee;
};

// A call over one app's tree, as a relay and its members' mirrors would hold it.
struct call_room {
  cvc::app app;
  txwtf tx;
  std::map<std::string, member> members;
  double now = 100.0;

  std::string at(const std::string &pid, const std::string &rest) const {
    return cf::room_participant_path(kRoom, pid) + "." + rest;
  }
  void set(const std::string &path, const std::string &v) {
    cvc::state &n = app.root()(path);
    n.touch();
    n.value(v);
  }
  std::string get(const std::string &path) {
    cvc::state *n = app.root().findDescendant(path);
    return n ? n->value() : std::string();
  }

  // The relay admits PID: its token, device key and presence; then its session starts.
  member &admit(const std::string &pid, char device_seed, const std::string &call = kCall) {
    member &m = members[pid];
    m.pid = pid;
    m.device = cvc::state_device_signer::derive(seed(device_seed), kAudience);
    m.token = tx.token(call, "sub-" + pid, "name-" + pid, m.device->public_key());
    set(at(pid, "call.token"), m.token);
    cf::write_participant_device_key(app, kRoom, pid, m.device->public_key());
    set(at(pid, "presence.joined"), "1");
    cf::call_e2ee::options o;
    o.call = kCall;
    o.room = kRoom;
    o.pid = pid;
    o.base = "doc.relays." + pid;
    o.token = m.token;
    o.issuer = kIssuer;
    o.keys = tx.keys();
    o.signer = m.device;
    std::string why;
    m.e2ee = cf::call_e2ee::make(app, o, why);
    EXPECT_TRUE(m.e2ee) << pid << ": " << why;
    return m;
  }
  void leave(const std::string &pid) {
    set(at(pid, "presence.joined"), "0");
    members[pid].e2ee->stop();
  }
  // Every member steps, this many times, the clock moving DT each time.
  void step(int times = 3, double dt = 0.05) {
    for (int i = 0; i < times; ++i) {
      now += dt;
      for (auto &[pid, m] : members)
        if (m.e2ee && get(at(pid, "presence.joined")) == "1")
          m.e2ee->step(now);
    }
  }
};

cvc::media_frame mic_frame(const std::string &from, std::int64_t seq) {
  cvc::media_frame f;
  f.origin_node_id = from;
  f.stream_id = "mic";
  f.codec = "opus";
  f.seq = seq;
  f.pts_seconds = 0.02 * static_cast<double>(seq);
  f.sample_rate = 48000;
  f.channels = 1;
  const std::string plain = "voice " + std::to_string(seq);
  f.payload.assign(plain.begin(), plain.end());
  return f;
}

#define REQUIRE_E2EE()                                                                             \
  do {                                                                                             \
    if (!cf::call_frame_available() || !cvc::device_keys_available()) {                            \
      if (std::getenv("CVC_REQUIRE_E2EE"))                                                         \
        FAIL() << "this build cannot encrypt a call";                                              \
      GTEST_SKIP() << "no libsodium or device keys";                                               \
    }                                                                                              \
  } while (0)

TEST(CallE2ee, TwoMembersOpenEachOthersFramesAndNoReplay) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  r.step();
  EXPECT_EQ(r.get("doc.relays.alice_1.call.e2ee"), "on");
  EXPECT_EQ(r.get("doc.relays.alice_1.call.members.bob_2.name"), "name-bob_2");
  cvc::media_frame f = mic_frame("alice_1", 1);
  ASSERT_TRUE(a.e2ee->seal(f));
  EXPECT_NE(std::string(f.payload.begin(), f.payload.end()), "voice 1") << "sealed";
  cvc::media_frame copy = f;
  ASSERT_TRUE(b.e2ee->open(f));
  EXPECT_EQ(std::string(f.payload.begin(), f.payload.end()), "voice 1");
  EXPECT_FALSE(b.e2ee->open(copy)) << "a replayed frame is dropped";
  cvc::media_frame g = mic_frame("bob_2", 1);
  ASSERT_TRUE(b.e2ee->seal(g));
  ASSERT_TRUE(a.e2ee->open(g));
  r.step(25); // the counters are shown each second
  EXPECT_EQ(r.get("doc.relays.bob_2.media.alice_1.e2ee.ok"), "1");
  EXPECT_EQ(r.get("doc.relays.bob_2.media.alice_1.e2ee.failed"), "1");
}

TEST(CallE2ee, ATamperedClearFieldOrAnotherMembersFrameDoesNotOpen) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  r.step();
  cvc::media_frame f = mic_frame("alice_1", 1);
  ASSERT_TRUE(a.e2ee->seal(f));
  cvc::media_frame moved = f;
  moved.seq = 2;
  EXPECT_FALSE(b.e2ee->open(moved));
  cvc::media_frame reattributed = f;
  reattributed.origin_node_id = "carol_3"; // not a member B verified
  EXPECT_FALSE(b.e2ee->open(reattributed));
  EXPECT_TRUE(b.e2ee->open(f));
}

TEST(CallE2ee, ALeaverCannotOpenWhatIsSentAfterItLeft) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  member &c = r.admit("carol_3", 'c');
  r.step(30); // past the joins' switch
  const std::int64_t before = a.e2ee->sending_kid();
  cvc::media_frame f = mic_frame("alice_1", 1);
  ASSERT_TRUE(a.e2ee->seal(f));
  cvc::media_frame fc = f;
  EXPECT_TRUE(c.e2ee->open(fc)) << "carol, present, opens it";
  // Carol leaves: Alice's next step switches at once, and Carol never holds that key.
  r.set(r.at("carol_3", "presence.joined"), "0");
  a.e2ee->step(r.now += 0.01);
  EXPECT_GT(a.e2ee->sending_kid(), before) << "a new key at once";
  r.step();
  cvc::media_frame g = mic_frame("alice_1", 2);
  ASSERT_TRUE(a.e2ee->seal(g));
  cvc::media_frame gc = g;
  EXPECT_FALSE(c.e2ee->open(gc)) << "the leaver";
  EXPECT_TRUE(b.e2ee->open(g)) << "the one who stayed";
}

TEST(CallE2ee, AfterAJoinTheSenderWaitsForEveryMemberToHoldItsKeyOrASecond) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  r.admit("bob_2", 'b');
  r.step(30);
  const std::int64_t before = a.e2ee->sending_kid();
  // Carol is admitted and writes her hello; from then only Alice steps: no one acks her new key,
  // so she keeps the old one.
  member &c = r.admit("carol_3", 'c');
  c.e2ee->step(r.now += 0.01);
  a.e2ee->step(r.now += 0.01);
  a.e2ee->step(r.now += 0.5);
  EXPECT_EQ(a.e2ee->sending_kid(), before) << "waiting for the acks";
  a.e2ee->step(r.now += 0.6);
  EXPECT_GT(a.e2ee->sending_kid(), before) << "a second has passed";
  // With everyone stepping, a join switches as soon as each holds the key.
  call_room q;
  member &qa = q.admit("alice_1", 'a');
  q.admit("bob_2", 'b');
  q.step(30);
  const std::int64_t qbefore = qa.e2ee->sending_kid();
  q.admit("carol_3", 'c');
  q.step(4, 0.01); // well within the second
  EXPECT_GT(qa.e2ee->sending_kid(), qbefore) << "every member acked";
}

TEST(CallE2ee, APeerIsUsedOnlyWhenItsTokenDeviceKeyAndHelloAgree) {
  REQUIRE_E2EE();
  {
    call_room r; // a token from another call
    member &a = r.admit("alice_1", 'a');
    member &b = r.admit("bob_2", 'b');
    r.set(r.at("bob_2", "call.token"),
          r.tx.token("another", "sub-bob_2", "name-bob_2", b.device->public_key()));
    r.step();
    EXPECT_EQ(r.get("doc.relays.alice_1.call.members.bob_2.verified"), "0");
    cvc::media_frame f = mic_frame("bob_2", 1);
    ASSERT_TRUE(b.e2ee->seal(f));
    EXPECT_FALSE(a.e2ee->open(f));
  }
  {
    call_room r; // the relay publishes another device key for Bob
    member &a = r.admit("alice_1", 'a');
    r.admit("bob_2", 'b');
    cf::write_participant_device_key(
        r.app, kRoom, "bob_2",
        cvc::state_device_signer::derive(seed('x'), kAudience)->public_key());
    r.step();
    EXPECT_EQ(r.get("doc.relays.alice_1.call.members.bob_2.verified"), "0");
    EXPECT_EQ(r.get("doc.relays.alice_1.call.e2ee"), "waiting");
    (void)a;
  }
  {
    call_room r; // a swapped call.keys entry: Alice's wrap for Bob put in Carol's slot
    member &a = r.admit("alice_1", 'a');
    r.admit("bob_2", 'b');
    member &c = r.admit("carol_3", 'c');
    r.step(30);
    const std::string for_bob = r.get(r.at("alice_1", "call.keys.bob_2"));
    ASSERT_FALSE(for_bob.empty());
    r.set(r.at("alice_1", "call.keys.carol_3"), for_bob);
    // Carol takes what is in her slot: it is not Alice's wrap to her, so she holds no new key.
    c.e2ee->step(r.now += 0.01);
    cvc::media_frame f = mic_frame("alice_1", 1);
    ASSERT_TRUE(a.e2ee->seal(f));
    (void)c.e2ee->open(f); // the key she took before still opens what was sealed under it
    EXPECT_EQ(r.get(r.at("carol_3", "call.acks.alice_1")), std::to_string(a.e2ee->sending_kid()))
        << "her ack names the last key she really opened";
  }
}

// The safety code (§4.5): the same at every member, the same across a member's reconnect (a new
// hello and ephemeral key from the same device), and new when a device joins or leaves.
TEST(CallE2ee, TheSafetyCodeFollowsTheDevicesNotTheConnections) {
  REQUIRE_E2EE();
  call_room r;
  r.admit("alice_1", 'a');
  r.admit("bob_2", 'b');
  r.step(30);
  const std::string two = r.get("doc.relays.alice_1.call.safety");
  ASSERT_EQ(two.size(), 23u) << two;
  EXPECT_EQ(r.get("doc.relays.bob_2.call.safety"), two) << "both see the same";
  EXPECT_EQ(r.get("doc.relays.alice_1.call.safety_members"), "2");
  // Bob's next connection: a new session (a new ephemeral key and hello), the same device.
  r.admit("bob_2", 'b');
  r.step(30);
  EXPECT_EQ(r.get("doc.relays.alice_1.call.safety"), two) << "stable across a reconnect";
  EXPECT_EQ(r.get("doc.relays.bob_2.call.safety"), two);
  r.admit("carol_3", 'c');
  r.step(30);
  const std::string three = r.get("doc.relays.alice_1.call.safety");
  EXPECT_NE(three, two) << "a device joins";
  EXPECT_EQ(r.get("doc.relays.carol_3.call.safety"), three);
  EXPECT_EQ(r.get("doc.relays.alice_1.call.safety_members"), "3");
  r.leave("carol_3");
  r.step(30);
  EXPECT_EQ(r.get("doc.relays.alice_1.call.safety"), two) << "and leaves";
}

TEST(CallE2ee, AMemberWhoseOwnTokenDoesNotVerifyGetsNoSession) {
  REQUIRE_E2EE();
  call_room r;
  cf::call_e2ee::options o;
  o.call = kCall;
  o.room = kRoom;
  o.pid = "alice_1";
  o.base = "doc";
  o.issuer = kIssuer;
  o.keys = r.tx.keys();
  o.signer = cvc::state_device_signer::derive(seed('a'), kAudience);
  o.token = r.tx.token(kCall, "s", "n", o.signer->public_key());
  std::string why;
  cf::call_e2ee::options wrong_issuer = o;
  wrong_issuer.issuer = "https://elsewhere.test";
  EXPECT_FALSE(cf::call_e2ee::make(r.app, wrong_issuer, why));
  EXPECT_NE(why.find("own call token"), std::string::npos) << why;
  cf::call_e2ee::options other_device = o;
  other_device.signer = cvc::state_device_signer::derive(seed('z'), kAudience);
  EXPECT_FALSE(cf::call_e2ee::make(r.app, other_device, why));
  EXPECT_TRUE(cf::call_e2ee::make(r.app, o, why)) << why;
}

} // namespace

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
#include <cvc/ariadne/conference/relay_session.h>
#include <cvc/ariadne/conference/room_intrinsics.h>
#include <cvc/ariadne/conference/room_net.h>
#include <cvc/ariadne/term_graphics.h>
#include <cvc/ariadne/value.h> // a relay: block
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
  // Carol leaves: Alice's next step switches at once, and Carol never holds that key. A hostile
  // leaver still reads the tree, so Carol goes on stepping.
  const std::string wrap_for_carol = r.get(r.at("alice_1", "call.keys.carol_3"));
  r.set(r.at("carol_3", "presence.joined"), "0");
  a.e2ee->step(r.now += 0.01);
  EXPECT_GT(a.e2ee->sending_kid(), before) << "a new key at once";
  for (int i = 0; i < 5; ++i) {
    r.step(1);
    c.e2ee->step(r.now);
  }
  EXPECT_EQ(r.get(r.at("alice_1", "call.keys.carol_3")), wrap_for_carol)
      << "no wrap for her under the new kid";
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
    call_room r; // a swapped call.keys entry: Alice's new key for Bob put in Carol's slot
    member &a = r.admit("alice_1", 'a');
    member &b = r.admit("bob_2", 'b');
    member &c = r.admit("carol_3", 'c');
    r.step(30);
    const std::string carol_ack = r.get(r.at("carol_3", "call.acks.alice_1"));
    // Alice makes a new key (her counter spent), wrapped for Bob and Carol; before Carol reads
    // hers, the relay puts Bob's wrap in her slot.
    a.e2ee->set_counter_for_test(UINT64_MAX);
    cvc::media_frame spent = mic_frame("alice_1", 0);
    EXPECT_FALSE(a.e2ee->seal(spent));
    a.e2ee->step(r.now += 0.01);
    r.set(r.at("alice_1", "call.keys.carol_3"), r.get(r.at("alice_1", "call.keys.bob_2")));
    b.e2ee->step(r.now += 0.01);
    c.e2ee->step(r.now += 0.01);
    cvc::media_frame f = mic_frame("alice_1", 1);
    ASSERT_TRUE(a.e2ee->seal(f));
    cvc::media_frame fc = f;
    EXPECT_TRUE(b.e2ee->open(f)) << "Bob holds Alice's new key";
    EXPECT_FALSE(c.e2ee->open(fc)) << "Carol does not: the wrap in her slot is Bob's";
    EXPECT_EQ(r.get(r.at("carol_3", "call.acks.alice_1")), carol_ack) << "and she acks nothing new";
    r.step(25); // the counters are shown each second
    EXPECT_EQ(r.get("doc.relays.carol_3.media.alice_1.e2ee.nokey"), "1");
  }
  {
    call_room r; // Bob's slot holds a hello under another device key, then one not signed by his
    member &a = r.admit("alice_1", 'a');
    r.admit("bob_2", 'b');
    r.admit("carol_3", 'c');
    r.step();
    r.set(r.at("bob_2", "call.hello"), r.get(r.at("carol_3", "call.hello")));
    a.e2ee->step(r.now += 0.01);
    EXPECT_EQ(r.get("doc.relays.alice_1.call.members.bob_2.verified"), "0") << "another key's";
    EXPECT_EQ(r.get("doc.relays.alice_1.call.members.bob_2.why"),
              "its hello is another device key's")
        << "refused for its device key, before its signature is checked";
    call_room q;
    member &qa = q.admit("alice_1", 'a');
    q.admit("bob_2", 'b');
    q.step();
    std::string hello;
    ASSERT_TRUE(cvc::ariadne::gfx::base64_decode(q.get(q.at("bob_2", "call.hello")), hello));
    hello[100] ^= 1; // in the signature
    q.set(q.at("bob_2", "call.hello"),
          cvc::ariadne::gfx::base64_encode(reinterpret_cast<const unsigned char *>(hello.data()),
                                           hello.size()));
    qa.e2ee->step(q.now += 0.01);
    EXPECT_EQ(q.get("doc.relays.alice_1.call.members.bob_2.verified"), "0") << "not signed by it";
    EXPECT_EQ(q.get("doc.relays.alice_1.call.members.bob_2.why"),
              "its hello is not signed by its device key, for its token");
  }
  {
    call_room r; // another valid token naming Bob's device key, at Bob's pid (S4)
    member &a = r.admit("alice_1", 'a');
    member &b = r.admit("bob_2", 'b');
    r.step();
    EXPECT_EQ(r.get("doc.relays.alice_1.call.members.bob_2.verified"), "1");
    r.set(r.at("bob_2", "call.token"),
          r.tx.token(kCall, "sub-mallory", "name-mallory", b.device->public_key()));
    a.e2ee->step(r.now += 0.01);
    EXPECT_EQ(r.get("doc.relays.alice_1.call.members.bob_2.verified"), "0");
    EXPECT_EQ(r.get("doc.relays.alice_1.call.members.bob_2.why"),
              "its hello is not signed by its device key, for its token");
    for (const char *leaf : {"name", "sub", "guest"}) // nothing of a token it no longer verifies
      EXPECT_EQ(
          r.app.root().findDescendant(std::string("doc.relays.alice_1.call.members.bob_2.") + leaf),
          nullptr)
          << leaf;
    cvc::media_frame f = mic_frame("bob_2", 1);
    ASSERT_TRUE(b.e2ee->seal(f));
    EXPECT_FALSE(a.e2ee->open(f)) << "his hello signs his own token, not this one";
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

// B1: the relay shows an old wrap again. Its kid is not newer than one taken, so it is refused:
// no key comes back, and what was sealed under it does not open again in a fresh window.
TEST(CallE2ee, AnOldWrapShownAgainIsRefused) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  r.step(30);
  const std::string old_wrap = r.get(r.at("alice_1", "call.keys.bob_2"));
  const std::string old_ack = r.get(r.at("bob_2", "call.acks.alice_1"));
  std::vector<cvc::media_frame> recorded;
  for (int i = 0; i < 3; ++i) {
    cvc::media_frame f = mic_frame("alice_1", i);
    ASSERT_TRUE(a.e2ee->seal(f));
    recorded.push_back(f);
    cvc::media_frame live = f;
    ASSERT_TRUE(b.e2ee->open(live));
  }
  a.e2ee->set_counter_for_test(UINT64_MAX); // a new key for Alice
  cvc::media_frame spent = mic_frame("alice_1", 9);
  EXPECT_FALSE(a.e2ee->seal(spent));
  r.step(100); // 5 s: Bob takes it and lets the old one go
  EXPECT_NE(r.get(r.at("bob_2", "call.acks.alice_1")), old_ack);
  r.set(r.at("alice_1", "call.keys.bob_2"), old_wrap);
  b.e2ee->step(r.now += 0.01);
  EXPECT_NE(r.get(r.at("bob_2", "call.acks.alice_1")), old_ack) << "not taken again";
  for (cvc::media_frame f : recorded)
    EXPECT_FALSE(b.e2ee->open(f)) << "the recorded media does not play again";
}

// B1: the relay shows an old hello again, an epoch Alice replaced: it is refused, so her old
// epoch's keys and media do not come back.
TEST(CallE2ee, AnOldHelloShownAgainIsRefused) {
  REQUIRE_E2EE();
  call_room r;
  r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  r.step(30);
  const std::string old_token = r.get(r.at("alice_1", "call.token"));
  const std::string old_hello = r.get(r.at("alice_1", "call.hello"));
  cvc::media_frame f = mic_frame("alice_1", 1);
  ASSERT_TRUE(r.members["alice_1"].e2ee->seal(f));
  cvc::media_frame recorded = f;
  ASSERT_TRUE(b.e2ee->open(f));
  r.admit("alice_1", 'a'); // her next connection: a new hello
  r.step(30);
  EXPECT_EQ(r.get("doc.relays.bob_2.call.members.alice_1.verified"), "1");
  // The old hello with the token it signs (a hello alone would fail on the token's digest once
  // the clock passes a second, and the token's minting time with it).
  r.set(r.at("alice_1", "call.token"), old_token);
  r.set(r.at("alice_1", "call.hello"), old_hello);
  b.e2ee->step(r.now += 0.01);
  EXPECT_EQ(r.get("doc.relays.bob_2.call.members.alice_1.verified"), "0") << "no going back";
  EXPECT_EQ(r.get("doc.relays.bob_2.call.members.alice_1.why"),
            "its hello goes back to an ephemeral key it replaced");
  EXPECT_FALSE(b.e2ee->open(recorded));
}

// B1: the relay hides a member's whole subtree for a step and puts it back, its wrap included, or
// shows inputs that fail a check for a step and then the right ones again. The key comes back
// with its replay windows: what was recorded does not play again, and its live media opens.
TEST(CallE2ee, AMemberHiddenAndShownAgainComesBackWithItsWindows) {
  REQUIRE_E2EE();
  for (const bool hide_subtree : {true, false}) {
    SCOPED_TRACE(hide_subtree ? "its subtree hidden" : "a check failed");
    call_room r;
    member &a = r.admit("alice_1", 'a');
    member &b = r.admit("bob_2", 'b');
    r.step(30);
    std::vector<cvc::media_frame> recorded;
    for (int i = 0; i < 3; ++i) {
      cvc::media_frame f = mic_frame("alice_1", i);
      ASSERT_TRUE(a.e2ee->seal(f));
      recorded.push_back(f);
      cvc::media_frame live = f;
      ASSERT_TRUE(b.e2ee->open(live));
    }
    const std::string ack = r.get(r.at("bob_2", "call.acks.alice_1"));
    const std::string token = r.get(r.at("alice_1", "call.token"));
    if (hide_subtree) {
      const std::string hello = r.get(r.at("alice_1", "call.hello"));
      const std::string wrap = r.get(r.at("alice_1", "call.keys.bob_2"));
      const std::string dk = a.device->public_key();
      const std::string path = cf::room_participant_path(kRoom, "alice_1");
      cvc::state *parent = r.app.root().findDescendant(path.substr(0, path.rfind('.')));
      ASSERT_NE(parent, nullptr);
      ASSERT_TRUE(parent->removeChild("alice_1"));
      b.e2ee->step(r.now += 0.05);
      EXPECT_EQ(r.get("doc.relays.bob_2.call.members.alice_1.verified"), "") << "gone";
      r.set(r.at("alice_1", "call.token"), token);
      r.set(r.at("alice_1", "call.hello"), hello);
      r.set(r.at("alice_1", "call.keys.bob_2"), wrap);
      cf::write_participant_device_key(r.app, kRoom, "alice_1", dk);
      r.set(r.at("alice_1", "presence.joined"), "1");
    } else {
      r.set(r.at("alice_1", "call.token"), "not-a-token");
      b.e2ee->step(r.now += 0.05);
      EXPECT_EQ(r.get("doc.relays.bob_2.call.members.alice_1.verified"), "0");
      r.set(r.at("alice_1", "call.token"), token);
    }
    b.e2ee->step(r.now += 0.05);
    EXPECT_EQ(r.get("doc.relays.bob_2.call.members.alice_1.verified"), "1");
    EXPECT_EQ(r.get(r.at("bob_2", "call.acks.alice_1")), ack) << "the same key, taken back";
    for (cvc::media_frame f : recorded)
      EXPECT_FALSE(b.e2ee->open(f)) << "the recorded media does not play again";
    cvc::media_frame f = mic_frame("alice_1", 3);
    ASSERT_TRUE(a.e2ee->seal(f));
    EXPECT_TRUE(b.e2ee->open(f)) << "her live media opens";
  }
}

// S1: a peer's previous key opens what was in flight for a while after a newer one is taken, and
// then not, even if the sender has gone quiet.
TEST(CallE2ee, APeersOldKeyGoesAfterItsGrace) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  r.step(30);
  cvc::media_frame early = mic_frame("alice_1", 1), late = mic_frame("alice_1", 2);
  ASSERT_TRUE(a.e2ee->seal(early));
  ASSERT_TRUE(a.e2ee->seal(late));
  a.e2ee->set_counter_for_test(UINT64_MAX);
  cvc::media_frame spent = mic_frame("alice_1", 9);
  EXPECT_FALSE(a.e2ee->seal(spent));
  r.step(2, 0.05); // Bob takes the new key
  EXPECT_TRUE(b.e2ee->open(early)) << "in flight: within the grace";
  r.step(70, 0.05); // 3.5 s after it was taken
  EXPECT_FALSE(b.e2ee->open(late)) << "past it";
}

// S1: after a leave, a key taken before it goes in 3 s though no newer one comes: the relay holding
// back Alice's new wrap does not keep alive the old key Carol, who left, also holds.
TEST(CallE2ee, AfterALeaveTheKeysTakenBeforeItGoEvenWithNoNewerOne) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  r.admit("carol_3", 'c');
  r.step(30);
  const std::string old_wrap = r.get(r.at("alice_1", "call.keys.bob_2"));
  const std::string old_ack = r.get(r.at("bob_2", "call.acks.alice_1"));
  cvc::media_frame early = mic_frame("alice_1", 1), late = mic_frame("alice_1", 2);
  ASSERT_TRUE(a.e2ee->seal(early)); // as Carol could, with the relay, under that key
  ASSERT_TRUE(a.e2ee->seal(late));
  r.leave("carol_3");
  for (int i = 0; i < 70; ++i) { // 3.5 s, Alice's new wrap for Bob held back
    a.e2ee->step(r.now += 0.05);
    r.set(r.at("alice_1", "call.keys.bob_2"), old_wrap);
    b.e2ee->step(r.now);
    if (i == 10)
      EXPECT_TRUE(b.e2ee->open(early)) << "within 3 s of the leave";
  }
  EXPECT_EQ(r.get(r.at("bob_2", "call.acks.alice_1")), old_ack) << "no newer key was taken";
  EXPECT_FALSE(b.e2ee->open(late)) << "the old key has gone";
}

// N1: a frame that does not authenticate leaves no replay window behind, whatever its stream.
TEST(CallE2ee, AFrameThatDoesNotOpenAddsNoWindow) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  r.step(30);
  cvc::media_frame f = mic_frame("alice_1", 1);
  ASSERT_TRUE(a.e2ee->seal(f));
  const std::size_t before = b.e2ee->windows_for_test();
  for (int i = 0; i < 100; ++i) {
    cvc::media_frame forged = f; // Alice's real kid, on a stream of the relay's choosing
    forged.stream_id = "s" + std::to_string(i);
    EXPECT_FALSE(b.e2ee->open(forged));
  }
  EXPECT_EQ(b.e2ee->windows_for_test(), before);
  ASSERT_TRUE(b.e2ee->open(f));
  EXPECT_EQ(b.e2ee->windows_for_test(), before + 1) << "one for a stream that opened";
}

// L1: a key keeps replay windows for 16 streams at most, since its sender picks the stream ids; a
// frame on a 17th counts as failed.
TEST(CallE2ee, AKeyKeepsWindowsForSixteenStreamsAtMost) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  r.step(30);
  for (int i = 0; i < 20; ++i) {
    cvc::media_frame f = mic_frame("alice_1", i);
    f.stream_id = "s" + std::to_string(i);
    ASSERT_TRUE(a.e2ee->seal(f));
    EXPECT_EQ(b.e2ee->open(f), i < 16) << "stream " << i;
  }
  EXPECT_EQ(b.e2ee->windows_for_test(), 16u);
  cvc::media_frame again = mic_frame("alice_1", 100);
  again.stream_id = "s3";
  ASSERT_TRUE(a.e2ee->seal(again));
  EXPECT_TRUE(b.e2ee->open(again)) << "a stream it keeps still opens";
  r.step(25); // the counters are shown each second
  EXPECT_EQ(r.get("doc.relays.bob_2.media.alice_1.e2ee.failed"), "4");
}

// L1: a member that rekeys at will costs the others only its keys still in their time: a key that
// has gone is erased, and the epoch's newest kid still refuses an old wrap shown again.
TEST(CallE2ee, AMemberThatRekeysAtWillCostsOnlyItsKeysInTime) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  r.step(30);
  const std::string first_wrap = r.get(r.at("alice_1", "call.keys.bob_2"));
  for (int i = 0; i < 40; ++i) { // a new key each step, for 2 s
    a.e2ee->set_counter_for_test(UINT64_MAX);
    cvc::media_frame spent = mic_frame("alice_1", i);
    EXPECT_FALSE(a.e2ee->seal(spent));
    r.step(1);
    EXPECT_LE(b.e2ee->records_for_test(), 8u) << "step " << i;
  }
  const std::string newest = r.get(r.at("bob_2", "call.acks.alice_1"));
  EXPECT_EQ(newest, std::to_string(a.e2ee->sending_kid())) << "Bob holds her newest";
  r.step(80); // 4 s: every older key's time is up
  EXPECT_EQ(b.e2ee->records_for_test(), 1u) << "only her newest is kept";
  r.set(r.at("alice_1", "call.keys.bob_2"), first_wrap);
  b.e2ee->step(r.now += 0.05);
  EXPECT_EQ(r.get(r.at("bob_2", "call.acks.alice_1")), newest)
      << "her first key is not taken again";
  cvc::media_frame f = mic_frame("alice_1", 100);
  ASSERT_TRUE(a.e2ee->seal(f));
  EXPECT_TRUE(b.e2ee->open(f)) << "and her live media still opens";
}

// S5: a second join while a sender waits on its first does not take away the key it is still
// using, and does not put off its switch.
TEST(CallE2ee, TwoJoinsInASecondKeepTheKeyInUse) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  r.step(30);
  const auto alice_and_bob = [&](int times) {
    for (int i = 0; i < times; ++i) {
      a.e2ee->step(r.now += 0.05);
      b.e2ee->step(r.now);
    }
  };
  // Carol and Dave write their hellos and then do not step: they ack nothing, so Alice waits.
  member &c = r.admit("carol_3", 'c');
  c.e2ee->step(r.now += 0.01);
  alice_and_bob(1); // Carol verifies: Alice's first new key, which Bob takes
  const double first_join = r.now;
  const std::int64_t in_use = a.e2ee->sending_kid();
  alice_and_bob(3);
  member &d = r.admit("dave_4", 'd');
  d.e2ee->step(r.now += 0.01);
  alice_and_bob(1); // Dave verifies, a few steps later: her second new key, which Bob takes
  EXPECT_EQ(a.e2ee->sending_kid(), in_use) << "Alice still sends under her old key";
  EXPECT_EQ(r.get(r.at("bob_2", "call.acks.alice_1")), std::to_string(in_use + 2))
      << "Bob holds it and both new ones";
  bool switched = false;
  for (int i = 0; i < 30; ++i) { // 1.5 s, Alice sending all the while
    alice_and_bob(1);
    if (!switched && a.e2ee->sending_kid() != in_use) {
      switched = true;
      EXPECT_LT(r.now - first_join, 1.0 + 0.06) << "a second after the first join, not the second";
    }
    cvc::media_frame f = mic_frame("alice_1", 100 + i);
    ASSERT_TRUE(a.e2ee->seal(f));
    EXPECT_TRUE(b.e2ee->open(f)) << "step " << i;
  }
  EXPECT_TRUE(switched);
}

// S7: a member that left: what was in flight as it went opens, then nothing of it, and its state
// goes.
TEST(CallE2ee, AMemberThatLeftIsOpenedOnlyWithinItsGrace) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  r.step(30);
  cvc::media_frame in_flight = mic_frame("bob_2", 1), later = mic_frame("bob_2", 2);
  ASSERT_TRUE(b.e2ee->seal(in_flight));
  ASSERT_TRUE(b.e2ee->seal(later));
  r.set(r.at("bob_2", "presence.joined"), "0");
  a.e2ee->step(r.now += 0.5);
  EXPECT_TRUE(a.e2ee->open(in_flight)) << "within its grace";
  EXPECT_EQ(r.get("doc.relays.alice_1.call.members.bob_2.name"), "") << "its state goes";
  a.e2ee->step(r.now += 2.0);
  EXPECT_FALSE(a.e2ee->open(later)) << "past it";
}

// The edges: no key yet, a layer refused without spending a counter, a spent counter, and after
// stop().
TEST(CallE2ee, SealAndOpenAtTheEdges) {
  REQUIRE_E2EE();
  call_room r;
  member &a = r.admit("alice_1", 'a');
  member &b = r.admit("bob_2", 'b');
  cvc::media_frame early = mic_frame("alice_1", 0);
  EXPECT_FALSE(a.e2ee->seal(early)) << "before its first key";
  r.step(30);
  const auto ctr_of = [](const cvc::media_frame &f) {
    std::uint64_t kid = 0, ctr = 0;
    std::size_t n = 0;
    const std::string_view p(reinterpret_cast<const char *>(f.payload.data()), f.payload.size());
    EXPECT_TRUE(cf::call_sframe_parse(p, kid, ctr, n));
    return ctr;
  };
  cvc::media_frame f1 = mic_frame("alice_1", 1), wide = mic_frame("alice_1", 2),
                   f2 = mic_frame("alice_1", 3);
  ASSERT_TRUE(a.e2ee->seal(f1));
  wide.layer = 256;
  EXPECT_FALSE(a.e2ee->seal(wide));
  ASSERT_TRUE(a.e2ee->seal(f2));
  EXPECT_EQ(ctr_of(f2), ctr_of(f1) + 1) << "a layer refused spends no counter";
  const std::int64_t kid = a.e2ee->sending_kid();
  a.e2ee->set_counter_for_test(UINT64_MAX);
  cvc::media_frame spent = mic_frame("alice_1", 4);
  EXPECT_FALSE(a.e2ee->seal(spent)) << "a spent counter seals nothing";
  a.e2ee->step(r.now += 0.01);
  EXPECT_GT(a.e2ee->sending_kid(), kid) << "and makes a new key";
  cvc::media_frame f3 = mic_frame("alice_1", 5);
  EXPECT_TRUE(a.e2ee->seal(f3));
  b.e2ee->stop();
  EXPECT_FALSE(b.e2ee->open(f3)) << "nothing opens after stop()";
  cvc::media_frame f4 = mic_frame("bob_2", 1);
  EXPECT_FALSE(b.e2ee->seal(f4)) << "nor seals";
}

// ARIADNE_SPEC.md 2.4 and 8.6: a relay: block's x- keys are extension keys, which the reader
// ignores, as the schema allows them; any other key it does not take is refused.
TEST(CallE2ee, ARelayBlocksExtensionKeysAreIgnored) {
  const auto entry = [](const std::string &k, const std::string &v) {
    cvc::ariadne::Value::Entry e;
    e.first = k;
    e.second.scalar = v;
    return e;
  };
  cvc::ariadne::Value block;
  block.kind = cvc::ariadne::Value::Kind::Map;
  block.entries = {entry("url", "ws://127.0.0.1:1"), entry("room", "ops"),
                   entry("x-note", "the lab's relay")};
  cf::relay_join j;
  EXPECT_EQ(cf::relay_join_from_block(block, "doc.ari", j), "");
  EXPECT_EQ(j.url, "ws://127.0.0.1:1");
  EXPECT_EQ(j.room, "ops");
  block.entries.push_back(entry("rooom", "ops"));
  EXPECT_NE(cf::relay_join_from_block(block, "doc.ari", j).find("unknown key 'rooom'"),
            std::string::npos);
}

// S2: a call's token on a link that is not a call's is refused before anything is dialed.
TEST(CallE2ee, ACallsTokenOnAnotherLinkIsRefused) {
  cvc::app app;
  cf::relay_session s(app);
  cf::relay_join j;
  j.url = "ws://127.0.0.1:1";
  j.room = kRoom;
  j.token = "cvc-call.a.b.c";
  const std::string why = s.begin(j);
  EXPECT_NE(why.find("a call's token opens only a call's link"), std::string::npos) << why;
  // Nor behind another token: the WebSocket relay would read the comma as two subprotocols.
  cf::relay_session t(app);
  j.token = "x,cvc-call.a.b.c";
  const std::string hidden = t.begin(j);
  EXPECT_NE(hidden.find("is not one token"), std::string::npos) << hidden;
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

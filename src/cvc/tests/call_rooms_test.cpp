/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A relay's call rooms (call_rooms.h, docs/roadmap/ARIADNE_CALLS.md §2, CR1), without transports:
// the gate's steps on tokens minted here, the room tree each step writes, the graces, server.calls,
// a stream's admission, and what the write gate lets a member write. The transports' side is
// call_rooms_relay_test.cpp; stock arisrv's is the arisrv_calls ctest.

#include <cvc/ariadne/conference/call_rooms.h>
#include <cvc/ariadne/conference/relay_links.h>
#include <cvc/ariadne/conference/room_write_gate.h>
#include <cvc/ariadne/principal.h> // set_scope_principal: a sandboxed scope
#include <cvc/ariadne/sandbox.h>   // sandbox_safe_verbs
#include <cvc/core/app.h>
#include <cvc/net/oidc.h>
#include <cvc/state/state.h>
#include <cvc/state/state_call_gate.h>
#include <cvc/state/state_change_journal.h>
#include <cvc/state/state_device_key.h>
#include <cvc/state/state_exec/exceptions.h> // field
#include <cvc/state/state_link_stats.h>
#include <cvc/state/state_peer_registry.h>
#include <gtest/gtest.h>
#include <string>
#include <vector>

namespace {

namespace rc = cvc::ariadne::conference;
namespace se = cvc::state_exec;

// The guest-challenge vector (AGuestChallengeIsSignedOverItsInstancesUrl), which Python's
// cryptography verifies too: the device's key for https://txwtf.test and its signature.
const char *kGuestVectorKey = "VVZoNof3jTEanpDxOmqY6YEO3FViyjCyAUBPpMUg6Vs";
const char *kGuestVectorSignature =
    "llar6YkHhyT99GT9SEJPa3vPsGkIYsUsHC4F9dm6_HSVKlGD0aW_abrutwhGwNv1zWqYZIHRV2PuShDYWmbFCQ";

const char *kIssuer = "https://txwtf.test";
const char *kAudience = "wss://relay.test";

std::string b64(const std::string &bytes) { return cvc::net::oidc::base64url_encode(bytes); }

// A relay's call rooms on clocks the test turns, with tokens it signs.
struct calls_fixture {
  std::shared_ptr<const cvc::state_device_signer> tx =
      cvc::state_device_signer::derive(std::string(32, 'x'), "txwtf.test");
  std::int64_t unix_s = 1'000'000;
  double mono_s = 100.0;
  std::vector<std::string> log;
  int jtis = 0;

  rc::call_rooms::options options() {
    rc::call_rooms::options o;
    o.issuer = kIssuer;
    o.audience = kAudience;
    o.unix_now = [this] { return unix_s; };
    o.steady_now = [this] { return mono_s; };
    o.log = [this](const std::string &line) { log.push_back(line); };
    return o;
  }
  std::unique_ptr<rc::call_rooms> make(rc::call_rooms::options o) {
    auto r = std::make_unique<rc::call_rooms>(std::move(o));
    cvc::net::call_key_set keys;
    keys.keys.push_back({"k1", tx->public_key()});
    r->set_keys(keys);
    return r;
  }
  std::unique_ptr<rc::call_rooms> make() { return make(options()); }

  struct claims {
    std::string call = "c1", sub = "42", name = "ada", media = "video";
    bool guest = false;
    int max = 8;
    std::string jti;               // "" makes a new one
    std::int64_t iat = 0, exp = 0; // 0: now, now + 120
    std::string dk = std::string(32, 'd');
  };
  std::string token(claims c) {
    if (c.jti.empty())
      c.jti = "j" + std::to_string(++jtis);
    if (c.iat == 0)
      c.iat = unix_s;
    if (c.exp == 0)
      c.exp = c.iat + 120;
    const std::string header = R"({"alg":"EdDSA","typ":"cvc-call+jwt","kid":"k1"})";
    const std::string payload =
        std::string(R"({"iss":")") + kIssuer + R"(","aud":")" + kAudience + R"(","call":")" +
        c.call + R"(","sub":")" + c.sub + R"(","name":")" + c.name + R"(","guest":)" +
        (c.guest ? "true" : "false") + R"(,"dk":")" + b64(c.dk) + R"(","max":)" +
        std::to_string(c.max) + R"(,"media":")" + c.media + R"(","iat":)" + std::to_string(c.iat) +
        R"(,"exp":)" + std::to_string(c.exp) + R"(,"jti":")" + c.jti + R"("})";
    const std::string signing = b64(header) + "." + b64(payload);
    return signing + "." + b64(tx->sign(signing));
  }
  std::shared_ptr<const cvc::state_call_member> member(rc::call_rooms &r, claims c,
                                                       std::string *reason = nullptr) {
    std::string why;
    auto m = r.check(token(std::move(c)), "test", "", why);
    if (reason)
      *reason = why;
    return m;
  }
};

std::string value_at(cvc::app &a, const std::string &path) {
  cvc::state *n = a.root().findDescendant(path);
  return n ? n->value() : std::string("<none>");
}
bool exists(cvc::app &a, const std::string &path) {
  return a.root().findDescendant(path) != nullptr;
}
std::string part(const std::string &room, const std::string &pid, const std::string &rest) {
  return "conf.rooms." + room + ".participants." + pid + "." + rest;
}

// Who: a connection, by address.
const int kConn1 = 1, kConn2 = 2, kConn3 = 3, kConn4 = 4;

} // namespace

TEST(CallRoomsTest, ACheckedTokenIsAMember) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  auto r = f.make();
  calls_fixture::claims c;
  c.guest = true;
  c.sub = "guest:9";
  c.media = "audio";
  c.max = 4;
  const std::string jwt = f.token(c);
  std::string reason;
  const auto m = r->check(jwt, "ws", "1.2.3.4:5", reason);
  ASSERT_TRUE(m) << reason;
  EXPECT_EQ(m->call, "c1");
  EXPECT_EQ(m->room, "call-c1");
  EXPECT_EQ(m->sub, "guest:9");
  EXPECT_EQ(m->name, "ada");
  EXPECT_TRUE(m->guest);
  EXPECT_FALSE(m->video);
  EXPECT_EQ(m->max, 4);
  EXPECT_EQ(m->device_key, std::string(32, 'd'));
  EXPECT_EQ(m->token, jwt);
  EXPECT_EQ(m->principal, "call:c1/guest:9");
}

TEST(CallRoomsTest, ATokenIsUsedOnce) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  auto r = f.make();
  calls_fixture::claims c;
  c.jti = "once";
  const std::string jwt = f.token(c);
  std::string reason;
  EXPECT_TRUE(r->check(jwt, "grpc", "", reason));
  EXPECT_FALSE(r->check(jwt, "grpc", "", reason)) << "a reused jti";
  EXPECT_EQ(reason, "refused");
  c.jti = "twice";
  EXPECT_TRUE(r->check(f.token(c), "grpc", "", reason)) << "another jti";
  EXPECT_EQ(r->totals().refused, 1u);
}

TEST(CallRoomsTest, RefusalsNameTheCallAndSubAndNeverTheToken) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  auto r = f.make();
  calls_fixture::claims c;
  c.iat = f.unix_s - 200;
  c.exp = f.unix_s - 31;
  const std::string late = f.token(c);
  std::string reason;
  EXPECT_FALSE(r->check(late, "ws", "1.2.3.4:5", reason));
  EXPECT_EQ(reason, "expired");
  c = calls_fixture::claims{};
  std::string forged = f.token(c);
  forged[forged.size() - 2] = forged[forged.size() - 2] == 'A' ? 'B' : 'A';
  EXPECT_FALSE(r->check(forged, "ws", "", reason));
  EXPECT_EQ(reason, "refused");
  ASSERT_EQ(f.log.size(), 2u);
  for (const std::string &line : f.log)
    EXPECT_EQ(line.find(late.substr(0, 40)), std::string::npos) << "never the token: " << line;
  EXPECT_NE(f.log[0].find("call c1: 42 refused (expired)"), std::string::npos) << f.log[0];
  EXPECT_NE(f.log[1].find("call c1: 42 (unverified) refused (refused)"), std::string::npos)
      << "what a token says before its signature verifies is anyone's: " << f.log[1];
  EXPECT_NE(f.log[1].find("signature"), std::string::npos) << f.log[1];
  EXPECT_EQ(r->totals().expired, 1u);
  EXPECT_EQ(r->totals().refused, 1u);

  // Without keys every token is refused.
  rc::call_rooms none(f.options());
  EXPECT_FALSE(none.check(f.token(calls_fixture::claims{}), "ws", "", reason));
  EXPECT_EQ(reason, "refused");
}

TEST(CallRoomsTest, ARoomTakesUpToItsCap) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  rc::call_rooms::options o = f.options();
  o.max_members = 3;
  auto r = f.make(std::move(o));
  calls_fixture::claims c;
  std::string reason;
  const auto m1 = f.member(*r, c), m2 = f.member(*r, c), m3 = f.member(*r, c), m4 = f.member(*r, c);
  ASSERT_TRUE(m1 && m2 && m3 && m4);
  EXPECT_TRUE(r->join(*m1, "a1", &kConn1, reason));
  EXPECT_TRUE(r->join(*m2, "a2", &kConn2, reason));
  EXPECT_TRUE(r->join(*m3, "a3", &kConn3, reason));
  EXPECT_FALSE(r->join(*m4, "a4", &kConn4, reason)) << "--call-max-members 3";
  EXPECT_EQ(reason, "full");
  // A token's max under the relay's caps the room for its holder.
  c.call = "c2";
  c.max = 2;
  const auto n1 = f.member(*r, c), n2 = f.member(*r, c), n3 = f.member(*r, c);
  EXPECT_TRUE(r->join(*n1, "b1", &kConn1, reason));
  EXPECT_TRUE(r->join(*n2, "b2", &kConn2, reason));
  EXPECT_FALSE(r->join(*n3, "b3", &kConn3, reason));
  EXPECT_EQ(reason, "full");
  EXPECT_EQ(r->totals().admitted, 5u);
  EXPECT_EQ(r->room_of("a2"), "call-c1");
  EXPECT_EQ(r->room_of("b1"), "call-c2");
  EXPECT_EQ(r->room_of("a4"), "");
  EXPECT_TRUE(r->in_room("call-c1", "a3"));
  EXPECT_FALSE(r->in_room("call-c2", "a3"));
}

TEST(CallRoomsTest, TheRelayHoldsAtMostItsRoomsMax) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  rc::call_rooms::options o = f.options();
  o.rooms_max = 1;
  o.grace_s = 5;
  auto r = f.make(std::move(o));
  calls_fixture::claims a, b;
  b.call = "c2";
  std::string reason;
  const auto ma = f.member(*r, a), mb = f.member(*r, b);
  ASSERT_TRUE(r->join(*ma, "a1", &kConn1, reason));
  EXPECT_FALSE(r->join(*mb, "b1", &kConn2, reason)) << "a second room";
  EXPECT_EQ(reason, "full");
  // The first room, empty, still counts until it is dropped.
  cvc::app app;
  r->leave(*ma, "a1", &kConn1);
  r->step(app);
  EXPECT_FALSE(r->join(*mb, "b1", &kConn2, reason));
  f.mono_s += 5;
  r->step(app);
  EXPECT_TRUE(r->join(*mb, "b1", &kConn2, reason)) << reason;
}

TEST(CallRoomsTest, ARoomIsMadeAtItsFirstJoinAndDroppedAfterTheGrace) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  rc::call_rooms::options o = f.options();
  o.grace_s = 30;
  auto r = f.make(std::move(o));
  cvc::app app;
  calls_fixture::claims c;
  c.guest = true;
  c.sub = "guest:7";
  c.name = "Bo";
  const std::string jwt = f.token(c);
  std::string reason;
  const auto m = r->check(jwt, "ws", "", reason);
  ASSERT_TRUE(m);
  EXPECT_FALSE(exists(app, "conf.rooms.call-c1"));
  ASSERT_TRUE(r->join(*m, "p1", &kConn1, reason));
  EXPECT_FALSE(exists(app, "conf.rooms.call-c1")) << "written on the room loop";
  r->step(app);
  EXPECT_EQ(value_at(app, part("call-c1", "p1", "call.sub")), "guest:7");
  EXPECT_EQ(value_at(app, part("call-c1", "p1", "call.guest")), "1");
  EXPECT_EQ(value_at(app, part("call-c1", "p1", "profile.name")), "Bo");
  EXPECT_EQ(value_at(app, part("call-c1", "p1", "call.token")), jwt);
  EXPECT_EQ(value_at(app, part("call-c1", "p1", "presence.joined")), "1");
  EXPECT_EQ(r->totals().rooms_made, 1u);

  r->leave(*m, "p1", &kConn1);
  EXPECT_EQ(r->room_of("p1"), "");
  r->step(app);
  EXPECT_EQ(value_at(app, part("call-c1", "p1", "presence.joined")), "0");
  f.mono_s += 29;
  r->step(app);
  EXPECT_TRUE(exists(app, "conf.rooms.call-c1")) << "within the grace";
  f.mono_s += 1;
  r->step(app);
  EXPECT_FALSE(exists(app, "conf.rooms.call-c1")) << "dropped after it";
  EXPECT_TRUE(exists(app, "conf.rooms")) << "the rest of the rooms stays";
  EXPECT_EQ(r->totals().rooms_dropped, 1u);
  EXPECT_EQ(r->totals().rooms, 0u);
  EXPECT_NE(f.log.back().find("call room call-c1 dropped"), std::string::npos) << f.log.back();
}

TEST(CallRoomsTest, AMemberBackWithinTheGraceKeepsTheRoom) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  auto r = f.make();
  cvc::app app;
  std::string reason;
  calls_fixture::claims c;
  const auto m = f.member(*r, c);
  ASSERT_TRUE(r->join(*m, "p1", &kConn1, reason));
  r->step(app);
  r->leave(*m, "p1", &kConn1);
  r->step(app);
  f.mono_s += 20;
  const auto back = f.member(*r, c); // a new token: one per connection
  ASSERT_TRUE(r->join(*back, "p1", &kConn2, reason));
  r->step(app);
  EXPECT_EQ(value_at(app, part("call-c1", "p1", "presence.joined")), "1");
  f.mono_s += 60;
  r->step(app);
  EXPECT_TRUE(exists(app, part("call-c1", "p1", "call.sub")));
  EXPECT_EQ(r->totals().rooms_dropped, 0u);
  EXPECT_EQ(r->totals().rooms_made, 1u);
}

TEST(CallRoomsTest, ALeaverIsRemovedAfterTheGraceWhileTheRoomLives) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  auto r = f.make();
  cvc::app app;
  std::string reason;
  calls_fixture::claims c;
  const auto a = f.member(*r, c), b = f.member(*r, c);
  ASSERT_TRUE(r->join(*a, "a", &kConn1, reason));
  ASSERT_TRUE(r->join(*b, "b", &kConn2, reason));
  r->step(app);
  r->leave(*b, "b", &kConn2);
  r->step(app);
  EXPECT_EQ(value_at(app, part("call-c1", "b", "presence.joined")), "0");
  f.mono_s += 30;
  r->step(app);
  EXPECT_FALSE(exists(app, "conf.rooms.call-c1.participants.b"));
  EXPECT_EQ(value_at(app, part("call-c1", "a", "presence.joined")), "1");
  const auto present = r->present();
  ASSERT_EQ(present.count("call-c1"), 1u);
  EXPECT_EQ(present.at("call-c1"), std::set<std::string>{"a"});
}

TEST(CallRoomsTest, TheSameMembersNextConnectionReplacesItsLast) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  auto r = f.make();
  std::string reason;
  calls_fixture::claims c;
  const auto first = f.member(*r, c), second = f.member(*r, c);
  ASSERT_TRUE(r->join(*first, "p1", &kConn1, reason));
  // The inbound gate let the member's next connection take the pid over (it was silent).
  ASSERT_TRUE(r->join(*second, "p1", &kConn2, reason));
  r->leave(*first, "p1", &kConn1);
  EXPECT_EQ(r->room_of("p1"), "call-c1") << "the old connection's close is not the member leaving";
  r->leave(*second, "p1", &kConn2);
  EXPECT_EQ(r->room_of("p1"), "");
  // Another member on a pid still held there is refused.
  const auto third = f.member(*r, c);
  ASSERT_TRUE(r->join(*third, "p2", &kConn3, reason));
  c.sub = "77";
  const auto other = f.member(*r, c);
  EXPECT_FALSE(r->join(*other, "p2", &kConn4, reason));
  EXPECT_EQ(reason, "refused");
}

TEST(CallRoomsTest, ServerCallsListsTheLiveRooms) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  auto r = f.make();
  std::string reason;
  calls_fixture::claims c;
  const auto a = f.member(*r, c);
  c.sub = "guest:5";
  c.guest = true;
  c.name = "Cy";
  const auto b = f.member(*r, c);
  ASSERT_TRUE(r->join(*a, "a", &kConn1, reason));
  ASSERT_TRUE(r->join(*b, "b", &kConn2, reason));
  f.mono_s += 12;
  std::vector<cvc::state_link_report> links(2);
  links[0].remote_node_id = "a";
  links[0].call = a;
  links[0].stats.bytes_in = 100;
  links[0].stats.bytes_out = 300;
  links[1].remote_node_id = "b";
  links[1].call = b;
  links[1].stats.bytes_in = 20;
  links[1].stats.bytes_out = 40;
  r->note_links(links);
  r->leave(*b, "b", &kConn2); // its bytes stay the room's

  const se::value_t v = r->list_value();
  const se::list_ptr *rooms = std::get_if<se::list_ptr>(&v.v);
  ASSERT_TRUE(rooms && *rooms);
  ASSERT_EQ((*rooms)->size(), 1u);
  const se::value_t &room = (**rooms)[0];
  const auto field = [&](const char *k) { return se::field(room, k); };
  ASSERT_TRUE(field("id") && field("members") && field("present") && field("age_s") &&
              field("bytes_in") && field("bytes_out") && field("room"));
  EXPECT_EQ(std::get<std::string>(field("id")->v), "c1");
  EXPECT_EQ(std::get<std::string>(field("room")->v), "call-c1");
  EXPECT_EQ(std::get<std::int64_t>(field("members")->v), 1);
  EXPECT_DOUBLE_EQ(std::get<double>(field("age_s")->v), 12.0);
  EXPECT_EQ(std::get<std::int64_t>(field("bytes_in")->v), 120);
  EXPECT_EQ(std::get<std::int64_t>(field("bytes_out")->v), 340);
  const se::list_ptr *present = std::get_if<se::list_ptr>(&field("present")->v);
  ASSERT_TRUE(present && *present);
  ASSERT_EQ((*present)->size(), 1u);
  const se::value_t &who = (**present)[0];
  EXPECT_EQ(std::get<std::string>(se::field(who, "pid")->v), "a");
  EXPECT_EQ(std::get<std::string>(se::field(who, "sub")->v), "42");
  EXPECT_EQ(std::get<std::string>(se::field(who, "name")->v), "ada");
  EXPECT_FALSE(std::get<bool>(se::field(who, "guest")->v));
}

TEST(CallRoomsTest, AStreamStaysInItsCallsRoom) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  auto r = f.make();
  std::string reason;
  calls_fixture::claims c;
  const auto a1 = f.member(*r, c), a2 = f.member(*r, c);
  c.call = "c2";
  const auto b1 = f.member(*r, c);
  ASSERT_TRUE(r->join(*a1, "a1", &kConn1, reason));
  ASSERT_TRUE(r->join(*a2, "a2", &kConn2, reason));
  ASSERT_TRUE(r->join(*b1, "b1", &kConn3, reason));
  const auto admit = [&](const std::string &room, const std::string &from, const std::string &to,
                         cvc::relay_stream_code &code) {
    cvc::relay_stream_request q;
    q.room = room;
    q.from_pid = from;
    q.to_pid = to;
    std::string why;
    return r->admit_stream(q, "main", code, why);
  };
  cvc::relay_stream_code code = cvc::relay_stream_code::error;
  EXPECT_TRUE(admit("call-c1", "a1", "a2", code));
  EXPECT_EQ(code, cvc::relay_stream_code::none) << "within the room";
  EXPECT_TRUE(admit("call-c1", "a1", "b1", code));
  EXPECT_EQ(code, cvc::relay_stream_code::refused) << "to another call's member";
  EXPECT_TRUE(admit("call-c2", "a1", "b1", code));
  EXPECT_EQ(code, cvc::relay_stream_code::refused) << "naming another call's room";
  EXPECT_TRUE(admit("main", "a1", "m", code));
  EXPECT_EQ(code, cvc::relay_stream_code::refused) << "a call member in the main room";
  EXPECT_TRUE(admit("call-c1", "m", "a1", code));
  EXPECT_EQ(code, cvc::relay_stream_code::refused) << "a main-room pid into a call room";
  EXPECT_FALSE(admit("main", "m", "n", code)) << "the main room's own, to judge as before";
}

TEST(CallRoomsTest, AMemberWritesOnlyItsOwnParticipantInItsRoom) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  auto r = f.make();
  std::string reason;
  const auto m = f.member(*r, calls_fixture::claims{});
  ASSERT_TRUE(r->join(*m, "a1", &kConn1, reason));
  rc::room_write_gate gate("main");
  gate.set_call_rooms([&r](const std::string &pid) { return r->room_of(pid); });
  const auto may = [&](const std::string &pid, const std::string &path,
                       cvc::state_mutation_op op = cvc::state_mutation_op::set_value) {
    return gate.may_write(pid, path, op);
  };
  for (const char *own :
       {"voice.talking", "video.off", "call.hello", "call.keys.a2", "call.acks.a2"})
    EXPECT_TRUE(may("a1", part("call-c1", "a1", own))) << own;
  for (const char *relays :
       {"call.sub", "call.guest", "call.token", "presence.joined", "net.relay.rtt_ms",
        "net.anything", "device", "device.key", "profile.name", "streams.camera.ready",
        "profile.color", "call.other", "call.keys", "call.keys.a2.x", "voice", "media.x"})
    EXPECT_FALSE(may("a1", part("call-c1", "a1", relays))) << relays;
  EXPECT_FALSE(may("a1", part("call-c1", "a2", "voice.talking"))) << "another member";
  EXPECT_FALSE(may("a1", part("main", "a1", "voice.talking"))) << "the main room";
  EXPECT_FALSE(may("a1", part("call-c2", "a1", "voice.talking"))) << "another call";
  EXPECT_FALSE(may("a1", "conf.rooms.call-c1.topic")) << "the room's own";
  const auto del = cvc::state_mutation_op::delete_subtree;
  EXPECT_TRUE(may("a1", part("call-c1", "a1", "call.keys"), del));
  EXPECT_TRUE(may("a1", part("call-c1", "a1", "call.acks.a2"), del));
  EXPECT_FALSE(may("a1", part("call-c1", "a1", "voice"), del));
  EXPECT_FALSE(may("a1", part("call-c1", "a1", "call"), del)) << "it holds call.sub";
  EXPECT_FALSE(may("a1", part("call-c1", "a1", "presence"), del));
  EXPECT_FALSE(may("a1", "conf.rooms.call-c1.participants.a1", del));
  // A main-room participant is as before, and never writes a call room.
  EXPECT_TRUE(may("m", part("main", "m", "voice.talking")));
  EXPECT_TRUE(may("m", part("main", "m", "presence.joined")));
  EXPECT_FALSE(may("m", part("call-c1", "m", "voice.talking")));
  // Once it leaves, its pid is the main room's again.
  r->leave(*m, "a1", &kConn1);
  EXPECT_FALSE(may("a1", part("call-c1", "a1", "voice.talking")));
  EXPECT_TRUE(may("a1", part("main", "a1", "voice.talking")));
}

TEST(CallRoomsTest, TheFiltersKeepEachRoomApart) {
  EXPECT_TRUE(cvc::state_is_call_room_path("conf.rooms.call-c1"));
  EXPECT_TRUE(cvc::state_is_call_room_path("conf.rooms.call-c1.participants.a"));
  EXPECT_FALSE(cvc::state_is_call_room_path("conf.rooms.call-"));
  EXPECT_FALSE(cvc::state_is_call_room_path("conf.rooms.calls"));
  EXPECT_FALSE(cvc::state_is_call_room_path("conf.rooms.main.participants.call-x"));
  EXPECT_FALSE(cvc::state_is_call_room_path("conf.rooms"));

  const auto scope = cvc::state_call_room_scope("call-c1");
  EXPECT_TRUE(scope->deliver("conf.rooms.call-c1.participants.a.call.sub"));
  EXPECT_FALSE(scope->deliver("conf.rooms.call-c10.participants.a"));
  EXPECT_FALSE(scope->deliver("conf.rooms.main.participants.a"));
  EXPECT_FALSE(scope->deliver("conf.rooms.call-c2"));
  EXPECT_TRUE(scope->delivers_below("conf.rooms"));

  const auto hidden = cvc::state_call_rooms_hidden(nullptr);
  EXPECT_TRUE(hidden->deliver("conf.rooms.main.participants.a"));
  EXPECT_TRUE(hidden->deliver("ui.anything"));
  EXPECT_FALSE(hidden->deliver("conf.rooms.call-c1.participants.a"));
  EXPECT_FALSE(hidden->delivers_below("conf.rooms.call-c1"));
  EXPECT_TRUE(hidden->delivers_below("conf.rooms"));
  const auto inner =
      std::make_shared<cvc::state_prefix_filter>(std::vector<std::string>{"conf.rooms"});
  const auto both = cvc::state_call_rooms_hidden(inner);
  EXPECT_TRUE(both->deliver("conf.rooms.main.x"));
  EXPECT_FALSE(both->deliver("ui.x")) << "the inner scope still holds";
  EXPECT_FALSE(both->deliver("conf.rooms.call-c1.x"));
}

TEST(CallRoomsTest, AMembersMediaIsItsMicAndItsTokensCamera) {
  cvc::state_call_member video, audio;
  video.video = true;
  EXPECT_TRUE(cvc::state_call_media_allowed(video, "mic"));
  EXPECT_TRUE(cvc::state_call_media_allowed(video, "camera"));
  EXPECT_FALSE(cvc::state_call_media_allowed(video, "screen"));
  EXPECT_FALSE(cvc::state_call_media_allowed(video, ""));
  EXPECT_TRUE(cvc::state_call_media_allowed(audio, "mic"));
  EXPECT_FALSE(cvc::state_call_media_allowed(audio, "camera"));

  // 80 kbit/s is 10000 bytes a second, a bucket of one second's.
  cvc::state_call_meter meter;
  const std::int64_t s = 1'000'000'000;
  EXPECT_TRUE(meter.take(6000, 80.0, 0));
  EXPECT_TRUE(meter.take(4000, 80.0, 0));
  EXPECT_FALSE(meter.take(1, 80.0, 0)) << "the second's budget is spent";
  EXPECT_TRUE(meter.take(5000, 80.0, s / 2)) << "half a second refills half";
  EXPECT_FALSE(meter.take(1000, 80.0, s / 2));
  EXPECT_TRUE(meter.take(10000, 80.0, 10 * s)) << "a full bucket, never more";
  EXPECT_FALSE(meter.take(1, 80.0, 10 * s));
  EXPECT_EQ(meter.dropped(), 3u);
  EXPECT_TRUE(meter.take(1 << 20, 0.0, 0)) << "0: no limit";
}

// A pid is one segment of the room's paths: the tree trims and skips segments, so "a1." or " a1"
// would land on a1's keys, which the relay owns.
TEST(CallRoomsTest, OnlyAnIdentifierIsAPid) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  auto r = f.make();
  cvc::app app;
  std::string reason;
  const auto a1 = f.member(*r, calls_fixture::claims{});
  ASSERT_TRUE(r->join(*a1, "a1", &kConn1, reason));
  for (const std::string &bad : {std::string("a1."), std::string(" a1"), std::string("a1 "),
                                 std::string(""), std::string(" "), std::string("_x"),
                                 std::string("1a"), std::string("a.b"), std::string(65, 'p')}) {
    const auto m = f.member(*r, calls_fixture::claims{});
    EXPECT_FALSE(r->join(*m, bad, &kConn2, reason)) << "'" << bad << "'";
    EXPECT_EQ(reason, "refused") << "'" << bad << "'";
  }
  const auto ok = f.member(*r, calls_fixture::claims{});
  EXPECT_TRUE(r->join(*ok, std::string(64, 'p'), &kConn2, reason)) << "64 bytes is one";
  r->step(app);
  EXPECT_EQ(value_at(app, part("call-c1", "a1", "call.sub")), "42");
  EXPECT_EQ(r->present().at("call-c1").size(), 2u) << "no participant for a refused pid";
}

// A member's pid stays its own through its grace: what it wrote there (its hello, its keys) is
// still in the tree, and another member taking the pid would pass for it.
TEST(CallRoomsTest, AnotherMembersPidIsRefusedThroughItsGrace) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  auto r = f.make();
  cvc::app app;
  std::string reason;
  calls_fixture::claims c;
  const auto first = f.member(*r, c);
  ASSERT_TRUE(r->join(*first, "p1", &kConn1, reason));
  r->step(app);
  r->leave(*first, "p1", &kConn1);
  r->step(app);
  c.sub = "77";
  const auto other = f.member(*r, c);
  EXPECT_FALSE(r->join(*other, "p1", &kConn2, reason)) << "within the grace";
  EXPECT_EQ(reason, "refused");
  c.sub = "42";
  const auto back = f.member(*r, c);
  EXPECT_TRUE(r->join(*back, "p1", &kConn3, reason)) << "the same member back";
  r->leave(*back, "p1", &kConn3);
  f.mono_s += 30;
  r->step(app); // the grace has passed: its subtree goes, and the room with it
  EXPECT_FALSE(exists(app, "conf.rooms.call-c1.participants.p1"));
  c.sub = "77";
  const auto later = f.member(*r, c);
  EXPECT_TRUE(r->join(*later, "p1", &kConn4, reason)) << "after it, the pid is free";
}

// An empty key set is one: under it every token is refused, so a key is revoked by leaving it
// out of the file.
TEST(CallRoomsTest, AnEmptyKeySetRefusesEveryToken) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  calls_fixture f;
  auto r = f.make();
  std::string reason;
  EXPECT_TRUE(f.member(*r, calls_fixture::claims{}, &reason)) << reason;
  const std::optional<cvc::net::call_key_set> none = cvc::net::parse_call_keys(R"({"keys":[]})");
  ASSERT_TRUE(none);
  r->set_keys(*none);
  EXPECT_EQ(r->key_count(), 0u);
  EXPECT_FALSE(f.member(*r, calls_fixture::claims{}, &reason));
  EXPECT_EQ(reason, "refused");
  EXPECT_NE(f.log.back().find("no call keys are loaded"), std::string::npos) << f.log.back();
}

// device-sign-challenge's bytes (relay_links.h, cy-pca/txwtf CALLS_AND_GUESTS.md §1): the label, a
// NUL, the instance's URL, a NUL and the challenge, signed with the device's key for that URL. The
// vector below is libcvc's (device seed the bytes 0x41 to 0x60, from which libcvc derives the key
// for the URL); TX.WTF's own (cy-pca/txwtf#61) is checked against the same bytes after it.
TEST(CallRoomsTest, AGuestChallengeIsSignedOverItsInstancesUrl) {
  const std::string m = rc::guest_challenge_message("https://tx.test", "ch4llenge");
  EXPECT_EQ(m, std::string("txwtf-guest-v1\0https://tx.test\0ch4llenge", 40));
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  std::string seed;
  for (int i = 0x41; i <= 0x60; ++i)
    seed.push_back(static_cast<char>(i));
  const std::string url = "https://txwtf.test";
  const std::string challenge = "AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8";
  const rc::guest_signature g = rc::sign_guest_challenge(seed, url, challenge);
  ASSERT_FALSE(g.key.empty());
  EXPECT_EQ(g.key, kGuestVectorKey);
  EXPECT_EQ(g.signature, kGuestVectorSignature);
  const auto unb64 = [](const std::string &t) {
    return cvc::net::oidc::base64url_decode(t).value_or("");
  };
  // Verified over exactly the bytes TX.WTF builds: "txwtf-guest-v1\0" + URL + "\0" + CHALLENGE.
  const std::string bytes = std::string("txwtf-guest-v1", 14) + '\0' + url + '\0' + challenge;
  EXPECT_TRUE(cvc::verify_device_proof(unb64(g.key), bytes, unb64(g.signature)));
  EXPECT_FALSE(cvc::verify_device_proof(unb64(g.key), bytes + "x", unb64(g.signature)));
  EXPECT_FALSE(cvc::verify_device_proof(
      unb64(g.key), rc::guest_challenge_message("https://other.test", challenge),
      unb64(g.signature)))
      << "another instance's";
  // TX.WTF's side of the same vector (cy-pca/txwtf#61, C1a's test_the_shared_signature_vector),
  // signed there with the raw Ed25519 seed 0x21..0x40: the same message, byte for byte, and its key
  // and signature verify over the message built here.
  std::string hex;
  for (const unsigned char ch : rc::guest_challenge_message(url, challenge)) {
    static constexpr char digits[] = "0123456789abcdef";
    hex.push_back(digits[ch >> 4]);
    hex.push_back(digits[ch & 15]);
  }
  EXPECT_EQ(hex, "74787774662d67756573742d76310068747470733a2f2f74787774662e7465"
                 "73740041414543417751464267634943516f4c4441304f4478415245684d55"
                 "4652595847426b6147787764486838");
  EXPECT_TRUE(cvc::verify_device_proof(
      unb64("5_FioQvsVZr-oZXk3OhLaVaNXSywlj60RsBoXisX8vA"),
      rc::guest_challenge_message(url, challenge),
      unb64("BlEWqqBK-"
            "bTYVXvaiJFHFEoauUD7Ejx4PjTYVxFg8mA9t27LS4H7v3SqHWoV9vbmjAXptXZNTWx9Ea2wWAyaBg")))
      << "TX.WTF's signature over libcvc's bytes";
  // Nothing with a NUL in it is signed: the message's fields are NUL-separated.
  EXPECT_TRUE(rc::sign_guest_challenge(seed, url, std::string("a\0b", 3)).key.empty());
  EXPECT_TRUE(
      rc::sign_guest_challenge(seed, std::string("https://a\0b", 11), challenge).key.empty());
  EXPECT_TRUE(rc::sign_guest_challenge(seed, url, "").key.empty());
}

// A sandboxed application never signs with this device's keys or learns them, and opens a link only
// to a relay its own network reaches; a local program may do all of it.
TEST(CallRoomsTest, ASandboxedApplicationIsHeldToItsOwn) {
  for (const char *verb :
       {"relay-open", "relay-close", "relay-device-key", "device-sign-challenge"})
    for (const std::string_view safe : cvc::ariadne::sandbox_safe_verbs())
      EXPECT_NE(safe, verb) << verb << " is no sandbox's unless its shell grants it";
  cvc::app app;
  cvc::ariadne::ScopePrincipal remote;
  remote.principal = "remote:https://app.example.org";
  ASSERT_EQ(cvc::ariadne::set_scope_principal(app, "shell.includes.app", remote), "");
  for (const char *verb : {"relay-device-key", "device-sign-challenge"}) {
    EXPECT_EQ(rc::relay_link_refusal(app, "", verb, "https://txwtf.test"), "") << verb;
    EXPECT_NE(rc::relay_link_refusal(app, "shell.includes.app", verb, "https://txwtf.test"), "")
        << verb;
    EXPECT_NE(rc::relay_link_refusal(app, "shell.includes.app.inner", verb, "https://txwtf.test"),
              "")
        << verb << " under it";
  }
  EXPECT_EQ(rc::relay_link_refusal(app, "", "relay-open", "ws://relay.test:7702"), "");
  EXPECT_NE(rc::relay_link_refusal(app, "shell.includes.app", "relay-open", "ws://relay.test:7702"),
            "")
      << "this host's network is off for it";
}

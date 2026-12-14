/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Call rooms on a relay's transports (docs/roadmap/ARIADNE_CALLS.md §2, CR1), on loopback. A
// relay is assembled as arisrv assembles one with --call-keys: gRPC and WebSocket bridged, a
// whole-tree shard on "conf", the room's write gate, the call rooms as the call gate, device pins,
// a media router and a stream table. Its clients are call members holding tokens minted here, each
// proving its device key, and a client of the main room. Each case checks what the clients
// actually got: their trees, their media and their streams.

#include <atomic>
#include <chrono>
#include <cvc/ariadne/conference/call_rooms.h>
#include <cvc/ariadne/conference/room_write_gate.h>
#include <cvc/core/app.h>
#include <cvc/media/media_router.h>
#include <cvc/net/oidc.h>
#include <cvc/state/relay_streams.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_device_key.h>
#include <cvc/state/state_transport_grpc.h>
#include <cvc/state/state_transport_ws.h>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(CVC_ENABLE_GRPC) && defined(CVC_ENABLE_WS)

namespace {

namespace rc = cvc::ariadne::conference;
using namespace std::chrono_literals;

const char *kIssuer = "https://txwtf.test";
const char *kAudience = "wss://relay.test";
const char *kMain = "main";

std::string b64(const std::string &bytes) { return cvc::net::oidc::base64url_encode(bytes); }

// A stream id: kRelayStreamIdBytes bytes, from NAME.
std::string sid(std::string name) {
  name.resize(cvc::kRelayStreamIdBytes, '.');
  return name;
}

template <typename Pred> bool wait_until(Pred pred, std::chrono::milliseconds to = 5000ms) {
  const auto deadline = std::chrono::steady_clock::now() + to;
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred())
      return true;
    std::this_thread::sleep_for(5ms);
  }
  return pred();
}

std::string value_at(cvc::app &a, const std::string &path) {
  cvc::state *n = a.root().findDescendant(path);
  return n ? n->value() : std::string();
}
bool has(cvc::app &a, const std::string &path) { return a.root().findDescendant(path) != nullptr; }
std::string part(const std::string &room, const std::string &pid, const std::string &rest) {
  return "conf.rooms." + room + ".participants." + pid + "." + rest;
}

// A relay with call rooms, stepped by step() as arisrv's room loop steps it.
struct call_relay {
  explicit call_relay(rc::call_rooms::options o = {}) {
    o.issuer = kIssuer;
    o.audience = kAudience;
    if (!o.log)
      o.log = [this](const std::string &line) {
        std::lock_guard<std::mutex> lk(log_mu);
        log.push_back(line);
      };
    calls = std::make_shared<rc::call_rooms>(std::move(o));
    cvc::net::call_key_set keys;
    keys.keys.push_back({"k1", tx->public_key()});
    calls->set_keys(keys);
    gate = std::make_shared<rc::room_write_gate>(kMain);
    gate->set_call_rooms([c = calls](const std::string &pid) { return c->room_of(pid); });
    shard = std::make_unique<cvc::state_cluster_shard>(app, "conf", "relay");
    shard->add_interest("conf");
    shard->set_enforce_interest(true);
    shard->add_publish_prefix("conf");
    shard->attach();
    shard->install_as_default();
    streams = std::make_shared<cvc::relay_streams>();
    streams->set_admit([this](const cvc::relay_stream_request &r, std::string &why) {
      if (cvc::relay_stream_code code; calls->admit_stream(r, kMain, code, why))
        return code;
      if (r.room != kMain) {
        why = "this relay's room is main";
        return cvc::relay_stream_code::refused;
      }
      return cvc::relay_stream_code::none; // the main room's members, for this test
    });
    for (cvc::state_transport *tp :
         {static_cast<cvc::state_transport *>(&grpc), static_cast<cvc::state_transport *>(&ws)}) {
      tp->set_inbound_gate(gate);
      tp->set_device_pins(pins);
      tp->set_call_gate(calls);
      tp->set_stream_relay(streams);
    }
    grpc.set_relay_requires_interest(true);
    grpc.set_backfill_on_connect(false);
    ws.set_relay_requires_interest(true);
    ws.set_backfill_on_connect(false);
    ws.set_media_backlog_drop(0);
    grpc.start("127.0.0.1:0", "relay", "conf");
    grpc.set_relay(true);
    grpc.register_shard(shard.get());
    ws.start("127.0.0.1:0", "relay", "conf");
    ws.set_relay(true);
    ws.register_shard(shard.get());
    grpc.set_bridge(&ws);
    ws.set_bridge(&grpc);
    router.add_endpoint(&grpc);
    router.add_endpoint(&ws);
    stepper = std::thread([this] {
      while (!stop_stepping.load()) {
        step();
        std::this_thread::sleep_for(16ms);
      }
    });
  }
  ~call_relay() {
    stop_stepping.store(true);
    stepper.join();
    router.remove_endpoint(&grpc);
    router.remove_endpoint(&ws);
    grpc.set_bridge(nullptr);
    ws.set_bridge(nullptr);
    ws.unregister_shard(shard.get());
    ws.stop();
    grpc.unregister_shard(shard.get());
    grpc.stop();
    shard->detach();
  }
  // arisrv's room step: the call rooms' joins and leaves into the tree, then the held admissions,
  // then the relay's own writes to every plane.
  void step() {
    std::lock_guard<std::mutex> lk(step_mu);
    calls->step(app);
    grpc.release_admissions();
    ws.release_admissions();
    for (const cvc::state_mutation &m : shard->drain_local()) {
      grpc.publish(m);
      ws.publish(m);
    }
    ws.broadcast_snapshot();
  }
  void write(const std::string &path, const std::string &v) {
    std::lock_guard<std::mutex> lk(step_mu);
    cvc::state &n = app.root()(path);
    n.touch();
    n.value(v);
  }

  // A token for CALL's member SUB, for the device key DK, signed by the relay's TX.WTF key.
  std::string token(const std::string &call, const std::string &sub, const std::string &dk,
                    const std::string &media = "video", int max = 8, std::int64_t exp_in = 120,
                    bool sign_right = true) {
    const std::int64_t now = std::chrono::duration_cast<std::chrono::seconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
    const std::int64_t iat = exp_in > 0 ? now : now + exp_in - 100;
    const std::string header = R"({"alg":"EdDSA","typ":"cvc-call+jwt","kid":"k1"})";
    const std::string payload = std::string(R"({"iss":")") + kIssuer + R"(","aud":")" + kAudience +
                                R"(","call":")" + call + R"(","sub":")" + sub + R"(","name":"n-)" +
                                sub + R"(","guest":false,"dk":")" + b64(dk) + R"(","max":)" +
                                std::to_string(max) + R"(,"media":")" + media + R"(","iat":)" +
                                std::to_string(iat) + R"(,"exp":)" + std::to_string(now + exp_in) +
                                R"(,"jti":"j)" + std::to_string(++jtis) + R"("})";
    const std::string signing = b64(header) + "." + b64(payload);
    std::string sig = tx->sign(signing);
    if (!sign_right)
      sig[0] = static_cast<char>(sig[0] ^ 1);
    return signing + "." + b64(sig);
  }
  std::uint64_t calls_refused() const {
    return grpc.total_calls_refused() + ws.total_calls_refused();
  }
  std::uint64_t auth_rejected() const {
    return grpc.total_auth_rejected() + ws.total_auth_rejected();
  }
  bool logged(const std::string &needle) {
    std::lock_guard<std::mutex> lk(log_mu);
    for (const std::string &l : log)
      if (l.find(needle) != std::string::npos)
        return true;
    return false;
  }

  std::shared_ptr<const cvc::state_device_signer> tx =
      cvc::state_device_signer::derive(std::string(32, 'x'), "txwtf.test");
  int jtis = 0;
  cvc::app app;
  std::unique_ptr<cvc::state_cluster_shard> shard;
  std::shared_ptr<rc::call_rooms> calls;
  std::shared_ptr<rc::room_write_gate> gate;
  std::shared_ptr<cvc::state_device_pins> pins = std::make_shared<cvc::state_device_pins>();
  std::shared_ptr<cvc::relay_streams> streams;
  cvc::state_transport_grpc grpc;
  cvc::state_transport_ws ws;
  cvc::media_router router; // after the transports: it clears their sinks first
  std::mutex step_mu;
  std::mutex log_mu;
  std::vector<std::string> log;
  std::atomic<bool> stop_stepping{false};
  std::thread stepper;
};

enum class kind { grpc, ws };

// A relay's client: a call member when it holds a token, else a client of the main room.
struct client {
  // Its device seed: SEED_, or one of its pid's own.
  client(std::string pid_, kind k_, std::string seed_ = std::string())
      : pid(std::move(pid_)), k(k_), seed(seed_.empty() ? pid : seed_) {
    seed.resize(32, '#');
    shard = std::make_unique<cvc::state_cluster_shard>(app, "conf", pid);
    shard->add_interest("conf");
    shard->set_enforce_interest(true);
    shard->attach();
  }
  ~client() {
    disconnect();
    shard->detach();
  }
  // This device's key for the relay's plane it dials: the token's dk.
  std::string device_key(call_relay &r) const {
    return cvc::state_device_signer::derive(seed, scope(r))->public_key();
  }
  std::string scope(call_relay &r) const {
    return k == kind::grpc ? r.grpc.listen_address() : "ws://" + r.ws.listen_address();
  }
  bool connect(call_relay &r, const std::string &token, bool prove = true) {
    const auto on_media = [this](const cvc::media_frame &f) {
      std::lock_guard<std::mutex> lk(mu);
      ++media[f.origin_node_id + "/" + f.stream_id];
    };
    const auto on_stream = [this](cvc::relay_stream_frame &&f) {
      std::lock_guard<std::mutex> lk(mu);
      stream_frames.push_back(std::move(f));
    };
    const std::string bearer = token.empty() ? std::string() : "cvc-call." + token;
    const auto signer = cvc::state_device_signer::derive(seed, scope(r));
    if (k == kind::grpc) {
      g = std::make_unique<cvc::state_transport_grpc>();
      g->set_auth_config({std::string(), bearer});
      g->set_device_id("dev" + pid);
      if (prove)
        g->set_device_signer(signer);
      g->start("127.0.0.1:0", pid, "conf");
      g->register_shard(shard.get());
      g->set_on_media(on_media);
      g->set_on_stream_frame(on_stream);
      shard->set_transport(g.get());
      return g->connect_to_peer(r.grpc.listen_address(), 4000ms);
    }
    w = std::make_unique<cvc::state_transport_ws>();
    w->set_auth_config({std::string(), bearer});
    w->set_device_id("dev" + pid);
    if (prove)
      w->set_device_signer(signer);
    w->register_shard(shard.get());
    w->set_on_media(on_media);
    w->set_on_stream_frame(on_stream);
    w->set_media_backlog_drop(0);
    shard->set_transport(w.get());
    return w->connect_to_peer("ws://" + r.ws.listen_address(), 4000ms);
  }
  void disconnect() {
    if (g) {
      g->stop();
      g->unregister_shard(shard.get());
      g.reset();
    }
    if (w) {
      w->stop();
      w->unregister_shard(shard.get());
      w.reset();
    }
  }
  cvc::state_transport *tp() { return g ? static_cast<cvc::state_transport *>(g.get()) : w.get(); }
  void write(const std::string &path, const std::string &v) {
    cvc::state &n = app.root()(path);
    n.touch();
    n.value(v);
    tp()->pump_all();
  }
  void send_media(const std::string &stream_id, std::size_t bytes = 200) {
    cvc::media_frame f;
    f.origin_node_id = pid;
    f.stream_id = stream_id;
    f.codec = stream_id == "mic" ? "f32" : "mjpeg";
    f.seq = ++seq;
    f.payload.assign(bytes, 7);
    if (g)
      g->publish_media_frame(f);
    else
      w->publish_media_frame(f);
  }
  int got(const std::string &from, const std::string &stream_id) {
    std::lock_guard<std::mutex> lk(mu);
    const auto it = media.find(from + "/" + stream_id);
    return it == media.end() ? 0 : it->second;
  }
  std::size_t links() const { return g ? g->connection_count() : w ? w->connection_count() : 0; }
  // The last stream frame it got for STREAM_ID, of kind K; false when none.
  bool stream_frame(const std::string &id, cvc::relay_stream_frame::kind kk,
                    cvc::relay_stream_frame &out) {
    std::lock_guard<std::mutex> lk(mu);
    for (auto it = stream_frames.rbegin(); it != stream_frames.rend(); ++it)
      if (it->stream_id == id && it->type == kk) {
        out = *it;
        return true;
      }
    return false;
  }

  std::string pid;
  kind k;
  std::string seed;
  cvc::app app;
  std::unique_ptr<cvc::state_cluster_shard> shard;
  std::unique_ptr<cvc::state_transport_grpc> g;
  std::unique_ptr<cvc::state_transport_ws> w;
  std::mutex mu;
  std::map<std::string, int> media;
  std::vector<cvc::relay_stream_frame> stream_frames;
  std::int64_t seq = 0;
};

} // namespace

// Two calls and the main room on one relay: each call member reads its own room's tree only,
// writes only there, and its media and streams reach its own room's members only; the main room's
// client reads none of the call rooms and its media reaches none of them. A1 dials gRPC and A2 the
// WebSocket, so the room crosses the bridge and the media router.
TEST(CallRoomsRelayTest, TwoCallsAndTheMainRoomStayApart) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no device keys in this build";
  call_relay r;
  r.write("conf.rooms.main.topic", "the main room");
  client A1("A1", kind::grpc), A2("A2", kind::ws), B1("B1", kind::grpc), M("M", kind::ws);
  ASSERT_TRUE(A1.connect(r, r.token("c1", "41", A1.device_key(r))));
  ASSERT_TRUE(A2.connect(r, r.token("c1", "42", A2.device_key(r), "audio")));
  ASSERT_TRUE(B1.connect(r, r.token("c2", "51", B1.device_key(r))));
  ASSERT_TRUE(M.connect(r, std::string()));
  // Each member sees the others of its room, as the relay wrote them.
  ASSERT_TRUE(wait_until([&] {
    return value_at(A1.app, part("call-c1", "A2", "presence.joined")) == "1" &&
           value_at(A2.app, part("call-c1", "A1", "presence.joined")) == "1" &&
           value_at(B1.app, part("call-c2", "B1", "presence.joined")) == "1" &&
           value_at(M.app, "conf.rooms.main.topic") == "the main room";
  })) << "joined";
  EXPECT_EQ(value_at(A1.app, part("call-c1", "A2", "call.sub")), "42");
  EXPECT_EQ(value_at(A1.app, part("call-c1", "A2", "profile.name")), "n-42");
  EXPECT_EQ(value_at(A1.app, part("call-c1", "A2", "call.guest")), "0");
  EXPECT_FALSE(value_at(A2.app, part("call-c1", "A1", "call.token")).empty());

  // Its own keys, written by a member, reach its room only.
  A1.write(part("call-c1", "A1", "call.hello"), "hello-from-A1");
  M.write(part("main", "M", "voice.talking"), "1");
  ASSERT_TRUE(wait_until(
      [&] { return value_at(A2.app, part("call-c1", "A1", "call.hello")) == "hello-from-A1"; }));
  ASSERT_TRUE(wait_until([&] { return has(r.app, part("main", "M", "voice.talking")); }));
  // A member's writes outside its own participant are dropped.
  A1.write(part("main", "A1", "voice.talking"), "1");
  A1.write(part("call-c1", "A1", "call.sub"), "forged");
  A1.write(part("call-c2", "A1", "voice.talking"), "1");
  std::this_thread::sleep_for(300ms);
  r.step();
  std::this_thread::sleep_for(300ms);
  EXPECT_FALSE(has(r.app, part("main", "A1", "voice.talking")));
  EXPECT_FALSE(has(r.app, "conf.rooms.call-c2.participants.A1"));
  EXPECT_EQ(value_at(r.app, part("call-c1", "A1", "call.sub")), "41") << "relay-owned";
  EXPECT_EQ(value_at(A2.app, part("call-c1", "A1", "call.sub")), "41");
  // What each one's tree holds (beside what A1 wrote into its own tree above).
  EXPECT_FALSE(has(A1.app, "conf.rooms.main.topic")) << "a member never sees the main room";
  EXPECT_FALSE(has(A1.app, part("main", "M", "voice.talking")));
  EXPECT_FALSE(has(A1.app, "conf.rooms.call-c2.participants.B1"));
  EXPECT_FALSE(has(A2.app, "conf.rooms.main"));
  EXPECT_FALSE(has(B1.app, "conf.rooms.call-c1"));
  EXPECT_FALSE(has(B1.app, "conf.rooms.main"));
  EXPECT_FALSE(has(M.app, "conf.rooms.call-c1")) << "the main room never sees a call room";
  EXPECT_FALSE(has(M.app, "conf.rooms.call-c2"));
  EXPECT_TRUE(has(M.app, part("main", "M", "voice.talking")));

  // Media: within its room only, and only mic, and camera on a video token.
  for (int i = 0; i < 5; ++i) {
    A1.send_media("mic");
    A1.send_media("camera");
    A1.send_media("screen");
    A2.send_media("mic");
    A2.send_media("camera"); // its token says audio
    B1.send_media("mic");
    M.send_media("mic");
    M.send_media("camera");
    std::this_thread::sleep_for(20ms);
  }
  ASSERT_TRUE(wait_until([&] {
    return A2.got("A1", "mic") == 5 && A2.got("A1", "camera") == 5 && A1.got("A2", "mic") == 5;
  })) << "A1 to A2: "
      << A2.got("A1", "mic") << " " << A2.got("A1", "camera");
  std::this_thread::sleep_for(300ms);
  EXPECT_EQ(A2.got("A1", "screen"), 0) << "neither mic nor camera";
  EXPECT_EQ(A1.got("A2", "camera"), 0) << "camera on an audio token";
  for (client *c : {&B1, &M})
    for (const char *s : {"mic", "camera"}) {
      EXPECT_EQ(c->got("A1", s), 0) << c->pid << " got A1's " << s;
      EXPECT_EQ(c->got("A2", s), 0) << c->pid << " got A2's " << s;
    }
  for (client *c : {&A1, &A2, &M})
    EXPECT_EQ(c->got("B1", "mic"), 0) << c->pid << " got B1's mic";
  for (client *c : {&A1, &A2, &B1})
    for (const char *s : {"mic", "camera"})
      EXPECT_EQ(c->got("M", s), 0) << c->pid << " got M's " << s;
  const auto call_media_dropped = [&] {
    return r.grpc.total_call_media_dropped() + r.ws.total_call_media_dropped();
  };
  EXPECT_TRUE(wait_until([&] { return call_media_dropped() >= 10u; })) << call_media_dropped();

  // Streams: within its room only.
  A1.tp()->send_stream_frame(cvc::relay_stream_open(sid("s-in"), "call-c1", "A2"));
  A1.tp()->send_stream_frame(cvc::relay_stream_open(sid("s-other"), "call-c1", "B1"));
  A1.tp()->send_stream_frame(cvc::relay_stream_open(sid("s-room"), "call-c2", "B1"));
  A1.tp()->send_stream_frame(cvc::relay_stream_open(sid("s-main"), kMain, "M"));
  M.tp()->send_stream_frame(cvc::relay_stream_open(sid("s-m"), "call-c1", "A1"));
  cvc::relay_stream_frame f;
  EXPECT_TRUE(wait_until([&] {
    return A2.stream_frame(sid("s-in"), cvc::relay_stream_frame::kind::open, f);
  })) << "an open within the room reaches its receiver";
  for (const std::string &id : {sid("s-other"), sid("s-room"), sid("s-main")}) {
    EXPECT_TRUE(wait_until([&] {
      return A1.stream_frame(id, cvc::relay_stream_frame::kind::close, f);
    })) << id;
    EXPECT_EQ(f.code, cvc::relay_stream_code::refused) << id;
  }
  EXPECT_TRUE(wait_until(
      [&] { return M.stream_frame(sid("s-m"), cvc::relay_stream_frame::kind::close, f); }));
  EXPECT_EQ(f.code, cvc::relay_stream_code::refused);
  EXPECT_FALSE(B1.stream_frame(sid("s-other"), cvc::relay_stream_frame::kind::open, f));
  EXPECT_FALSE(B1.stream_frame(sid("s-room"), cvc::relay_stream_frame::kind::open, f));
  EXPECT_FALSE(M.stream_frame(sid("s-main"), cvc::relay_stream_frame::kind::open, f));

  // The links say who is in which call.
  std::map<std::string, std::string> call_of;
  for (cvc::state_transport *tp :
       {static_cast<cvc::state_transport *>(&r.grpc), static_cast<cvc::state_transport *>(&r.ws)})
    for (const cvc::state_link_report &l : tp->link_reports())
      call_of[l.remote_node_id] = l.call ? l.call->call + "/" + l.call->sub : "";
  EXPECT_EQ(call_of["A1"], "c1/41");
  EXPECT_EQ(call_of["A2"], "c1/42");
  EXPECT_EQ(call_of["B1"], "c2/51");
  EXPECT_EQ(call_of["M"], "");

  // A member that leaves is marked left in its room.
  A2.disconnect();
  EXPECT_TRUE(wait_until(
      [&] { return value_at(A1.app, part("call-c1", "A2", "presence.joined")) == "0"; }));
  // The call rooms log a leave after they queue it for the step that writes it.
  EXPECT_TRUE(wait_until([&] { return r.logged("call c1: 42 (A2) left"); }));
}

// A token refused at its upgrade is sent nothing: a forged one, an expired one, one for another
// audience, a reused one.
TEST(CallRoomsRelayTest, ABadTokenIsRefusedBeforeAnythingIsSent) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no device keys in this build";
  call_relay r;
  r.write("conf.rooms.main.topic", "the main room");
  client W1("W1", kind::ws), W2("W2", kind::ws), W3("W3", kind::ws), G1("G1", kind::grpc);
  EXPECT_FALSE(W1.connect(r, r.token("c1", "1", W1.device_key(r), "video", 8, 120, false)))
      << "a forged signature: the upgrade is refused";
  EXPECT_FALSE(W2.connect(r, r.token("c1", "2", W2.device_key(r), "video", 8, -60))) << "expired";
  const std::string once = r.token("c1", "3", W3.device_key(r));
  ASSERT_TRUE(W3.connect(r, once));
  ASSERT_TRUE(wait_until(
      [&] { return value_at(W3.app, part("call-c1", "W3", "presence.joined")) == "1"; }));
  client W4("W3b", kind::ws, W3.seed);
  EXPECT_FALSE(W4.connect(r, once)) << "a reused jti";
  // gRPC: the stream ends UNAUTHENTICATED, with nothing sent.
  G1.connect(r, r.token("c1", "4", G1.device_key(r), "video", 8, 120, false));
  EXPECT_TRUE(wait_until([&] { return r.auth_rejected() >= 4; })) << r.auth_rejected();
  std::this_thread::sleep_for(300ms);
  EXPECT_FALSE(has(G1.app, "conf")) << "nothing";
  EXPECT_TRUE(r.logged("call c1: 1 (unverified) refused (refused)")) << "before its signature";
  EXPECT_TRUE(r.logged("call c1: 2 refused (expired)"));
  EXPECT_TRUE(r.logged("call c1: 3 refused (refused)"));
  EXPECT_TRUE(r.logged("call c1: 4 (unverified) refused (refused) over grpc"));
}

// Admitted by its token, a call connection still joins only once its device proves the token's
// dk, on a pid no other connection holds, into a room with space, on a relay with rooms to spare.
TEST(CallRoomsRelayTest, AMemberJoinsOnlyWithTheTokensDeviceAndARoom) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no device keys in this build";
  rc::call_rooms::options o;
  o.max_members = 2;
  o.rooms_max = 1;
  call_relay r(std::move(o));
  client A("A", kind::ws), B("B", kind::grpc), C("C", kind::ws), D("D", kind::grpc),
      E("E", kind::ws), M("M", kind::ws), X("M", kind::grpc);
  // A transport counts a refusal before the call rooms count and log it: both are waited for.
  // Another device's key: refused once it proves its own.
  ASSERT_TRUE(A.connect(r, r.token("c1", "1", B.device_key(r))));
  ASSERT_TRUE(wait_until([&] { return r.calls_refused() == 1; })) << "dk is another device's";
  EXPECT_TRUE(wait_until([&] {
    return r.logged("call c1: 1 refused (refused) as A: its device key is not its token's dk");
  }));
  EXPECT_TRUE(wait_until([&] { return A.links() == 0; })) << "closed";
  // A pid another connection holds.
  ASSERT_TRUE(M.connect(r, std::string()));
  ASSERT_TRUE(wait_until([&] {
    for (const cvc::state_link_report &l : r.ws.link_reports())
      if (l.remote_node_id == "M" && l.holds_id)
        return true;
    return false;
  }));
  ASSERT_TRUE(X.connect(r, r.token("c1", "2", X.device_key(r))));
  ASSERT_TRUE(wait_until([&] { return r.calls_refused() == 2; })) << "M is the main room's";
  EXPECT_TRUE(wait_until([&] { return r.logged("as M: its pid is another connection's"); }));
  // A full room: two members, then a third.
  ASSERT_TRUE(B.connect(r, r.token("c1", "3", B.device_key(r))));
  ASSERT_TRUE(C.connect(r, r.token("c1", "4", C.device_key(r))));
  ASSERT_TRUE(wait_until([&] { return r.calls->totals().admitted == 2; }));
  ASSERT_TRUE(D.connect(r, r.token("c1", "5", D.device_key(r))));
  ASSERT_TRUE(wait_until([&] { return r.calls_refused() == 3; }));
  EXPECT_TRUE(r.logged("call c1: 5 refused (full) as D"));
  // Too many rooms.
  ASSERT_TRUE(E.connect(r, r.token("c2", "6", E.device_key(r))));
  ASSERT_TRUE(wait_until([&] { return r.calls_refused() == 4; }));
  EXPECT_TRUE(r.logged("call c2: 6 refused (full) as E"));
  EXPECT_TRUE(wait_until([&] { return r.calls->totals().full == 2u; })) << r.calls->totals().full;
  // C's join reaches B once a step has written it and published it, which the refusals above,
  // decided at admission, need not wait for; D and E, refused, never see it.
  const auto c_joined = [&] { return value_at(B.app, part("call-c1", "C", "presence.joined")); };
  EXPECT_TRUE(wait_until([&] { return c_joined() == "1"; }))
      << "B sees C: presence.joined is \"" << c_joined() << "\"";
  EXPECT_FALSE(has(D.app, "conf.rooms"));
  EXPECT_FALSE(has(E.app, "conf.rooms"));
}

// A call connection that never proves a device key is closed once kCallJoinS has passed.
TEST(CallRoomsRelayTest, ACallConnectionWithoutADeviceProofIsClosed) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no device keys in this build";
  call_relay r;
  client G("G", kind::grpc), W("W", kind::ws);
  ASSERT_TRUE(G.connect(r, r.token("c1", "1", G.device_key(r)), /*prove=*/false));
  ASSERT_TRUE(W.connect(r, r.token("c1", "2", W.device_key(r)), /*prove=*/false));
  ASSERT_TRUE(
      wait_until([&] { return r.grpc.connection_count() == 1 && r.ws.connection_count() == 1; }));
  std::this_thread::sleep_for(std::chrono::seconds(cvc::kCallJoinS - 2));
  EXPECT_FALSE(has(G.app, "conf.rooms")) << "held, unjoined";
  EXPECT_EQ(r.calls->totals().admitted, 0u);
  EXPECT_TRUE(wait_until(
      [&] {
        std::size_t open = 0;
        for (const auto &l : r.grpc.link_reports())
          open += l.accepted ? 1 : 0;
        for (const auto &l : r.ws.link_reports())
          open += l.accepted ? 1 : 0;
        return open == 0;
      },
      std::chrono::seconds(6)))
      << "closed at kCallJoinS";
  EXPECT_FALSE(has(W.app, "conf.rooms"));
}

// A relay with call rooms keeps its main room as it was: a client of the main room gets its
// bootstrap and live writes at once, through the scope that hides the call rooms.
TEST(CallRoomsRelayTest, TheMainRoomIsUnchanged) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no device keys in this build";
  call_relay r;
  r.write("conf.rooms.main.topic", "t1");
  r.write("conf.rooms.call-zz.participants.q.call.sub", "hidden");
  client M("M", kind::grpc), N("N", kind::ws);
  ASSERT_TRUE(M.connect(r, std::string()));
  ASSERT_TRUE(N.connect(r, std::string()));
  ASSERT_TRUE(wait_until([&] {
    return value_at(M.app, "conf.rooms.main.topic") == "t1" &&
           value_at(N.app, "conf.rooms.main.topic") == "t1";
  }));
  M.write(part("main", "M", "profile.color"), "red");
  ASSERT_TRUE(
      wait_until([&] { return value_at(N.app, part("main", "M", "profile.color")) == "red"; }));
  r.write("conf.rooms.main.topic", "t2");
  ASSERT_TRUE(wait_until([&] { return value_at(N.app, "conf.rooms.main.topic") == "t2"; }));
  for (int i = 0; i < 3; ++i) {
    M.send_media("mic");
    std::this_thread::sleep_for(10ms);
  }
  EXPECT_TRUE(wait_until([&] { return N.got("M", "mic") == 3; }));
  EXPECT_FALSE(has(M.app, "conf.rooms.call-zz"));
  EXPECT_FALSE(has(N.app, "conf.rooms.call-zz"));
}

#endif // CVC_ENABLE_GRPC && CVC_ENABLE_WS

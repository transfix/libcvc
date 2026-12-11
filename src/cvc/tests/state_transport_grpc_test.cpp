/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <atomic>
#include <boost/any.hpp>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/media/media_frame.h>
#include <cvc/media/media_router.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_device_key.h>
#include <cvc/state/state_peer_registry.h>
#include <cvc/state/state_transport.h>
#include <cvc/state/state_transport_grpc.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

bool env_flag(const char *name) {
  const char *v = std::getenv(name);
  return v != nullptr && std::string(v) == "1";
}

bool wait_connected(cvc::state_transport_grpc &a, cvc::state_transport_grpc &b,
                    std::chrono::milliseconds to) {
  auto deadline = std::chrono::steady_clock::now() + to;
  while (std::chrono::steady_clock::now() < deadline) {
    if (a.connection_count() >= 1 && b.connection_count() >= 1)
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return false;
}

// Spin until `pred` holds or timeout. Receive-side assertions need
// this rather than wait_for_received(): that counter is incremented
// by the reader thread when a frame is decoded, which is before
// on_inbound_mutation has ingested it, so it can be satisfied a
// moment before the mutation is visible in the tree or the replica.
template <typename Pred> bool wait_until(Pred pred, std::chrono::milliseconds to) {
  auto deadline = std::chrono::steady_clock::now() + to;
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return pred();
}

} // namespace

TEST(StateTransportGrpcTest, StartStopBindsEphemeralPort) {
  cvc::state_transport_grpc t;
  ASSERT_NO_THROW(t.start("127.0.0.1:0", "A", "C"));
  EXPECT_FALSE(t.listen_address().empty());
  EXPECT_NE(t.listen_address(), "127.0.0.1:0");
  t.stop();
}

TEST(StateTransportGrpcTest, ConnectFailsWhenPeerMissing) {
  cvc::state_transport_grpc t;
  t.start("127.0.0.1:0", "A", "C");
  // Connect to a port that should be unbound.
  EXPECT_FALSE(t.connect_to_peer("127.0.0.1:1", std::chrono::milliseconds(150)));
  t.stop();
}

// A peer named by host, not IP, through whichever resolver the transport leaves gRPC on. On Windows
// that is the native one: gRPC's c-ares resolver aborted the process on its first real DNS lookup
// (src/cvc/state/grpc_dns_resolver.h), so a transport sets GRPC_DNS_RESOLVER=native before gRPC
// first reads it, unless it was already set. ("localhost" never reached that path: c-ares answers
// it without a query, which is why the TLS test below dialing it passed all along.)
TEST(StateTransportGrpcTest, ConnectsToAPeerNamedByHost) {
  cvc::state_transport_grpc tA, tB;
#ifdef _WIN32
  const char *resolver = std::getenv("GRPC_DNS_RESOLVER");
  ASSERT_NE(resolver, nullptr) << "a gRPC transport on Windows leaves GRPC_DNS_RESOLVER set";
#endif
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  const std::string target = tA.listen_address();
  const std::string port = target.substr(target.find_last_of(':') + 1);
  EXPECT_TRUE(tB.connect_to_peer("localhost:" + port, std::chrono::seconds(5)));
  tB.stop();
  tA.stop();
}

// "[::1]:0" binds IPv6 loopback and a peer dials it there: listen_address() keeps the brackets,
// and a write made before the peer came is backfilled to it over IPv6.
TEST(StateTransportGrpcTest, Ipv6LoopbackListenAndDial) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  try {
    tA.start("[::1]:0", "A", "C");
  } catch (const std::exception &e) {
    GTEST_SKIP() << "no IPv6 loopback: " << e.what();
  }
  EXPECT_EQ(tA.listen_address().rfind("[::1]:", 0), 0u) << tA.listen_address();
  tB.start("[::1]:0", "B", "C");
  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);
  cvc::state::instance(aA)("v6.k").value(std::string("v1"));
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();
  ASSERT_TRUE(tB.connect_to_peer(tA.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));
  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aB)("v6.k").value() == "v1"; },
                         std::chrono::milliseconds(3000)));
  tB.stop();
  tA.stop();
}

// "[::]:0" is both families on one port: an IPv4 peer and an IPv6 one are both admitted, and the
// IPv4 one's peer is its IPv4 address (gRPC writes a v4-mapped peer as ipv4:).
TEST(StateTransportGrpcTest, ADualStackListenTakesBothFamilies) {
  cvc::app aR, a4, a6;
  cvc::state_transport_grpc tR, t4, t6;
  std::mutex mu;
  std::vector<std::string> peers;
  tR.set_authenticator([&](const cvc::state_credential &c, std::string &) -> std::string {
    std::lock_guard<std::mutex> lk(mu);
    peers.push_back(c.peer);
    return c.bearer == "token-v4" ? "v4" : "v6";
  });
  try {
    tR.start("[::]:0", "R", "C");
  } catch (const std::exception &e) {
    GTEST_SKIP() << "no IPv6: " << e.what();
  }
  const std::string listen = tR.listen_address();
  ASSERT_EQ(listen.rfind("[::]:", 0), 0u) << listen;
  const std::string port = listen.substr(listen.rfind(':') + 1);
  cvc::state_cluster_shard sR(aR, "C", "R"), s4(a4, "C", "P4"), s6(a6, "C", "P6");
  for (cvc::state_cluster_shard *s : {&sR, &s4, &s6})
    s->attach();
  tR.register_shard(&sR);
  t4.set_auth_config({std::string(), "token-v4"});
  t6.set_auth_config({std::string(), "token-v6"});
  t4.start("127.0.0.1:0", "P4", "C");
  t6.start("[::1]:0", "P6", "C");
  t4.register_shard(&s4);
  t6.register_shard(&s6);
  ASSERT_TRUE(t4.connect_to_peer("127.0.0.1:" + port, std::chrono::milliseconds(2000)));
  ASSERT_TRUE(t6.connect_to_peer("[::1]:" + port, std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return peers.size() == 2;
      },
      std::chrono::seconds(3)));
  {
    std::lock_guard<std::mutex> lk(mu);
    const bool v4 = std::any_of(peers.begin(), peers.end(), [](const std::string &p) {
      return p.find("127.0.0.1") != std::string::npos && p.find("ffff") == std::string::npos;
    });
    const bool v6 = std::any_of(peers.begin(), peers.end(), [](const std::string &p) {
      return p.find("::1") != std::string::npos && p.find("ffff") == std::string::npos;
    });
    EXPECT_TRUE(v4 && v6) << peers[0] << " " << peers[1];
  }
  t4.stop();
  t6.stop();
  tR.stop();
}

// A writes and pumps while nobody is connected. pump_shard() drains
// the journal and advances the publish cursor regardless of whether
// there was anywhere to send, so without backfill-on-connect those
// mutations are gone: a peer that connects afterwards would never
// see them, however long it pumps.
//
// B dials A here, so the backfill goes out from A's server-side
// stream handler.
TEST(StateTransportGrpcTest, LateJoinerReceivesWritesMadeBeforeItConnected) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state::instance(aA)("late.k").value(std::string("v1"));

  // The drop: drained with zero connections, cursor advanced anyway.
  ASSERT_EQ(tA.connection_count(), 0u);
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();
  EXPECT_GT(sA.published_cursor(), 0u);

  // B joins only now, and A never writes again.
  ASSERT_TRUE(tB.connect_to_peer(tA.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aB)("late.k").value() == "v1"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(cvc::state::instance(aB)("late.k").value(), "v1");
  EXPECT_GT(tA.total_backfilled(), 0u);

  tA.stop();
  tB.stop();
}

// Same, but A dials B, so the backfill goes out from A's client-side
// connect_to_peer() path instead. gRPC establishes streams in two
// places and both have to replay.
TEST(StateTransportGrpcTest, LateJoinerBackfilledWhenLocalNodeDials) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state::instance(aA)("dial.k").value(std::string("v1"));
  ASSERT_EQ(tA.connection_count(), 0u);
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();

  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aB)("dial.k").value() == "v1"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(cvc::state::instance(aB)("dial.k").value(), "v1");
  EXPECT_GT(tA.total_backfilled(), 0u);

  tA.stop();
  tB.stop();
}

namespace {
struct GrpcSnapDesc {
  int w = 0, h = 0;
};
std::vector<unsigned char> enc_grpc_snap(const boost::any &v) {
  const GrpcSnapDesc d = boost::any_cast<GrpcSnapDesc>(v);
  std::vector<unsigned char> b(sizeof(GrpcSnapDesc));
  std::memcpy(b.data(), &d, sizeof(GrpcSnapDesc));
  return b;
}
boost::any dec_grpc_snap(const std::vector<unsigned char> &b) {
  GrpcSnapDesc d{};
  if (b.size() == sizeof(GrpcSnapDesc))
    std::memcpy(&d, b.data(), sizeof(GrpcSnapDesc));
  return boost::any(d);
}
} // namespace

// A node's data() (not just value() + metadata) now crosses in a gRPC snapshot:
// B requests a snapshot from A and the entry carries the codec-encoded data().
// (Closes the PR4-deferred gap where the gRPC SnapshotEntry dropped data().)
TEST(StateTransportGrpcTest, SnapshotCarriesData) {
  cvc::app aA, aB;
  aA.registerDataType<GrpcSnapDesc>("grpc.snap.desc");
  aB.registerDataType<GrpcSnapDesc>("grpc.snap.desc");

  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.codecs().register_codec("grpc.snap.desc", enc_grpc_snap, dec_grpc_snap);
  sB.codecs().register_codec("grpc.snap.desc", enc_grpc_snap, dec_grpc_snap);
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  // A holds a node with value + data(); snapshot reads the tree directly, so a
  // single set suffices (no live-replication first-write quirk here).
  cvc::state::instance(aA)("snap.cam").value(std::string("live"));
  cvc::state::instance(aA)("snap.cam").data(boost::any(GrpcSnapDesc{1920, 1080}));

  ASSERT_TRUE(tB.connect_to_peer(tA.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  std::mutex mu;
  std::vector<cvc::state_transport::snapshot_entry> got;
  tB.request_snapshot("C", "",
                      [&](const std::vector<cvc::state_transport::snapshot_entry> &entries, bool) {
                        std::lock_guard<std::mutex> lk(mu);
                        for (const auto &e : entries)
                          got.push_back(e);
                      });

  ASSERT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        for (const auto &e : got)
          if (e.path == "snap.cam" && !e.data_type_name.empty())
            return true;
        return false;
      },
      std::chrono::milliseconds(3000)));

  std::lock_guard<std::mutex> lk(mu);
  const cvc::state_transport::snapshot_entry *cam = nullptr;
  for (const auto &e : got)
    if (e.path == "snap.cam")
      cam = &e;
  ASSERT_NE(cam, nullptr);
  EXPECT_EQ(cam->string_value, "live");
  EXPECT_EQ(cam->data_type_name, "grpc.snap.desc");
  ASSERT_EQ(cam->data_payload.kind, cvc::state_payload_kind::inline_bytes);
  const GrpcSnapDesc d = boost::any_cast<GrpcSnapDesc>(
      sB.codecs().decode("grpc.snap.desc", cam->data_payload.inline_bytes));
  EXPECT_EQ(d.w, 1920);
  EXPECT_EQ(d.h, 1080);

  tA.stop();
  tB.stop();
}

// Backfill must reach the peer ahead of any concurrently published
// mutation. The receiving replica's seen-set is exact membership,
// not a high-water mark, so if a live frame overtook the replay the
// older values would be applied last and clobber the newer one.
//
// B dials A, so A replays on its server handler thread while A's
// main thread keeps publishing — that concurrency is the whole
// point, and dialling from A instead would complete the backfill
// inside connect_to_peer() before any live write could race it.
// A writes strictly increasing v0..vN, so B's view must never move
// backwards.
TEST(StateTransportGrpcTest, BackfillPrecedesConcurrentLiveTraffic) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  auto suffix = [](const std::string &v) -> long {
    if (v.size() < 2 || v[0] != 'v')
      return -1;
    try {
      return std::stol(v.substr(1));
    } catch (...) {
      return -1;
    }
  };

  cvc::state::instance(aA)("ord.k").value(std::string("seed"));
  for (int i = 0; i < 64; ++i)
    cvc::state::instance(aA)("ord.k").value("v" + std::to_string(i));
  tA.pump_all(); // Dropped: no peers yet. Journal keeps all 64.
  tA.flush();

  // Watch B for a value that goes backwards while the race is on.
  std::atomic<bool> stop_watch{false};
  std::atomic<long> regressions{0};
  std::thread watcher([&]() {
    long seen = -1;
    while (!stop_watch.load()) {
      long cur = suffix(cvc::state::instance(aB)("ord.k").value());
      if (cur >= 0) {
        if (cur < seen)
          regressions.fetch_add(1);
        else
          seen = cur;
      }
    }
  });

  // Publish continuously; B connects into the middle of it.
  std::atomic<bool> stop_writer{false};
  std::atomic<int> last_written{63};
  std::thread writer([&]() {
    for (int i = 64; !stop_writer.load(); ++i) {
      cvc::state::instance(aA)("ord.k").value("v" + std::to_string(i));
      tA.pump_all();
      tA.flush();
      last_written.store(i);
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });

  ASSERT_TRUE(tB.connect_to_peer(tA.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  stop_writer.store(true);
  writer.join();

  std::string want = "v" + std::to_string(last_written.load());
  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aB)("ord.k").value() == want; },
                         std::chrono::milliseconds(3000)));
  stop_watch.store(true);
  watcher.join();

  EXPECT_EQ(regressions.load(), 0)
      << "B's value moved backwards: backfill lost the race with live traffic";
  EXPECT_EQ(cvc::state::instance(aB)("ord.k").value(), want);
  EXPECT_GT(tA.total_backfilled(), 0u);

  tA.stop();
  tB.stop();
}

// The escape hatch: with backfill disabled the transport keeps its
// old behaviour, so the late joiner sees nothing.
TEST(StateTransportGrpcTest, BackfillCanBeDisabled) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.set_backfill_on_connect(false);
  EXPECT_FALSE(tA.backfill_on_connect());
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state::instance(aA)("nobf.k").value(std::string("v1"));
  tA.pump_all();
  tA.flush();

  ASSERT_TRUE(tB.connect_to_peer(tA.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));
  std::this_thread::sleep_for(std::chrono::milliseconds(300));

  EXPECT_EQ(tA.total_backfilled(), 0u);
  EXPECT_NE(cvc::state::instance(aB)("nobf.k").value(), "v1");

  tA.stop();
  tB.stop();
}

TEST(StateTransportGrpcTest, TwoEndpointConvergence) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state::instance(aA)("k").value(std::string("v1"));

  std::size_t pumped = tA.pump_all();
  EXPECT_GE(pumped, 1u);
  tA.flush();
  tB.wait_for_received(1, std::chrono::milliseconds(2000));

  EXPECT_EQ(cvc::state::instance(aB)("k").value(), "v1");
  EXPECT_GE(sB.replica().last_applied("A"), 1u);

  tA.stop();
  tB.stop();
}

TEST(StateTransportGrpcTest, RoundTripSuppressedByDedup) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state::instance(aA)("rt").value(std::string("payload"));
  tA.pump_all();
  tA.flush();
  tB.wait_for_received(1, std::chrono::milliseconds(2000));

  std::size_t b_pumped = tB.pump_all();
  EXPECT_EQ(b_pumped, 0u);

  cvc::state::instance(aA)("rt").value(std::string("payload2"));
  tA.pump_all();
  tA.flush();
  tB.wait_for_received(2, std::chrono::milliseconds(2000));
  EXPECT_EQ(cvc::state::instance(aB)("rt").value(), "payload2");
  tA.stop();
  tB.stop();
}

TEST(StateTransportGrpcTest, CrossClusterIsolation) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C1");
  tB.start("127.0.0.1:0", "B", "C2");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C1", "A");
  cvc::state_cluster_shard sB(aB, "C2", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state::instance(aA)("iso").value(std::string("v"));
  tA.pump_all();
  tA.flush();
  tB.wait_for_received(1, std::chrono::milliseconds(500));

  EXPECT_NE(cvc::state::instance(aB)("iso").value(), "v");
  EXPECT_EQ(sB.replica().last_applied("A"), 0u);
  tA.stop();
  tB.stop();
}

TEST(StateTransportGrpcTest, ThreeEndpointFanOut) {
  cvc::app aA, aB, aC;
  cvc::state_transport_grpc tA, tB, tC;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  tC.start("127.0.0.1:0", "C", "C");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tA.connect_to_peer(tC.listen_address(), std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C");
  sA.attach();
  sB.attach();
  sC.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);
  tC.register_shard(&sC);

  // One write to a fresh node, and one frame: the adapter journals a node's first write.
  cvc::state::instance(aA)("fan").value(std::string("hello"));
  tA.pump_all();
  tA.flush();
  tB.wait_for_received(1, std::chrono::milliseconds(2000));
  tC.wait_for_received(1, std::chrono::milliseconds(2000));

  EXPECT_EQ(cvc::state::instance(aB)("fan").value(), "hello");
  EXPECT_EQ(cvc::state::instance(aC)("fan").value(), "hello");
  tA.stop();
  tB.stop();
  tC.stop();
}

TEST(StateTransportGrpcTest, BlobPayloadRoundTrip) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state_mutation m;
  m.cluster_id = "C";
  m.tree_id = "default";
  m.origin_node_id = "A";
  m.sequence = 100;
  m.mutation_id = "A:100";
  m.path = "blob.path";
  m.op = cvc::state_mutation_op::set_value;
  m.type_name = "std::string";
  m.string_value = "blob-name";
  m.payload.kind = cvc::state_payload_kind::blob;
  m.payload.blob.digest = "deadbeefcafebabe";
  m.payload.blob.size_bytes = 4096;
  m.payload.blob.codec = "raw";
  m.latest_value_only = false;

  tA.publish(m);
  tA.flush();
  tB.wait_for_received(1, std::chrono::milliseconds(2000));

  EXPECT_GE(tB.total_received_frames(), 1u);
  EXPECT_EQ(sB.replica().last_applied("A"), 100u);
  tA.stop();
  tB.stop();
}

// A relay learns when a peer's stream ends, with the peer's node id (the WS transport's contract),
// so it can retract a departed native client from the room; its own shutdown reports nothing.
TEST(StateTransportGrpcTest, ConnectionClosedReportsThePeersNodeId) {
  cvc::state_transport_grpc relay, client;
  std::mutex mu;
  std::vector<std::string> closed;
  relay.set_on_connection_closed([&](const std::string &node_id) {
    std::lock_guard<std::mutex> lk(mu);
    closed.push_back(node_id);
  });
  relay.start("127.0.0.1:0", "relay", "C");
  client.start("127.0.0.1:0", "alice", "C");
  ASSERT_TRUE(client.connect_to_peer(relay.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(client, relay, std::chrono::milliseconds(2000)));
  // Leave only once the relay has READ alice's Hello: a cancelled stream drops frames the relay has
  // not read yet, and a stream that never identified itself is (by contract) not reported.
  const auto hello_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    const auto links = relay.link_reports();
    if (!links.empty() && links[0].remote_node_id == "alice")
      break;
    ASSERT_LT(std::chrono::steady_clock::now(), hello_deadline) << "the relay never saw alice";
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }

  client.stop(); // alice leaves
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  for (;;) {
    {
      std::lock_guard<std::mutex> lk(mu);
      if (!closed.empty())
        break;
    }
    ASSERT_LT(std::chrono::steady_clock::now(), deadline) << "no connection-closed report";
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  relay.stop();
  std::lock_guard<std::mutex> lk(mu);
  ASSERT_EQ(closed.size(), 1u) << "reported once, and not again on the relay's own stop()";
  EXPECT_EQ(closed[0], "alice");
}

namespace {
// Poll DONE every 5 ms until it holds or TIMEOUT passes; whether it held.
template <class F> bool poll_until(F done, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!done()) {
    if (std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return true;
}
} // namespace

// A silent stream (a peer gone without closing: a crash behind NAT, a suspended phone) is closed by
// reap_idle once it has sent nothing for the timeout, at either end. At the relay its on-close
// report fires, as for a stream that ended; at the client the relay is no longer a link (so it
// dials again). The probe is off here, so a live peer is silent too.
TEST(StateTransportGrpcTest, ReapIdleClosesASilentStreamAtEitherEnd) {
  for (const bool at_relay : {true, false}) {
    SCOPED_TRACE(at_relay ? "the relay reaps" : "the client reaps");
    cvc::state_transport_grpc relay, client;
    relay.set_ping_interval(std::chrono::milliseconds(0));
    client.set_ping_interval(std::chrono::milliseconds(0));
    std::mutex mu;
    std::vector<std::string> closed;
    relay.set_on_connection_closed([&](const std::string &node_id) {
      std::lock_guard<std::mutex> lk(mu);
      closed.push_back(node_id);
    });
    relay.start("127.0.0.1:0", "relay", "C");
    client.start("127.0.0.1:0", "alice", "C");
    ASSERT_TRUE(client.connect_to_peer(relay.listen_address(), std::chrono::milliseconds(2000)));
    ASSERT_TRUE(poll_until(
        [&] {
          const auto links = relay.link_reports();
          return !links.empty() && links[0].remote_node_id == "alice";
        },
        std::chrono::milliseconds(5000)))
        << "the relay never saw alice";
    EXPECT_EQ((at_relay ? relay : client).reap_idle(std::chrono::seconds(10)), 0u)
        << "not silent that long";

    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    EXPECT_EQ((at_relay ? relay : client).reap_idle(std::chrono::milliseconds(20)), 1u);
    EXPECT_TRUE(poll_until(
        [&] {
          std::lock_guard<std::mutex> lk(mu);
          return !closed.empty();
        },
        std::chrono::milliseconds(5000)))
        << "no connection-closed report";
    EXPECT_TRUE(
        poll_until([&] { return client.link_reports().empty(); }, std::chrono::milliseconds(5000)))
        << "the client still has a link to the relay";
    EXPECT_TRUE(relay.link_reports().empty());
    client.stop();
    relay.stop();
    std::lock_guard<std::mutex> lk(mu);
    ASSERT_EQ(closed.size(), 1u);
    EXPECT_EQ(closed[0], "alice");
  }
}

// A client that sends nothing of its own but answers the relay's Pings is alive: the reaper keeps
// it (the gRPC twin of the WebSocket transport's QuietClientAnsweringPingsIsNotReaped).
TEST(StateTransportGrpcTest, AQuietClientAnsweringPingsIsNotReaped) {
  cvc::state_transport_grpc relay, client;
  relay.set_ping_interval(std::chrono::milliseconds(20));
  client.set_ping_interval(std::chrono::milliseconds(0)); // the client never initiates anything
  std::atomic<int> closed{0};
  relay.set_on_connection_closed([&](const std::string &) { closed.fetch_add(1); });
  relay.start("127.0.0.1:0", "relay", "C");
  client.start("127.0.0.1:0", "alice", "C");
  ASSERT_TRUE(client.connect_to_peer(relay.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(client, relay, std::chrono::milliseconds(2000)));
  // ~2 s of reaping with a 750 ms limit (the probe runs on a 50 ms tick; a loaded runner needs the
  // margin), well past what a client that did not answer would survive.
  for (int i = 0; i < 40; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    relay.reap_idle(std::chrono::milliseconds(750));
  }
  EXPECT_EQ(closed.load(), 0) << "a client answering Pings is not a ghost";
  EXPECT_EQ(relay.connection_count(), 1u);
  client.stop();
  relay.stop();
}

// The link probe: both ends Ping, the other end Pongs, and each measures the round trip on its own
// clock. Each side reports one link with its peer's node id, traffic both ways, and an RTT -- the
// same report a relay gets for a client and a server gets for a peer (delegation) server.
TEST(StateTransportGrpcTest, LinkProbeMeasuresRoundTripAtBothEnds) {
  cvc::state_transport_grpc relay, client;
  relay.set_ping_interval(std::chrono::milliseconds(30));
  client.set_ping_interval(std::chrono::milliseconds(30));
  relay.start("127.0.0.1:0", "relay", "C");
  client.start("127.0.0.1:0", "alice", "C");
  ASSERT_TRUE(client.connect_to_peer(relay.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(client, relay, std::chrono::milliseconds(2000)));
  const auto measured = [](const cvc::state_transport_grpc &t) {
    const auto links = t.link_reports();
    return links.size() == 1 && links[0].stats.pongs_received >= 2 && links[0].stats.rtt_ms >= 0.0;
  };
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (!(measured(relay) && measured(client))) {
    ASSERT_LT(std::chrono::steady_clock::now(), deadline) << "no round trip measured";
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  const auto server_end = relay.link_reports().at(0);
  const auto client_end = client.link_reports().at(0);
  EXPECT_EQ(server_end.transport, "grpc");
  EXPECT_TRUE(server_end.accepted);
  EXPECT_EQ(server_end.remote_node_id, "alice");
  EXPECT_FALSE(client_end.accepted);
  EXPECT_EQ(client_end.remote_node_id, "relay");
  for (const auto &r : {server_end, client_end}) {
    EXPECT_GT(r.stats.bytes_in, 0u);
    EXPECT_GT(r.stats.bytes_out, 0u);
    EXPECT_LT(r.stats.rtt_ms, 1000.0) << "loopback round trip";
    // The Pong carries the answerer's wall clock: one machine, so the offset is about nothing.
    EXPECT_TRUE(r.stats.peer_clock);
    EXPECT_LT(std::abs(r.stats.clock_offset_ms), 1000.0);
  }
  client.stop();
  relay.stop();
}

TEST(StateTransportGrpcTest, DisconnectAfterStop) {
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));
  tA.stop();
  tB.stop();
  SUCCEED();
}

TEST(StateTransportGrpcStressTest, OptionalConcurrentPublishStress) {
  if (!env_flag("CVC_DISTRIBUTED_STATE_STRESS")) {
    GTEST_SKIP() << "Set CVC_DISTRIBUTED_STATE_STRESS=1 to run grpc "
                    "transport stress tests";
  }
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  const int kPerWriter = 200;
  std::atomic<bool> stop{false};
  std::thread pumper([&]() {
    while (!stop.load()) {
      tA.pump_all();
      tB.pump_all();
      std::this_thread::sleep_for(std::chrono::microseconds(50));
    }
  });

  std::thread wA([&]() {
    for (int i = 0; i < kPerWriter; ++i) {
      cvc::state::instance(aA)("stress.A").value(std::string("v0"));
      cvc::state::instance(aA)("stress.A").value("v" + std::to_string(i));
    }
  });
  std::thread wB([&]() {
    for (int i = 0; i < kPerWriter; ++i) {
      cvc::state::instance(aB)("stress.B").value(std::string("v0"));
      cvc::state::instance(aB)("stress.B").value("v" + std::to_string(i));
    }
  });
  wA.join();
  wB.join();

  for (int i = 0; i < 32; ++i) {
    if (tA.pump_all() == 0 && tB.pump_all() == 0)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  stop.store(true);
  pumper.join();
  while (tA.pump_all() > 0 || tB.pump_all() > 0) {
  }
  // Wait for receive convergence: poll the observable state until it
  // matches the final writers' values, with a generous timeout.
  std::string lastA = "v" + std::to_string(kPerWriter - 1);
  std::string lastB = "v" + std::to_string(kPerWriter - 1);
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(5000);
  while (std::chrono::steady_clock::now() < deadline) {
    if (cvc::state::instance(aB)("stress.A").value() == lastA &&
        cvc::state::instance(aA)("stress.B").value() == lastB)
      break;
    tA.pump_all();
    tB.pump_all();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }

  EXPECT_EQ(cvc::state::instance(aB)("stress.A").value(), lastA);
  EXPECT_EQ(cvc::state::instance(aA)("stress.B").value(), lastB);
  tA.stop();
  tB.stop();
}

TEST(StateTransportGrpcPerformanceTest, OptionalRoundTripThroughputSmoke) {
  if (!env_flag("CVC_DISTRIBUTED_STATE_PERF")) {
    GTEST_SKIP() << "Set CVC_DISTRIBUTED_STATE_PERF=1 to run grpc "
                    "transport perf tests";
  }
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state::instance(aA)("perf.k").value(std::string("seed"));

  const int kIters = 2000;
  auto start = std::chrono::steady_clock::now();
  for (int i = 0; i < kIters; ++i) {
    cvc::state::instance(aA)("perf.k").value("v" + std::to_string(i));
    if ((i & 0x3F) == 0)
      tA.pump_all();
  }
  while (tA.pump_all() > 0) {
  }
  tA.flush();
  tB.wait_for_received(static_cast<std::uint64_t>(kIters / 64), std::chrono::milliseconds(5000));
  auto elapsed = std::chrono::steady_clock::now() - start;
  double secs = std::chrono::duration_cast<std::chrono::duration<double>>(elapsed).count();
  std::cerr << "[transport_grpc perf] " << kIters << " mutations across gRPC in " << secs << "s ("
            << (kIters / secs) << " mut/s, sent=" << tA.total_sent_frames()
            << ", recv=" << tB.total_received_frames() << ")\n";
  EXPECT_LT(secs, 30.0);
  tA.stop();
  tB.stop();
}

// ----------------------------------------------------------------------------
// Phase 4: out-of-band messaging tests.
// ----------------------------------------------------------------------------

#include <cvc/state/state_message.h>
#include <cvc/state/state_message_bus.h>

namespace {

cvc::state_message make_oob_grpc(const std::string &cluster, const std::string &origin,
                                 const std::string &id, const std::string &path,
                                 const std::string &str = {}) {
  cvc::state_message m;
  m.cluster_id = cluster;
  m.origin_node_id = origin;
  m.message_id = id;
  m.path = path;
  m.string_value = str;
  m.content_type = "text/plain";
  return m;
}

} // namespace

TEST(StateTransportGrpcTest, MessageRoundTripCrossPeer) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  std::atomic<int> hits{0};
  std::string payload;
  sB.message_bus().subscribe("chat", [&](const cvc::state_message &m) {
    payload = m.string_value;
    hits.fetch_add(1);
  });

  tA.publish_message(make_oob_grpc("C", "A", "m1", "chat.lobby", "hi"));
  EXPECT_TRUE(tB.wait_for_received_messages(1, std::chrono::milliseconds(2000)));
  EXPECT_EQ(hits.load(), 1);
  EXPECT_EQ(payload, "hi");
  EXPECT_EQ(sB.replica().last_applied("A"), 0u);

  tA.stop();
  tB.stop();
}

TEST(StateTransportGrpcTest, MessageDedupAcrossRedundantPublish) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  std::atomic<int> hits{0};
  sB.message_bus().subscribe("", [&](const cvc::state_message &) { hits.fetch_add(1); });

  auto m = make_oob_grpc("C", "A", "m1", "x", "v");
  tA.publish_message(m);
  tA.publish_message(m);
  tA.publish_message(m);

  EXPECT_TRUE(tB.wait_for_received_messages(1, std::chrono::milliseconds(2000)));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(hits.load(), 1);

  tA.stop();
  tB.stop();
}

TEST(StateTransportGrpcTest, MessageCrossClusterIsolation) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C1");
  tB.start("127.0.0.1:0", "B", "C2");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C1", "A");
  cvc::state_cluster_shard sB(aB, "C2", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  std::atomic<int> hits{0};
  sB.message_bus().subscribe("", [&](const cvc::state_message &) { hits.fetch_add(1); });

  tA.publish_message(make_oob_grpc("C1", "A", "m1", "x", "v"));
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_EQ(hits.load(), 0);

  tA.stop();
  tB.stop();
}

TEST(StateTransportGrpcTest, MessageDoesNotAdvanceJournalOrClock) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  auto a_jb = sA.journal().size();
  auto b_jb = sB.journal().size();

  tA.publish_message(make_oob_grpc("C", "A", "m1", "x", "v"));
  tA.publish_message(make_oob_grpc("C", "A", "m2", "y", "w"));
  EXPECT_TRUE(tB.wait_for_received_messages(2, std::chrono::milliseconds(2000)));

  EXPECT_EQ(sA.journal().size(), a_jb);
  EXPECT_EQ(sB.journal().size(), b_jb);
  EXPECT_EQ(sB.replica().last_applied("A"), 0u);

  tA.stop();
  tB.stop();
}

// ---- Phase 5: bearer-token authentication ----

TEST(StateTransportGrpcPhase5, BearerTokenAcceptsValidPeer) {
  cvc::state_transport_grpc tA, tB;
  cvc::state_transport_grpc::auth_config auth;
  auth.expected_token = "secret-123";
  auth.outbound_token = "secret-123";
  tA.set_auth_config(auth);
  tB.set_auth_config(auth);

  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  ASSERT_TRUE(tB.connect_to_peer(tA.listen_address()));

  cvc::app aA, aB;
  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state_mutation m;
  m.cluster_id = "C";
  m.origin_node_id = "B";
  m.sequence = 1;
  m.path = "k";
  m.string_value = "v";
  m.type_name = "std::string";
  tB.publish(m);
  EXPECT_TRUE(tA.wait_for_received(1, std::chrono::milliseconds(2000)));
  tA.stop();
  tB.stop();
}

TEST(StateTransportGrpcPhase5, BearerTokenRejectsMissingMetadata) {
  cvc::state_transport_grpc tA, tB;
  cvc::state_transport_grpc::auth_config server_auth;
  server_auth.expected_token = "secret-456";
  tA.set_auth_config(server_auth);
  // tB has no outbound_token; server should reject.

  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  // Connect may succeed at the channel layer; the bidi RPC will be
  // rejected. We don't strictly need to assert connect_to_peer's
  // return — the receive count must stay at zero.
  (void)tB.connect_to_peer(tA.listen_address());

  cvc::app aA, aB;
  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state_mutation m;
  m.cluster_id = "C";
  m.origin_node_id = "B";
  m.sequence = 1;
  m.path = "k";
  m.string_value = "v";
  m.type_name = "std::string";
  tB.publish(m);

  // Give the server a brief chance to (not) deliver.
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_EQ(0u, tA.total_received_mutations());
  EXPECT_GE(tA.total_auth_rejected(), 1u) << "the refused stream is counted";
  EXPECT_TRUE(tA.link_reports().empty()) << "and never admitted";

  tA.stop();
  tB.stop();
}

// ---- Phase 5: TLS handshake (opt-in) ----
//
// Generates a self-signed certificate at runtime via /usr/bin/openssl.
// Skipped unless CVC_DISTRIBUTED_STATE_TLS_TESTS=1 and openssl is
// available.

namespace {

bool tls_tests_enabled() {
  const char *e = std::getenv("CVC_DISTRIBUTED_STATE_TLS_TESTS");
  return e != nullptr && std::string(e) == "1";
}

// mkdtemp(3) is POSIX-only; create a unique temp dir portably so this file
// compiles on MSVC (the TLS tests stay gated off on Windows via the env check).
std::string make_temp_dir(const char *prefix) {
  std::error_code ec;
  std::filesystem::path base = std::filesystem::temp_directory_path(ec);
  if (ec)
    return {};
  std::random_device rd;
  for (int i = 0; i < 100; ++i) {
    std::filesystem::path cand = base / (std::string(prefix) + std::to_string(rd()));
    if (std::filesystem::create_directory(cand, ec) && !ec)
      return cand.string();
  }
  return {};
}

bool generate_self_signed(std::string &cert_pem, std::string &key_pem) {
  std::string dir = make_temp_dir("cvc_tls_");
  if (dir.empty())
    return false;
  std::string cmd = "openssl req -x509 -newkey rsa:2048 -keyout " + dir + "/k.pem -out " + dir +
                    "/c.pem -days 1 -nodes -subj '/CN=localhost' "
                    "-addext 'subjectAltName=DNS:localhost,IP:127.0.0.1' "
                    ">/dev/null 2>&1";
  if (std::system(cmd.c_str()) != 0)
    return false;
  auto slurp = [](const std::string &p, std::string &out) -> bool {
    std::ifstream f(p);
    if (!f)
      return false;
    std::stringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return !out.empty();
  };
  bool ok = slurp(dir + "/c.pem", cert_pem) && slurp(dir + "/k.pem", key_pem);
  std::system(("rm -rf " + dir).c_str());
  return ok;
}

} // namespace

TEST(StateTransportGrpcPhase5, TlsHandshakeRoundTrip) {
  if (!tls_tests_enabled()) {
    GTEST_SKIP() << "Set CVC_DISTRIBUTED_STATE_TLS_TESTS=1 to run TLS tests";
  }
  std::string cert, key;
  if (!generate_self_signed(cert, key)) {
    GTEST_SKIP() << "openssl not available; cannot generate self-signed cert";
  }

  cvc::state_transport_grpc tA, tB;
  cvc::state_transport_grpc::tls_config tls;
  tls.server_cert_pem = cert;
  tls.server_key_pem = key;
  tls.root_ca_pem = cert; // self-signed: cert == its own CA
  tls.require_client_auth = false;

  tA.set_tls_config(tls);
  tB.set_tls_config(tls);

  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  // gRPC TLS validates the server name against the certificate. Our
  // SAN includes localhost; gRPC parses host:port from the target.
  std::string target = tA.listen_address();
  // Replace 127.0.0.1 with localhost so SAN check matches.
  auto colon = target.find_last_of(':');
  std::string port = target.substr(colon + 1);
  ASSERT_TRUE(tB.connect_to_peer("localhost:" + port));

  cvc::app aA, aB;
  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state_mutation m;
  m.cluster_id = "C";
  m.origin_node_id = "B";
  m.sequence = 1;
  m.path = "k.tls";
  m.string_value = "v";
  m.type_name = "std::string";
  tB.publish(m);
  EXPECT_TRUE(tA.wait_for_received(1, std::chrono::milliseconds(3000)));

  tA.stop();
  tB.stop();
}

// ---------------------------------------------------------------
// Reconnect / resilience tests for the gRPC transport.
// ---------------------------------------------------------------

TEST(StateTransportGrpcReconnectTest, StopRestartReconnect) {
  cvc::app aA, aB;

  auto tA = std::make_unique<cvc::state_transport_grpc>();
  cvc::state_transport_grpc tB;
  tA->start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  auto addrB = tB.listen_address();
  ASSERT_TRUE(tA->connect_to_peer(addrB, std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(*tA, tB, std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA->register_shard(&sA);
  tB.register_shard(&sB);

  // Phase 1: replicate a value (a fresh node's first write, one frame).
  cvc::state::instance(aA)("k").value(std::string("v1"));
  tA->pump_all();
  tA->flush();
  tB.wait_for_received(1, std::chrono::milliseconds(2000));
  EXPECT_EQ(cvc::state::instance(aB)("k").value(), "v1");

  // Phase 2: stop A's transport (simulate restart).
  tA->unregister_shard(&sA);
  tA->stop();
  tA.reset();
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  // Phase 3: restart A, reconnect to B.
  tA = std::make_unique<cvc::state_transport_grpc>();
  tA->start("127.0.0.1:0", "A", "C");
  ASSERT_TRUE(tA->connect_to_peer(addrB, std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(*tA, tB, std::chrono::milliseconds(2000)));
  tA->register_shard(&sA);

  // Phase 4: replicate after reconnect.
  cvc::state::instance(aA)("k").value(std::string("v2_after_reconnect"));
  tA->pump_all();
  tA->flush();
  tB.wait_for_received(2, std::chrono::milliseconds(2000));
  EXPECT_EQ(cvc::state::instance(aB)("k").value(), "v2_after_reconnect");

  tA->stop();
  tB.stop();
}

TEST(StateTransportGrpcReconnectTest, PeerDisconnectNoHang) {
  cvc::app aA, aB;

  cvc::state_transport_grpc tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state::instance(aA)("x").value(std::string("v1"));
  tA.pump_all();
  tA.flush();
  tB.wait_for_received(1, std::chrono::milliseconds(2000));
  EXPECT_EQ(cvc::state::instance(aB)("x").value(), "v1");

  // B goes away.
  tB.stop();
  std::this_thread::sleep_for(std::chrono::milliseconds(50));

  // A can still pump without crashing.
  cvc::state::instance(aA)("x").value(std::string("v2"));
  EXPECT_NO_THROW(tA.pump_all());
  EXPECT_NO_THROW(tA.flush());

  tA.stop();
}

TEST(StateTransportGrpcReconnectTest, ConnectionCountTracking) {
  cvc::state_transport_grpc tA, tB;
  EXPECT_EQ(tA.connection_count(), 0u);

  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  EXPECT_EQ(tA.connection_count(), 0u);

  ASSERT_TRUE(tA.connect_to_peer(tB.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));
  EXPECT_GE(tA.connection_count(), 1u);
  EXPECT_GE(tB.connection_count(), 1u);

  tB.stop();
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_NO_THROW(tA.connection_count());

  tA.stop();
}

// Star topology: a RELAY server R that two clients A and B each dial, but A and B do NOT dial each
// other. With set_relay(true), a write on A reaches B THROUGH R — the foundation of a hosted,
// NAT-friendly conference (clients only ever connect to the server).
TEST(StateTransportGrpcTest, RelayForwardsBetweenStarClients) {
  cvc::app aA, aB;
  cvc::state_transport_grpc tR, tA, tB;
  tR.start("127.0.0.1:0", "R", "C"); // the relay has no shard — it only forwards
  tR.set_relay(true);
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  // A and B each dial ONLY the relay (never each other).
  ASSERT_TRUE(tA.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));

  // connect_to_peer returns once the CLIENT stream is open, which can be before the relay has
  // admitted the connection server-side. The relay forwards a frame only to the connections that
  // are present (alive + writable) WHEN THE FRAME ARRIVES, and nothing re-pumps A afterward, so if
  // A's single write/pump below raced ahead of B's admission at R the one forwarded batch would be
  // lost and B would never converge. Gate on R having admitted BOTH connections first: a server
  // connection binds its writer (can_write()) before it is counted, so connection_count() == 2
  // means both A and B are live forward targets. Bounded wait -> deterministic, not a fixed sleep.
  {
    auto connect_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (tR.connection_count() < 2 && std::chrono::steady_clock::now() < connect_deadline)
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_EQ(tR.connection_count(), 2u)
        << "relay R should have admitted both A and B before A writes";
  }

  // A writes and pumps -> A -> R -> B.
  cvc::state::instance(aA)("k").value(std::string("v1"));
  EXPECT_GT(tA.pump_all(), 0u);

  auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
  while (cvc::state::instance(aB)("k").value() != "v1" &&
         std::chrono::steady_clock::now() < deadline)
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  EXPECT_EQ(cvc::state::instance(aB)("k").value(), "v1")
      << "the relay should forward A's write to B even though they never connected directly";

  tA.stop();
  tB.stop();
  tR.stop();
  sA.detach();
  sB.detach();
}

namespace {
bool has_node(cvc::app &a, const std::string &path) {
  return cvc::state::instance(a).findDescendant(path) != nullptr;
}
} // namespace

// A node the relay's tree loses goes from its clients too, over gRPC as over WS: the removal is
// journaled as one delete and published like a write.
TEST(StateTransportGrpcTest, ARelayDeleteReachesItsClients) {
  using ms = std::chrono::milliseconds;
  cvc::app aR, aB;
  cvc::state_transport_grpc tR, tB;
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tB.start("127.0.0.1:0", "B", "C");
  cvc::state_cluster_shard sR(aR, "C", "R");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sR.attach();
  sB.attach();
  tR.register_shard(&sR);
  tB.register_shard(&sB);
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), ms(2000)));
  ASSERT_TRUE(wait_until([&] { return tR.connection_count() >= 1; }, ms(3000)));

  cvc::state::instance(aR)("room.vehicles.v1.x").value(std::string("1"));
  cvc::state::instance(aR)("room.vehicles.v2.x").value(std::string("2"));
  EXPECT_GT(tR.pump_all(), 0u);
  ASSERT_TRUE(wait_until([&] { return has_node(aB, "room.vehicles.v2.x"); }, ms(3000)));
  ASSERT_TRUE(has_node(aB, "room.vehicles.v1.x"));

  ASSERT_TRUE(cvc::state::instance(aR)("room.vehicles").removeChild("v1"));
  EXPECT_EQ(tR.pump_all(), 1u);
  EXPECT_TRUE(wait_until([&] { return !has_node(aB, "room.vehicles.v1"); }, ms(3000)));
  EXPECT_TRUE(has_node(aB, "room.vehicles.v2.x"));
  EXPECT_EQ(tB.pump_all(), 0u) << "B applied the delete without journaling one";

  tB.stop();
  tR.stop();
  sR.detach();
  sB.detach();
}

// A relay that does not backfill repeats, after a joiner's admit snapshot, the deletes it remembers
// whose subtree is still gone, so a client back from a dropped link loses what went meanwhile.
TEST(StateTransportGrpcTest, AnAdmitRepeatsTheDeletesAReturningClientMissed) {
  using ms = std::chrono::milliseconds;
  cvc::app aR, aB;
  cvc::state_transport_grpc tR;
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tR.set_backfill_on_connect(false);
  cvc::state_cluster_shard sR(aR, "C", "R");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sR.attach();
  sB.attach();
  tR.register_shard(&sR);
  cvc::state::instance(aR)("room.v1.x").value(std::string("1"));
  cvc::state::instance(aR)("room.v2.x").value(std::string("2"));
  tR.pump_all();
  {
    cvc::state_transport_grpc tB;
    tB.start("127.0.0.1:0", "B", "C");
    tB.register_shard(&sB);
    ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), ms(2000)));
    ASSERT_TRUE(wait_until([&] { return has_node(aB, "room.v2.x"); }, ms(3000)));
    tB.unregister_shard(&sB);
    tB.stop();
  }
  ASSERT_TRUE(wait_until([&] { return tR.connection_count() == 0; }, ms(3000)));

  ASSERT_TRUE(cvc::state::instance(aR)("room").removeChild("v1"));
  tR.pump_all(); // to no one
  ASSERT_TRUE(has_node(aB, "room.v1.x"));

  cvc::state_transport_grpc tB2;
  tB2.start("127.0.0.1:0", "B", "C");
  tB2.register_shard(&sB);
  ASSERT_TRUE(tB2.connect_to_peer(tR.listen_address(), ms(2000)));
  EXPECT_TRUE(wait_until([&] { return !has_node(aB, "room.v1"); }, ms(3000)));
  EXPECT_TRUE(has_node(aB, "room.v2.x"));
  EXPECT_EQ(tR.total_deletes_repeated(), 1u);

  tB2.stop();
  tR.stop();
  sR.detach();
  sB.detach();
}

// ----------------------------------------------------------------------------
// Per-peer delivery on a relay: connection identity, the relay interest gate, registry-filtered
// forwards and snapshots, targeted snapshot pushes, and the media egress gate.
// ----------------------------------------------------------------------------

namespace {

// Wait until `t` has a live link identified (its Hello read) as each of `ids`.
bool wait_identified(const cvc::state_transport_grpc &t, const std::vector<std::string> &ids,
                     std::chrono::milliseconds to) {
  return wait_until(
      [&] {
        const auto links = t.link_reports();
        return std::all_of(ids.begin(), ids.end(), [&](const std::string &id) {
          return std::any_of(links.begin(), links.end(), [&](const cvc::state_link_report &l) {
            return l.remote_node_id == id;
          });
        });
      },
      to);
}

// The value at `path`, or "<absent>" when the node does not exist (looked up without creating it).
std::string leaf(cvc::app &a, const std::string &path) {
  cvc::state *n = cvc::state::instance(a).findDescendant(path);
  return n ? n->value() : std::string("<absent>");
}

// Write `v` at a fresh `path`, which journals it (as in RelayForwardsBetweenStarClients).
void write_fresh(cvc::app &a, const std::string &path, const std::string &v) {
  cvc::state::instance(a)(path).value(v);
}

cvc::state_mutation value_mutation(const std::string &origin, std::uint64_t seq,
                                   const std::string &path, const std::string &value) {
  cvc::state_mutation m;
  m.cluster_id = "C";
  m.tree_id = "default";
  m.origin_node_id = origin;
  m.sequence = seq;
  m.mutation_id = origin + ":" + std::to_string(seq);
  m.path = path;
  m.op = cvc::state_mutation_op::set_value;
  m.type_name = "std::string";
  m.string_value = value;
  return m;
}

cvc::state_transport::snapshot_entry leaf_entry(const std::string &path, const std::string &value) {
  cvc::state_transport::snapshot_entry e;
  e.path = path;
  e.string_value = value;
  e.type_name = "std::string";
  return e;
}

// Denies one path prefix (and everything under it); delivers the rest.
class deny_prefix_filter final : public cvc::state_delivery_filter {
public:
  explicit deny_prefix_filter(std::string prefix) : _prefix(std::move(prefix)) {}
  bool deliver(const std::string &path) const noexcept override {
    return !cvc::state_peer_registry::prefix_matches(_prefix, path);
  }

private:
  std::string _prefix;
};

std::uint64_t filtered_count(const cvc::state_transport_grpc &t, const std::string &node_id) {
  for (const auto &p : t.peers().snapshot())
    if (p.node_id == node_id)
      return p.deliveries_filtered;
  return 0;
}

} // namespace

// A connection's peer is unknown until a Hello names it. A client whose Hello carries no node id
// stays unknown: its link reports no id and the registry cannot filter it, so it gets everything.
// A client whose Hello names it reports that name, and its registry entry filters publish() from
// then on.
TEST(StateTransportGrpcTest, PeerIdUnknownUntilHello) {
  cvc::app aN, aB;
  cvc::state_transport_grpc tR, tN, tB;
  tR.start("127.0.0.1:0", "R", "C");
  tN.start("127.0.0.1:0"); // no node id: its Hello names nobody
  tB.start("127.0.0.1:0", "B", "C");
  tR.peers().add_peer("B", "C", "", {"room"});

  cvc::state_cluster_shard sN(aN, "C", "N");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sN.attach();
  sB.attach();
  tN.register_shard(&sN);
  tB.register_shard(&sB);

  ASSERT_TRUE(tN.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until([&] { return tR.connection_count() == 2; }, std::chrono::seconds(3)));
  ASSERT_TRUE(wait_identified(tR, {"B"}, std::chrono::seconds(3)));
  {
    const auto links = tR.link_reports();
    ASSERT_EQ(links.size(), 2u);
    EXPECT_EQ(
        std::count_if(links.begin(), links.end(),
                      [](const cvc::state_link_report &l) { return l.remote_node_id.empty(); }),
        1)
        << "the unnamed client's link reports no peer id";
  }

  // other.k is outside B's subscription; room.k (published after it) is inside.
  tR.publish(value_mutation("R", 1, "other.k", "o"));
  tR.publish(value_mutation("R", 2, "room.k", "r"));

  EXPECT_TRUE(wait_until([&] { return leaf(aB, "room.k") == "r"; }, std::chrono::seconds(3)));
  EXPECT_TRUE(wait_until([&] { return leaf(aN, "room.k") == "r" && leaf(aN, "other.k") == "o"; },
                         std::chrono::seconds(3)))
      << "an unknown peer gets everything";
  EXPECT_EQ(leaf(aB, "other.k"), "<absent>") << "B's subscription filters what precedes room.k";
  EXPECT_GE(filtered_count(tR, "B"), 1u);

  tN.stop();
  tB.stop();
  tR.stop();
}

// With the interest gate on, a relay whose shard enforces "conf" withholds a client's ui.docs.*
// write from the other clients (no shard of its own would take it) while conf.* still flows; with
// the gate off it forwards both, as before.
TEST(StateTransportGrpcTest, RelayInterestGateWithholdsOutOfInterestPaths) {
  cvc::app aR, aA, aB;
  cvc::state_transport_grpc tR, tA, tB;
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tR.set_relay_requires_interest(true);
  EXPECT_TRUE(tR.relay_requires_interest());
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sR(aR, "C", "R");
  sR.add_interest("conf");
  sR.set_enforce_interest(true);
  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sR.attach();
  sA.attach();
  sB.attach();
  tR.register_shard(&sR);
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  ASSERT_TRUE(tA.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until([&] { return tR.connection_count() == 2; }, std::chrono::seconds(3)));

  // ui.docs.x goes first on A's stream, so once conf.rooms.r.y reaches B the relay has already
  // decided ui.docs.x.
  write_fresh(aA, "ui.docs.x", "u1");
  write_fresh(aA, "conf.rooms.r.y", "c1");
  EXPECT_GT(tA.pump_all(), 0u);
  EXPECT_TRUE(
      wait_until([&] { return leaf(aB, "conf.rooms.r.y") == "c1"; }, std::chrono::seconds(3)));
  EXPECT_EQ(leaf(aB, "ui.docs.x"), "<absent>") << "the relay withholds an out-of-interest write";
  EXPECT_EQ(leaf(aR, "conf.rooms.r.y"), "c1") << "ingest is unchanged";
  const std::uint64_t withheld = tR.total_relay_withheld();
  EXPECT_GE(withheld, 1u);

  tR.set_relay_requires_interest(false);
  cvc::state::instance(aA)("ui.docs.x").value(std::string("u2"));
  cvc::state::instance(aA)("conf.rooms.r.y").value(std::string("c2"));
  EXPECT_GT(tA.pump_all(), 0u);
  EXPECT_TRUE(wait_until(
      [&] { return leaf(aB, "ui.docs.x") == "u2" && leaf(aB, "conf.rooms.r.y") == "c2"; },
      std::chrono::seconds(3)))
      << "with the gate off the relay forwards everything";
  EXPECT_EQ(tR.total_relay_withheld(), withheld);

  tA.stop();
  tB.stop();
  tR.stop();
}

// The gate keeps the ingest exemption for delegation ops: a delegation over an out-of-interest
// subtree still reaches the other client, while a plain write under it is withheld.
TEST(StateTransportGrpcTest, RelayInterestGateForwardsDelegationOps) {
  cvc::app aR, aA, aB;
  cvc::state_transport_grpc tR, tA, tB;
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tR.set_relay_requires_interest(true);
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sR(aR, "C", "R");
  sR.add_interest("conf");
  sR.set_enforce_interest(true);
  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sR.attach();
  sA.attach();
  sB.attach();
  tR.register_shard(&sR);
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  ASSERT_TRUE(tA.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until([&] { return tR.connection_count() == 2; }, std::chrono::seconds(3)));

  // A plain write under ui.docs is withheld (conf.rooms.r.y, written after it, marks the point by
  // which the relay has decided it)...
  write_fresh(aA, "ui.docs.x", "u1");
  write_fresh(aA, "conf.rooms.r.y", "c1");
  EXPECT_GT(tA.pump_all(), 0u);
  EXPECT_TRUE(
      wait_until([&] { return leaf(aB, "conf.rooms.r.y") == "c1"; }, std::chrono::seconds(3)));
  EXPECT_EQ(leaf(aB, "ui.docs.x"), "<absent>");
  const std::uint64_t withheld = tR.total_relay_withheld();
  EXPECT_GE(withheld, 1u);

  // ...but a delegation of that subtree is forwarded.
  sA.publish_delegation("ui.docs", "C2");
  cvc::state::instance(aA)("conf.rooms.r.y").value(std::string("c2"));
  EXPECT_GT(tA.pump_all(), 0u);
  EXPECT_TRUE(
      wait_until([&] { return leaf(aB, "conf.rooms.r.y") == "c2"; }, std::chrono::seconds(3)));
  EXPECT_EQ(sB.total_delegations_applied(), 1u) << "the delegation op is forwarded";
  EXPECT_EQ(tR.total_relay_withheld(), withheld);

  tA.stop();
  tB.stop();
  tR.stop();
}

// A relay forward consults each target's registry entry: B's delivery filter denies x.secret, so
// B gets only x.pub, while C (no entry) gets both.
TEST(StateTransportGrpcTest, RelayForwardHonorsPeerFilter) {
  cvc::app aA, aB, aC;
  cvc::state_transport_grpc tR, tA, tB, tC;
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  tC.start("127.0.0.1:0", "C", "C");

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C");
  sA.attach();
  sB.attach();
  sC.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);
  tC.register_shard(&sC);

  ASSERT_TRUE(tA.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"A", "B", "C"}, std::chrono::seconds(3)));
  tR.peers().add_peer("B", "C");
  ASSERT_TRUE(tR.peers().set_filter("B", std::make_shared<deny_prefix_filter>("x.secret")));

  write_fresh(aA, "x.secret", "s1");
  write_fresh(aA, "x.pub", "p1");
  EXPECT_GT(tA.pump_all(), 0u);

  EXPECT_TRUE(wait_until([&] { return leaf(aB, "x.pub") == "p1"; }, std::chrono::seconds(3)));
  EXPECT_TRUE(wait_until([&] { return leaf(aC, "x.pub") == "p1" && leaf(aC, "x.secret") == "s1"; },
                         std::chrono::seconds(3)));
  EXPECT_EQ(leaf(aB, "x.secret"), "<absent>") << "B's filter denies x.secret on the forward";
  EXPECT_GE(filtered_count(tR, "B"), 1u);

  tA.stop();
  tB.stop();
  tC.stop();
  tR.stop();
}

// The snapshot responder answers with what the requester's registry entry lets it see.
TEST(StateTransportGrpcTest, SnapshotRequestFilteredByRequester) {
  cvc::app aR;
  cvc::state_transport_grpc tR, tB, tC;
  tR.set_backfill_on_connect(false);
  tR.start("127.0.0.1:0", "R", "C");
  tB.start("127.0.0.1:0", "B", "C");
  tC.start("127.0.0.1:0", "C", "C");

  cvc::state_cluster_shard sR(aR, "C", "R");
  sR.attach();
  tR.register_shard(&sR);
  // The snapshot reads the tree directly, so a single set suffices.
  cvc::state::instance(aR)("x.secret").value(std::string("s"));
  cvc::state::instance(aR)("x.pub").value(std::string("p"));

  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"B", "C"}, std::chrono::seconds(3)));
  tR.peers().add_peer("B", "C");
  ASSERT_TRUE(tR.peers().set_filter("B", std::make_shared<deny_prefix_filter>("x.secret")));

  const auto paths_from = [](cvc::state_transport_grpc &t) {
    std::mutex mu;
    std::vector<std::string> paths;
    const bool ok = t.request_snapshot(
        "C", "x", [&](const std::vector<cvc::state_transport::snapshot_entry> &es, bool) {
          std::lock_guard<std::mutex> lk(mu);
          for (const auto &e : es)
            paths.push_back(e.path);
        });
    EXPECT_TRUE(ok);
    std::lock_guard<std::mutex> lk(mu);
    return paths;
  };
  const auto has = [](const std::vector<std::string> &v, const char *p) {
    return std::find(v.begin(), v.end(), p) != v.end();
  };

  const auto gotB = paths_from(tB);
  EXPECT_TRUE(has(gotB, "x.pub"));
  EXPECT_FALSE(has(gotB, "x.secret")) << "B's filter applies to its snapshot";
  const auto gotC = paths_from(tC);
  EXPECT_TRUE(has(gotC, "x.pub"));
  EXPECT_TRUE(has(gotC, "x.secret")) << "an unfiltered requester gets everything";

  tB.stop();
  tC.stop();
  tR.stop();
}

// push_snapshot_to writes only to the connection identified as the named peer.
TEST(StateTransportGrpcTest, PushSnapshotToReachesOnlyNamedPeer) {
  cvc::app aB, aC;
  cvc::state_transport_grpc tR, tB, tC;
  tR.start("127.0.0.1:0", "R", "C");
  tB.start("127.0.0.1:0", "B", "C");
  tC.start("127.0.0.1:0", "C", "C");

  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C");
  sB.attach();
  sC.attach();
  tB.register_shard(&sB);
  tC.register_shard(&sC);

  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"B", "C"}, std::chrono::seconds(3)));

  const std::vector<cvc::state_transport::snapshot_entry> forB = {leaf_entry("pushed.k", "v")};
  EXPECT_EQ(tR.push_snapshot_to("B", forB), 1u);
  EXPECT_EQ(tR.push_snapshot_to("nobody", forB), 0u) << "an unknown peer gets nothing";
  EXPECT_EQ(tR.push_snapshot_to("B", {}), 0u) << "an empty push writes nothing";
  // C's own push, sent after B's, marks the point by which anything for C has landed.
  EXPECT_EQ(tR.push_snapshot_to("C", {leaf_entry("pushed.c", "c")}), 1u);

  EXPECT_TRUE(wait_until([&] { return leaf(aB, "pushed.k") == "v"; }, std::chrono::seconds(3)));
  EXPECT_TRUE(wait_until([&] { return leaf(aC, "pushed.c") == "c"; }, std::chrono::seconds(3)));
  EXPECT_EQ(leaf(aC, "pushed.k"), "<absent>");
  EXPECT_EQ(leaf(aB, "pushed.c"), "<absent>");

  tB.stop();
  tC.stop();
  tR.stop();
}

namespace {
// A pose snapshot with one named entry and one difference, every field set.
cvc::pose_snapshot sample_poses() {
  cvc::pose_snapshot s;
  s.server_tick = 123456789;
  s.seq = 7;
  s.base_seq = 6;
  cvc::pose_entry a;
  a.slot = 3;
  a.pid = "alice";
  a.x = 4000, a.y = -2500, a.z = 1;
  a.vx = 3000, a.vy = -1, a.vz = 0;
  a.qw = 32767, a.qx = 0, a.qy = -5, a.qz = 12;
  a.wx = -120, a.wy = 45, a.wz = 350, a.steer = -123456; // OW5n
  cvc::pose_entry b;
  b.slot = 4;
  b.x = 67, b.y = -66;
  s.entries = {a, b};
  s.gone = {1, 2};
  s.carries = cvc::pose_snapshot::kCarriesMotion;
  return s;
}
bool same_poses(const cvc::pose_snapshot &a, const cvc::pose_snapshot &b) {
  if (a.server_tick != b.server_tick || a.seq != b.seq || a.base_seq != b.base_seq ||
      a.gone != b.gone || a.carries != b.carries || a.entries.size() != b.entries.size())
    return false;
  for (std::size_t i = 0; i < a.entries.size(); ++i) {
    const cvc::pose_entry &x = a.entries[i], &y = b.entries[i];
    if (x.slot != y.slot || x.pid != y.pid || x.x != y.x || x.y != y.y || x.z != y.z ||
        x.vx != y.vx || x.vy != y.vy || x.vz != y.vz || x.qw != y.qw || x.qx != y.qx ||
        x.qy != y.qy || x.qz != y.qz || x.wx != y.wx || x.wy != y.wy || x.wz != y.wz ||
        x.steer != y.steer)
      return false;
  }
  return true;
}
} // namespace

// A pose snapshot reaches only the named peer, intact, through its set_on_pose_snapshot.
TEST(StateTransportGrpcTest, PoseSnapshotReachesOnlyNamedPeer) {
  cvc::app aB, aC;
  cvc::state_transport_grpc tR, tB, tC;
  std::mutex mu;
  std::vector<cvc::pose_snapshot> atB, atC;
  tB.set_on_pose_snapshot([&](const cvc::pose_snapshot &s) {
    std::lock_guard<std::mutex> lk(mu);
    atB.push_back(s);
  });
  tC.set_on_pose_snapshot([&](const cvc::pose_snapshot &s) {
    std::lock_guard<std::mutex> lk(mu);
    atC.push_back(s);
  });
  tR.start("127.0.0.1:0", "R", "C");
  tB.start("127.0.0.1:0", "B", "C");
  tC.start("127.0.0.1:0", "C", "C");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C");
  sB.attach();
  sC.attach();
  tB.register_shard(&sB);
  tC.register_shard(&sC);
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"B", "C"}, std::chrono::seconds(3)));

  const cvc::pose_snapshot snap = sample_poses();
  EXPECT_EQ(tR.push_pose_snapshot_to("nobody", snap), 0u);
  EXPECT_EQ(tR.push_pose_snapshot_to("B", snap), 1u);
  cvc::pose_snapshot forC;
  forC.server_tick = 1;
  forC.seq = 1;
  EXPECT_EQ(tR.push_pose_snapshot_to("C", forC), 1u);
  ASSERT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return atB.size() == 1 && atC.size() == 1;
      },
      std::chrono::seconds(3)));
  std::lock_guard<std::mutex> lk(mu);
  EXPECT_TRUE(same_poses(atB[0], snap));
  EXPECT_EQ(atC[0].seq, 1u) << "C got its own, not B's";
  EXPECT_EQ(tR.total_pose_snapshots_sent(), 2u);
  EXPECT_EQ(tB.total_pose_snapshots_received(), 1u);

  tB.stop();
  tC.stop();
  tR.stop();
}

// A push and the publishes that follow it on the same thread keep their order on the wire: a
// snapshot entry bypasses the receiver's conflict gate, so a push overtaken by the newer live write
// would leave the old value behind.
TEST(StateTransportGrpcTest, PushThenPublishKeepsOrder) {
  cvc::app aB;
  cvc::state_transport_grpc tR, tB;
  tR.start("127.0.0.1:0", "R", "C");
  tB.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sB(aB, "C", "B");
  sB.attach();
  tB.register_shard(&sB);

  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"B"}, std::chrono::seconds(3)));

  ASSERT_EQ(tR.push_snapshot_to("B", {leaf_entry("room.p", "v1")}), 1u);
  tR.publish(value_mutation("R", 1, "room.p", "v2"));
  tR.publish(value_mutation("R", 2, "room.done", "1"));

  EXPECT_TRUE(wait_until([&] { return leaf(aB, "room.done") == "1"; }, std::chrono::seconds(3)));
  EXPECT_EQ(leaf(aB, "room.p"), "v2");

  tB.stop();
  tR.stop();
}

// The media gate on the relay's fan-out: a receiver it denies is skipped while the others still get
// the frame, and a node's own uplink is never gated.
TEST(StateTransportGrpcTest, MediaGateOnGrpc) {
  cvc::state_transport_grpc tR, tA, tB, tC;
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_media_stall_drop(std::chrono::milliseconds(40)); // healthy loopback writes never trip it
  // Declared after tR so it destructs first, clearing tR's media sink while tR is still alive.
  cvc::media_router mr;
  mr.add_endpoint(&tR);
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  tC.start("127.0.0.1:0", "C", "C");

  std::mutex mu;
  std::vector<std::int64_t> seqB, seqC;
  std::atomic<int> gotA{0};
  tA.set_on_media([&](const cvc::media_frame &) { gotA.fetch_add(1); });
  tB.set_on_media([&](const cvc::media_frame &f) {
    std::lock_guard<std::mutex> lk(mu);
    seqB.push_back(f.seq);
  });
  tC.set_on_media([&](const cvc::media_frame &f) {
    std::lock_guard<std::mutex> lk(mu);
    seqC.push_back(f.seq);
  });

  ASSERT_TRUE(tA.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"A", "B", "C"}, std::chrono::seconds(3)));

  tR.set_media_gate([](const cvc::media_frame &, const std::string &rx) { return rx != "B"; });
  // A gate that denies everything on A's own transport: its uplink must ignore it.
  tA.set_media_gate([](const cvc::media_frame &, const std::string &) { return false; });

  cvc::media_frame m;
  m.origin_node_id = "A";
  m.stream_id = "camera";
  m.codec = "mjpeg";
  m.width = 64;
  m.height = 48;
  m.seq = 1;
  m.payload = {0xff, 0xd8, 0x01, 0xff, 0xd9};
  tA.publish_media_frame(m);
  EXPECT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return !seqC.empty();
      },
      std::chrono::seconds(3)));
  EXPECT_EQ(tR.total_media_gated(), 1u) << "B is the only receiver denied";

  // Clearing the gate restores full fan-out. B's stream is FIFO, so once seq 2 arrives a seq 1
  // sent to B would already be there.
  tR.set_media_gate({});
  m.seq = 2;
  tA.publish_media_frame(m);
  EXPECT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return seqB.size() == 1 && seqC.size() == 2;
      },
      std::chrono::seconds(3)));
  {
    std::lock_guard<std::mutex> lk(mu);
    EXPECT_EQ(seqB, std::vector<std::int64_t>{2});
  }
  EXPECT_EQ(tA.total_media_sent(), 2u) << "the uplink is never gated";
  EXPECT_EQ(tR.total_media_gated(), 1u);
  EXPECT_EQ(tR.total_media_stall_dropped(), 0u);
  EXPECT_EQ(tR.total_media_delay_dropped(), 0u);
  EXPECT_EQ(gotA.load(), 0) << "the origin is still skipped";

  tA.stop();
  tB.stop();
  tC.stop();
  tR.stop();
}

TEST(StateTransportGrpcTest, MediaWriteStalled) {
  using T = cvc::state_transport_grpc;
  constexpr std::uint64_t kMs = 1'000'000;
  constexpr std::uint64_t now = 10'000 * kMs;
  EXPECT_FALSE(T::media_write_stalled(0, now, 40 * kMs)) << "no write in flight";
  EXPECT_FALSE(T::media_write_stalled(now - 39 * kMs, now, 40 * kMs));
  EXPECT_TRUE(T::media_write_stalled(now - 41 * kMs, now, 40 * kMs));
  EXPECT_FALSE(T::media_write_stalled(now - 41 * kMs, now, 0)) << "0 turns the drop off";
}

TEST(StateTransportGrpcTest, ProbeQueueDelay) {
  using T = cvc::state_transport_grpc;
  constexpr std::int64_t kMs = 1'000'000;
  constexpr std::int64_t now = 10'000 * kMs;
  EXPECT_EQ(T::probe_queue_delay_ns(0, 40 * kMs, now), 0) << "no probe out";
  EXPECT_EQ(T::probe_queue_delay_ns(now - 500 * kMs, -1, now), 0) << "the peer never answered";
  EXPECT_EQ(T::probe_queue_delay_ns(now - 30 * kMs, 40 * kMs, now), 0) << "within a round trip";
  EXPECT_EQ(T::probe_queue_delay_ns(now - 190 * kMs, 40 * kMs, now), 150 * kMs);
  EXPECT_EQ(T::probe_queue_delay_ns(now - 5 * kMs, 0, now), 5 * kMs);
}

// A receiver that stops reading (its media callback blocks the reader thread) leaves the sender's
// queue probe unanswered. Once that has waited past the delay drop, the sender skips its media and
// pose snapshots instead of queueing them behind the stall, and sends again once the receiver
// catches up.
TEST(StateTransportGrpcTest, DelayDropSkipsAStalledReceiver) {
  cvc::state_transport_grpc tA, tB;
  // Twice the default, so a slow machine's scheduling never trips it on the healthy stream.
  tA.set_media_delay_drop(std::chrono::milliseconds(200));
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");

  std::atomic<bool> stall{false};
  std::atomic<std::int64_t> last_seq{0};
  std::atomic<int> got{0};
  tB.set_on_media([&](const cvc::media_frame &f) {
    got.fetch_add(1);
    last_seq.store(f.seq);
    if (stall.exchange(false))
      std::this_thread::sleep_for(std::chrono::milliseconds(1200));
  });
  tB.set_on_pose_snapshot([](const cvc::pose_snapshot &) {});
  ASSERT_TRUE(tB.connect_to_peer(tA.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tA, {"B"}, std::chrono::seconds(3)));

  cvc::media_frame m;
  m.origin_node_id = "A";
  m.stream_id = "camera";
  m.codec = "mjpeg";
  m.payload.assign(2048, 0x5a); // past the probe's byte threshold every frame
  std::int64_t seq = 0;
  const cvc::pose_snapshot snap = sample_poses();
  const auto send_for = [&](std::chrono::milliseconds span) {
    const auto end = std::chrono::steady_clock::now() + span;
    while (std::chrono::steady_clock::now() < end) {
      m.seq = ++seq;
      tA.publish_media_frame(m);
      tA.push_pose_snapshot_to("B", snap);
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  };

  // A healthy stream: the probes come back at once, and nothing is dropped.
  send_for(std::chrono::milliseconds(200));
  ASSERT_TRUE(wait_until([&] { return last_seq.load() == seq; }, std::chrono::seconds(3)));
  EXPECT_EQ(tA.total_media_delay_dropped(), 0u);
  EXPECT_EQ(tA.total_pose_snapshots_skipped(), 0u);

  // The receiver stalls for 1.2 s on the next frame: video is dropped past 200 ms, poses past 400.
  stall.store(true);
  send_for(std::chrono::milliseconds(1000));
  EXPECT_GT(tA.total_media_delay_dropped(), 0u);
  EXPECT_GT(tA.total_pose_snapshots_skipped(), 0u);

  // Once it reads again, the probes return and frames flow: the newest one arrives.
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (last_seq.load() != seq && std::chrono::steady_clock::now() < deadline)
    send_for(std::chrono::milliseconds(20));
  EXPECT_EQ(last_seq.load(), seq) << "the drop let go once the receiver caught up";
  EXPECT_EQ(static_cast<std::uint64_t>(got.load()) + tA.total_media_delay_dropped(),
            static_cast<std::uint64_t>(seq))
      << "each frame either arrived or was dropped";

  tB.stop();
  tA.stop();
}

// A client shard that enforces interest takes from an unsolicited (relay admit) snapshot only what
// it would take live; a shard that does not enforce still takes everything.
TEST(StateTransportGrpcTest, ClientSnapshotIngestHonorsEnforcedInterest) {
  cvc::app aR, aB, aC;
  cvc::state_transport_grpc tR, tB, tC;
  tR.set_backfill_on_connect(false); // the admit snapshot alone carries the relay's state
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tB.start("127.0.0.1:0", "B", "C");
  tC.start("127.0.0.1:0", "C", "C");

  cvc::state_cluster_shard sR(aR, "C", "R");
  sR.attach();
  tR.register_shard(&sR);
  cvc::state::instance(aR)("conf.x").value(std::string("c"));
  cvc::state::instance(aR)("ui.y").value(std::string("u"));

  cvc::state_cluster_shard sB(aB, "C", "B");
  sB.add_interest("conf");
  sB.set_enforce_interest(true);
  cvc::state_cluster_shard sC(aC, "C", "C");
  sB.attach();
  sC.attach();
  tB.register_shard(&sB);
  tC.register_shard(&sC);

  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"B", "C"}, std::chrono::seconds(3)));
  // The relay reads a Hello only after the admit snapshot is written, so a push now lands behind
  // it: once the push is applied, so is the admit snapshot.
  ASSERT_EQ(tR.push_snapshot_to("B", {leaf_entry("conf.done", "1")}), 1u);
  ASSERT_EQ(tR.push_snapshot_to("C", {leaf_entry("conf.done", "1")}), 1u);
  EXPECT_TRUE(
      wait_until([&] { return leaf(aB, "conf.done") == "1" && leaf(aC, "conf.done") == "1"; },
                 std::chrono::seconds(3)));

  EXPECT_EQ(leaf(aB, "conf.x"), "c");
  EXPECT_EQ(leaf(aB, "ui.y"), "<absent>") << "outside B's enforced interest";
  EXPECT_EQ(leaf(aC, "conf.x"), "c");
  EXPECT_EQ(leaf(aC, "ui.y"), "u");

  tB.stop();
  tC.stop();
  tR.stop();
}

// The admission hold: an accepted stream gets the relay's Hello and nothing else -- no admit
// snapshot, no push, no live write -- until release_admissions() finds a rule for its peer. Its
// admit snapshot then goes through that rule and holds what the relay wrote meanwhile: B never
// sees x.secret, not even in its bootstrap, and x.late, written while B was held, arrives in it.
TEST(StateTransportGrpcTest, AdmissionHoldFiltersTheBootstrap) {
  cvc::app aR, aB;
  cvc::state_transport_grpc tR, tB;
  tR.set_backfill_on_connect(false);
  tR.set_admission_hold(std::chrono::seconds(30));
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tB.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sR(aR, "C", "R");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sR.attach();
  sB.attach();
  tR.register_shard(&sR);
  tB.register_shard(&sB);
  cvc::state::instance(aR)("x.secret").value(std::string("s"));
  cvc::state::instance(aR)("x.pub").value(std::string("p"));

  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"B"}, std::chrono::seconds(3)));
  EXPECT_EQ(tR.total_admissions_held(), 1u);
  EXPECT_EQ(tR.release_admissions(), 0u) << "no rule for B yet";
  EXPECT_EQ(tR.push_snapshot_to("B", {leaf_entry("x.pushed", "1")}), 0u);
  write_fresh(aR, "x.late", "l");
  tR.pump_all(); // x.late goes out live, to no one
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_EQ(leaf(aB, "x.pub"), "<absent>") << "a held peer gets no bootstrap";
  EXPECT_EQ(leaf(aB, "x.late"), "<absent>") << "...and no live write";
  EXPECT_EQ(leaf(aB, "x.pushed"), "<absent>") << "...and no push";

  tR.peers().add_peer("B", "C");
  ASSERT_TRUE(tR.peers().set_filter("B", std::make_shared<deny_prefix_filter>("x.secret")));
  EXPECT_EQ(tR.release_admissions(), 1u);
  EXPECT_EQ(tR.release_admissions(), 0u) << "released once";
  EXPECT_TRUE(wait_until([&] { return leaf(aB, "x.pub") == "p" && leaf(aB, "x.late") == "l"; },
                         std::chrono::seconds(3)))
      << "the bootstrap carries what was written during the hold";
  EXPECT_EQ(leaf(aB, "x.secret"), "<absent>") << "the bootstrap goes through B's rule";
  EXPECT_EQ(tR.total_admission_timeouts(), 0u);

  cvc::state::instance(aR)("x.late").value(std::string("l2"));
  tR.pump_all();
  EXPECT_TRUE(wait_until([&] { return leaf(aB, "x.late") == "l2"; }, std::chrono::seconds(3)))
      << "live from the release on";

  tB.stop();
  tR.stop();
}

// With backfill on (a relay that keeps its journal), the release replays the journal through the
// peer's rule too, not only the snapshot.
TEST(StateTransportGrpcTest, AdmissionHoldFiltersTheBackfillToo) {
  cvc::app aR, aB;
  cvc::state_transport_grpc tR, tB;
  tR.set_admission_hold(std::chrono::seconds(30));
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tB.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sR(aR, "C", "R");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sR.attach();
  sB.attach();
  tR.register_shard(&sR);
  tB.register_shard(&sB);
  write_fresh(aR, "x.secret", "s");
  write_fresh(aR, "x.pub", "p");

  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"B"}, std::chrono::seconds(3)));
  tR.peers().add_peer("B", "C");
  ASSERT_TRUE(tR.peers().set_filter("B", std::make_shared<deny_prefix_filter>("x.secret")));
  const std::uint64_t backfilled = tR.total_backfilled();
  EXPECT_EQ(tR.release_admissions(), 1u);
  EXPECT_TRUE(wait_until([&] { return leaf(aB, "x.pub") == "p"; }, std::chrono::seconds(3)));
  EXPECT_GT(tR.total_backfilled(), backfilled) << "the journal was replayed";
  EXPECT_EQ(leaf(aB, "x.secret"), "<absent>") << "...through B's rule";

  tB.stop();
  tR.stop();
}

// A peer the registry never gets a rule for is bootstrapped, unfiltered, once the hold runs out,
// and counted as a timeout. Turning the hold off releases a held stream at the next pass.
TEST(StateTransportGrpcTest, AdmissionHoldTimesOutUnfiltered) {
  cvc::app aR, aB, aC;
  cvc::state_transport_grpc tR, tB, tC;
  tR.set_backfill_on_connect(false);
  tR.set_admission_hold(std::chrono::milliseconds(500));
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tB.start("127.0.0.1:0", "B", "C");
  tC.start("127.0.0.1:0", "C", "C");

  cvc::state_cluster_shard sR(aR, "C", "R");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C");
  sR.attach();
  sB.attach();
  sC.attach();
  tR.register_shard(&sR);
  tB.register_shard(&sB);
  tC.register_shard(&sC);
  cvc::state::instance(aR)("x.secret").value(std::string("s"));

  const auto opened = std::chrono::steady_clock::now();
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"B"}, std::chrono::seconds(3)));
  if (std::chrono::steady_clock::now() - opened < std::chrono::milliseconds(400))
    EXPECT_EQ(tR.release_admissions(), 0u) << "the hold has time left";
  EXPECT_TRUE(wait_until([&] { return tR.release_admissions() == 1u; }, std::chrono::seconds(3)));
  EXPECT_EQ(tR.total_admission_timeouts(), 1u);
  EXPECT_TRUE(wait_until([&] { return leaf(aB, "x.secret") == "s"; }, std::chrono::seconds(3)))
      << "no rule: the old, unfiltered bootstrap";

  tR.set_admission_hold(std::chrono::seconds(30));
  ASSERT_TRUE(tC.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"C"}, std::chrono::seconds(3)));
  EXPECT_EQ(tR.release_admissions(), 0u);
  tR.set_admission_hold(std::chrono::milliseconds(0));
  EXPECT_EQ(tR.release_admissions(), 1u) << "0 releases what is held";
  EXPECT_TRUE(wait_until([&] { return leaf(aC, "x.secret") == "s"; }, std::chrono::seconds(3)));
  EXPECT_EQ(tR.total_admissions_held(), 2u);

  tB.stop();
  tC.stop();
  tR.stop();
}

// A wrong bearer token is refused like a missing one: counted, never admitted.
TEST(StateTransportGrpcPhase5, BearerTokenRejectsAWrongToken) {
  cvc::state_transport_grpc tA, tB;
  tA.set_auth_config({"room-token-0123456789", ""});
  tB.set_auth_config({"", "room-token-9876543210"});
  tA.start("127.0.0.1:0", "A", "C");
  tB.start("127.0.0.1:0", "B", "C");
  (void)tB.connect_to_peer(tA.listen_address());
  EXPECT_TRUE(wait_until([&] { return tA.total_auth_rejected() >= 1; }, std::chrono::seconds(3)));
  EXPECT_TRUE(tA.link_reports().empty());
  tB.stop();
  tA.stop();
}

// A peer's Hello carries its device id (set_device_id), which the other end reports for the link;
// a peer that sets none reports "".
TEST(StateTransportGrpcTest, HelloCarriesTheDeviceId) {
  cvc::app aR, aB, aC;
  cvc::state_transport_grpc tR, tB, tC;
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tB.set_device_id("0123456789abcdef0123456789abcdef");
  tB.start("127.0.0.1:0", "B", "C");
  tC.start("127.0.0.1:0", "C", "C");
  cvc::state_cluster_shard sR(aR, "C", "R");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C");
  for (cvc::state_cluster_shard *s : {&sR, &sB, &sC})
    s->attach();
  tR.register_shard(&sR);
  tB.register_shard(&sB);
  tC.register_shard(&sC);
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"B", "C"}, std::chrono::seconds(3)));
  std::map<std::string, std::string> device;
  for (const cvc::state_link_report &l : tR.link_reports())
    device[l.remote_node_id] = l.remote_device_id;
  EXPECT_EQ(device["B"], "0123456789abcdef0123456789abcdef");
  EXPECT_EQ(device["C"], "");

  tB.stop();
  tC.stop();
  tR.stop();
}

// Device keys (state_device_key.h) over gRPC: as the WebSocket test, a relay with a pin store
// verifies a client that proves its key, pins it, and refuses another key for the same id.
TEST(StateTransportGrpcTest, DeviceProofsPinOnFirstUse) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no device keys in this build";
  const std::string dev_b = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
  cvc::app aR, aB, aN, aI;
  cvc::state_transport_grpc tR, tB, tN, tI;
  tR.set_device_pins(std::make_shared<cvc::state_device_pins>());
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  const std::string scope = tR.listen_address();
  tB.set_device_id(dev_b);
  tB.set_device_signer(cvc::state_device_signer::derive(std::string(32, 'b'), scope));
  tN.set_device_id("nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn");
  tI.set_device_id(dev_b);
  tI.set_device_signer(cvc::state_device_signer::derive(std::string(32, 'i'), scope));
  tB.start("127.0.0.1:0", "B", "C");
  tN.start("127.0.0.1:0", "N", "C");
  tI.start("127.0.0.1:0", "I", "C");
  cvc::state_cluster_shard sR(aR, "C", "R"), sB(aB, "C", "B"), sN(aN, "C", "N"), sI(aI, "C", "I");
  for (cvc::state_cluster_shard *s : {&sR, &sB, &sN, &sI})
    s->attach();
  tR.register_shard(&sR);
  tB.register_shard(&sB);
  tN.register_shard(&sN);
  tI.register_shard(&sI);
  ASSERT_TRUE(tB.connect_to_peer(scope, std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tN.connect_to_peer(scope, std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until([&] { return tR.total_devices_verified() == 1; }, std::chrono::seconds(3)))
      << "B proves its key";
  ASSERT_TRUE(tI.connect_to_peer(scope, std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return tR.total_device_proofs_refused() == 1; }, std::chrono::seconds(3)))
      << "I shows B's id under another key";
  ASSERT_TRUE(wait_identified(tR, {"B", "N", "I"}, std::chrono::seconds(3)));
  std::map<std::string, bool> verified;
  for (const cvc::state_link_report &l : tR.link_reports())
    verified[l.remote_node_id] = l.device_verified;
  EXPECT_TRUE(verified["B"]);
  EXPECT_FALSE(verified["N"]) << "an id without a key";
  EXPECT_FALSE(verified["I"]) << "another key for a pinned id";
  EXPECT_EQ(tR.total_devices_verified(), 1u);
  EXPECT_EQ(tR.total_device_proofs_refused(), 1u);

  tB.stop();
  tN.stop();
  tI.stop();
  tR.stop();
}

// The inbound gate's rule in these tests: a peer may write only below x.<its node id>.
class own_prefix_gate final : public cvc::state_inbound_gate {
public:
  bool admit(const std::string &node_id, const cvc::state_mutation &m) const override {
    return cvc::state_peer_registry::prefix_matches("x." + node_id, m.path);
  }
  bool admit(const std::string &node_id, const cvc::state_message &m) const override {
    return cvc::state_peer_registry::prefix_matches("x." + node_id, m.path);
  }
};

// Connection-bound identity (state_inbound_gate): an accepted stream speaks only as the node id of
// its Hello, and the gate's rule decides what it may write. A write to another peer's path, a
// mutation or media frame naming another origin, and a snapshot pushed at the relay are dropped:
// not applied, not forwarded, and counted.
TEST(StateTransportGrpcTest, InboundGateTakesOnlyWhatAPeerMayWriteAsItself) {
  cvc::app aR, aB, aD;
  cvc::state_transport_grpc tR, tB, tD;
  tR.set_inbound_gate(std::make_shared<own_prefix_gate>());
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tB.start("127.0.0.1:0", "B", "C");
  tD.start("127.0.0.1:0", "D", "C");
  std::atomic<int> media_as_b{0}, media_as_d{0};
  tD.set_on_media([&](const cvc::media_frame &f) {
    (f.origin_node_id == "B" ? media_as_b : media_as_d).fetch_add(1);
  });
  // The relay fans media to its other streams (a media_router does this in arisrv).
  tR.set_on_media([&](const cvc::media_frame &f) { tR.publish_media_frame(f); });

  cvc::state_cluster_shard sR(aR, "C", "R");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sD(aD, "C", "D");
  sR.attach();
  sB.attach();
  sD.attach();
  tR.register_shard(&sR);
  tB.register_shard(&sB);
  tD.register_shard(&sD);

  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tD.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"B", "D"}, std::chrono::seconds(3)));
  ASSERT_TRUE(wait_identified(tB, {"R"}, std::chrono::seconds(3)));

  cvc::media_frame m;
  m.stream_id = "camera";
  m.codec = "mjpeg";
  m.width = 64;
  m.height = 48;
  m.payload = {0xff, 0xd8, 0x01, 0xff, 0xd9};
  m.origin_node_id = "D";
  m.seq = 1;
  tB.publish_media_frame(m);                              // as D
  tB.publish(value_mutation("B", 1, "x.D.k", "b"));       // D's path
  tB.publish(value_mutation("D", 2, "x.D.k", "spoofed")); // as D
  cvc::state_message msg;                                 // a message to D's path
  msg.cluster_id = "C";
  msg.origin_node_id = "B";
  msg.message_id = "B:1";
  msg.path = "x.D.inbox";
  msg.content_type = cvc::state_message::MIME_TEXT;
  msg.string_value = "hi";
  tB.publish_message(msg);
  EXPECT_EQ(tB.push_snapshot_to("R", {leaf_entry("x.B.pushed", "1")}), 1u);
  m.origin_node_id = "B";
  m.seq = 2;
  tB.publish_media_frame(m);                          // its own
  tB.publish(value_mutation("B", 3, "x.B.k", "own")); // its own, after the rest
  EXPECT_TRUE(wait_until([&] { return leaf(aD, "x.B.k") == "own"; }, std::chrono::seconds(3)))
      << "its own path is taken and forwarded";
  EXPECT_TRUE(wait_until([&] { return media_as_b.load() == 1; }, std::chrono::seconds(3)))
      << "...and so is its own media";
  EXPECT_EQ(leaf(aR, "x.B.k"), "own");
  EXPECT_EQ(leaf(aR, "x.D.k"), "<absent>") << "another peer's path, or as another peer";
  EXPECT_EQ(leaf(aD, "x.D.k"), "<absent>") << "...is not forwarded either";
  EXPECT_EQ(leaf(aR, "x.B.pushed"), "<absent>") << "a client's snapshot is not applied";
  EXPECT_EQ(media_as_d.load(), 0) << "media as another peer is not fanned";
  EXPECT_EQ(tR.total_inbound_rejected(), 5u);

  tB.stop();
  tD.stop();
  tR.stop();
}

// One live stream at a time holds a node id: a second stream claiming B is not B. Its writes are
// dropped and its close is not B leaving, until the first stream closes and frees the id.
TEST(StateTransportGrpcTest, InboundGateBindsANodeIdToOneStream) {
  cvc::app aR, aB, aB2, aB3;
  cvc::state_transport_grpc tR, tB, tB2, tB3;
  auto gate = std::make_shared<own_prefix_gate>();
  tR.set_inbound_gate(gate);
  std::mutex mu;
  std::vector<std::string> closed;
  tR.set_on_connection_closed([&](const std::string &id) {
    std::lock_guard<std::mutex> lk(mu);
    closed.push_back(id);
  });
  const auto closed_now = [&] {
    std::lock_guard<std::mutex> lk(mu);
    return closed;
  };
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tB.start("127.0.0.1:0", "B", "C");
  tB2.start("127.0.0.1:0", "B", "C");
  tB3.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sR(aR, "C", "R");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sB2(aB2, "C", "B");
  cvc::state_cluster_shard sB3(aB3, "C", "B");
  for (cvc::state_cluster_shard *s : {&sR, &sB, &sB2, &sB3})
    s->attach();
  tR.register_shard(&sR);
  tB.register_shard(&sB);
  tB2.register_shard(&sB2);
  tB3.register_shard(&sB3);

  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until([&] { return gate->holder("B") != nullptr; }, std::chrono::seconds(3)))
      << "B is bound at its Hello";
  ASSERT_TRUE(tB2.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until([&] { return tR.link_reports().size() == 2; }, std::chrono::seconds(3)));

  tB2.publish(value_mutation("B", 20, "x.B.second", "2"));
  tB.publish(value_mutation("B", 10, "x.B.first", "1"));
  EXPECT_TRUE(wait_until([&] { return leaf(aR, "x.B.first") == "1"; }, std::chrono::seconds(3)));
  EXPECT_TRUE(
      wait_until([&] { return tR.total_inbound_rejected() == 1; }, std::chrono::seconds(3)));
  EXPECT_EQ(leaf(aR, "x.B.second"), "<absent>") << "a second stream claiming B is not B";

  tB2.stop();
  ASSERT_TRUE(wait_until([&] { return tR.link_reports().size() == 1; }, std::chrono::seconds(3)));
  tB.stop();
  EXPECT_TRUE(wait_until([&] { return gate->holder("B") == nullptr; }, std::chrono::seconds(3)))
      << "freed when its holder closes";
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(closed_now(), std::vector<std::string>{"B"}) << "only the holder's close is B leaving";

  ASSERT_TRUE(tB3.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  tB3.publish(value_mutation("B", 30, "x.B.third", "3"));
  EXPECT_TRUE(wait_until([&] { return leaf(aR, "x.B.third") == "3"; }, std::chrono::seconds(3)))
      << "a free node id is claimed again";

  tB3.stop();
  tR.stop();
}

// push_snapshot_to_holder writes only to the stream that HOLDS the node id under the inbound gate
// (as StateTransportWsTest.PushToHolderSkipsAConnectionClaimingTheId).
TEST(StateTransportGrpcTest, PushToHolderSkipsAStreamClaimingTheId) {
  cvc::app aR, aB, aB2;
  cvc::state_transport_grpc tR, tB, tB2;
  auto gate = std::make_shared<own_prefix_gate>();
  tR.set_inbound_gate(gate);
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tB.start("127.0.0.1:0", "B", "C");
  tB2.start("127.0.0.1:0", "B", "C");
  cvc::state_cluster_shard sR(aR, "C", "R");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sB2(aB2, "C", "B");
  for (cvc::state_cluster_shard *s : {&sR, &sB, &sB2})
    s->attach();
  tR.register_shard(&sR);
  tB.register_shard(&sB);
  tB2.register_shard(&sB2);
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until([&] { return gate->holder("B") != nullptr; }, std::chrono::seconds(3)));
  ASSERT_TRUE(tB2.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until(
      [&] {
        const auto links = tR.link_reports();
        return std::count_if(links.begin(), links.end(), [](const cvc::state_link_report &l) {
                 return l.remote_node_id == "B";
               }) == 2;
      },
      std::chrono::seconds(3)))
      << "both streams have read their Hello";

  EXPECT_EQ(tR.push_snapshot_to_holder("B", {leaf_entry("dm.k", "private")}), 1u);
  EXPECT_EQ(tR.push_snapshot_to("B", {leaf_entry("all.k", "both")}), 2u);
  ASSERT_TRUE(wait_until([&] { return leaf(aB2, "all.k") == "both"; }, std::chrono::seconds(3)));
  EXPECT_EQ(leaf(aB, "dm.k"), "private");
  EXPECT_EQ(leaf(aB2, "dm.k"), "<absent>") << "the holder's push came first on the same thread";

  tB.stop();
  tB2.stop();
  tR.stop();
}

// A message with ttl_hops 0 stays at the relay (as StateTransportWsTest.
// MessageWithTtlZeroStaysAtTheRelay).
TEST(StateTransportGrpcTest, MessageWithTtlZeroStaysAtTheRelay) {
  cvc::app aR, aB, aD;
  cvc::state_transport_grpc tR, tB, tD;
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tB.start("127.0.0.1:0", "B", "C");
  tD.start("127.0.0.1:0", "D", "C");
  cvc::state_cluster_shard sR(aR, "C", "R");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sD(aD, "C", "D");
  for (cvc::state_cluster_shard *s : {&sR, &sB, &sD})
    s->attach();
  tR.register_shard(&sR);
  tB.register_shard(&sB);
  tD.register_shard(&sD);
  std::mutex mu;
  std::vector<std::string> at_relay, at_d;
  sR.message_bus().subscribe("x", [&](const cvc::state_message &m) {
    std::lock_guard<std::mutex> lk(mu);
    at_relay.push_back(m.string_value);
  });
  sD.message_bus().subscribe("x", [&](const cvc::state_message &m) {
    std::lock_guard<std::mutex> lk(mu);
    at_d.push_back(m.string_value);
  });
  const auto seen = [&](const std::vector<std::string> &v) {
    std::lock_guard<std::mutex> lk(mu);
    return v;
  };
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tD.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"B", "D"}, std::chrono::seconds(3)));

  cvc::state_message m;
  m.cluster_id = "C";
  m.origin_node_id = "B";
  m.path = "x.B.req";
  m.content_type = cvc::state_message::MIME_TEXT;
  m.message_id = "B:1";
  m.string_value = "to the relay";
  m.ttl_hops = 0;
  tB.publish_message(m);
  m.message_id = "B:2";
  m.string_value = "to everyone";
  m.ttl_hops = 8;
  tB.publish_message(m);
  ASSERT_TRUE(wait_until([&] { return seen(at_d).size() == 1; }, std::chrono::seconds(3)));
  EXPECT_EQ(seen(at_d), std::vector<std::string>{"to everyone"});
  EXPECT_EQ(seen(at_relay), (std::vector<std::string>{"to the relay", "to everyone"}));

  tB.stop();
  tD.stop();
  tR.stop();
}

// A client naming the relay's own node id in its Hello never speaks: as "R" its writes would pass
// the relay's own-origin skip unapplied yet still be forwarded, and with sequences just ahead of
// the relay's journal they would make every client drop the relay's real writes as duplicates.
TEST(StateTransportGrpcTest, InboundGateRefusesTheRelaysOwnId) {
  cvc::app aR, aE, aB;
  cvc::state_transport_grpc tR, tE, tB;
  auto gate = std::make_shared<own_prefix_gate>();
  tR.set_inbound_gate(gate);
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tE.start("127.0.0.1:0", "R", "C"); // claims the relay's id
  tB.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sR(aR, "C", "R");
  cvc::state_cluster_shard sE(aE, "C", "R");
  cvc::state_cluster_shard sB(aB, "C", "B");
  for (cvc::state_cluster_shard *s : {&sR, &sE, &sB})
    s->attach();
  tR.register_shard(&sR);
  tE.register_shard(&sE);
  tB.register_shard(&sB);

  ASSERT_TRUE(tE.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tR, {"R", "B"}, std::chrono::seconds(3)));
  tE.publish(value_mutation("R", 1000, "x.R.k", "forged"));
  EXPECT_TRUE(
      wait_until([&] { return tR.total_inbound_rejected() == 1; }, std::chrono::seconds(3)));
  EXPECT_EQ(gate->holder("R"), nullptr) << "the relay's id is never bound";

  // The relay's own writes still reach B: nothing went out in its name.
  tR.publish(value_mutation("R", 1000, "x.R.real", "1"));
  EXPECT_TRUE(wait_until([&] { return leaf(aB, "x.R.real") == "1"; }, std::chrono::seconds(3)));
  EXPECT_EQ(leaf(aB, "x.R.k"), "<absent>");

  tE.stop();
  tB.stop();
  tR.stop();
}

// A holder that has fallen silent (its peer went away without closing the stream) loses its node
// id to the next claim. The displaced stream speaks no more, and its close is not a departure;
// the new holder's is.
TEST(StateTransportGrpcTest, InboundGateHandsASilentHoldersIdOver) {
  cvc::app aR, aB, aB2;
  cvc::state_transport_grpc tR, tB, tB2;
  auto gate = std::make_shared<own_prefix_gate>();
  gate->set_takeover_after(std::chrono::milliseconds(1000));
  tR.set_inbound_gate(gate);
  // No probes: a holder that sends nothing is silent.
  tR.set_ping_interval(std::chrono::minutes(10));
  std::mutex mu;
  std::vector<std::string> closed;
  tR.set_on_connection_closed([&](const std::string &id) {
    std::lock_guard<std::mutex> lk(mu);
    closed.push_back(id);
  });
  const auto closed_now = [&] {
    std::lock_guard<std::mutex> lk(mu);
    return closed;
  };
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  tB.set_ping_interval(std::chrono::minutes(10)); // nor does B probe the relay
  tB.start("127.0.0.1:0", "B", "C");
  tB2.start("127.0.0.1:0", "B", "C");

  cvc::state_cluster_shard sR(aR, "C", "R");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sB2(aB2, "C", "B");
  for (cvc::state_cluster_shard *s : {&sR, &sB, &sB2})
    s->attach();
  tR.register_shard(&sR);
  tB.register_shard(&sB);
  tB2.register_shard(&sB2);

  ASSERT_TRUE(tB.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until([&] { return gate->holder("B") != nullptr; }, std::chrono::seconds(3)));
  std::this_thread::sleep_for(std::chrono::milliseconds(1500)); // B is silent past the takeover
  ASSERT_TRUE(tB2.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  EXPECT_TRUE(wait_until([&] { return gate->total_takeovers() == 1; }, std::chrono::seconds(3)))
      << "the second claim takes the silent holder's id";

  tB2.publish(value_mutation("B", 20, "x.B.new", "2"));
  EXPECT_TRUE(wait_until([&] { return leaf(aR, "x.B.new") == "2"; }, std::chrono::seconds(3)));
  tB.publish(value_mutation("B", 10, "x.B.old", "1"));
  EXPECT_TRUE(wait_until([&] { return tR.total_inbound_rejected() == 1; }, std::chrono::seconds(3)))
      << "the displaced stream speaks no more";
  EXPECT_EQ(leaf(aR, "x.B.old"), "<absent>");

  tB.stop();
  ASSERT_TRUE(wait_until([&] { return tR.link_reports().size() == 1; }, std::chrono::seconds(3)));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_TRUE(closed_now().empty()) << "the displaced stream's close is not B leaving";
  tB2.stop();
  EXPECT_TRUE(wait_until([&] { return closed_now() == std::vector<std::string>{"B"}; },
                         std::chrono::seconds(3)))
      << "the holder's close is";

  tR.stop();
}

// The gate's principal (S5, ARIADNE_SCRIPTING_HOSTS.md §6.5.4): a node id is its holder's
// principal's, so a silent holder's id is taken over only by a claim of the same principal, and
// principal_of() names whose it is.
TEST(StateTransportGrpcTest, InboundGateKeysANodeIdToItsPrincipal) {
  cvc::state_inbound_gate gate;
  gate.set_takeover_after(std::chrono::milliseconds(0));
  std::atomic<std::int64_t> rx1{1}, rx2{1}, rx3{1};
  std::atomic<bool> d1{false}, d2{false}, d3{false};
  int w1 = 0, w2 = 0, w3 = 0;
  ASSERT_TRUE(gate.bind("A", &w1, &rx1, &d1, "alice"));
  EXPECT_EQ(gate.principal_of("A"), "alice");
  EXPECT_EQ(gate.principal_of("nobody"), "");
  EXPECT_FALSE(gate.bind("A", &w2, &rx2, &d2, "bob")) << "another principal never takes it over";
  EXPECT_EQ(gate.total_principal_refusals(), 1u);
  EXPECT_EQ(gate.holder("A"), &w1);
  EXPECT_TRUE(gate.bind("A", &w3, &rx3, &d3, "alice")) << "its own principal does, once silent";
  EXPECT_TRUE(d1.load());
  EXPECT_EQ(gate.holder("A"), &w3);
  EXPECT_TRUE(gate.release("A", &w3));
  EXPECT_TRUE(gate.bind("A", &w2, &rx2, &d2, "bob")) << "a released id is anyone's again";
  EXPECT_EQ(gate.principal_of("A"), "bob");
}

// An authenticator (state_transport::set_authenticator) judges each accepted stream's bearer before
// it is admitted, in place of the room token: a refused one is never admitted, an admitted one's
// node id is bound with its principal, and disconnect_principal closes that principal's streams.
TEST(StateTransportGrpcTest, AnAuthenticatorAdmitsAndBindsPrincipals) {
  cvc::app aR, aA, aX;
  cvc::state_transport_grpc tR, tA, tX;
  auto gate = std::make_shared<cvc::state_inbound_gate>();
  tR.set_inbound_gate(gate);
  std::atomic<int> asked{0};
  std::string seen_transport, seen_peer;
  tR.set_authenticator([&](const cvc::state_credential &c, std::string &why) -> std::string {
    ++asked;
    seen_transport = c.transport;
    seen_peer = c.peer;
    if (c.bearer == "token-alice")
      return "alice";
    why = "no such token";
    return std::string();
  });
  std::mutex mu;
  std::vector<std::string> closed;
  tR.set_on_connection_closed([&](const std::string &id) {
    std::lock_guard<std::mutex> lk(mu);
    closed.push_back(id);
  });
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  cvc::state_cluster_shard sR(aR, "C", "R"), sA(aA, "C", "A"), sX(aX, "C", "X");
  for (cvc::state_cluster_shard *s : {&sR, &sA, &sX})
    s->attach();
  tR.register_shard(&sR);

  tX.set_auth_config({std::string(), "token-wrong"});
  tX.start("127.0.0.1:0", "X", "C");
  tX.register_shard(&sX);
  (void)tX.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000));
  EXPECT_TRUE(wait_until([&] { return tR.total_auth_rejected() == 1; }, std::chrono::seconds(3)))
      << "a bearer the authenticator refuses";
  EXPECT_EQ(gate->holder("X"), nullptr) << "never admitted";

  tA.set_auth_config({std::string(), "token-alice"});
  tA.start("127.0.0.1:0", "A", "C");
  tA.register_shard(&sA);
  ASSERT_TRUE(tA.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until([&] { return gate->holder("A") != nullptr; }, std::chrono::seconds(3)));
  EXPECT_EQ(gate->principal_of("A"), "alice");
  EXPECT_EQ(asked.load(), 2);
  EXPECT_EQ(seen_transport, "grpc");
  EXPECT_FALSE(seen_peer.empty());

  EXPECT_EQ(tR.disconnect_principal("bob"), 0u);
  EXPECT_EQ(tR.disconnect_principal("alice"), 1u);
  EXPECT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return closed == std::vector<std::string>{"A"};
      },
      std::chrono::seconds(3)))
      << "alice's stream closed, and A left";
  tA.stop();
  tX.stop();
  tR.stop();
}

// A read scope (state_transport::set_read_scope, S6) bounds what a principal's stream is sent: its
// bootstrap and its live stream carry only the paths the scope delivers, and refresh_read_scope
// sends it what it can newly read and deletes what it no longer can.
TEST(StateTransportGrpcTest, AReadScopeBoundsWhatAPrincipalReads) {
  cvc::app aR, aA;
  cvc::state_transport_grpc tR, tA;
  tR.set_authenticator([](const cvc::state_credential &c, std::string &why) -> std::string {
    if (c.bearer == "token-alice")
      return "alice";
    why = "no such token";
    return std::string();
  });
  std::mutex mu;
  std::vector<std::string> prefixes{"pub", "own"};
  std::string asked_for;
  tR.set_read_scope(
      [&](const std::string &principal,
          const std::string &node_id) -> std::shared_ptr<const cvc::state_delivery_filter> {
        std::lock_guard<std::mutex> lk(mu);
        asked_for = principal + "/" + node_id;
        return std::make_shared<cvc::state_prefix_filter>(prefixes);
      });
  tR.start("127.0.0.1:0", "R", "C");
  tR.set_relay(true);
  cvc::state_cluster_shard sR(aR, "C", "R"), sA(aA, "C", "A");
  sR.attach();
  sA.attach();
  tR.register_shard(&sR);
  write_fresh(aR, "pub.x", "1");
  write_fresh(aR, "own.y", "2");
  write_fresh(aR, "secret.z", "3");

  tA.set_auth_config({std::string(), "token-alice"});
  tA.start("127.0.0.1:0", "A", "C");
  tA.register_shard(&sA);
  ASSERT_TRUE(tA.connect_to_peer(tR.listen_address(), std::chrono::milliseconds(2000)));
  // No admission hold, but a scoped stream is held until its Hello sets its scope.
  ASSERT_TRUE(wait_until(
      [&] {
        tR.release_admissions();
        return leaf(aA, "own.y") == "2";
      },
      std::chrono::seconds(3)));
  EXPECT_EQ(leaf(aA, "pub.x"), "1");
  EXPECT_EQ(leaf(aA, "secret.z"), "<absent>") << "outside its scope: not in its bootstrap";
  {
    std::lock_guard<std::mutex> lk(mu);
    EXPECT_EQ(asked_for, "alice/A");
  }

  write_fresh(aR, "secret.w", "4");
  write_fresh(aR, "pub.v", "5");
  tR.pump_all();
  ASSERT_TRUE(wait_until([&] { return leaf(aA, "pub.v") == "5"; }, std::chrono::seconds(3)));
  EXPECT_EQ(leaf(aA, "secret.w"), "<absent>") << "nor in its live stream";

  {
    std::lock_guard<std::mutex> lk(mu);
    prefixes = {"pub", "secret"};
  }
  EXPECT_EQ(tR.refresh_read_scope("bob"), 0u);
  EXPECT_EQ(tR.refresh_read_scope("alice"), 1u);
  EXPECT_TRUE(wait_until([&] { return leaf(aA, "secret.z") == "3" && leaf(aA, "secret.w") == "4"; },
                         std::chrono::seconds(3)))
      << "what it can newly read, as a snapshot";
  EXPECT_TRUE(wait_until([&] { return leaf(aA, "own.y") == "<absent>"; }, std::chrono::seconds(3)))
      << "what it no longer can, deleted";
  EXPECT_EQ(tR.total_scope_retractions(), 1u) << "one delete, at the subtree's root";
  EXPECT_EQ(leaf(aA, "pub.x"), "1") << "what it still reads stays";

  write_fresh(aR, "own.q", "6");
  write_fresh(aR, "pub.u", "7");
  tR.pump_all();
  ASSERT_TRUE(wait_until([&] { return leaf(aA, "pub.u") == "7"; }, std::chrono::seconds(3)));
  EXPECT_EQ(leaf(aA, "own.q"), "<absent>") << "the retracted subtree stays out of its stream";
  tA.stop();
  tR.stop();
}

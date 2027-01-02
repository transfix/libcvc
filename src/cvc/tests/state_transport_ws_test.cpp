/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Mirrors state_transport_grpc_test for the WebSocket backend: two transports over ws://127.0.0.1:0
// replicate a room tree, a late joiner converges via backfill, and a relay bridges two pure clients
// (the browser topology — clients that dial without a local acceptor, as a wasm peer will).

#include <atomic>
#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>
#include <chrono>
#include <cmath>
#include <cvc/core/app.h>
#include <cvc/media/media_router.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_device_key.h>
#include <cvc/state/state_transport.h>
#include <cvc/state/state_transport_ws.h>
#if defined(CVC_ENABLE_GRPC)
#include <cvc/state/state_transport_grpc.h>
#endif
#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/state/relay_streams.h>
#include <deque>
#include <functional>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>
#ifdef CVC_WS_TEST_TLS
#include "local_https_server.h" // the wss:// cases' certificates

#include <array>
#include <boost/asio/ssl.hpp>
#include <openssl/ssl.h>
#include <tuple>
#endif

namespace {

bool wait_connected(cvc::state_transport_ws &a, cvc::state_transport_ws &b,
                    std::chrono::milliseconds to) {
  auto deadline = std::chrono::steady_clock::now() + to;
  while (std::chrono::steady_clock::now() < deadline) {
    if (a.connection_count() >= 1 && b.connection_count() >= 1)
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return false;
}

// Spin until `pred` holds or timeout. Receive-side assertions need this rather than
// wait_for_received(): that counter is bumped when a frame is decoded, a moment before
// on_inbound_mutation has ingested it into the tree/replica.
template <typename Pred> bool wait_until(Pred pred, std::chrono::milliseconds to) {
  auto deadline = std::chrono::steady_clock::now() + to;
  while (std::chrono::steady_clock::now() < deadline) {
    if (pred())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return pred();
}

std::string ws(const std::string &hostport) { return "ws://" + hostport; }

// Protobuf wire helpers for a raw client (no generated code in the tests): a length-delimited
// field, and the first length-delimited field FIELD of MSG ("" when absent).
std::string pb_field(unsigned field, const std::string &bytes) {
  std::string out;
  const auto varint = [&out](std::uint64_t v) {
    for (; v >= 0x80; v >>= 7)
      out.push_back(static_cast<char>((v & 0x7f) | 0x80));
    out.push_back(static_cast<char>(v));
  };
  varint((field << 3) | 2);
  varint(bytes.size());
  return out + bytes;
}
std::string pb_get(const std::string &msg, unsigned field) {
  std::size_t i = 0;
  const auto varint = [&]() {
    std::uint64_t v = 0;
    for (int shift = 0; i < msg.size() && shift < 64; shift += 7) {
      const auto b = static_cast<unsigned char>(msg[i++]);
      v |= static_cast<std::uint64_t>(b & 0x7f) << shift;
      if (!(b & 0x80))
        break;
    }
    return v;
  };
  while (i < msg.size()) {
    const std::uint64_t key = varint();
    switch (key & 7) {
    case 0:
      (void)varint();
      break;
    case 1:
      i += 8;
      break;
    case 5:
      i += 4;
      break;
    case 2: {
      const std::uint64_t n = varint();
      if (n > msg.size() - (std::min)(i, msg.size()))
        return {};
      if ((key >> 3) == field)
        return msg.substr(i, n);
      i += n;
      break;
    }
    default:
      return {};
    }
  }
  return {};
}

// A WebSocket client speaking raw frames to ADDR (host:port), so a test can send what a
// state_transport_ws client never would, in any order.
class raw_ws_client {
public:
  explicit raw_ws_client(const std::string &addr) : _resolver(_ioc), _ws(_ioc) {
    const std::size_t colon = addr.rfind(':');
    boost::asio::connect(_ws.next_layer(),
                         _resolver.resolve(addr.substr(0, colon), addr.substr(colon + 1)));
    _ws.handshake(addr, "/");
    _ws.binary(true);
  }
  // The next binary frame.
  std::string read() {
    boost::beast::flat_buffer buf;
    _ws.read(buf);
    return boost::beast::buffers_to_string(buf.data());
  }
  void write(const std::string &frame) { _ws.write(boost::asio::buffer(frame)); }

private:
  boost::asio::io_context _ioc;
  boost::asio::ip::tcp::resolver _resolver;
  boost::beast::websocket::stream<boost::asio::ip::tcp::socket> _ws;
};

// Frame{hello: Hello{node_id, cluster_id, device_id}} and Frame{device_proof: DeviceProof}.
std::string hello_frame(const std::string &node, const std::string &cluster,
                        const std::string &device) {
  return pb_field(1, pb_field(1, node) + pb_field(2, cluster) + pb_field(3, device));
}
std::string proof_frame(const std::string &key, const std::string &signature) {
  return pb_field(12, pb_field(1, key) + pb_field(2, signature));
}

// Spin until `t` reports at least `n` links whose peer has identified itself (sent its Hello). A
// registry rule or a push keyed by node id only applies to a connection once this holds.
bool wait_identified(const cvc::state_transport &t, std::size_t n, std::chrono::milliseconds to) {
  return wait_until(
      [&] {
        std::size_t k = 0;
        for (const auto &r : t.link_reports())
          if (!r.remote_node_id.empty())
            ++k;
        return k >= n;
      },
      to);
}

// Bytes this end has written on each link, keyed by the peer's node id.
std::map<std::string, std::uint64_t> bytes_out_by_peer(const cvc::state_transport &t) {
  std::map<std::string, std::uint64_t> out;
  for (const auto &r : t.link_reports())
    out[r.remote_node_id] = r.stats.bytes_out;
  return out;
}

std::string value_at(cvc::app &a, const std::string &path) {
  return cvc::state::instance(a)(path).value();
}

// Write `v` at `path`, which journals it (a fresh node's first write too).
void write_value(cvc::app &a, const std::string &path, const std::string &v) {
  cvc::state::instance(a)(path).value(v);
}

cvc::state_transport::snapshot_entry entry(const std::string &path, const std::string &v) {
  cvc::state_transport::snapshot_entry e;
  e.path = path;
  e.string_value = v;
  return e;
}

// A value mutation as `origin` wrote it (publish() sends it as is, whoever the sender is).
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

// A delivery filter that denies one subtree.
class deny_prefix_filter final : public cvc::state_delivery_filter {
public:
  explicit deny_prefix_filter(std::string prefix) : _prefix(std::move(prefix)) {}
  bool deliver(const std::string &path) const noexcept override {
    return !cvc::state_peer_registry::prefix_matches(_prefix, path);
  }

private:
  std::string _prefix;
};

std::uint64_t deliveries_filtered(const cvc::state_transport &t, const std::string &node_id) {
  for (const auto &p : t.peers().snapshot())
    if (p.node_id == node_id)
      return p.deliveries_filtered;
  return 0;
}

// Protobuf wire bytes of one length-delimited field (payloads under 128 bytes).
std::string pb_field(int field, const std::string &bytes) {
  std::string out;
  out.push_back(static_cast<char>((field << 3) | 2));
  out.push_back(static_cast<char>(bytes.size()));
  out += bytes;
  return out;
}

// A raw cvc.transport.v1.Frame carrying a Hello (Frame.hello = 1; Hello.node_id = 1,
// Hello.cluster_id = 2), and one carrying an empty Ping (Frame.ping = 10).
std::string hello_frame(const std::string &node_id, const std::string &cluster_id) {
  return pb_field(1, pb_field(1, node_id) + pb_field(2, cluster_id));
}
std::string ping_frame() { return pb_field(10, std::string()); }

} // namespace

TEST(StateTransportWsTest, StartStopBindsEphemeralPort) {
  cvc::state_transport_ws t;
  ASSERT_NO_THROW(t.start("127.0.0.1:0", "A", "C"));
  EXPECT_FALSE(t.listen_address().empty());
  EXPECT_NE(t.listen_address(), "127.0.0.1:0");
  t.stop();
}

// Whether this host can bind IPv6 loopback (a CI container may have IPv6 off).
static bool have_ipv6_loopback() {
  boost::asio::io_context io;
  boost::asio::ip::tcp::acceptor a(io);
  boost::system::error_code ec;
  a.open(boost::asio::ip::tcp::v6(), ec);
  if (!ec)
    a.bind({boost::asio::ip::address_v6::loopback(), 0}, ec);
  return !ec;
}

// "[::1]:0" binds IPv6 loopback (its brackets were once taken for part of the host), the native
// client dials ws://[::1]:port, a write crosses, and stop() returns: it wakes its accept thread on
// the bound family's loopback, where 127.0.0.1 would find nothing listening and hang.
TEST(StateTransportWsTest, Ipv6LoopbackListenDialAndStop) {
  if (!have_ipv6_loopback())
    GTEST_SKIP() << "no IPv6 loopback";
  cvc::app aA, aB;
  cvc::state_transport_ws tA, tB;
  ASSERT_NO_THROW(tA.start("[::1]:0", "A", "C"));
  EXPECT_EQ(tA.listen_address().rfind("[::1]:", 0), 0u) << tA.listen_address();
  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);
  ASSERT_TRUE(tB.connect_to_peer(ws(tA.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));
  cvc::state::instance(aA)("v6.k").value(std::string("v1"));
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();
  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aB)("v6.k").value() == "v1"; },
                         std::chrono::milliseconds(3000)));
  tB.stop();
  const auto t0 = std::chrono::steady_clock::now();
  tA.stop();
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(5));

  cvc::state_transport_ws bare; // the unbracketed form, as before
  ASSERT_NO_THROW(bare.start("::1:0", "A", "C"));
  bare.stop();
}

// A malformed listen address is refused, not bound somewhere else: an unclosed bracket, anything
// but ":port" after one, a port that is not 0-65535. And the client refuses such a URL.
TEST(StateTransportWsTest, AMalformedListenAddressThrows) {
  for (const char *bad :
       {"[::1:7702", "[::1]7702", "[::1]x:7702", "127.0.0.1:65536", "127.0.0.1:x", ":7702"}) {
    cvc::state_transport_ws t;
    EXPECT_THROW(t.start(bad, "A", "C"), std::runtime_error) << bad;
    EXPECT_TRUE(t.listen_address().empty()) << bad;
  }
  cvc::state_transport_ws c;
  EXPECT_FALSE(c.connect_to_peer("ws://[::1]x:7702/", std::chrono::milliseconds(300)));
  EXPECT_FALSE(c.connect_to_peer("ws://127.0.0.1:70000/", std::chrono::milliseconds(300)));
  c.stop();
}

// stop()'s wake goes to the first address that takes a connection: where one refuses (::1 on a
// host with IPv6 turned off, or nothing listening there), the next is tried. A dual-stack "::"
// is woken through 127.0.0.1 first, so it can't hang where ::1 is missing. Runs everywhere.
TEST(StateTransportWsTest, TheWakeTriesEachAddressInTurn) {
  boost::asio::io_context io;
  boost::asio::ip::tcp::acceptor a(
      io, boost::asio::ip::tcp::endpoint(boost::asio::ip::address_v4::loopback(), 0));
  const unsigned short port = a.local_endpoint().port();
  EXPECT_TRUE(cvc::state_transport_ws::wake_listener({"::1", "not an address", "127.0.0.1"}, port));
  boost::asio::ip::tcp::socket woken(io);
  a.accept(woken); // the wake arrived
  EXPECT_FALSE(cvc::state_transport_ws::wake_listener({"::1", "not an address"}, port));
  EXPECT_FALSE(cvc::state_transport_ws::wake_listener({}, port));
}

// "[::]:0" is both families on one port. The authenticate hook's peer for an IPv4 client is its
// IPv4 address, not the dual-stack socket's ::ffff: form.
TEST(StateTransportWsTest, ADualStackListenTakesBothFamilies) {
  if (!have_ipv6_loopback())
    GTEST_SKIP() << "no IPv6 loopback";
  cvc::app aS;
  cvc::state_transport_ws S;
  std::mutex mu;
  std::vector<std::string> peers;
  S.set_authenticator([&](const cvc::state_credential &c, std::string &) -> std::string {
    std::lock_guard<std::mutex> lk(mu);
    peers.push_back(c.peer);
    return c.bearer == "token-v4" ? "v4" : "v6";
  });
  ASSERT_NO_THROW(S.start("[::]:0", "S", "C"));
  const std::string listen = S.listen_address();
  ASSERT_EQ(listen.rfind("[::]:", 0), 0u) << listen;
  const std::string port = listen.substr(listen.rfind(':') + 1);
  cvc::state_cluster_shard sS(aS, "C", "S");
  sS.attach();
  S.register_shard(&sS);
  cvc::state_transport_ws c4, c6;
  c4.set_auth_config({"", "token-v4"});
  c6.set_auth_config({"", "token-v6"});
  ASSERT_TRUE(c4.connect_to_peer(ws("127.0.0.1:" + port), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(c6.connect_to_peer(ws("[::1]:" + port), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return peers.size() == 2;
      },
      std::chrono::milliseconds(3000)));
  {
    std::lock_guard<std::mutex> lk(mu);
    std::sort(peers.begin(), peers.end());
    EXPECT_EQ(peers[0].rfind("127.0.0.1:", 0), 0u) << peers[0];
    EXPECT_EQ(peers[1].rfind("[::1]:", 0), 0u) << peers[1];
  }
  c4.stop();
  c6.stop();
  const auto t0 = std::chrono::steady_clock::now();
  S.stop(); // woken through 127.0.0.1
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(5));
}

TEST(StateTransportWsTest, ConnectFailsWhenPeerMissing) {
  cvc::state_transport_ws t;
  // A pure client needs no prior start(); dialing an unbound port must fail fast.
  EXPECT_FALSE(t.connect_to_peer(ws("127.0.0.1:1"), std::chrono::milliseconds(300)));
  t.stop();
}

// A server, B client. B dials A, then A writes — the mutation crosses live over the one WS stream.
TEST(StateTransportWsTest, LiveMutationCrossesServerToClient) {
  cvc::app aA, aB;
  cvc::state_transport_ws tA, tB;
  tA.start("127.0.0.1:0", "A", "C");

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  ASSERT_TRUE(tB.connect_to_peer(ws(tA.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  cvc::state::instance(aA)("live.k").value(std::string("v1"));
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();

  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aB)("live.k").value() == "v1"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(cvc::state::instance(aB)("live.k").value(), "v1");

  tA.stop();
  tB.stop();
}

// A writes and pumps with nobody connected (the cursor advances regardless). B joins afterward and
// must still converge — backfill-on-connect replays A's journaled local mutations to the new peer.
TEST(StateTransportWsTest, LateJoinerReceivesWritesMadeBeforeItConnected) {
  cvc::app aA, aB;
  cvc::state_transport_ws tA, tB;
  tA.start("127.0.0.1:0", "A", "C");

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  cvc::state::instance(aA)("late.k").value(std::string("v1"));

  ASSERT_EQ(tA.connection_count(), 0u);
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();

  // B dials A only now; the backfill goes out from A's server-side accept path. A never writes
  // again.
  ASSERT_TRUE(tB.connect_to_peer(ws(tA.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(2000)));

  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aB)("late.k").value() == "v1"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(cvc::state::instance(aB)("late.k").value(), "v1");
  EXPECT_GT(tA.total_backfilled(), 0u);

  tA.stop();
  tB.stop();
}

// The conference topology: a relay server S bridges two PURE clients (neither calls start(), as a
// browser peer cannot). A's mutation reaches B only because S re-sends it to every other
// connection.
TEST(StateTransportWsTest, RelayBridgesTwoClients) {
  cvc::app aA, aB;
  cvc::state_transport_ws S, tA, tB;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true); // without this a leaf frame would die at the server

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  ASSERT_TRUE(tA.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  // Both clients must be on S before A writes, or the relayed frame has nowhere to land (S holds no
  // journal of its own to backfill B with).
  ASSERT_TRUE(
      wait_until([&] { return S.connection_count() >= 2; }, std::chrono::milliseconds(2000)));

  cvc::state::instance(aA)("relay.k").value(std::string("hello"));
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();

  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aB)("relay.k").value() == "hello"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(cvc::state::instance(aB)("relay.k").value(), "hello");

  tA.stop();
  tB.stop();
  S.stop();
}

// Media plane: a client's MediaFrame reaches the OTHER client through the relay's fan-out (SFU),
// carrying its origin + codec + size + payload intact, and the publisher does NOT receive its own
// frame back (the relay skips the origin connection). Media never enters a shard.
TEST(StateTransportWsTest, RelayFansMediaFrameToOtherClient) {
  cvc::app aA, aB;
  cvc::state_transport_ws S, tA, tB;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  // Media now fans through a media_router (set_relay governs the control plane only). Declared
  // after S so it destructs first, clearing S's media sink while S is still alive.
  cvc::media_router mr;
  mr.add_endpoint(&S);

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  std::mutex mu;
  std::vector<cvc::ws_media_frame> gotB;
  std::atomic<int> gotA{0};
  tB.set_on_media([&](const cvc::ws_media_frame &m) {
    std::lock_guard<std::mutex> lk(mu);
    gotB.push_back(m);
  });
  tA.set_on_media([&](const cvc::ws_media_frame &) { gotA.fetch_add(1); });

  ASSERT_TRUE(tA.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return S.connection_count() >= 2; }, std::chrono::milliseconds(2000)));

  cvc::ws_media_frame m;
  m.origin_node_id = "A";
  m.stream_id = "camera";
  m.codec = "mjpeg";
  m.width = 640;
  m.height = 480;
  m.seq = 7;
  m.pts_seconds = 1.5;
  m.payload = {0xff, 0xd8, 0x01, 0x02, 0x03, 0xff, 0xd9}; // a tiny JPEG-ish blob
  tA.publish_media_frame(m);

  ASSERT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return !gotB.empty();
      },
      std::chrono::milliseconds(3000)));
  {
    std::lock_guard<std::mutex> lk(mu);
    ASSERT_EQ(gotB.size(), 1u);
    EXPECT_EQ(gotB[0].origin_node_id, "A");
    EXPECT_EQ(gotB[0].stream_id, "camera");
    EXPECT_EQ(gotB[0].codec, "mjpeg");
    EXPECT_EQ(gotB[0].width, 640u);
    EXPECT_EQ(gotB[0].height, 480u);
    EXPECT_EQ(gotB[0].seq, 7);
    EXPECT_EQ(gotB[0].payload, m.payload);
  }
  // The publisher must not receive its own frame back.
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_EQ(gotA.load(), 0);
  EXPECT_EQ(tB.total_media_received(), 1u);
  EXPECT_EQ(tA.total_media_sent(), 1u);

  tA.stop();
  tB.stop();
  S.stop();
}

// Ghost reaping: a client whose tab navigated/reloaded away stops streaming and its socket may not
// close cleanly. reap_idle shuts the silent connection down after the idle timeout, which fires the
// on-close retraction (so the roster drops the ghost) and then sweeps the connection.
TEST(StateTransportWsTest, RelayReapsIdleConnection) {
  cvc::app aA;
  cvc::state_transport_ws S, tA;
  // No link probe here: a client that answers Pings is NOT idle (see QuietClientAnsweringPings...).
  S.set_ping_interval(std::chrono::milliseconds(0));
  tA.set_ping_interval(std::chrono::milliseconds(0));
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  std::mutex mu;
  std::vector<std::string> reaped;
  S.set_on_connection_closed([&](const std::string &nid) {
    std::lock_guard<std::mutex> lk(mu);
    reaped.push_back(nid);
  });
  cvc::state_cluster_shard sA(aA, "C", "A");
  sA.attach();
  tA.register_shard(&sA);
  ASSERT_TRUE(tA.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return S.connection_count() >= 1; }, std::chrono::milliseconds(2000)));

  // tA sends nothing further, so S's connection goes idle (only the Hello set its last-rx). Let it
  // age past the timeout, then reap: the stale connection is shut down and retracted ("A").
  std::this_thread::sleep_for(std::chrono::milliseconds(80));
  S.reap_idle(std::chrono::milliseconds(20));
  EXPECT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return !reaped.empty();
      },
      std::chrono::milliseconds(2000)));
  // A second pass sweeps the finished reader (join + erase), so connections don't accumulate.
  EXPECT_TRUE(wait_until(
      [&] {
        S.reap_idle(std::chrono::milliseconds(20));
        return S.connection_count() == 0;
      },
      std::chrono::milliseconds(2000)));
  {
    std::lock_guard<std::mutex> lk(mu);
    ASSERT_FALSE(reaped.empty());
    EXPECT_EQ(reaped[0], "A"); // tA's Hello node id (adopted from its shard)
  }
  tA.stop();
  S.stop();
}

// The link probe: both ends Ping, the other end Pongs, and each measures the round trip on its own
// clock. Each side reports one link with its peer's node id, traffic both ways, and an RTT.
TEST(StateTransportWsTest, LinkProbeMeasuresRoundTripAtBothEnds) {
  cvc::app aA;
  cvc::state_transport_ws S, tA;
  S.set_ping_interval(std::chrono::milliseconds(30));
  tA.set_ping_interval(std::chrono::milliseconds(30));
  S.start("127.0.0.1:0", "S", "C");
  cvc::state_cluster_shard sA(aA, "C", "A");
  sA.attach();
  tA.register_shard(&sA);
  ASSERT_TRUE(tA.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  const auto measured = [](const cvc::state_transport_ws &t) {
    const auto links = t.link_reports();
    return links.size() == 1 && links[0].stats.pongs_received >= 2 && links[0].stats.rtt_ms >= 0.0;
  };
  ASSERT_TRUE(
      wait_until([&] { return measured(S) && measured(tA); }, std::chrono::milliseconds(3000)));
  const auto server = S.link_reports().at(0);
  const auto client = tA.link_reports().at(0);
  EXPECT_EQ(server.transport, "ws");
  EXPECT_TRUE(server.accepted);
  EXPECT_EQ(server.remote_node_id, "A");
  EXPECT_FALSE(client.accepted);
  EXPECT_EQ(client.remote_node_id, "S");
  for (const auto &r : {server, client}) {
    EXPECT_GT(r.stats.bytes_in, 0u);
    EXPECT_GT(r.stats.bytes_out, 0u);
    EXPECT_GE(r.stats.rtt_min_ms, 0.0);
    EXPECT_LT(r.stats.rtt_ms, 1000.0) << "loopback round trip";
    EXPECT_GE(r.age_s, 0.0);
    // The Pong carries the answerer's wall clock: one machine, so the offset is about nothing.
    EXPECT_TRUE(r.stats.peer_clock);
    EXPECT_LT(std::abs(r.stats.clock_offset_ms), 1000.0);
  }
  tA.stop();
  S.stop();
}

// A client that sends nothing of its own but still answers the relay's Pings is alive, so the idle
// reaper keeps it (a page with nothing to say: its WebSocket onmessage answers). A client that
// cannot answer is still reaped (RelayReapsIdleConnection), unless it asked for a quiet allowance
// first (AQuietAllowanceKeepsASilentClientPastTheIdleTimeout: a hidden page the browser holds).
TEST(StateTransportWsTest, QuietClientAnsweringPingsIsNotReaped) {
  cvc::app aA;
  cvc::state_transport_ws S, tA;
  S.set_ping_interval(std::chrono::milliseconds(20));
  tA.set_ping_interval(std::chrono::milliseconds(0)); // the client never initiates anything
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  std::atomic<int> reaped{0};
  S.set_on_connection_closed([&](const std::string &) { reaped.fetch_add(1); });
  cvc::state_cluster_shard sA(aA, "C", "A");
  sA.attach();
  tA.register_shard(&sA);
  ASSERT_TRUE(tA.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return S.connection_count() >= 1; }, std::chrono::milliseconds(2000)));
  // ~2 s of reaping with a 750 ms idle limit. The probe thread pings on a 50 ms tick, and a loaded
  // CI runner (macOS) can leave a couple of hundred ms between Pongs, so the limit needs the
  // margin; 2 s is still well past it, so a client that did not answer would be reaped.
  for (int i = 0; i < 40; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    S.reap_idle(std::chrono::milliseconds(750));
  }
  EXPECT_EQ(reaped.load(), 0) << "a client answering Pings is not a ghost";
  EXPECT_EQ(S.connection_count(), 1u);
  tA.stop();
  S.stop();
}

// A hidden browser page asks its relay for a quiet allowance (Ping.quiet_ms): the browser may hold
// the page, and the WebSocket event that answers the relay's Pings, for seconds at a time. These
// raw clients send a Hello and one Ping with an ask, then nothing at all (a page the browser holds:
// no frames, no answers), and the relay's reaper runs with a short timeout.
namespace {
std::string varint_field(unsigned field, std::uint64_t v) {
  std::string out(1, static_cast<char>(field << 3)); // wire type 0
  for (; v >= 0x80; v >>= 7)
    out.push_back(static_cast<char>((v & 0x7f) | 0x80));
  out.push_back(static_cast<char>(v));
  return out;
}
// Frame{ping: Ping{seq: 1, quiet_ms: QUIET}} (Frame.ping = 10; Ping.quiet_ms = 3).
std::string quiet_ping_frame(std::uint32_t quiet_ms) {
  return pb_field(10u, varint_field(1, 1) + varint_field(3, quiet_ms));
}
struct quiet_relay {
  cvc::state_transport_ws S;
  std::atomic<int> closed{0};
  std::atomic<std::int64_t> closed_at_ms{0};
  std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
  explicit quiet_relay(std::chrono::milliseconds max_quiet) {
    S.set_ping_interval(std::chrono::milliseconds(0)); // the raw clients answer nothing anyway
    S.set_max_quiet(max_quiet);
    S.start("127.0.0.1:0", "S", "C");
    S.set_relay(true);
    S.set_on_connection_closed([this](const std::string &) {
      closed_at_ms.store(elapsed_ms());
      closed.fetch_add(1);
    });
  }
  std::int64_t elapsed_ms() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                 t0)
        .count();
  }
  // Reap with TIMEOUT every 20 ms until the client is gone or UNTIL_MS since t0 has passed.
  void reap_until(std::chrono::milliseconds timeout, std::int64_t until_ms) {
    while (closed.load() == 0 && elapsed_ms() < until_ms) {
      S.reap_idle(timeout);
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
  }
};
// The raw client: its Hello as node Q, then pings, each an ask; t0 is set after the last.
void ask_quiet(quiet_relay &r, raw_ws_client &c, std::initializer_list<std::uint32_t> asks) {
  c.write(hello_frame("Q", "C", ""));
  for (const std::uint32_t q : asks)
    c.write(quiet_ping_frame(q));
  ASSERT_TRUE(wait_until(
      [&] {
        const auto links = r.S.link_reports();
        return links.size() == 1 && links[0].remote_node_id == "Q" &&
               std::abs(links[0].quiet_s - static_cast<double>(*(asks.end() - 1)) * 1e-3) < 1e-6;
      },
      std::chrono::milliseconds(2000)))
      << "the relay took the last ask";
  r.t0 = std::chrono::steady_clock::now();
}
} // namespace

TEST(StateTransportWsTest, AQuietAllowanceKeepsASilentClientPastTheIdleTimeout) {
  quiet_relay r(std::chrono::seconds(5));
  raw_ws_client c(r.S.listen_address());
  ask_quiet(r, c, {1200});
  // Silent for 0.8 s against a 150 ms timeout: kept, as the ask says.
  r.reap_until(std::chrono::milliseconds(150), 800);
  EXPECT_EQ(r.closed.load(), 0) << "reaped at " << r.closed_at_ms.load() << " ms, inside its ask";
  EXPECT_EQ(r.S.connection_count(), 1u);
  // Past the ask it is a ghost like any other.
  r.reap_until(std::chrono::milliseconds(150), 5000);
  EXPECT_EQ(r.closed.load(), 1) << "a client silent past its ask is reaped";
  EXPECT_GE(r.closed_at_ms.load(), 1100) << "kept through most of its ask";
  r.S.stop();
}

TEST(StateTransportWsTest, AQuietAllowanceIsCappedByTheRelaysMaxQuiet) {
  quiet_relay r(std::chrono::milliseconds(500));
  raw_ws_client c(r.S.listen_address());
  ask_quiet(r, c, {3600000}); // a hidden page asks for an hour
  r.reap_until(std::chrono::milliseconds(100), 5000);
  EXPECT_EQ(r.closed.load(), 1);
  EXPECT_GE(r.closed_at_ms.load(), 400) << "kept for about the relay's max_quiet";
  EXPECT_LT(r.closed_at_ms.load(), 3000) << "not for the hour it asked for";
  r.S.stop();
}

TEST(StateTransportWsTest, AnAskOfZeroEndsTheQuietAllowance) {
  quiet_relay r(std::chrono::seconds(30));
  raw_ws_client c(r.S.listen_address());
  ask_quiet(r, c, {20000, 0}); // hidden, then shown again
  r.reap_until(std::chrono::milliseconds(150), 5000);
  EXPECT_EQ(r.closed.load(), 1);
  EXPECT_LT(r.closed_at_ms.load(), 3000) << "the timeout again, not the 20 s it asked for before";
  r.S.stop();
}

TEST(StateTransportWsTest, AMaxQuietOfZeroHonoursNoAsk) {
  quiet_relay r(std::chrono::milliseconds(0));
  raw_ws_client c(r.S.listen_address());
  ask_quiet(r, c, {20000});
  r.reap_until(std::chrono::milliseconds(150), 5000);
  EXPECT_EQ(r.closed.load(), 1);
  EXPECT_LT(r.closed_at_ms.load(), 3000) << "reaped at the timeout";
  r.S.stop();
}

// A client transport's own ask (set_quiet_allowance) rides its Pings, a change at once, and the
// relay keeps its link through a silence that long.
TEST(StateTransportWsTest, AClientsQuietAllowanceRidesItsPings) {
  cvc::app aA;
  cvc::state_transport_ws S, tA;
  S.set_ping_interval(std::chrono::milliseconds(0));
  tA.set_ping_interval(std::chrono::seconds(30)); // the first Ping, then only a changed ask
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sA(aA, "C", "A");
  sA.attach();
  tA.register_shard(&sA);
  ASSERT_TRUE(tA.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 1, std::chrono::milliseconds(2000)));
  const auto quiet_at_relay = [&] {
    const auto links = S.link_reports();
    return links.size() == 1 ? links[0].quiet_s : -1.0;
  };
  EXPECT_EQ(quiet_at_relay(), 0.0) << "no ask until one is made";
  tA.set_quiet_allowance(std::chrono::seconds(7));
  EXPECT_EQ(tA.quiet_allowance(), std::chrono::seconds(7));
  EXPECT_TRUE(wait_until([&] { return quiet_at_relay() == 7.0; }, std::chrono::milliseconds(2000)))
      << "a changed ask goes out at once, not at the next 30 s Ping: " << quiet_at_relay();
  tA.set_quiet_allowance(std::chrono::milliseconds(0));
  EXPECT_TRUE(wait_until([&] { return quiet_at_relay() == 0.0; }, std::chrono::milliseconds(2000)))
      << quiet_at_relay();
  tA.stop();
  S.stop();
}

// A peer that stops reading (a frozen browser tab, a dead network) must not hang the relay: a write
// to it blocks once its TCP buffers fill, holding the connection's write lock, so without the write
// watchdog every later writer to it -- the relay's main loop included -- waits forever (seen in
// production). The watchdog closes a connection whose write has been blocked > 3 s: the write
// returns and the connection is gone.
TEST(StateTransportWsTest, WriteToAPeerThatStopsReadingIsAbortedNotHung) {
  namespace beast = boost::beast;
  namespace asio = boost::asio;
  cvc::state_transport_ws S;
  S.set_ping_interval(std::chrono::milliseconds(0)); // the watchdog still runs; no probe traffic
  S.start("127.0.0.1:0", "S", "C");
  const std::string addr = S.listen_address();
  const std::string port = addr.substr(addr.rfind(':') + 1);

  // A raw WebSocket peer: completes the handshake, then never reads.
  asio::io_context ioc;
  asio::ip::tcp::resolver resolver(ioc);
  asio::ip::tcp::socket sock(ioc);
  asio::connect(sock, resolver.resolve("127.0.0.1", port));
  beast::websocket::stream<asio::ip::tcp::socket> peer(std::move(sock));
  peer.handshake("127.0.0.1", "/");
  ASSERT_TRUE(
      wait_until([&] { return S.connection_count() == 1; }, std::chrono::milliseconds(2000)));

  std::atomic<bool> returned{false};
  std::thread writer([&] {
    cvc::ws_media_frame m;
    m.origin_node_id = "S";
    m.stream_id = "camera";
    m.codec = "mjpeg";
    m.payload.assign(std::size_t(32) << 20, 0x5a); // far beyond any socket buffer
    S.publish_media_frame(m);
    S.publish_media_frame(m);
    returned.store(true);
  });
  EXPECT_TRUE(wait_until([&] { return returned.load(); }, std::chrono::milliseconds(10000)))
      << "the write to a non-reading peer never returned (the relay would be hung)";
  EXPECT_TRUE(
      wait_until([&] { return S.connection_count() == 0; }, std::chrono::milliseconds(5000)))
      << "the stalled connection was not closed";
  writer.join();
  beast::error_code ec;
  peer.next_layer().close(ec);
  S.stop();
}

// Late-joiner bootstrap: a relay that holds the room tree in its own shard pushes a full snapshot
// to each newly admitted connection, so a client that joins AFTER others are present still sees
// them (live set_relay forwarding only carries writes made after the client connects). This is what
// lets a browser that refreshes / opens late see everyone already in the conference room.
TEST(StateTransportWsTest, RelayBackfillsLateJoinerWithExistingState) {
  cvc::app aS, aA, aB;
  cvc::state_transport_ws S, tA, tB;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);

  cvc::state_cluster_shard sS(aS, "C", "S"); // the relay aggregates the room tree here
  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sA.attach();
  sB.attach();
  S.register_shard(&sS);
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  // A joins first and writes; its forwarded mutation lands in the relay's shard.
  ASSERT_TRUE(tA.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return S.connection_count() >= 1; }, std::chrono::milliseconds(2000)));
  cvc::state::instance(aA)("room.a.name").value(std::string("alice"));
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();
  ASSERT_TRUE(wait_until([&] { return cvc::state::instance(aS)("room.a.name").value() == "alice"; },
                         std::chrono::milliseconds(3000)));

  // B joins LATE and never writes; A never writes again. B must still see A, which can only come
  // from the relay's snapshot push on connect.
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aB)("room.a.name").value() == "alice"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(cvc::state::instance(aB)("room.a.name").value(), "alice");

  tA.stop();
  tB.stop();
  S.stop();
}

// A connection's identity is the node id of its FIRST Hello: unknown before it, and a later Hello
// naming someone else changes nothing -- neither the link report nor which connection a push
// addressed to that id reaches.
TEST(StateTransportWsTest, SecondHelloIsIgnored) {
  namespace beast = boost::beast;
  namespace asio = boost::asio;
  cvc::state_transport_ws S;
  S.set_ping_interval(std::chrono::milliseconds(0)); // the raw peer's frames are the only traffic
  S.start("127.0.0.1:0", "S", "C");
  const std::string addr = S.listen_address();
  const std::string port = addr.substr(addr.rfind(':') + 1);

  asio::io_context ioc;
  asio::ip::tcp::resolver resolver(ioc);
  asio::ip::tcp::socket sock(ioc);
  asio::connect(sock, resolver.resolve("127.0.0.1", port));
  beast::websocket::stream<asio::ip::tcp::socket> peer(std::move(sock));
  peer.handshake("127.0.0.1", "/");
  ASSERT_TRUE(
      wait_until([&] { return S.connection_count() == 1; }, std::chrono::milliseconds(2000)));
  ASSERT_EQ(S.link_reports().size(), 1u);
  EXPECT_EQ(S.link_reports()[0].remote_node_id, "") << "no identity before the Hello";
  EXPECT_EQ(S.push_snapshot_to("first", {entry("k", "v")}), 0u);

  peer.binary(true);
  peer.write(asio::buffer(hello_frame("first", "C")));
  peer.write(asio::buffer(hello_frame("second", "C")));
  peer.write(asio::buffer(ping_frame()));
  // One reader parses a connection's frames in order and counts each as it starts on it, so a
  // third inbound frame means the second Hello has been fully handled.
  ASSERT_TRUE(wait_until(
      [&] {
        const auto links = S.link_reports();
        return links.size() == 1 && links[0].stats.frames_in >= 3;
      },
      std::chrono::milliseconds(2000)));
  const auto links = S.link_reports();
  ASSERT_EQ(links.size(), 1u);
  EXPECT_EQ(links[0].remote_node_id, "first");
  EXPECT_EQ(S.push_snapshot_to("second", {entry("k", "v")}), 0u);
  EXPECT_EQ(S.push_snapshot_to("first", {entry("k", "v")}), 1u);

  beast::error_code ec;
  peer.next_layer().close(ec);
  S.stop();
}

// The opt-in relay interest gate: a frame no local shard admits is neither re-fanned nor bridged.
// The relay's shard takes only "conf" (as a conference relay's does), so A's ui.docs.* write stays
// at the relay while its conf.* write reaches B; with the gate off the same write is forwarded.
TEST(StateTransportWsTest, RelayInterestGateWithholdsOutOfInterestPaths) {
  cvc::app aS, aA, aB;
  cvc::state_transport_ws S, tA, tB;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  EXPECT_FALSE(S.relay_requires_interest()) << "off by default";
  S.set_relay_requires_interest(true);
  EXPECT_TRUE(S.relay_requires_interest());

  cvc::state_cluster_shard sS(aS, "C", "S");
  sS.add_interest("conf");
  sS.set_enforce_interest(true);
  // B mirrors everything, so whatever it lacks was withheld by the relay, not refused by B.
  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sA.attach();
  sB.attach();
  S.register_shard(&sS);
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  ASSERT_TRUE(tA.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return S.connection_count() >= 2; }, std::chrono::milliseconds(2000)));

  write_value(aA, "ui.docs.x", "echo");
  write_value(aA, "conf.rooms.r.y", "joined");
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();
  // A's frames reach the relay, and B, in order over one connection each: once conf.* has landed,
  // a forwarded ui.docs.* would already have landed before it.
  ASSERT_TRUE(wait_until([&] { return value_at(aB, "conf.rooms.r.y") == "joined"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(value_at(aB, "ui.docs.x"), "");
  EXPECT_GE(S.total_relay_withheld(), 1u);
  EXPECT_EQ(value_at(aS, "conf.rooms.r.y"), "joined") << "ingest is unchanged";

  S.set_relay_requires_interest(false);
  const std::uint64_t withheld = S.total_relay_withheld();
  cvc::state::instance(aA)("ui.docs.x").value(std::string("echo2"));
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();
  EXPECT_TRUE(wait_until([&] { return value_at(aB, "ui.docs.x") == "echo2"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(S.total_relay_withheld(), withheld);

  tA.stop();
  tB.stop();
  S.stop();
}

// The gate keeps ingest's delegation exemption: a delegate op on a path outside the relay's
// interest still reaches the other clients, while an ordinary write to that subtree does not.
TEST(StateTransportWsTest, RelayInterestGateForwardsDelegationOps) {
  cvc::app aS, aA, aB;
  cvc::state_transport_ws S, tA, tB;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  S.set_relay_requires_interest(true);

  cvc::state_cluster_shard sS(aS, "C", "S");
  sS.add_interest("conf");
  sS.set_enforce_interest(true);
  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sA.attach();
  sB.attach();
  S.register_shard(&sS);
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  ASSERT_TRUE(tA.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return S.connection_count() >= 2; }, std::chrono::milliseconds(2000)));

  write_value(aA, "ui.docs.x", "echo");
  sA.publish_delegation("ui.docs.owned", "other-cluster", "", /*lease=*/0);
  write_value(aA, "conf.k", "after");
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();
  ASSERT_TRUE(wait_until([&] { return value_at(aB, "conf.k") == "after"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(sB.total_delegations_applied(), 1u) << "the delegation op was forwarded";
  EXPECT_EQ(sS.total_delegations_applied(), 1u);
  EXPECT_EQ(value_at(aB, "ui.docs.x"), "") << "the ordinary write was withheld";
  EXPECT_GE(S.total_relay_withheld(), 1u);

  tA.stop();
  tB.stop();
  S.stop();
}

// The relay's re-fan honours each target's registry entry: B's delivery filter denies x.secret, so
// B receives only x.pub, while C (unregistered) receives both.
TEST(StateTransportWsTest, RelayForwardHonorsPeerFilter) {
  cvc::app aA, aB, aC;
  cvc::state_transport_ws S, tA, tB, tC;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true); // no shard: a pure forwarding relay

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C1");
  sA.attach();
  sB.attach();
  sC.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);
  tC.register_shard(&sC);

  ASSERT_TRUE(tA.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 3, std::chrono::milliseconds(2000)));
  S.peers().add_peer("B", "C");
  ASSERT_TRUE(S.peers().set_filter("B", std::make_shared<deny_prefix_filter>("x.secret")));

  write_value(aA, "x.secret", "s");
  write_value(aA, "x.pub", "p");
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();
  ASSERT_TRUE(wait_until(
      [&] {
        return value_at(aC, "x.secret") == "s" && value_at(aC, "x.pub") == "p" &&
               value_at(aB, "x.pub") == "p";
      },
      std::chrono::milliseconds(3000)));
  EXPECT_EQ(value_at(aB, "x.secret"), "");
  EXPECT_GE(deliveries_filtered(S, "B"), 1u);

  tA.stop();
  tB.stop();
  tC.stop();
  S.stop();
}

// The periodic broadcast is filtered per connection. B's filter denies room.secret, so its frame
// omits it; C (unregistered) and D (registered with no rule) are unfiltered and hold the same, so
// they get the same frame -- byte-for-byte, and larger than B's.
TEST(StateTransportWsTest, BroadcastSnapshotIsPerConnectionFiltered) {
  cvc::app aS, aB, aC, aD;
  cvc::state_transport_ws S, tB, tC, tD;
  // No link probe at either end: the broadcast is the only traffic the byte counts below see.
  for (auto *t : {&S, &tB, &tC, &tD})
    t->set_ping_interval(std::chrono::milliseconds(0));
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);

  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C1");
  cvc::state_cluster_shard sD(aD, "C", "D");
  sS.attach();
  sB.attach();
  sC.attach();
  sD.attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  tC.register_shard(&sC);
  tD.register_shard(&sD);

  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tD.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 3, std::chrono::milliseconds(2000)));
  S.peers().add_peer("B", "C");
  ASSERT_TRUE(S.peers().set_filter("B", std::make_shared<deny_prefix_filter>("room.secret")));
  S.peers().add_peer("D", "C");

  // Relay-local writes made after everyone identified, and never pumped: only the broadcast can
  // carry them.
  write_value(aS, "room.secret", "s");
  write_value(aS, "room.pub", "p");
  // A connection's admit frames go out under its write lock, which flush() waits for, so the
  // broadcast's bytes stand alone.
  S.flush();
  const auto before = bytes_out_by_peer(S);
  EXPECT_EQ(S.broadcast_snapshot(), 3u);
  const auto after = bytes_out_by_peer(S);
  EXPECT_EQ(S.broadcast_snapshot(), 0u) << "every peer already holds what it is delivered";
  // A push queued behind the broadcast on B's connection: once it lands, B has applied the whole
  // broadcast frame.
  ASSERT_EQ(S.push_snapshot_to("B", {entry("room.sentinel", "1")}), 1u);
  ASSERT_TRUE(wait_until(
      [&] {
        return value_at(aB, "room.sentinel") == "1" && value_at(aC, "room.secret") == "s" &&
               value_at(aC, "room.pub") == "p" && value_at(aD, "room.secret") == "s" &&
               value_at(aD, "room.pub") == "p";
      },
      std::chrono::milliseconds(3000)));
  EXPECT_EQ(value_at(aB, "room.pub"), "p");
  EXPECT_EQ(value_at(aB, "room.secret"), "");

  const std::uint64_t sent_b = after.at("B") - before.at("B");
  const std::uint64_t sent_c = after.at("C1") - before.at("C1");
  const std::uint64_t sent_d = after.at("D") - before.at("D");
  EXPECT_GT(sent_c, 0u);
  EXPECT_EQ(sent_c, sent_d) << "unfiltered connections share one frame";
  EXPECT_LT(sent_b, sent_c) << "the filtered connection's frame omits the denied entry";

  tB.stop();
  tC.stop();
  tD.stop();
  S.stop();
}

// The broadcast sends diffs, and must still converge a client that lost frames. Each way to lose
// one, and what heals it:
//   1. a change no live frame carried (a missed re-fan): the next diff carries it, and only it;
//   2. a live frame that reached the client, then a change back to the value the relay last
//      broadcast that the client missed: the live frame made the relay forget what the client held
//      there, so the diff re-sends it even though the tree matches the last broadcast again;
//   3. a frame the client dropped itself (no shard registered when it arrived): the relay wrote it,
//      so no diff re-sends it, and only the client's full-refresh request heals it;
//   4. the client's own write, overridden on the relay without a live frame: its write made the
//      relay forget what it held there, so the diff sends the tree's value back.
TEST(StateTransportWsTest, BroadcastDiffConvergesAClientThatDroppedFrames) {
  using ms = std::chrono::milliseconds;
  cvc::app aS, aB;
  cvc::state_transport_ws S, tB;
  for (auto *t : {&S, &tB})
    t->set_ping_interval(ms(0)); // only the frames below cross the link
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);

  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sB.attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  write_value(aS, "room.k", "v0");
  EXPECT_GT(S.pump_all(), 0u); // no connection yet: later pumps carry only later writes
  const auto set = [](cvc::app &a, const std::string &v) {
    cvc::state::instance(a)("room.k").value(v);
  };

  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), ms(2000)));
  ASSERT_TRUE(wait_identified(S, 1, ms(2000)));
  S.flush(); // B's admit snapshot is out
  ASSERT_TRUE(wait_until([&] { return value_at(aB, "room.k") == "v0"; }, ms(3000)));
  EXPECT_EQ(S.broadcast_snapshot(), 0u) << "B holds what its admit snapshot carried";

  // 1.
  set(aS, "v1"); // never pumped
  std::uint64_t e0 = S.total_broadcast_entries();
  EXPECT_EQ(S.broadcast_snapshot(), 1u);
  EXPECT_EQ(S.total_broadcast_entries() - e0, 1u) << "only the changed entry";
  ASSERT_TRUE(wait_until([&] { return value_at(aB, "room.k") == "v1"; }, ms(3000)));
  EXPECT_EQ(S.broadcast_snapshot(), 0u);

  // 2.
  set(aS, "v2");
  EXPECT_GT(S.pump_all(), 0u);
  ASSERT_TRUE(wait_until([&] { return value_at(aB, "room.k") == "v2"; }, ms(3000)));
  set(aS, "v1"); // never pumped: the tree is back to what the last broadcast carried
  EXPECT_EQ(S.broadcast_snapshot(), 1u);
  ASSERT_TRUE(wait_until([&] { return value_at(aB, "room.k") == "v1"; }, ms(3000)));

  // 3.
  tB.unregister_shard(&sB);
  set(aS, "v3"); // never pumped
  const std::uint64_t r0 = tB.total_received_frames();
  EXPECT_EQ(S.broadcast_snapshot(), 1u);
  // B reads its frames in order on one thread, so once the push behind the diff has arrived, B is
  // done with the diff -- which it dropped, having no shard.
  ASSERT_EQ(S.push_snapshot_to("B", {entry("room.sentinel", "1")}), 1u);
  ASSERT_TRUE(wait_until([&] { return tB.total_received_frames() >= r0 + 2; }, ms(3000)));
  tB.register_shard(&sB);
  EXPECT_EQ(S.broadcast_snapshot(), 0u) << "the relay believes B holds v3";
  EXPECT_EQ(value_at(aB, "room.k"), "v1");
  ASSERT_EQ(tB.request_full_refresh(), 1u);
  e0 = S.total_broadcast_entries();
  ASSERT_TRUE(wait_until([&] { return S.broadcast_snapshot() == 1u; }, ms(3000)));
  EXPECT_GE(S.total_broadcast_entries() - e0, 2u) << "the whole tree: room and room.k";
  ASSERT_TRUE(wait_until([&] { return value_at(aB, "room.k") == "v3"; }, ms(3000)));
  EXPECT_EQ(S.broadcast_snapshot(), 0u) << "back to diffs";

  // 4.
  set(aB, "b4");
  EXPECT_GT(tB.pump_all(), 0u);
  ASSERT_TRUE(wait_until([&] { return value_at(aS, "room.k") == "b4"; }, ms(3000)));
  set(aS, "v3"); // never pumped: the relay overrides B's write with what it last sent B
  EXPECT_EQ(S.broadcast_snapshot(), 1u);
  EXPECT_TRUE(wait_until([&] { return value_at(aB, "room.k") == "v3"; }, ms(3000)));

  tB.stop();
  S.stop();
}

namespace {
bool has_node(cvc::app &a, const std::string &path) {
  return cvc::state::instance(a).findDescendant(path) != nullptr;
}
} // namespace

// A node the relay's tree loses (a world letting an entity go, a document rewriting a list) goes
// from its clients too: the removal is journaled as one delete and published like a write.
TEST(StateTransportWsTest, ARelayDeleteReachesItsClients) {
  using ms = std::chrono::milliseconds;
  cvc::app aS, aB;
  cvc::state_transport_ws S, tB;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sB.attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), ms(2000)));
  ASSERT_TRUE(wait_identified(S, 1, ms(2000)));

  write_value(aS, "room.vehicles.v1.x", "1");
  write_value(aS, "room.vehicles.v2.x", "2");
  EXPECT_GT(S.pump_all(), 0u);
  ASSERT_TRUE(wait_until([&] { return has_node(aB, "room.vehicles.v2.x"); }, ms(3000)));
  ASSERT_TRUE(has_node(aB, "room.vehicles.v1.x"));

  ASSERT_TRUE(cvc::state::instance(aS)("room.vehicles").removeChild("v1"));
  EXPECT_EQ(S.pump_all(), 1u);
  EXPECT_TRUE(wait_until([&] { return !has_node(aB, "room.vehicles.v1"); }, ms(3000)));
  EXPECT_TRUE(has_node(aB, "room.vehicles.v2.x"));
  EXPECT_EQ(tB.pump_all(), 0u) << "B applied the delete without journaling one";

  tB.stop();
  S.stop();
}

// A client that never got a live delete (here the relay drained it unsent) loses the subtree at
// the next broadcast: one delete for the subtree's top, not one per node. A path that only left
// the client's view is not deleted.
TEST(StateTransportWsTest, BroadcastTakesWhatLeftTheTreeFromAPeerThatMissedTheDelete) {
  using ms = std::chrono::milliseconds;
  cvc::app aS, aB;
  cvc::state_transport_ws S, tB;
  for (auto *t : {&S, &tB})
    t->set_ping_interval(ms(0));
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sB.attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  write_value(aS, "room.gone.a", "1");
  write_value(aS, "room.gone.b.c", "2");
  write_value(aS, "room.hidden", "3");
  write_value(aS, "room.keep", "4");
  EXPECT_GT(S.pump_all(), 0u); // no connection yet
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), ms(2000)));
  ASSERT_TRUE(wait_identified(S, 1, ms(2000)));
  ASSERT_TRUE(wait_until([&] { return has_node(aB, "room.gone.b.c"); }, ms(3000)));
  ASSERT_TRUE(wait_until([&] { return has_node(aB, "room.hidden"); }, ms(3000)));
  EXPECT_EQ(S.broadcast_snapshot(), 0u);

  ASSERT_TRUE(cvc::state::instance(aS)("room").removeChild("gone"));
  ASSERT_EQ(sS.drain_local().size(), 1u) << "the delete, never sent";
  S.peers().add_peer("B", "C");
  S.peers().set_filter("B", std::make_shared<deny_prefix_filter>("room.hidden"));
  const std::uint64_t d0 = S.total_broadcast_deletes();
  EXPECT_EQ(S.broadcast_snapshot(), 1u);
  EXPECT_EQ(S.total_broadcast_deletes() - d0, 1u) << "room.gone alone";
  EXPECT_TRUE(wait_until([&] { return !has_node(aB, "room.gone"); }, ms(3000)));
  EXPECT_TRUE(has_node(aB, "room.keep"));
  EXPECT_TRUE(has_node(aB, "room.hidden")) << "out of view is not out of the tree";
  EXPECT_EQ(S.broadcast_snapshot(), 0u);
  EXPECT_EQ(S.total_broadcast_deletes() - d0, 1u);

  tB.stop();
  S.stop();
}

// A relay that does not backfill (it trims its journal) repeats, after a joiner's admit snapshot,
// the deletes it remembers whose subtree is still gone: a client back from a dropped link loses
// what was deleted while it was away, and keeps what was deleted and made again.
TEST(StateTransportWsTest, AnAdmitRepeatsTheDeletesAReturningClientMissed) {
  using ms = std::chrono::milliseconds;
  cvc::app aS, aB;
  cvc::state_transport_ws S;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  S.set_backfill_on_connect(false);
  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sB.attach();
  S.register_shard(&sS);
  write_value(aS, "room.v1.x", "1");
  write_value(aS, "room.v2.x", "2");
  write_value(aS, "room.v3.x", "3");
  S.pump_all();
  {
    cvc::state_transport_ws tB;
    tB.register_shard(&sB);
    ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), ms(2000)));
    ASSERT_TRUE(wait_until([&] { return has_node(aB, "room.v3.x"); }, ms(3000)));
    tB.unregister_shard(&sB);
    tB.stop();
  }
  ASSERT_TRUE(wait_until([&] { return S.connection_count() == 0; }, ms(3000)));

  ASSERT_TRUE(cvc::state::instance(aS)("room").removeChild("v1"));
  ASSERT_TRUE(cvc::state::instance(aS)("room").removeChild("v3"));
  write_value(aS, "room.v3.y", "again");
  S.pump_all(); // to no one
  ASSERT_TRUE(has_node(aB, "room.v1.x"));

  cvc::state_transport_ws tB2;
  tB2.register_shard(&sB);
  ASSERT_TRUE(tB2.connect_to_peer(ws(S.listen_address()), ms(2000)));
  EXPECT_TRUE(wait_until([&] { return !has_node(aB, "room.v1"); }, ms(3000)));
  ASSERT_TRUE(wait_until([&] { return has_node(aB, "room.v3.y"); }, ms(3000)));
  EXPECT_TRUE(has_node(aB, "room.v2.x"));
  EXPECT_EQ(S.total_deletes_repeated(), 1u) << "room.v1; room.v3 is back";

  tB2.stop();
  S.stop();
}

// push_snapshot_to writes only to the connection that identified as the named node, regardless of
// the registry (the caller decided), and reports how many connections it wrote.
TEST(StateTransportWsTest, PushSnapshotToReachesOnlyNamedPeer) {
  cvc::app aB, aC;
  cvc::state_transport_ws S, tB, tC;
  S.start("127.0.0.1:0", "S", "C");

  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C1");
  sB.attach();
  sC.attach();
  tB.register_shard(&sB);
  tC.register_shard(&sC);
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 2, std::chrono::milliseconds(2000)));
  // B's registry entry would deny push.* to the live stream; a push bypasses it.
  S.peers().add_peer("B", "C", std::string(), {"other"});

  EXPECT_EQ(S.push_snapshot_to("nobody", {entry("push.k", "v")}), 0u);
  EXPECT_EQ(S.push_snapshot_to("B", {}), 0u);
  EXPECT_EQ(S.push_snapshot_to("B", {entry("push.k", "for-b")}), 1u);
  EXPECT_EQ(S.push_snapshot_to("C1", {entry("push.c", "for-c")}), 1u);
  ASSERT_TRUE(wait_until(
      [&] { return value_at(aB, "push.k") == "for-b" && value_at(aC, "push.c") == "for-c"; },
      std::chrono::milliseconds(3000)));
  // C's push was written after B's, on the same thread: had B's frame also gone to C, C would have
  // applied it first.
  EXPECT_EQ(value_at(aC, "push.k"), "");
  EXPECT_EQ(value_at(aB, "push.c"), "");

  tB.stop();
  tC.stop();
  S.stop();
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
TEST(StateTransportWsTest, PoseSnapshotReachesOnlyNamedPeer) {
  cvc::app aB, aC;
  cvc::state_transport_ws S, tB, tC;
  S.start("127.0.0.1:0", "S", "C");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C1");
  sB.attach();
  sC.attach();
  tB.register_shard(&sB);
  tC.register_shard(&sC);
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
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 2, std::chrono::milliseconds(2000)));

  const cvc::pose_snapshot snap = sample_poses();
  EXPECT_EQ(S.push_pose_snapshot_to("nobody", snap), 0u);
  EXPECT_EQ(S.push_pose_snapshot_to("B", snap), 1u);
  cvc::pose_snapshot forC;
  forC.server_tick = 1;
  forC.seq = 1;
  EXPECT_EQ(S.push_pose_snapshot_to("C1", forC), 1u);
  ASSERT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return atB.size() == 1 && atC.size() == 1;
      },
      std::chrono::milliseconds(3000)));
  std::lock_guard<std::mutex> lk(mu);
  EXPECT_TRUE(same_poses(atB[0], snap));
  EXPECT_EQ(atC[0].seq, 1u) << "C got its own, not B's";
  EXPECT_TRUE(atC[0].entries.empty());
  EXPECT_EQ(S.total_pose_snapshots_sent(), 2u);
  EXPECT_EQ(tB.total_pose_snapshots_received(), 1u);

  tB.stop();
  tC.stop();
  S.stop();
}

// A push and the publishes after it share the connection's FIFO, so a pushed value never lands on
// top of a newer live write -- and a push after the last live write wins.
TEST(StateTransportWsTest, PushThenPublishKeepsOrder) {
  cvc::app aS, aB;
  cvc::state_transport_ws S, tB;
  S.start("127.0.0.1:0", "S", "C");
  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sB.attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 1, std::chrono::milliseconds(2000)));

  write_value(aS, "p", "live-start");
  S.pump_all();
  for (int i = 0; i < 20; ++i) {
    const std::string n = std::to_string(i);
    ASSERT_EQ(S.push_snapshot_to("B", {entry("p", "push-" + n)}), 1u);
    cvc::state::instance(aS)("p").value("live-" + n);
    EXPECT_GT(S.pump_all(), 0u);
  }
  ASSERT_TRUE(
      wait_until([&] { return value_at(aB, "p") == "live-19"; }, std::chrono::milliseconds(3000)));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(value_at(aB, "p"), "live-19") << "no pushed value arrived after the newer live write";

  ASSERT_EQ(S.push_snapshot_to("B", {entry("p", "push-last")}), 1u);
  EXPECT_TRUE(wait_until([&] { return value_at(aB, "p") == "push-last"; },
                         std::chrono::milliseconds(3000)));

  tB.stop();
  S.stop();
}

// The media egress gate is asked once per identified receiver of a fanned frame: the receiver it
// denies is skipped, the others still receive, the origin is never asked, and the relay's own
// uplink (publish_media_frame) is never gated. Clearing the gate restores the full fan-out.
TEST(StateTransportWsTest, RelayMediaGateSkipsDeniedReceiver) {
  std::mutex mu;
  std::vector<std::string> asked;
  std::vector<std::int64_t> gotB;
  std::atomic<int> gotC{0};
  cvc::app aA, aB, aC;
  cvc::state_transport_ws S, tA, tB, tC;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::media_router mr;
  mr.add_endpoint(&S);
  S.set_media_gate([&](const cvc::media_frame &, const std::string &receiver) {
    std::lock_guard<std::mutex> lk(mu);
    asked.push_back(receiver);
    return receiver != "B";
  });

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C1");
  sA.attach();
  sB.attach();
  sC.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);
  tC.register_shard(&sC);
  tB.set_on_media([&](const cvc::ws_media_frame &m) {
    std::lock_guard<std::mutex> lk(mu);
    gotB.push_back(m.seq);
  });
  tC.set_on_media([&](const cvc::ws_media_frame &) { gotC.fetch_add(1); });

  ASSERT_TRUE(tA.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 3, std::chrono::milliseconds(2000)));

  cvc::ws_media_frame m;
  m.origin_node_id = "A";
  m.stream_id = "camera";
  m.codec = "mjpeg";
  m.seq = 1;
  m.payload = {0xff, 0xd8, 0x01, 0xff, 0xd9};
  tA.publish_media_frame(m);
  ASSERT_TRUE(wait_until([&] { return gotC.load() >= 1; }, std::chrono::milliseconds(3000)));
  // Wait for the gate's decision on every receiver (C's delivery does not order B's).
  ASSERT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return asked.size() >= 2;
      },
      std::chrono::milliseconds(3000)));
  // Counted just after the gate returns, so wait for it rather than racing the fanning thread.
  EXPECT_TRUE(
      wait_until([&] { return S.total_media_gated() == 1; }, std::chrono::milliseconds(3000)));

  cvc::ws_media_frame own = m;
  own.origin_node_id = "S";
  own.seq = 2;
  S.publish_media_frame(own);
  ASSERT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return !gotB.empty();
      },
      std::chrono::milliseconds(3000)));
  {
    std::lock_guard<std::mutex> lk(mu);
    EXPECT_EQ(gotB, std::vector<std::int64_t>{2}) << "B gets the relay's own frame, not A's";
    std::vector<std::string> sorted = asked;
    std::sort(sorted.begin(), sorted.end());
    EXPECT_EQ(sorted, (std::vector<std::string>{"B", "C1"})) << "once per receiver, never A";
  }

  S.set_media_gate({});
  m.seq = 3;
  tA.publish_media_frame(m);
  EXPECT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return gotB.size() == 2 && gotB[1] == 3;
      },
      std::chrono::milliseconds(3000)));
  EXPECT_EQ(S.total_media_gated(), 1u);

  tA.stop();
  tB.stop();
  tC.stop();
  S.stop();
}

// A client whose shard enforces an interest set applies only the snapshot entries inside it, as
// live ingest does: the relay's whole-tree admit snapshot (and a push) no longer plants ui.docs.*
// nodes in a client that takes only conf.*. A client that does not enforce still takes them all.
TEST(StateTransportWsTest, ClientSnapshotIngestHonorsEnforcedInterest) {
  cvc::app aS, aB, aC;
  cvc::state_transport_ws S, tB, tC;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);                // the admit snapshot
  S.set_backfill_on_connect(false); // ... and nothing else carries the relay-local writes

  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C1");
  sB.add_interest("conf");
  sB.set_enforce_interest(true);
  sS.attach();
  sB.attach();
  sC.attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  tC.register_shard(&sC);

  write_value(aS, "ui.docs.b", "relay-ui");
  write_value(aS, "conf.a", "relay-conf");

  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 2, std::chrono::milliseconds(2000)));
  // Queued behind the admit snapshot on B's connection; its last entry landing means B has
  // processed both frames.
  ASSERT_EQ(S.push_snapshot_to("B", {entry("ui.docs.c", "pushed-ui"), entry("conf.z", "z")}), 1u);
  ASSERT_TRUE(
      wait_until([&] { return value_at(aB, "conf.z") == "z"; }, std::chrono::milliseconds(3000)));
  EXPECT_EQ(value_at(aB, "conf.a"), "relay-conf");
  EXPECT_EQ(value_at(aB, "ui.docs.b"), "");
  EXPECT_EQ(value_at(aB, "ui.docs.c"), "");

  EXPECT_TRUE(wait_until(
      [&] {
        return value_at(aC, "ui.docs.b") == "relay-ui" && value_at(aC, "conf.a") == "relay-conf";
      },
      std::chrono::milliseconds(3000)));

  tB.stop();
  tC.stop();
  S.stop();
}

// The admission hold (as StateTransportGrpcTest.AdmissionHoldFiltersTheBootstrap): an accepted
// connection gets the relay's Hello and nothing else until release_admissions() finds a rule for
// its peer; then its admit snapshot goes through the rule and holds what was written meanwhile.
TEST(StateTransportWsTest, AdmissionHoldFiltersTheBootstrap) {
  cvc::app aS, aB;
  cvc::state_transport_ws S, tB;
  S.set_backfill_on_connect(false);
  S.set_admission_hold(std::chrono::seconds(30));
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);

  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sB.attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  write_value(aS, "x.secret", "s");
  write_value(aS, "x.pub", "p");

  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 1, std::chrono::milliseconds(2000)));
  EXPECT_EQ(S.total_admissions_held(), 1u) << "held before it was visible";
  EXPECT_EQ(S.release_admissions(), 0u) << "no rule for B yet";
  EXPECT_EQ(S.push_snapshot_to("B", {entry("x.pushed", "1")}), 0u);
  write_value(aS, "x.late", "l");
  S.pump_all(); // x.late goes out live, to no one
  S.broadcast_snapshot();
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_EQ(value_at(aB, "x.pub"), "") << "a held peer gets no bootstrap or re-broadcast";
  EXPECT_EQ(value_at(aB, "x.late"), "") << "...and no live write";
  EXPECT_EQ(value_at(aB, "x.pushed"), "") << "...and no push";

  S.peers().add_peer("B", "C");
  ASSERT_TRUE(S.peers().set_filter("B", std::make_shared<deny_prefix_filter>("x.secret")));
  EXPECT_EQ(S.release_admissions(), 1u);
  EXPECT_EQ(S.release_admissions(), 0u) << "released once";
  EXPECT_TRUE(
      wait_until([&] { return value_at(aB, "x.pub") == "p" && value_at(aB, "x.late") == "l"; },
                 std::chrono::milliseconds(3000)))
      << "the bootstrap carries what was written during the hold";
  EXPECT_EQ(value_at(aB, "x.secret"), "") << "the bootstrap goes through B's rule";
  EXPECT_EQ(S.total_admission_timeouts(), 0u);

  cvc::state::instance(aS)("x.late").value(std::string("l2"));
  S.pump_all();
  EXPECT_TRUE(
      wait_until([&] { return value_at(aB, "x.late") == "l2"; }, std::chrono::milliseconds(3000)))
      << "live from the release on";

  // The release recorded only what B's rule let through as B's starting point for the broadcast
  // diff, so once the rule allows x.secret the next broadcast sends it.
  ASSERT_TRUE(S.peers().set_filter("B", std::make_shared<deny_prefix_filter>("x.none")));
  S.broadcast_snapshot();
  EXPECT_TRUE(
      wait_until([&] { return value_at(aB, "x.secret") == "s"; }, std::chrono::milliseconds(3000)))
      << "an entry the release withheld is not taken as held";

  tB.stop();
  S.stop();
}

// With backfill on (a relay that keeps its journal), the release replays the journal through the
// peer's rule too, not only the snapshot.
TEST(StateTransportWsTest, AdmissionHoldFiltersTheBackfillToo) {
  cvc::app aS, aB;
  cvc::state_transport_ws S, tB;
  S.set_admission_hold(std::chrono::seconds(30));
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);

  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sB.attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  write_value(aS, "x.secret", "s");
  write_value(aS, "x.pub", "p");

  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 1, std::chrono::milliseconds(2000)));
  S.peers().add_peer("B", "C");
  ASSERT_TRUE(S.peers().set_filter("B", std::make_shared<deny_prefix_filter>("x.secret")));
  const std::uint64_t backfilled = S.total_backfilled();
  EXPECT_EQ(S.release_admissions(), 1u);
  EXPECT_TRUE(
      wait_until([&] { return value_at(aB, "x.pub") == "p"; }, std::chrono::milliseconds(3000)));
  EXPECT_GT(S.total_backfilled(), backfilled) << "the journal was replayed";
  EXPECT_EQ(value_at(aB, "x.secret"), "") << "...through B's rule";

  tB.stop();
  S.stop();
}

// A peer with no rule is bootstrapped, unfiltered, when the hold runs out (counted as a timeout).
TEST(StateTransportWsTest, AdmissionHoldTimesOutUnfiltered) {
  cvc::app aS, aB;
  cvc::state_transport_ws S, tB;
  S.set_backfill_on_connect(false);
  S.set_admission_hold(std::chrono::milliseconds(500));
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);

  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sB.attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  write_value(aS, "x.secret", "s");

  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 1, std::chrono::milliseconds(2000)));
  EXPECT_TRUE(
      wait_until([&] { return S.release_admissions() == 1u; }, std::chrono::milliseconds(3000)));
  EXPECT_EQ(S.total_admission_timeouts(), 1u);
  EXPECT_TRUE(
      wait_until([&] { return value_at(aB, "x.secret") == "s"; }, std::chrono::milliseconds(3000)))
      << "no rule: the old, unfiltered bootstrap";

  tB.stop();
  S.stop();
}

// A relay with a room token (auth_config) refuses the upgrade of a client that does not offer it,
// before any frame, so such a client is sent nothing; one that offers it is admitted and
// bootstrapped. The device id its Hello carried shows in the relay's link report.
TEST(StateTransportWsTest, RoomTokenIsCheckedAtTheHandshake) {
  cvc::app aS, aB;
  cvc::state_transport_ws S;
  S.set_auth_config({"room-token-0123456789", ""});
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sS(aS, "C", "S");
  sS.attach();
  S.register_shard(&sS);
  write_value(aS, "x.secret", "s");

  {
    cvc::state_transport_ws none;
    EXPECT_FALSE(none.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)))
        << "no token";
  }
  {
    cvc::state_transport_ws wrong;
    wrong.set_auth_config({"", "room-token-9876543210"});
    EXPECT_FALSE(wrong.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)))
        << "a wrong token";
  }
  EXPECT_EQ(S.total_auth_rejected(), 2u);
  EXPECT_EQ(S.connection_count(), 0u) << "neither was admitted";

  cvc::state_transport_ws tB;
  cvc::state_cluster_shard sB(aB, "C", "B");
  sB.attach();
  tB.register_shard(&sB);
  tB.set_auth_config({"", "room-token-0123456789"});
  tB.set_device_id("0123456789abcdef0123456789abcdef");
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 1, std::chrono::milliseconds(3000)));
  const auto links = S.link_reports();
  ASSERT_EQ(links.size(), 1u);
  EXPECT_EQ(links[0].remote_device_id, "0123456789abcdef0123456789abcdef");
  EXPECT_TRUE(
      wait_until([&] { return value_at(aB, "x.secret") == "s"; }, std::chrono::milliseconds(3000)))
      << "admitted, and bootstrapped";
  EXPECT_EQ(S.total_auth_rejected(), 2u);

  // A browser requires the reply to name one of the subprotocols it offered: a raw handshake with
  // the browser's offer gets cvc.v1 back. (Beast's own client does not check, so this would pass
  // tB's connect even if the reply were wrong.)
  {
    namespace beast = boost::beast;
    boost::asio::io_context ioc;
    boost::asio::ip::tcp::resolver resolver(ioc);
    const std::string addr = S.listen_address();
    const std::size_t colon = addr.rfind(':');
    beast::websocket::stream<boost::asio::ip::tcp::socket> raw(ioc);
    boost::asio::connect(raw.next_layer(),
                         resolver.resolve(addr.substr(0, colon), addr.substr(colon + 1)));
    raw.set_option(
        beast::websocket::stream_base::decorator([](beast::websocket::request_type &req) {
          req.set(beast::http::field::sec_websocket_protocol,
                  "cvc.v1,cvc-token.room-token-0123456789");
        }));
    beast::websocket::response_type res;
    beast::error_code ec;
    raw.handshake(res, addr, "/", ec);
    ASSERT_FALSE(ec) << ec.message();
    EXPECT_EQ(std::string(res[beast::http::field::sec_websocket_protocol]), "cvc.v1");
    raw.next_layer().close(ec);
  }

  tB.stop();
  S.stop();
}

// An authenticator (state_transport::set_authenticator, S5) judges each upgrade's bearer, its
// cvc-token.<token> subprotocol, in place of the room token: a refused upgrade is never admitted,
// an admitted connection's node id is bound with its principal, and disconnect_principal closes it.
// A bearer may be longer than a room token (an OIDC access token).
TEST(StateTransportWsTest, AnAuthenticatorJudgesTheHandshake) {
  cvc::app aS, aB;
  cvc::state_transport_ws S;
  auto gate = std::make_shared<cvc::state_inbound_gate>();
  S.set_inbound_gate(gate);
  const std::string jwt = std::string(600, 'a') + "." + std::string(300, 'b');
  std::string seen_transport;
  S.set_authenticator([&](const cvc::state_credential &c, std::string &why) -> std::string {
    seen_transport = c.transport;
    if (c.bearer == jwt)
      return "alice";
    why = "unauthenticated: no such token";
    return std::string();
  });
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sS(aS, "C", "S");
  sS.attach();
  S.register_shard(&sS);
  {
    cvc::state_transport_ws wrong;
    wrong.set_auth_config({"", "token-wrong"});
    EXPECT_FALSE(wrong.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  }
  EXPECT_EQ(S.total_auth_rejected(), 1u);
  EXPECT_EQ(S.connection_count(), 0u);

  cvc::state_transport_ws tB;
  cvc::state_cluster_shard sB(aB, "C", "B");
  sB.attach();
  tB.register_shard(&sB);
  tB.set_auth_config({"", jwt});
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 1, std::chrono::milliseconds(3000)));
  ASSERT_TRUE(wait_until([&] { return gate->principal_of("B") == "alice"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(seen_transport, "ws");
  EXPECT_EQ(S.disconnect_principal("alice"), 1u);
  EXPECT_TRUE(
      wait_until([&] { return S.connection_count() == 0u; }, std::chrono::milliseconds(3000)));
  tB.stop();
  S.stop();
}

// A read scope (state_transport::set_read_scope, S6) bounds what a principal's connection is sent:
// its bootstrap, its live stream and the broadcasts carry only the paths the scope delivers, and
// refresh_read_scope sends it what it can newly read and deletes what it no longer can.
TEST(StateTransportWsTest, AReadScopeBoundsWhatAPrincipalReads) {
  cvc::app aS, aB;
  cvc::state_transport_ws S;
  S.set_authenticator([](const cvc::state_credential &c, std::string &why) -> std::string {
    if (c.bearer == "token-alice")
      return "alice";
    why = "unauthenticated: no such token";
    return std::string();
  });
  std::mutex mu;
  std::vector<std::string> prefixes{"pub", "own"};
  S.set_read_scope([&](const std::string &,
                       const std::string &) -> std::shared_ptr<const cvc::state_delivery_filter> {
    std::lock_guard<std::mutex> lk(mu);
    return std::make_shared<cvc::state_prefix_filter>(prefixes);
  });
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sS(aS, "C", "S");
  sS.attach();
  S.register_shard(&sS);
  write_value(aS, "pub.x", "1");
  write_value(aS, "own.y", "2");
  write_value(aS, "secret.z", "3");
  const auto absent = [&](const std::string &path) {
    return cvc::state::instance(aB).findDescendant(path) == nullptr;
  };

  cvc::state_transport_ws tB;
  cvc::state_cluster_shard sB(aB, "C", "B");
  sB.attach();
  tB.register_shard(&sB);
  tB.set_auth_config({"", "token-alice"});
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  // No admission hold, but a scoped connection is held until its Hello sets its scope.
  ASSERT_TRUE(wait_until(
      [&] {
        S.release_admissions();
        return !absent("own.y") && value_at(aB, "own.y") == "2";
      },
      std::chrono::milliseconds(3000)));
  EXPECT_EQ(value_at(aB, "pub.x"), "1");
  EXPECT_TRUE(absent("secret.z")) << "outside its scope: not in its bootstrap";

  write_value(aS, "secret.w", "4");
  write_value(aS, "pub.v", "5");
  S.pump_all();
  S.broadcast_snapshot();
  ASSERT_TRUE(wait_until([&] { return !absent("pub.v") && value_at(aB, "pub.v") == "5"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_TRUE(absent("secret.w")) << "nor in its live stream or a broadcast";

  {
    std::lock_guard<std::mutex> lk(mu);
    prefixes = {"pub", "secret"};
  }
  EXPECT_EQ(S.refresh_read_scope("bob"), 0u);
  EXPECT_EQ(S.refresh_read_scope("alice"), 1u);
  EXPECT_TRUE(wait_until(
      [&] {
        return !absent("secret.z") && !absent("secret.w") && value_at(aB, "secret.z") == "3" &&
               value_at(aB, "secret.w") == "4";
      },
      std::chrono::milliseconds(3000)))
      << "what it can newly read, as a snapshot";
  EXPECT_TRUE(wait_until([&] { return absent("own"); }, std::chrono::milliseconds(3000)))
      << "what it no longer can, deleted";
  EXPECT_EQ(S.total_scope_retractions(), 1u) << "one delete, at the subtree's root";
  EXPECT_EQ(value_at(aB, "pub.x"), "1") << "what it still reads stays";

  write_value(aS, "own.q", "6");
  write_value(aS, "pub.u", "7");
  S.pump_all();
  S.broadcast_snapshot();
  ASSERT_TRUE(wait_until([&] { return !absent("pub.u") && value_at(aB, "pub.u") == "7"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_TRUE(absent("own")) << "the retracted subtree stays out of its stream";
  tB.stop();
  S.stop();
}

// A client that offers a room token to an open relay (no expected_token) is admitted as before.
TEST(StateTransportWsTest, ARoomTokenOfferedToAnOpenRelayIsHarmless) {
  cvc::app aS, aB;
  cvc::state_transport_ws S, tB;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sB.attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  write_value(aS, "x.k", "v");
  tB.set_auth_config({"", "room-token-0123456789"});
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  EXPECT_TRUE(
      wait_until([&] { return value_at(aB, "x.k") == "v"; }, std::chrono::milliseconds(3000)));
  EXPECT_EQ(S.total_auth_rejected(), 0u);
  tB.stop();
  S.stop();
}

// Each accepted connection does its handshake on its own thread: a client that connects and sends
// nothing does not hold up the next join.
TEST(StateTransportWsTest, AnIdleHandshakeDoesNotBlockOtherJoins) {
  cvc::app aS, aB;
  cvc::state_transport_ws S, tB;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sS.attach();
  sB.attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);

  boost::asio::io_context ioc;
  boost::asio::ip::tcp::socket idle(ioc);
  const std::string addr = S.listen_address();
  const std::size_t colon = addr.rfind(':');
  boost::asio::ip::tcp::resolver resolver(ioc);
  boost::asio::connect(idle, resolver.resolve(addr.substr(0, colon), addr.substr(colon + 1)));
  std::this_thread::sleep_for(std::chrono::milliseconds(100)); // accepted, and silent

  const auto t0 = std::chrono::steady_clock::now();
  ASSERT_TRUE(tB.connect_to_peer(ws(addr), std::chrono::milliseconds(2000)));
  EXPECT_TRUE(wait_identified(S, 1, std::chrono::milliseconds(2000)));
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(2));

  boost::system::error_code ec;
  idle.close(ec);
  tB.stop();
  S.stop(); // returns although a handshake was pending
}

// The link report says which link holds its node id at the inbound gate (a relay writes a
// participant's per-link leaves from that one only), and carries only a valid device id.
TEST(StateTransportWsTest, LinkReportsShowTheHolderAndAValidDeviceId) {
  cvc::app aS, aB, aB2, aC;
  cvc::state_transport_ws S, tB, tB2, tC;
  S.set_inbound_gate(std::make_shared<cvc::state_inbound_gate>());
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sB2(aB2, "C", "B");
  cvc::state_cluster_shard sC(aC, "C", "C");
  for (cvc::state_cluster_shard *s : {&sS, &sB, &sB2, &sC})
    s->attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  tB2.register_shard(&sB2);
  tC.register_shard(&sC);
  tB.set_device_id("bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb");
  tB2.set_device_id("dddddddddddddddddddddddddddddddd");
  tC.set_device_id(std::string(65, 'c')); // too long: ignored
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 1, std::chrono::milliseconds(3000)));
  ASSERT_TRUE(tB2.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tC.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 3, std::chrono::milliseconds(3000)));

  int holders_of_b = 0;
  for (const cvc::state_link_report &l : S.link_reports()) {
    if (l.remote_node_id == "B" && l.holds_id) {
      ++holders_of_b;
      EXPECT_EQ(l.remote_device_id, "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb")
          << "the first claim holds B";
    }
    if (l.remote_node_id == "B" && !l.holds_id)
      EXPECT_EQ(l.remote_device_id, "dddddddddddddddddddddddddddddddd");
    if (l.remote_node_id == "C")
      EXPECT_EQ(l.remote_device_id, "") << "an oversized device id is ignored";
  }
  EXPECT_EQ(holders_of_b, 1);

  tB.stop();
  tB2.stop();
  tC.stop();
  S.stop();
}

// Device keys (state_device_key.h): a relay with a pin store challenges each client in its Hello.
// A client with a key and a device id proves it and is verified, pinning its key; one with an id
// and no key, or a key and no id, is not; one showing a pinned id under another key is refused.
// A relay without pins challenges nobody, so nothing is sent to refuse.
TEST(StateTransportWsTest, DeviceProofsPinOnFirstUse) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no device keys in this build";
  const std::string dev_b = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
  cvc::app aS, aB, aN, aK, aI;
  cvc::state_transport_ws S, tB, tN, tK, tI;
  S.set_device_pins(std::make_shared<cvc::state_device_pins>());
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sS(aS, "C", "S"), sB(aB, "C", "B"), sN(aN, "C", "N"), sK(aK, "C", "K"),
      sI(aI, "C", "I");
  for (cvc::state_cluster_shard *s : {&sS, &sB, &sN, &sK, &sI})
    s->attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  tN.register_shard(&sN);
  tK.register_shard(&sK);
  tI.register_shard(&sI);
  const std::string scope = ws(S.listen_address());
  tB.set_device_id(dev_b);
  tB.set_device_signer(cvc::state_device_signer::derive(std::string(32, 'b'), scope));
  tN.set_device_id("nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn");
  tK.set_device_signer(cvc::state_device_signer::derive(std::string(32, 'k'), scope));
  tI.set_device_id(dev_b);
  tI.set_device_signer(cvc::state_device_signer::derive(std::string(32, 'i'), scope));
  for (cvc::state_transport_ws *t : {&tB, &tN, &tK})
    ASSERT_TRUE(t->connect_to_peer(scope, std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return S.total_devices_verified() == 1; }, std::chrono::milliseconds(3000)))
      << "B proves its key";
  ASSERT_TRUE(tI.connect_to_peer(scope, std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until([&] { return S.total_device_proofs_refused() == 1; },
                         std::chrono::milliseconds(3000)))
      << "I shows B's id under another key";
  ASSERT_TRUE(wait_identified(S, 4, std::chrono::milliseconds(3000)));
  std::map<std::string, bool> verified;
  for (const cvc::state_link_report &l : S.link_reports())
    verified[l.remote_node_id] = l.device_verified;
  EXPECT_TRUE(verified["B"]);
  EXPECT_FALSE(verified["N"]) << "an id without a key";
  EXPECT_FALSE(verified["K"]) << "a key without an id";
  EXPECT_FALSE(verified["I"]) << "another key for a pinned id";
  EXPECT_EQ(S.total_devices_verified(), 1u);
  EXPECT_EQ(S.total_device_proofs_refused(), 1u);
  for (const cvc::state_link_report &l : tB.link_reports())
    EXPECT_FALSE(l.device_verified) << "a client verifies no relay";

  cvc::app aP;
  cvc::state_transport_ws P; // no pins
  P.start("127.0.0.1:0", "P", "C");
  cvc::state_cluster_shard sP(aP, "C", "P");
  sP.attach();
  P.register_shard(&sP);
  cvc::app aB2;
  cvc::state_transport_ws tB2;
  cvc::state_cluster_shard sB2(aB2, "C", "B2");
  sB2.attach();
  tB2.register_shard(&sB2);
  tB2.set_device_id(dev_b);
  tB2.set_device_signer(cvc::state_device_signer::derive(std::string(32, 'b'), scope));
  ASSERT_TRUE(tB2.connect_to_peer(ws(P.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(P, 1, std::chrono::milliseconds(3000)));
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_EQ(P.total_devices_verified(), 0u);
  EXPECT_EQ(P.total_device_proofs_refused(), 0u) << "unchallenged, B2 sent no proof";

  for (cvc::state_transport_ws *t : {&tB, &tN, &tK, &tI, &tB2})
    t->stop();
  P.stop();
  S.stop();
}

// The order a relay must not depend on: a client's reader can answer the relay's challenge before
// the client's own Hello is written. A proof that comes first is held and checked when the Hello
// names the device. A proof answers one challenge only, and one for another device id is refused.
TEST(StateTransportWsTest, AProofBeforeTheHelloIsCheckedWhenItComes) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no device keys in this build";
  cvc::app aS;
  cvc::state_transport_ws S;
  S.set_device_pins(std::make_shared<cvc::state_device_pins>());
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sS(aS, "C", "S");
  sS.attach();
  S.register_shard(&sS);
  const auto key = cvc::state_device_signer::derive(std::string(32, 'r'), "raw");
  ASSERT_NE(key, nullptr);
  const std::string dev = "rrrrrrrrrrrrrrrrrrrrrrrrrrrrrrrr";

  raw_ws_client R(S.listen_address());
  const std::string nonce = pb_get(pb_get(R.read(), 1), 4); // the relay's Hello comes first
  ASSERT_EQ(nonce.size(), cvc::kDeviceNonceBytes);
  const std::string proof =
      proof_frame(key->public_key(), key->sign(cvc::device_proof_message(nonce, "S", "R", dev)));
  R.write(proof);
  R.write(hello_frame("R", "C", dev));
  ASSERT_TRUE(
      wait_until([&] { return S.total_devices_verified() == 1; }, std::chrono::milliseconds(3000)))
      << "the early proof is checked once the Hello comes";
  EXPECT_EQ(S.total_device_proofs_refused(), 0u);
  R.write(proof); // the same proof again
  EXPECT_TRUE(wait_until([&] { return S.total_device_proofs_refused() == 1; },
                         std::chrono::milliseconds(3000)))
      << "a challenge is answered once";
  bool verified = false;
  for (const cvc::state_link_report &l : S.link_reports())
    if (l.remote_node_id == "R")
      verified = l.device_verified;
  EXPECT_TRUE(verified) << "and the replay does not undo the proof";

  raw_ws_client Q(S.listen_address());
  const std::string nonce_q = pb_get(pb_get(Q.read(), 1), 4);
  ASSERT_EQ(nonce_q.size(), cvc::kDeviceNonceBytes);
  Q.write(hello_frame("Q", "C", "qqqqqqqqqqqqqqqqqqqqqqqqqqqqqqqq"));
  Q.write(proof_frame(key->public_key(), key->sign(cvc::device_proof_message(
                                             nonce_q, "S", "Q", "another-device-id"))));
  EXPECT_TRUE(wait_until([&] { return S.total_device_proofs_refused() == 2; },
                         std::chrono::milliseconds(3000)))
      << "a proof signed for another device id";
  EXPECT_EQ(S.total_devices_verified(), 1u);
  S.stop();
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

// Connection-bound identity (as
// StateTransportGrpcTest.InboundGateTakesOnlyWhatAPeerMayWriteAsItself): a write to another peer's
// path, a mutation or media frame naming another origin, and a snapshot pushed at the relay are
// dropped -- not applied, not forwarded -- and counted.
TEST(StateTransportWsTest, InboundGateTakesOnlyWhatAPeerMayWriteAsItself) {
  cvc::app aS, aB, aD;
  cvc::state_transport_ws S, tB, tD;
  S.set_inbound_gate(std::make_shared<own_prefix_gate>());
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  std::atomic<int> media_as_b{0}, media_as_d{0};
  tD.set_on_media([&](const cvc::ws_media_frame &f) {
    (f.origin_node_id == "B" ? media_as_b : media_as_d).fetch_add(1);
  });
  // The relay fans media to its other connections (a media_router does this in arisrv).
  S.set_on_media([&](const cvc::ws_media_frame &f) { S.publish_media_frame(f); });

  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sD(aD, "C", "D");
  sS.attach();
  sB.attach();
  sD.attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  tD.register_shard(&sD);

  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tD.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 2, std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(tB, 1, std::chrono::milliseconds(2000)));

  cvc::ws_media_frame m;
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
  EXPECT_EQ(tB.push_snapshot_to("S", {entry("x.B.pushed", "1")}), 1u);
  m.origin_node_id = "B";
  m.seq = 2;
  tB.publish_media_frame(m);                          // its own
  tB.publish(value_mutation("B", 3, "x.B.k", "own")); // its own, after the rest
  EXPECT_TRUE(
      wait_until([&] { return value_at(aD, "x.B.k") == "own"; }, std::chrono::milliseconds(3000)))
      << "its own path is taken and forwarded";
  EXPECT_TRUE(wait_until([&] { return media_as_b.load() == 1; }, std::chrono::milliseconds(3000)))
      << "...and so is its own media";
  EXPECT_EQ(value_at(aS, "x.B.k"), "own");
  EXPECT_EQ(value_at(aS, "x.D.k"), "") << "another peer's path, or as another peer";
  EXPECT_EQ(value_at(aD, "x.D.k"), "") << "...is not forwarded either";
  EXPECT_EQ(value_at(aS, "x.B.pushed"), "") << "a client's snapshot is not applied";
  EXPECT_EQ(media_as_d.load(), 0) << "media as another peer is not fanned";
  EXPECT_EQ(S.total_inbound_rejected(), 5u);

  tB.stop();
  tD.stop();
  S.stop();
}

// One live connection at a time holds a node id (as StateTransportGrpcTest.
// InboundGateBindsANodeIdToOneStream): a second connection claiming B is not B until the first
// closes, and only the holder's close is B leaving.
TEST(StateTransportWsTest, InboundGateBindsANodeIdToOneConnection) {
  cvc::app aS, aB, aB2, aB3;
  cvc::state_transport_ws S, tB, tB2, tB3;
  auto gate = std::make_shared<own_prefix_gate>();
  S.set_inbound_gate(gate);
  std::mutex mu;
  std::vector<std::string> closed;
  S.set_on_connection_closed([&](const std::string &id) {
    std::lock_guard<std::mutex> lk(mu);
    closed.push_back(id);
  });
  const auto closed_now = [&] {
    std::lock_guard<std::mutex> lk(mu);
    return closed;
  };
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);

  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sB2(aB2, "C", "B");
  cvc::state_cluster_shard sB3(aB3, "C", "B");
  for (cvc::state_cluster_shard *s : {&sS, &sB, &sB2, &sB3})
    s->attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  tB2.register_shard(&sB2);
  tB3.register_shard(&sB3);

  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return gate->holder("B") != nullptr; }, std::chrono::milliseconds(3000)))
      << "B is bound at its Hello";
  ASSERT_TRUE(tB2.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 2, std::chrono::milliseconds(3000)));

  tB2.publish(value_mutation("B", 20, "x.B.second", "2"));
  tB.publish(value_mutation("B", 10, "x.B.first", "1"));
  EXPECT_TRUE(wait_until([&] { return value_at(aS, "x.B.first") == "1"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_TRUE(
      wait_until([&] { return S.total_inbound_rejected() == 1; }, std::chrono::milliseconds(3000)));
  EXPECT_EQ(value_at(aS, "x.B.second"), "") << "a second connection claiming B is not B";

  tB2.stop();
  ASSERT_TRUE(
      wait_until([&] { return S.connection_count() == 1; }, std::chrono::milliseconds(3000)));
  tB.stop();
  EXPECT_TRUE(
      wait_until([&] { return gate->holder("B") == nullptr; }, std::chrono::milliseconds(3000)))
      << "freed when its holder closes";
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_EQ(closed_now(), std::vector<std::string>{"B"}) << "only the holder's close is B leaving";

  ASSERT_TRUE(tB3.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  tB3.publish(value_mutation("B", 30, "x.B.third", "3"));
  EXPECT_TRUE(
      wait_until([&] { return value_at(aS, "x.B.third") == "3"; }, std::chrono::milliseconds(3000)))
      << "a free node id is claimed again";

  tB3.stop();
  S.stop();
}

// push_snapshot_to_holder writes only to the connection that HOLDS the node id under the inbound
// gate: a second connection claiming B gets nothing, where push_snapshot_to writes to both.
TEST(StateTransportWsTest, PushToHolderSkipsAConnectionClaimingTheId) {
  cvc::app aS, aB, aB2;
  cvc::state_transport_ws S, tB, tB2;
  auto gate = std::make_shared<own_prefix_gate>();
  S.set_inbound_gate(gate);
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sB2(aB2, "C", "B");
  for (cvc::state_cluster_shard *s : {&sS, &sB, &sB2})
    s->attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  tB2.register_shard(&sB2);
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return gate->holder("B") != nullptr; }, std::chrono::milliseconds(3000)));
  ASSERT_TRUE(tB2.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 2, std::chrono::milliseconds(3000)));

  EXPECT_EQ(S.push_snapshot_to_holder("B", {entry("dm.k", "private")}), 1u);
  EXPECT_EQ(S.push_snapshot_to("B", {entry("all.k", "both")}), 2u);
  ASSERT_TRUE(wait_until([&] { return value_at(aB2, "all.k") == "both"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(value_at(aB, "dm.k"), "private");
  EXPECT_EQ(value_at(aB2, "dm.k"), "") << "the holder's push came first on the same thread";

  tB.stop();
  tB2.stop();
  S.stop();
}

// A message with ttl_hops 0 is for the relay: its shards take it, and no other connection is sent
// it. One with any other ttl_hops is relayed as before.
TEST(StateTransportWsTest, MessageWithTtlZeroStaysAtTheRelay) {
  cvc::app aS, aB, aD;
  cvc::state_transport_ws S, tB, tD;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sD(aD, "C", "D");
  for (cvc::state_cluster_shard *s : {&sS, &sB, &sD})
    s->attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  tD.register_shard(&sD);
  std::mutex mu;
  std::vector<std::string> at_relay, at_d;
  sS.message_bus().subscribe("x", [&](const cvc::state_message &m) {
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
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tD.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 2, std::chrono::milliseconds(2000)));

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
  ASSERT_TRUE(wait_until([&] { return seen(at_d).size() == 1; }, std::chrono::milliseconds(3000)));
  EXPECT_EQ(seen(at_d), std::vector<std::string>{"to everyone"})
      << "frames from B arrive in order, so the first would have come first";
  EXPECT_EQ(seen(at_relay), (std::vector<std::string>{"to the relay", "to everyone"}));

  tB.stop();
  tD.stop();
  S.stop();
}

// A client naming the relay's own node id never speaks (as StateTransportGrpcTest.
// InboundGateRefusesTheRelaysOwnId).
TEST(StateTransportWsTest, InboundGateRefusesTheRelaysOwnId) {
  cvc::app aS, aE, aB;
  cvc::state_transport_ws S, tE, tB;
  auto gate = std::make_shared<own_prefix_gate>();
  S.set_inbound_gate(gate);
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);

  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sE(aE, "C", "S"); // claims the relay's id
  cvc::state_cluster_shard sB(aB, "C", "B");
  for (cvc::state_cluster_shard *s : {&sS, &sE, &sB})
    s->attach();
  S.register_shard(&sS);
  tE.register_shard(&sE);
  tB.register_shard(&sB);

  ASSERT_TRUE(tE.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 2, std::chrono::milliseconds(3000)));
  tE.publish(value_mutation("S", 1000, "x.S.k", "forged"));
  EXPECT_TRUE(
      wait_until([&] { return S.total_inbound_rejected() == 1; }, std::chrono::milliseconds(3000)));
  EXPECT_EQ(gate->holder("S"), nullptr) << "the relay's id is never bound";

  S.publish(value_mutation("S", 1000, "x.S.real", "1"));
  EXPECT_TRUE(
      wait_until([&] { return value_at(aB, "x.S.real") == "1"; }, std::chrono::milliseconds(3000)))
      << "nothing went out in the relay's name";
  EXPECT_EQ(value_at(aB, "x.S.k"), "");

  tE.stop();
  tB.stop();
  S.stop();
}

// A silent holder's id goes to the next claim (as StateTransportGrpcTest.
// InboundGateHandsASilentHoldersIdOver).
TEST(StateTransportWsTest, InboundGateHandsASilentHoldersIdOver) {
  cvc::app aS, aB, aB2;
  cvc::state_transport_ws S, tB, tB2;
  auto gate = std::make_shared<own_prefix_gate>();
  gate->set_takeover_after(std::chrono::milliseconds(1000));
  S.set_inbound_gate(gate);
  // No probes: a holder that sends nothing is silent.
  S.set_ping_interval(std::chrono::minutes(10));
  tB.set_ping_interval(std::chrono::minutes(10));
  std::mutex mu;
  std::vector<std::string> closed;
  S.set_on_connection_closed([&](const std::string &id) {
    std::lock_guard<std::mutex> lk(mu);
    closed.push_back(id);
  });
  const auto closed_now = [&] {
    std::lock_guard<std::mutex> lk(mu);
    return closed;
  };
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);

  cvc::state_cluster_shard sS(aS, "C", "S");
  cvc::state_cluster_shard sB(aB, "C", "B");
  cvc::state_cluster_shard sB2(aB2, "C", "B");
  for (cvc::state_cluster_shard *s : {&sS, &sB, &sB2})
    s->attach();
  S.register_shard(&sS);
  tB.register_shard(&sB);
  tB2.register_shard(&sB2);

  ASSERT_TRUE(tB.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return gate->holder("B") != nullptr; }, std::chrono::milliseconds(3000)));
  std::this_thread::sleep_for(std::chrono::milliseconds(1500)); // B is silent past the takeover
  ASSERT_TRUE(tB2.connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  EXPECT_TRUE(
      wait_until([&] { return gate->total_takeovers() == 1; }, std::chrono::milliseconds(3000)))
      << "the second claim takes the silent holder's id";

  tB2.publish(value_mutation("B", 20, "x.B.new", "2"));
  EXPECT_TRUE(
      wait_until([&] { return value_at(aS, "x.B.new") == "2"; }, std::chrono::milliseconds(3000)));
  tB.publish(value_mutation("B", 10, "x.B.old", "1"));
  EXPECT_TRUE(
      wait_until([&] { return S.total_inbound_rejected() == 1; }, std::chrono::milliseconds(3000)))
      << "the displaced connection speaks no more";
  EXPECT_EQ(value_at(aS, "x.B.old"), "");

  tB.stop();
  ASSERT_TRUE(
      wait_until([&] { return S.connection_count() == 1; }, std::chrono::milliseconds(3000)));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  EXPECT_TRUE(closed_now().empty()) << "the displaced connection's close is not B leaving";
  tB2.stop();
  EXPECT_TRUE(wait_until([&] { return closed_now() == std::vector<std::string>{"B"}; },
                         std::chrono::milliseconds(3000)))
      << "the holder's close is";

  S.stop();
}

#if defined(CVC_ENABLE_GRPC)
// The WS<->gRPC bridge (the wasm-interop payoff): a relay runs a gRPC acceptor AND a WebSocket
// acceptor over the SAME shard, bridged both ways. A native WS client and a native gRPC client each
// reach the other — exactly what a browser (WS) client and a native (gRPC) client will do in one
// room, which is the whole point of carrying the identical Frame wire on both transports.
// One inbound gate on a relay's two transports: a pid held over gRPC cannot be claimed over WS
// until its gRPC stream closes.
TEST(StateTransportWsTest, InboundGateSpansBothTransports) {
  cvc::app aR, aG, aW;
  cvc::state_transport_grpc G, gB;
  cvc::state_transport_ws W, wB;
  auto gate = std::make_shared<own_prefix_gate>();
  G.set_inbound_gate(gate);
  W.set_inbound_gate(gate);
  G.start("127.0.0.1:0", "relay", "C");
  W.start("127.0.0.1:0", "relay", "C");
  G.set_relay(true);
  W.set_relay(true);
  cvc::state_cluster_shard sR(aR, "C", "relay");
  sR.attach();
  G.register_shard(&sR);
  W.register_shard(&sR);

  cvc::state_cluster_shard sG(aG, "C", "B");
  cvc::state_cluster_shard sW(aW, "C", "B");
  sG.attach();
  sW.attach();
  gB.start("127.0.0.1:0", "B", "C");
  gB.register_shard(&sG);
  wB.register_shard(&sW);
  ASSERT_TRUE(gB.connect_to_peer(G.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return gate->holder("B") != nullptr; }, std::chrono::milliseconds(3000)));
  ASSERT_TRUE(wB.connect_to_peer(ws(W.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(W, 1, std::chrono::milliseconds(3000)));

  wB.publish(value_mutation("B", 20, "x.B.ws", "1"));
  EXPECT_TRUE(
      wait_until([&] { return W.total_inbound_rejected() == 1; }, std::chrono::milliseconds(3000)))
      << "B is held over gRPC";
  EXPECT_EQ(value_at(aR, "x.B.ws"), "");

  gB.stop();
  ASSERT_TRUE(
      wait_until([&] { return gate->holder("B") == nullptr; }, std::chrono::milliseconds(3000)));
  wB.publish(value_mutation("B", 21, "x.B.ws2", "2"));
  EXPECT_TRUE(
      wait_until([&] { return value_at(aR, "x.B.ws2") == "2"; }, std::chrono::milliseconds(3000)))
      << "free again once the gRPC stream closed";

  wB.stop();
  G.unregister_shard(&sR);
  W.unregister_shard(&sR);
  W.stop();
  G.stop();
}

TEST(StateTransportWsTest, BridgeWsAndGrpcClientsShareARoom) {
  cvc::app aRelay, aWs, aGrpc;

  // Relay: both backends over one shared shard, each relaying, bridged to each other.
  cvc::state_transport_grpc G;
  cvc::state_transport_ws W;
  G.start("127.0.0.1:0", "relay", "C");
  W.start("127.0.0.1:0", "relay", "C");
  G.set_relay(true);
  W.set_relay(true);
  G.set_bridge(&W);
  W.set_bridge(&G);
  cvc::state_cluster_shard sR(aRelay, "C", "relay");
  sR.attach();
  G.register_shard(&sR);
  W.register_shard(&sR);

  // A WebSocket client (dials with no local acceptor — the browser topology).
  cvc::state_transport_ws wc;
  cvc::state_cluster_shard sWs(aWs, "C", "wsclient");
  sWs.attach();
  wc.register_shard(&sWs);
  ASSERT_TRUE(wc.connect_to_peer(ws(W.listen_address()), std::chrono::milliseconds(2000)));

  // A gRPC client.
  cvc::state_transport_grpc gc;
  gc.start("127.0.0.1:0", "grpcclient", "C");
  cvc::state_cluster_shard sGrpc(aGrpc, "C", "grpcclient");
  sGrpc.attach();
  gc.register_shard(&sGrpc);
  ASSERT_TRUE(gc.connect_to_peer(G.listen_address(), std::chrono::milliseconds(2000)));

  ASSERT_TRUE(wait_until([&] { return G.connection_count() >= 1 && W.connection_count() >= 1; },
                         std::chrono::milliseconds(2000)));

  // WS client writes -> reaches the gRPC client through the bridge.
  cvc::state::instance(aWs)("bridge.ws.k").value(std::string("from-ws"));
  wc.pump_all();
  wc.flush();
  EXPECT_TRUE(
      wait_until([&] { return cvc::state::instance(aGrpc)("bridge.ws.k").value() == "from-ws"; },
                 std::chrono::milliseconds(3000)));
  EXPECT_EQ(cvc::state::instance(aGrpc)("bridge.ws.k").value(), "from-ws");

  // gRPC client writes -> reaches the WS client through the bridge.
  cvc::state::instance(aGrpc)("bridge.grpc.k").value(std::string("from-grpc"));
  gc.pump_all();
  gc.flush();
  EXPECT_TRUE(
      wait_until([&] { return cvc::state::instance(aWs)("bridge.grpc.k").value() == "from-grpc"; },
                 std::chrono::milliseconds(3000)));
  EXPECT_EQ(cvc::state::instance(aWs)("bridge.grpc.k").value(), "from-grpc");

  wc.stop();
  gc.stop();
  W.stop();
  G.stop();
}

// The interest gate covers the bridge leg in both directions: with the relay's shard taking only
// "conf", a client's ui.docs.* write is neither re-fanned nor bridged to the other protocol, while
// its conf.* write crosses.
TEST(StateTransportWsTest, BridgeLegHonoursGate) {
  cvc::app aRelay, aWs, aGrpc;
  cvc::state_transport_grpc G;
  cvc::state_transport_ws W;
  G.start("127.0.0.1:0", "relay", "C");
  W.start("127.0.0.1:0", "relay", "C");
  G.set_relay(true);
  W.set_relay(true);
  G.set_relay_requires_interest(true);
  W.set_relay_requires_interest(true);
  G.set_bridge(&W);
  W.set_bridge(&G);
  cvc::state_cluster_shard sR(aRelay, "C", "relay");
  sR.add_interest("conf");
  sR.set_enforce_interest(true);
  sR.attach();
  G.register_shard(&sR);
  W.register_shard(&sR);

  // Neither client enforces interest, so what one lacks was withheld by the relay.
  cvc::state_transport_ws wc;
  cvc::state_cluster_shard sWs(aWs, "C", "wsclient");
  sWs.attach();
  wc.register_shard(&sWs);
  ASSERT_TRUE(wc.connect_to_peer(ws(W.listen_address()), std::chrono::milliseconds(2000)));
  cvc::state_transport_grpc gc;
  gc.start("127.0.0.1:0", "grpcclient", "C");
  cvc::state_cluster_shard sGrpc(aGrpc, "C", "grpcclient");
  sGrpc.attach();
  gc.register_shard(&sGrpc);
  ASSERT_TRUE(gc.connect_to_peer(G.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_until([&] { return G.connection_count() >= 1 && W.connection_count() >= 1; },
                         std::chrono::milliseconds(2000)));

  // WS -> gRPC. The WS reader withholds or bridges each frame in order, onto one gRPC stream.
  write_value(aWs, "ui.docs.w", "from-ws");
  write_value(aWs, "conf.w", "from-ws");
  wc.pump_all();
  wc.flush();
  ASSERT_TRUE(wait_until([&] { return value_at(aGrpc, "conf.w") == "from-ws"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(value_at(aGrpc, "ui.docs.w"), "");
  EXPECT_GE(W.total_relay_withheld(), 1u);

  // gRPC -> WS.
  write_value(aGrpc, "ui.docs.g", "from-grpc");
  write_value(aGrpc, "conf.g", "from-grpc");
  gc.pump_all();
  gc.flush();
  ASSERT_TRUE(wait_until([&] { return value_at(aWs, "conf.g") == "from-grpc"; },
                         std::chrono::milliseconds(3000)));
  EXPECT_EQ(value_at(aWs, "ui.docs.g"), "");
  EXPECT_GE(G.total_relay_withheld(), 1u);

  wc.stop();
  gc.stop();
  W.stop();
  G.stop();
}

// The bridge leg goes through the destination transport's publish(), so it honours THAT
// transport's registry: the WS client's filter denies x.secret, which a gRPC client writes.
TEST(StateTransportWsTest, BridgeLegHonorsDestinationRegistry) {
  cvc::app aRelay, aWs, aGrpc;
  cvc::state_transport_grpc G;
  cvc::state_transport_ws W;
  G.start("127.0.0.1:0", "relay", "C");
  W.start("127.0.0.1:0", "relay", "C");
  G.set_relay(true);
  W.set_relay(true);
  G.set_bridge(&W);
  W.set_bridge(&G);
  cvc::state_cluster_shard sR(aRelay, "C", "relay");
  sR.attach();
  G.register_shard(&sR);
  W.register_shard(&sR);

  cvc::state_transport_ws wc;
  cvc::state_cluster_shard sWs(aWs, "C", "wsclient");
  sWs.attach();
  wc.register_shard(&sWs);
  ASSERT_TRUE(wc.connect_to_peer(ws(W.listen_address()), std::chrono::milliseconds(2000)));
  cvc::state_transport_grpc gc;
  gc.start("127.0.0.1:0", "grpcclient", "C");
  cvc::state_cluster_shard sGrpc(aGrpc, "C", "grpcclient");
  sGrpc.attach();
  gc.register_shard(&sGrpc);
  ASSERT_TRUE(gc.connect_to_peer(G.listen_address(), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(
      wait_until([&] { return G.connection_count() >= 1; }, std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(W, 1, std::chrono::milliseconds(2000)));
  W.peers().add_peer("wsclient", "C");
  ASSERT_TRUE(W.peers().set_filter("wsclient", std::make_shared<deny_prefix_filter>("x.secret")));

  write_value(aGrpc, "x.secret", "s");
  write_value(aGrpc, "x.pub", "p");
  gc.pump_all();
  gc.flush();
  ASSERT_TRUE(
      wait_until([&] { return value_at(aWs, "x.pub") == "p"; }, std::chrono::milliseconds(3000)));
  EXPECT_EQ(value_at(aWs, "x.secret"), "");
  EXPECT_EQ(value_at(aRelay, "x.secret"), "s") << "the relay itself still ingested it";
  EXPECT_GE(deliveries_filtered(W, "wsclient"), 1u);

  wc.stop();
  gc.stop();
  W.stop();
  G.stop();
}
#endif // CVC_ENABLE_GRPC

// The media egress shaper is asked after the gate, per receiver: one gets a variant (its own
// smaller copy), one gets nothing, one the frame as sent. Each delivery counts on that receiver's
// link (state_link_stats media_sent), and a frame shaped out is not a link drop: the rung
// controller reads media_dropped as congestion, and must not see its own off rung as one.
TEST(StateTransportWsTest, RelayMediaShaperSendsEachReceiverItsShape) {
  std::mutex mu;
  std::vector<cvc::ws_media_frame> gotB, gotD;
  std::atomic<int> gotC{0};
  cvc::app aA, aB, aC, aD;
  cvc::state_transport_ws S, tA, tB, tC, tD;
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  cvc::media_router mr;
  mr.add_endpoint(&S);
  auto small = std::make_shared<cvc::media_frame>();
  small->origin_node_id = "A";
  small->stream_id = "camera";
  small->codec = "mjpeg";
  small->width = 80;
  small->height = 60;
  small->seq = 1;
  small->payload = {0xff, 0xd8, 0xff, 0xd9};
  S.set_media_shaper([&](const cvc::media_frame &, const std::string &receiver) {
    cvc::media_shape s;
    if (receiver == "B")
      s.variant = small;
    else if (receiver == "C1")
      s.drop = true;
    return s;
  });

  cvc::state_cluster_shard sA(aA, "C", "A"), sB(aB, "C", "B"), sC(aC, "C", "C1"), sD(aD, "C", "D");
  for (cvc::state_cluster_shard *s : {&sA, &sB, &sC, &sD})
    s->attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);
  tC.register_shard(&sC);
  tD.register_shard(&sD);
  tB.set_on_media([&](const cvc::ws_media_frame &m) {
    std::lock_guard<std::mutex> lk(mu);
    gotB.push_back(m);
  });
  tC.set_on_media([&](const cvc::ws_media_frame &) { gotC.fetch_add(1); });
  tD.set_on_media([&](const cvc::ws_media_frame &m) {
    std::lock_guard<std::mutex> lk(mu);
    gotD.push_back(m);
  });
  for (cvc::state_transport_ws *t : {&tA, &tB, &tC, &tD})
    ASSERT_TRUE(t->connect_to_peer(ws(S.listen_address()), std::chrono::milliseconds(2000)));
  ASSERT_TRUE(wait_identified(S, 4, std::chrono::milliseconds(2000)));

  cvc::ws_media_frame m;
  m.origin_node_id = "A";
  m.stream_id = "camera";
  m.codec = "mjpeg";
  m.width = 320;
  m.height = 240;
  m.seq = 1;
  m.payload.assign(2000, 0x5a);
  tA.publish_media_frame(m);
  ASSERT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(mu);
        return !gotB.empty() && !gotD.empty();
      },
      std::chrono::milliseconds(3000)));
  ASSERT_TRUE(wait_until([&] { return S.total_media_shape_dropped() == 1; },
                         std::chrono::milliseconds(3000)));
  {
    std::lock_guard<std::mutex> lk(mu);
    EXPECT_EQ(gotB[0].width, 80u) << "B gets its variant";
    EXPECT_EQ(gotB[0].payload.size(), 4u);
    EXPECT_EQ(gotD[0].width, 320u) << "D gets the frame as sent";
    EXPECT_EQ(gotD[0].payload.size(), 2000u);
  }
  EXPECT_EQ(gotC.load(), 0) << "C gets nothing";
  EXPECT_EQ(S.total_media_shaped(), 1u);
  std::map<std::string, cvc::state_link_stats::counters> by;
  for (const cvc::state_link_report &l : S.link_reports())
    by[l.remote_node_id] = l.stats;
  EXPECT_EQ(by["B"].media_sent, 1u);
  EXPECT_EQ(by["D"].media_sent, 1u);
  EXPECT_EQ(by["C1"].media_sent, 0u) << "a shaped-out frame is not a delivery";
  EXPECT_EQ(by["C1"].media_dropped, 0u) << "nor a drop";

  for (cvc::state_transport_ws *t : {&tA, &tB, &tC, &tD})
    t->stop();
  S.stop();
}

// ── Relay byte streams (docs/roadmap/RELAY_STREAMS.md, X8a) ──

namespace {

using cvc::relay_stream_code;
using cvc::relay_stream_frame;
using frame_kind = cvc::relay_stream_frame::kind;
using ms = std::chrono::milliseconds;

// A 16-byte stream id, distinct for each N.
std::string stream_id(int n) {
  std::string id(cvc::kRelayStreamIdBytes, 'x');
  id[0] = static_cast<char>(n & 0xff);
  id[1] = static_cast<char>((n >> 8) & 0xff);
  return id;
}

// A relay in room "r" that carries streams between the pids in `joined`, its inbound gate binding
// each pid to one connection.
struct stream_relay_fixture {
  explicit stream_relay_fixture(cvc::relay_stream_limits limits = cvc::relay_stream_limits())
      : table(std::make_shared<cvc::relay_streams>(limits)) {
    table->set_admit([this](const cvc::relay_stream_request &r, std::string &why) {
      std::lock_guard<std::mutex> lk(mu);
      if (r.room != "r" || !joined.count(r.from_pid) || !joined.count(r.to_pid)) {
        why = "both ends must be joined";
        return relay_stream_code::refused;
      }
      return relay_stream_code::none;
    });
    S.set_inbound_gate(gate);
    S.set_stream_relay(table);
    S.start("127.0.0.1:0", "S", "C");
  }
  ~stream_relay_fixture() { S.stop(); }
  void join(const std::string &pid) {
    std::lock_guard<std::mutex> lk(mu);
    joined.insert(pid);
  }

  std::mutex mu;
  std::set<std::string> joined;
  std::shared_ptr<cvc::state_inbound_gate> gate = std::make_shared<cvc::state_inbound_gate>();
  std::shared_ptr<cvc::relay_streams> table;
  cvc::state_transport_ws S;
};

// The stream frames a participant was sent, kept for the test to wait on, unless `hook` (set
// before connecting, called on the transport's reader) takes one.
class stream_inbox {
public:
  void take(relay_stream_frame &&f) {
    if (hook && hook(f))
      return;
    {
      std::lock_guard<std::mutex> lk(_mu);
      _frames.push_back(std::move(f));
    }
    _cv.notify_all();
  }
  // The first frame of kind K for stream ID, waiting up to TO.
  bool wait(frame_kind k, const std::string &id, relay_stream_frame *out = nullptr,
            ms to = ms(10000)) {
    std::unique_lock<std::mutex> lk(_mu);
    const auto found = [&] {
      for (const relay_stream_frame &f : _frames)
        if (f.type == k && f.stream_id == id) {
          if (out)
            *out = f;
          return true;
        }
      return false;
    };
    return _cv.wait_for(lk, to, found);
  }
  // How stream ID was closed (none when no close came within TO), and why.
  relay_stream_code wait_close(const std::string &id, std::string *reason = nullptr,
                               ms to = ms(10000)) {
    relay_stream_frame f;
    if (!wait(frame_kind::close, id, &f, to))
      return relay_stream_code::none;
    if (reason)
      *reason = f.reason;
    return f.code;
  }
  std::size_t count(frame_kind k, const std::string &id) {
    std::lock_guard<std::mutex> lk(_mu);
    return static_cast<std::size_t>(
        std::count_if(_frames.begin(), _frames.end(), [&](const relay_stream_frame &f) {
          return f.type == k && f.stream_id == id;
        }));
  }

  std::function<bool(relay_stream_frame &)> hook;

private:
  std::mutex _mu;
  std::condition_variable _cv;
  std::vector<relay_stream_frame> _frames;
};

// A participant dialed to the relay over WebSocket as PID.
class stream_peer : public stream_inbox {
public:
  explicit stream_peer(const std::string &pid) : _pid(pid), _shard(_app, "C", pid) {
    _shard.attach();
    t.register_shard(&_shard);
    t.set_on_stream_frame([this](relay_stream_frame &&f) { take(std::move(f)); });
  }
  ~stream_peer() { t.stop(); }

  bool connect(stream_relay_fixture &r) {
    return t.connect_to_peer(ws(r.S.listen_address()), ms(2000)) &&
           wait_until([&] { return r.gate->holder(_pid) != nullptr; }, ms(3000));
  }
  void send(relay_stream_frame f) { ASSERT_EQ(t.send_stream_frame(std::move(f)), 1u); }

  cvc::state_transport_ws t;

private:
  std::string _pid;
  cvc::app _app;
  cvc::state_cluster_shard _shard;
};

} // namespace

// Two participants stream 100 MiB through the relay while the receiver grants credit slowly: a
// 1 MiB window, topped up as it consumes. Every byte arrives, in order, the opener's `done`
// follows its last data, and the relay never holds more of the stream queued than the window.
TEST(StateTransportWsTest, StreamCarries100MiBInOrderWithinTheWindow) {
  constexpr std::uint64_t kTotal = 100ull << 20;
  constexpr std::uint64_t kWindow = 1ull << 20;
  constexpr std::uint32_t kChunk = 64u << 10;
  stream_relay_fixture R;
  R.join("A");
  R.join("B");
  // The bytes at offset i are pat[i % kPeriod]: a period that no chunk size divides.
  constexpr std::size_t kPeriod = (1u << 20) + 7;
  std::string pat(kPeriod + kChunk, '\0');
  std::mt19937 rng(42);
  for (char &c : pat)
    c = static_cast<char>(rng() & 0xff);
  const std::string id = stream_id(1);

  // What the two peers' hooks share with the test, declared first so it outlives their readers.
  std::mutex amu, bmu;
  std::condition_variable acv, bcv;
  std::uint64_t credit = 0;
  std::deque<relay_stream_frame> chunks;
  std::atomic<std::uint64_t> delivered{0}, deliveredAtClose{0};
  stream_peer A("A"), B("B");
  // A: the opener, sending within the credit B grants.
  A.hook = [&](relay_stream_frame &f) {
    if (f.type != frame_kind::credit)
      return false;
    {
      std::lock_guard<std::mutex> lk(amu);
      credit += f.credit;
    }
    acv.notify_all();
    return true;
  };
  // B: the receiver. Its reader hands each chunk to a consumer that checks it, sleeps now and
  // then, and grants credit for what it took.
  B.hook = [&](relay_stream_frame &f) {
    if (f.type == frame_kind::close)
      deliveredAtClose = delivered.load();
    if (f.type != frame_kind::data)
      return false;
    delivered += f.bytes.size();
    {
      std::lock_guard<std::mutex> lk(bmu);
      chunks.push_back(std::move(f));
    }
    bcv.notify_all();
    return true;
  };
  ASSERT_TRUE(A.connect(R));
  ASSERT_TRUE(B.connect(R));

  A.send(cvc::relay_stream_open(id, "r", "B", "file.bin 0-100MiB", kChunk));
  relay_stream_frame open;
  ASSERT_TRUE(B.wait(frame_kind::open, id, &open));
  EXPECT_EQ(open.from_pid, "A") << "the relay names the opener";
  EXPECT_EQ(open.room, "r");
  EXPECT_EQ(open.meta, "file.bin 0-100MiB");
  EXPECT_EQ(open.max_chunk, kChunk);
  B.send(cvc::relay_stream_credit(id, kWindow));

  std::atomic<bool> stop{false};
  std::atomic<std::uint64_t> consumed{0};
  std::uint64_t nextSeq = 0; // the consumer's, read after it is joined
  bool inOrder = true;
  std::thread consumer([&] {
    std::uint64_t ungranted = 0, sinceNap = 0;
    while (consumed < kTotal && !stop) {
      relay_stream_frame f;
      {
        std::unique_lock<std::mutex> lk(bmu);
        if (!bcv.wait_for(lk, ms(100), [&] { return !chunks.empty(); }))
          continue;
        f = std::move(chunks.front());
        chunks.pop_front();
      }
      const std::size_t at = static_cast<std::size_t>(consumed.load() % kPeriod);
      if (f.seq != nextSeq++ || f.bytes.size() > kChunk ||
          std::memcmp(f.bytes.data(), pat.data() + at, f.bytes.size()) != 0)
        inOrder = false;
      consumed += f.bytes.size();
      ungranted += f.bytes.size();
      sinceNap += f.bytes.size();
      if (sinceNap >= (1u << 20)) { // slow: a nap each MiB
        sinceNap = 0;
        std::this_thread::sleep_for(ms(3));
      }
      if (ungranted >= (256u << 10)) {
        B.send(cvc::relay_stream_credit(id, ungranted));
        ungranted = 0;
      }
    }
  });

  std::uint64_t sent = 0, seq = 0;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(5);
  while (sent < kTotal && std::chrono::steady_clock::now() < deadline) {
    std::uint64_t n = 0;
    {
      std::unique_lock<std::mutex> lk(amu);
      acv.wait_for(lk, ms(100), [&] { return credit > 0; });
      n = (std::min)({credit, kTotal - sent, static_cast<std::uint64_t>(kChunk)});
      credit -= n;
    }
    if (n == 0)
      continue;
    const std::size_t at = static_cast<std::size_t>(sent % kPeriod);
    A.send(cvc::relay_stream_data(id, seq++, pat.substr(at, static_cast<std::size_t>(n))));
    sent += n;
  }
  ASSERT_EQ(sent, kTotal) << "credit stopped coming";
  A.send(cvc::relay_stream_close(id, relay_stream_code::done));

  EXPECT_EQ(B.wait_close(id, nullptr, ms(60000)), relay_stream_code::done);
  EXPECT_EQ(deliveredAtClose.load(), kTotal) << "the close follows the last data";
  EXPECT_TRUE(wait_until([&] { return consumed >= kTotal; }, ms(60000)));
  stop = true;
  consumer.join();
  EXPECT_EQ(consumed.load(), kTotal);
  EXPECT_TRUE(inOrder) << "every byte in order";
  EXPECT_EQ(nextSeq, seq);

  EXPECT_EQ(R.table->total_bytes(), kTotal);
  EXPECT_EQ(R.table->total_closed(relay_stream_code::done), 1u);
  EXPECT_EQ(R.table->open_count(), 0u);
  EXPECT_GT(R.table->peak_stream_queued(), 0u);
  EXPECT_LE(R.table->peak_stream_queued(), kWindow)
      << "the relay holds no more of a stream than its window";
  EXPECT_EQ(A.count(frame_kind::close, id), 0u) << "the opener's own close is not echoed";
}

// An open to a participant that is not joined, or not connected, is refused, and the relay sends
// the would-be receiver nothing. So is an open from one that is not joined.
TEST(StateTransportWsTest, StreamToAPidNotJoinedIsRefused) {
  stream_relay_fixture R;
  R.join("A");
  R.join("B");
  stream_peer A("A"), B("B"), C("C");
  ASSERT_TRUE(A.connect(R));
  ASSERT_TRUE(B.connect(R));
  ASSERT_TRUE(C.connect(R));

  A.send(cvc::relay_stream_open(stream_id(1), "r", "C"));     // connected, not joined
  A.send(cvc::relay_stream_open(stream_id(2), "r", "Z"));     // neither
  A.send(cvc::relay_stream_open(stream_id(3), "other", "B")); // another room
  C.send(cvc::relay_stream_open(stream_id(4), "r", "B"));     // from one not joined
  std::string why;
  EXPECT_EQ(A.wait_close(stream_id(1), &why), relay_stream_code::refused);
  EXPECT_EQ(why, "both ends must be joined");
  EXPECT_EQ(A.wait_close(stream_id(2)), relay_stream_code::refused);
  EXPECT_EQ(A.wait_close(stream_id(3)), relay_stream_code::refused);
  EXPECT_EQ(C.wait_close(stream_id(4)), relay_stream_code::refused);

  // Joined, a stream to the same pid goes through.
  R.join("C");
  A.send(cvc::relay_stream_open(stream_id(5), "r", "C"));
  EXPECT_TRUE(C.wait(frame_kind::open, stream_id(5)));
  EXPECT_EQ(C.count(frame_kind::open, stream_id(1)), 0u) << "a refused open reaches no one";
  EXPECT_EQ(B.count(frame_kind::open, stream_id(4)), 0u);
  EXPECT_EQ(R.table->total_refused(), 4u);
  EXPECT_EQ(R.table->total_opened(), 1u);
}

// The relay checks each stream's data against the credit, the order and the window: data past the
// credit closes the stream `flow` at both ends, and so on.
TEST(StateTransportWsTest, StreamDataPastTheCreditClosesItWithFlow) {
  cvc::relay_stream_limits limits;
  limits.window_max = 1000;
  stream_relay_fixture R(limits);
  R.join("A");
  R.join("B");
  stream_peer A("A"), B("B");
  ASSERT_TRUE(A.connect(R));
  ASSERT_TRUE(B.connect(R));

  const auto opened = [&](const std::string &id) {
    A.send(cvc::relay_stream_open(id, "r", "B"));
    return B.wait(frame_kind::open, id);
  };
  // Past the credit: flow.
  ASSERT_TRUE(opened(stream_id(1)));
  B.send(cvc::relay_stream_credit(stream_id(1), 100));
  ASSERT_TRUE(A.wait(frame_kind::credit, stream_id(1)));
  A.send(cvc::relay_stream_data(stream_id(1), 0, std::string(60, 'a')));
  A.send(cvc::relay_stream_data(stream_id(1), 1, std::string(41, 'b')));
  EXPECT_EQ(A.wait_close(stream_id(1)), relay_stream_code::flow);
  EXPECT_EQ(B.wait_close(stream_id(1)), relay_stream_code::flow);

  // Before any credit: flow too.
  ASSERT_TRUE(opened(stream_id(2)));
  A.send(cvc::relay_stream_data(stream_id(2), 0, "x"));
  EXPECT_EQ(A.wait_close(stream_id(2)), relay_stream_code::flow);
  EXPECT_EQ(B.wait_close(stream_id(2)), relay_stream_code::flow);

  // Out of order: error.
  ASSERT_TRUE(opened(stream_id(3)));
  B.send(cvc::relay_stream_credit(stream_id(3), 100));
  ASSERT_TRUE(A.wait(frame_kind::credit, stream_id(3)));
  A.send(cvc::relay_stream_data(stream_id(3), 1, "x"));
  std::string why;
  EXPECT_EQ(A.wait_close(stream_id(3), &why), relay_stream_code::error);
  EXPECT_EQ(why, "data out of order: seq 1, expected 0");

  // Credit past the window: limit.
  ASSERT_TRUE(opened(stream_id(4)));
  B.send(cvc::relay_stream_credit(stream_id(4), 600));
  B.send(cvc::relay_stream_credit(stream_id(4), 401));
  EXPECT_EQ(B.wait_close(stream_id(4)), relay_stream_code::limit);
  EXPECT_EQ(A.wait_close(stream_id(4)), relay_stream_code::limit);
  EXPECT_EQ(A.count(frame_kind::credit, stream_id(4)), 1u) << "only the credit within the window";

  // A receiver's close reaches the opener with its code and reason.
  ASSERT_TRUE(opened(stream_id(5)));
  B.send(cvc::relay_stream_close(stream_id(5), relay_stream_code::refused, "no room"));
  EXPECT_EQ(A.wait_close(stream_id(5), &why), relay_stream_code::refused);
  EXPECT_EQ(why, "no room");

  EXPECT_EQ(R.table->total_closed(relay_stream_code::flow), 2u);
  EXPECT_EQ(R.table->total_closed(relay_stream_code::error), 1u);
  EXPECT_EQ(R.table->total_closed(relay_stream_code::limit), 1u);
  EXPECT_EQ(R.table->total_closed(relay_stream_code::refused), 1u);
  EXPECT_TRUE(wait_until([&] { return R.table->open_count() == 0; }, ms(3000)));
}

// When either end's connection goes, its streams close and the other end hears `gone`.
TEST(StateTransportWsTest, StreamClosesWithGoneWhenAnEndDisconnects) {
  stream_relay_fixture R;
  for (const char *p : {"A", "B", "C"})
    R.join(p);
  stream_peer A("A"), B("B"), C("C");
  ASSERT_TRUE(A.connect(R));
  ASSERT_TRUE(B.connect(R));
  ASSERT_TRUE(C.connect(R));

  // A opens to B; B opens to C.
  A.send(cvc::relay_stream_open(stream_id(1), "r", "B"));
  ASSERT_TRUE(B.wait(frame_kind::open, stream_id(1)));
  B.send(cvc::relay_stream_credit(stream_id(1), 1000));
  B.send(cvc::relay_stream_open(stream_id(2), "r", "C"));
  ASSERT_TRUE(C.wait(frame_kind::open, stream_id(2)));
  C.send(cvc::relay_stream_credit(stream_id(2), 1000));
  ASSERT_TRUE(A.wait(frame_kind::credit, stream_id(1)));
  ASSERT_TRUE(B.wait(frame_kind::credit, stream_id(2)));
  EXPECT_EQ(R.table->open_count(), 2u);

  A.t.stop(); // the opener goes
  EXPECT_EQ(B.wait_close(stream_id(1)), relay_stream_code::gone);
  C.t.stop(); // the receiver goes
  EXPECT_EQ(B.wait_close(stream_id(2)), relay_stream_code::gone);
  EXPECT_TRUE(wait_until([&] { return R.table->open_count() == 0; }, ms(3000)));
  EXPECT_EQ(R.table->total_closed(relay_stream_code::gone), 2u);
}

// The open limits: streams open each way, opens a minute, meta and chunk sizes, and the first
// credit's deadline.
TEST(StateTransportWsTest, StreamOpensAreHeldToTheLimits) {
  cvc::relay_stream_limits limits;
  limits.streams_out = 2;
  limits.streams_in = 2;
  limits.opens_per_minute = 5;
  limits.chunk_max = 1000;
  stream_relay_fixture R(limits);
  for (const char *p : {"A", "B", "C"})
    R.join(p);
  stream_peer A("A"), B("B"), C("C");
  ASSERT_TRUE(A.connect(R));
  ASSERT_TRUE(B.connect(R));
  ASSERT_TRUE(C.connect(R));
  std::string why;

  // Two streams out of A, and a third refused.
  A.send(cvc::relay_stream_open(stream_id(1), "r", "B"));
  A.send(cvc::relay_stream_open(stream_id(2), "r", "B"));
  ASSERT_TRUE(B.wait(frame_kind::open, stream_id(1)));
  ASSERT_TRUE(B.wait(frame_kind::open, stream_id(2)));
  A.send(cvc::relay_stream_open(stream_id(3), "r", "C"));
  EXPECT_EQ(A.wait_close(stream_id(3), &why), relay_stream_code::limit);
  EXPECT_EQ(why, "2 streams open already");
  // Two streams into B, and a third refused.
  C.send(cvc::relay_stream_open(stream_id(4), "r", "B"));
  EXPECT_EQ(C.wait_close(stream_id(4), &why), relay_stream_code::limit);
  EXPECT_EQ(why, "B has 2 streams open");
  // An open's meta and chunk.
  C.send(cvc::relay_stream_open(stream_id(5), "r", "A", std::string(4097, 'm')));
  EXPECT_EQ(C.wait_close(stream_id(5)), relay_stream_code::limit);
  C.send(cvc::relay_stream_open(stream_id(6), "r", "A", std::string(), 1001));
  EXPECT_EQ(C.wait_close(stream_id(6)), relay_stream_code::limit);
  // A data chunk over the stream's max_chunk.
  C.send(cvc::relay_stream_open(stream_id(7), "r", "A", std::string(), 10));
  ASSERT_TRUE(A.wait(frame_kind::open, stream_id(7)));
  A.send(cvc::relay_stream_credit(stream_id(7), 100));
  ASSERT_TRUE(C.wait(frame_kind::credit, stream_id(7)));
  C.send(cvc::relay_stream_data(stream_id(7), 0, std::string(11, 'c')));
  EXPECT_EQ(C.wait_close(stream_id(7)), relay_stream_code::limit);

  // Opens a minute: A has made three (one refused); closing its streams frees them, not its
  // opens.
  A.send(cvc::relay_stream_close(stream_id(1), relay_stream_code::done));
  A.send(cvc::relay_stream_close(stream_id(2), relay_stream_code::done));
  EXPECT_EQ(B.wait_close(stream_id(2)), relay_stream_code::done);
  A.send(cvc::relay_stream_open(stream_id(8), "r", "C"));
  A.send(cvc::relay_stream_open(stream_id(9), "r", "C"));
  ASSERT_TRUE(C.wait(frame_kind::open, stream_id(8)));
  ASSERT_TRUE(C.wait(frame_kind::open, stream_id(9)));
  A.send(cvc::relay_stream_close(stream_id(8), relay_stream_code::done));
  ASSERT_EQ(C.wait_close(stream_id(8)), relay_stream_code::done);
  A.send(cvc::relay_stream_open(stream_id(10), "r", "C"));
  EXPECT_EQ(A.wait_close(stream_id(10), &why), relay_stream_code::limit);
  EXPECT_EQ(why, "over 5 opens a minute");

  // An id its opener has open already is refused, and the open stream is left alone.
  A.send(cvc::relay_stream_open(stream_id(9), "r", "B"));
  EXPECT_EQ(A.wait_close(stream_id(9), &why), relay_stream_code::error);
  EXPECT_EQ(why, "the stream id is in use");
  EXPECT_EQ(C.count(frame_kind::close, stream_id(9)), 0u);
  EXPECT_EQ(B.count(frame_kind::open, stream_id(9)), 0u);
  EXPECT_EQ(R.table->total_opened(), 5u);
  EXPECT_EQ(R.table->open_count(), 1u); // A's stream 9
}

// An open the receiver never grants credit is closed `refused` at both ends once the first
// credit is overdue.
TEST(StateTransportWsTest, StreamWithNoFirstCreditIsRefused) {
  cvc::relay_stream_limits limits;
  limits.credit_timeout = ms(300);
  stream_relay_fixture R(limits);
  R.join("A");
  R.join("B");
  stream_peer A("A"), B("B");
  ASSERT_TRUE(A.connect(R));
  ASSERT_TRUE(B.connect(R));
  A.send(cvc::relay_stream_open(stream_id(1), "r", "B"));
  ASSERT_TRUE(B.wait(frame_kind::open, stream_id(1)));
  std::string why;
  EXPECT_EQ(A.wait_close(stream_id(1), &why), relay_stream_code::refused);
  EXPECT_EQ(why, "no credit in 300 ms");
  EXPECT_EQ(B.wait_close(stream_id(1)), relay_stream_code::refused);
  EXPECT_EQ(R.table->open_count(), 0u);
}

// A receiver that grants credit but does not read lets the relay's queue for it grow: past the
// cap, its streams close `limit`, and its connection stays.
TEST(StateTransportWsTest, StreamQueueLimitClosesTheStreamsNotTheConnection) {
  cvc::relay_stream_limits limits;
  limits.window_max = 256ull << 20;
  limits.queue_max = 1ull << 20;
  stream_relay_fixture R(limits);
  R.join("A");
  R.join("B");
  // B's reader stops at the first data until the test lets it go: B's socket fills, and so does
  // the relay's queue for B.
  std::mutex gmu;
  std::condition_variable gcv;
  bool go = false;
  stream_peer A("A"), B("B");
  B.hook = [&](relay_stream_frame &f) {
    if (f.type != frame_kind::data)
      return false;
    std::unique_lock<std::mutex> lk(gmu);
    gcv.wait(lk, [&] { return go; });
    return true;
  };
  ASSERT_TRUE(A.connect(R));
  ASSERT_TRUE(B.connect(R));
  const std::string id = stream_id(1);
  A.send(cvc::relay_stream_open(id, "r", "B"));
  ASSERT_TRUE(B.wait(frame_kind::open, id));
  B.send(cvc::relay_stream_credit(id, limits.window_max));
  ASSERT_TRUE(A.wait(frame_kind::credit, id));

  const std::string chunk(64u << 10, 'q');
  std::uint64_t seq = 0, sent = 0;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::minutes(2);
  while (A.count(frame_kind::close, id) == 0 && sent + chunk.size() <= limits.window_max &&
         std::chrono::steady_clock::now() < deadline) {
    if (A.t.stream_queued_bytes() > (1u << 20)) { // A's own queue: let it drain
      std::this_thread::sleep_for(ms(1));
      continue;
    }
    A.send(cvc::relay_stream_data(id, seq++, chunk));
    sent += chunk.size();
  }
  std::string why;
  const relay_stream_code atA = A.wait_close(id, &why, ms(30000));
  {
    std::lock_guard<std::mutex> lk(gmu);
    go = true;
  }
  gcv.notify_all();
  EXPECT_EQ(atA, relay_stream_code::limit);
  EXPECT_EQ(why, "more than 1 MiB queued for a receiver");
  EXPECT_EQ(B.wait_close(id, nullptr, ms(30000)), relay_stream_code::limit);

  // B's connection stays: it takes a new stream.
  EXPECT_EQ(R.S.connection_count(), 2u);
  A.send(cvc::relay_stream_open(stream_id(2), "r", "B"));
  EXPECT_TRUE(B.wait(frame_kind::open, stream_id(2)));
  EXPECT_EQ(R.table->total_closed(relay_stream_code::limit), 1u);
}

#if defined(CVC_ENABLE_GRPC)
// ── Relay byte streams over gRPC, and between a WebSocket and a gRPC client ──

namespace {

// A participant dialed to the relay over gRPC as PID.
class grpc_stream_peer : public stream_inbox {
public:
  explicit grpc_stream_peer(const std::string &pid) : _pid(pid), _shard(_app, "C", pid) {
    _shard.attach();
    t.set_on_stream_frame([this](relay_stream_frame &&f) { take(std::move(f)); });
    t.start("127.0.0.1:0", pid, "C");
    t.register_shard(&_shard);
  }
  ~grpc_stream_peer() { t.stop(); }

  bool connect(const std::string &addr, cvc::state_inbound_gate &gate) {
    return t.connect_to_peer(addr, ms(2000)) &&
           wait_until([&] { return gate.holder(_pid) != nullptr; }, ms(3000));
  }
  void send(relay_stream_frame f) { ASSERT_EQ(t.send_stream_frame(std::move(f)), 1u); }

  cvc::state_transport_grpc t;

private:
  std::string _pid;
  cvc::app _app;
  cvc::state_cluster_shard _shard;
};

// A relay with a WebSocket and a gRPC transport, one stream table and one inbound gate.
struct mixed_stream_relay : stream_relay_fixture {
  explicit mixed_stream_relay(cvc::relay_stream_limits limits = cvc::relay_stream_limits())
      : stream_relay_fixture(limits) {
    G.set_inbound_gate(gate);
    G.set_stream_relay(table);
    G.start("127.0.0.1:0", "S", "C");
  }
  ~mixed_stream_relay() { G.stop(); }
  cvc::state_transport_grpc G;
};

// Byte I of every test stream.
char stream_byte(std::uint64_t i) { return static_cast<char>(((i * 2654435761u) >> 13) & 0xff); }

// One peer's part in test transfers, as its hook (set before it connects): a credit adds to what
// it may send on that stream, and a data chunk is checked to be the next bytes of its stream and
// is granted back at once, so the receiver's window stays as first granted.
struct stream_flow {
  std::function<void(relay_stream_frame)> send; // the peer's send_stream_frame
  std::mutex mu;
  std::condition_variable cv;
  std::map<std::string, std::uint64_t> credit, received, seq;
  bool inOrder = true;

  bool hook(relay_stream_frame &f) {
    if (f.type == frame_kind::credit) {
      {
        std::lock_guard<std::mutex> lk(mu);
        credit[f.stream_id] += f.credit;
      }
      cv.notify_all();
      return true;
    }
    if (f.type != frame_kind::data)
      return false;
    {
      std::lock_guard<std::mutex> lk(mu);
      std::uint64_t &at = received[f.stream_id];
      if (f.seq != seq[f.stream_id]++)
        inOrder = false;
      for (std::size_t i = 0; i < f.bytes.size(); ++i)
        if (f.bytes[i] != stream_byte(at + i)) {
          inOrder = false;
          break;
        }
      at += f.bytes.size();
    }
    send(cvc::relay_stream_credit(f.stream_id, f.bytes.size()));
    return true;
  }
  // Send TOTAL bytes on stream ID within the credit granted, in CHUNK pieces, then `done`. False
  // when the credit stopped coming.
  bool push(const std::string &id, std::uint64_t total, std::uint64_t chunk) {
    std::uint64_t sent = 0, s = 0;
    while (sent < total) {
      std::uint64_t n = 0;
      {
        std::unique_lock<std::mutex> lk(mu);
        if (!cv.wait_for(lk, ms(10000), [&] { return credit[id] > 0; }))
          return false;
        n = (std::min)({credit[id], total - sent, chunk});
        credit[id] -= n;
      }
      std::string bytes(static_cast<std::size_t>(n), '\0');
      for (std::size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = stream_byte(sent + i);
      send(cvc::relay_stream_data(id, s++, std::move(bytes)));
      sent += n;
    }
    send(cvc::relay_stream_close(id, relay_stream_code::done));
    return true;
  }
  std::uint64_t received_on(const std::string &id) {
    std::lock_guard<std::mutex> lk(mu);
    return received[id];
  }
};

} // namespace

// Two gRPC clients stream through a gRPC relay: 16 MiB within a 256 KiB window, in order, `done`
// after the data; then a receiver that goes leaves its opener a `gone`.
TEST(RelayStreamsGrpcTest, StreamBetweenGrpcClientsWithinTheWindow) {
  constexpr std::uint64_t kTotal = 16ull << 20, kWindow = 256u << 10;
  mixed_stream_relay R;
  R.join("A");
  R.join("B");
  stream_flow fa, fb;
  grpc_stream_peer A("A"), B("B");
  fa.send = [&](relay_stream_frame f) { A.send(std::move(f)); };
  fb.send = [&](relay_stream_frame f) { B.send(std::move(f)); };
  A.hook = [&](relay_stream_frame &f) { return fa.hook(f); };
  B.hook = [&](relay_stream_frame &f) { return fb.hook(f); };
  ASSERT_TRUE(A.connect(R.G.listen_address(), *R.gate));
  ASSERT_TRUE(B.connect(R.G.listen_address(), *R.gate));

  const std::string id = stream_id(1);
  A.send(cvc::relay_stream_open(id, "r", "B", std::string(), 64u << 10));
  relay_stream_frame open;
  ASSERT_TRUE(B.wait(frame_kind::open, id, &open));
  EXPECT_EQ(open.from_pid, "A");
  B.send(cvc::relay_stream_credit(id, kWindow));
  ASSERT_TRUE(fa.push(id, kTotal, 64u << 10));
  EXPECT_EQ(B.wait_close(id), relay_stream_code::done);
  EXPECT_EQ(fb.received_on(id), kTotal);
  {
    std::lock_guard<std::mutex> lk(fb.mu);
    EXPECT_TRUE(fb.inOrder);
  }
  EXPECT_LE(R.table->peak_stream_queued(), kWindow);
  EXPECT_EQ(R.table->total_bytes(), kTotal);

  // The receiver goes: the opener hears `gone`.
  const std::string id2 = stream_id(2);
  A.send(cvc::relay_stream_open(id2, "r", "B"));
  ASSERT_TRUE(B.wait(frame_kind::open, id2));
  B.send(cvc::relay_stream_credit(id2, 100));
  ASSERT_TRUE(wait_until(
      [&] {
        std::lock_guard<std::mutex> lk(fa.mu);
        return fa.credit[id2] > 0;
      },
      ms(5000)));
  B.t.stop();
  EXPECT_EQ(A.wait_close(id2), relay_stream_code::gone);
  EXPECT_TRUE(wait_until([&] { return R.table->open_count() == 0; }, ms(3000)));
}

// A stream crosses the relay's two transports both ways through one table: from a WebSocket
// client to a gRPC client, and back. An open to a gRPC client that is not joined is refused.
TEST(RelayStreamsGrpcTest, StreamCrossesBetweenWebSocketAndGrpc) {
  constexpr std::uint64_t kTotal = 4ull << 20, kWindow = 1ull << 20;
  mixed_stream_relay R;
  R.join("W");
  R.join("G");
  stream_flow fw, fg;
  stream_peer W("W");
  grpc_stream_peer G("G"), C("C");
  fw.send = [&](relay_stream_frame f) { W.send(std::move(f)); };
  fg.send = [&](relay_stream_frame f) { G.send(std::move(f)); };
  W.hook = [&](relay_stream_frame &f) { return fw.hook(f); };
  G.hook = [&](relay_stream_frame &f) { return fg.hook(f); };
  ASSERT_TRUE(W.connect(R));
  ASSERT_TRUE(G.connect(R.G.listen_address(), *R.gate));
  ASSERT_TRUE(C.connect(R.G.listen_address(), *R.gate));

  // WebSocket to gRPC.
  const std::string wg = stream_id(1);
  W.send(cvc::relay_stream_open(wg, "r", "G"));
  relay_stream_frame open;
  ASSERT_TRUE(G.wait(frame_kind::open, wg, &open));
  EXPECT_EQ(open.from_pid, "W");
  G.send(cvc::relay_stream_credit(wg, kWindow));
  ASSERT_TRUE(fw.push(wg, kTotal, 64u << 10));
  EXPECT_EQ(G.wait_close(wg), relay_stream_code::done);
  EXPECT_EQ(fg.received_on(wg), kTotal);

  // gRPC to WebSocket.
  const std::string gw = stream_id(2);
  G.send(cvc::relay_stream_open(gw, "r", "W"));
  ASSERT_TRUE(W.wait(frame_kind::open, gw, &open));
  EXPECT_EQ(open.from_pid, "G");
  W.send(cvc::relay_stream_credit(gw, kWindow));
  ASSERT_TRUE(fg.push(gw, kTotal, 64u << 10));
  EXPECT_EQ(W.wait_close(gw), relay_stream_code::done);
  EXPECT_EQ(fw.received_on(gw), kTotal);
  {
    std::lock_guard<std::mutex> lk(fg.mu);
    EXPECT_TRUE(fg.inOrder);
  }
  {
    std::lock_guard<std::mutex> lk(fw.mu);
    EXPECT_TRUE(fw.inOrder);
  }

  // A gRPC client that is not joined.
  W.send(cvc::relay_stream_open(stream_id(3), "r", "C"));
  EXPECT_EQ(W.wait_close(stream_id(3)), relay_stream_code::refused);
  EXPECT_EQ(C.count(frame_kind::open, stream_id(3)), 0u);
  EXPECT_EQ(R.table->total_closed(relay_stream_code::done), 2u);
  EXPECT_LE(R.table->peak_stream_queued(), kWindow);
}
#endif // CVC_ENABLE_GRPC

#ifdef CVC_WS_TEST_TLS
// ── wss:// (transfix/libcvc#2093) ──
// A native client dials wss:// through libcurl's TLS, under the same Beast WebSocket as ws://. The
// relay's acceptor serves ws:// alone, so these put WssProxy in front of it, as a site's reverse
// proxy publishes a relay at wss://site/relay-ws.
namespace {

namespace asio = boost::asio;
using asio_tcp = boost::asio::ip::tcp;

// Ends TLS on 127.0.0.1 with IDENTITY's certificate and hands each connection's bytes to the
// relay at 127.0.0.1:BACKEND. A request whose path is not PATH is answered 404; with SILENT, no
// request is answered (a server that takes TLS and then says nothing). It records each request's
// first line, its Host and the ALPN protocols the client offered.
class WssProxy {
public:
  WssProxy(const cvc_test::TlsIdentity &identity, unsigned short backend, std::string path,
           bool silent = false)
      : _tls(asio::ssl::context::tls_server), _backend(backend), _path(std::move(path)),
        _silent(silent),
        _acceptor(_io, asio_tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0)) {
    _tls.use_certificate_chain(asio::buffer(identity.cert_pem.data(), identity.cert_pem.size()));
    _tls.use_private_key(asio::buffer(identity.key_pem.data(), identity.key_pem.size()),
                         asio::ssl::context::pem);
    SSL_CTX_set_alpn_select_cb(_tls.native_handle(), &WssProxy::select_alpn, this);
    accept();
    _thread = std::thread([this] { _io.run(); });
  }
  ~WssProxy() {
    _io.stop();
    if (_thread.joinable())
      _thread.join();
  }
  WssProxy(const WssProxy &) = delete;
  WssProxy &operator=(const WssProxy &) = delete;

  unsigned short port() const { return _acceptor.local_endpoint().port(); }
  std::vector<std::string> request_lines() const {
    std::lock_guard<std::mutex> lk(_mu);
    return _lines;
  }
  std::vector<std::string> hosts() const {
    std::lock_guard<std::mutex> lk(_mu);
    return _hosts;
  }
  std::vector<std::string> alpn_offered() const {
    std::lock_guard<std::mutex> lk(_mu);
    return _alpn;
  }

private:
  struct session : std::enable_shared_from_this<session> {
    session(WssProxy &p, asio_tcp::socket s)
        : proxy(p), tls(std::move(s), p._tls), backend(p._io) {}
    WssProxy &proxy;
    asio::ssl::stream<asio_tcp::socket> tls;
    asio_tcp::socket backend;
    std::array<char, 16384> up{}, down{};
    std::string head;

    void start() {
      auto self = shared_from_this();
      tls.async_handshake(asio::ssl::stream_base::server, [self](boost::system::error_code ec) {
        if (!ec)
          self->read_head();
      });
    }
    void read_head() {
      auto self = shared_from_this();
      tls.async_read_some(asio::buffer(up), [self](boost::system::error_code ec, std::size_t n) {
        if (ec)
          return;
        self->head.append(self->up.data(), n);
        const std::size_t end = self->head.find("\r\n\r\n");
        if (end == std::string::npos)
          return self->head.size() < 65536 ? self->read_head() : void();
        self->route(end);
      });
    }
    // The request's head is in: forward it, or answer 404.
    void route(std::size_t end) {
      const std::string first = head.substr(0, head.find("\r\n"));
      std::string host;
      for (std::size_t at = head.find("\r\n"); at < end;) {
        const std::size_t next = head.find("\r\n", at + 2);
        const std::string line = head.substr(at + 2, next - at - 2);
        if (line.size() > 5 &&
            (line.compare(0, 5, "Host:") == 0 || line.compare(0, 5, "host:") == 0))
          host = line.substr(line.find_first_not_of(' ', 5));
        at = next;
      }
      {
        std::lock_guard<std::mutex> lk(proxy._mu);
        proxy._lines.push_back(first);
        proxy._hosts.push_back(host);
      }
      if (proxy._silent)
        return keep_silent();
      const std::size_t sp = first.find(' ');
      const std::string target = first.substr(sp + 1, first.rfind(' ') - sp - 1);
      boost::system::error_code ec;
      if (target.substr(0, target.find('?')) != proxy._path) {
        static const std::string kNotFound =
            "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
        asio::write(tls, asio::buffer(kNotFound), ec);
        tls.lowest_layer().close(ec);
        return;
      }
      backend.connect(asio_tcp::endpoint(asio::ip::make_address("127.0.0.1"), proxy._backend), ec);
      if (!ec)
        asio::write(backend, asio::buffer(head), ec);
      if (ec) {
        tls.lowest_layer().close(ec);
        return;
      }
      pump_up();
      pump_down();
    }
    // Read and drop what the client sends, never answering, until it goes.
    void keep_silent() {
      auto self = shared_from_this();
      tls.async_read_some(asio::buffer(up), [self](boost::system::error_code ec, std::size_t) {
        if (!ec)
          self->keep_silent();
      });
    }
    void pump_up() {
      auto self = shared_from_this();
      tls.async_read_some(asio::buffer(up), [self](boost::system::error_code ec, std::size_t n) {
        if (ec) {
          self->backend.shutdown(asio_tcp::socket::shutdown_send, ec);
          return;
        }
        asio::async_write(self->backend, asio::buffer(self->up.data(), n),
                          [self](boost::system::error_code wec, std::size_t) {
                            if (!wec)
                              self->pump_up();
                          });
      });
    }
    void pump_down() {
      auto self = shared_from_this();
      backend.async_read_some(
          asio::buffer(down), [self](boost::system::error_code ec, std::size_t n) {
            if (ec) {
              self->tls.lowest_layer().close(ec);
              return;
            }
            asio::async_write(self->tls, asio::buffer(self->down.data(), n),
                              [self](boost::system::error_code wec, std::size_t) {
                                if (!wec)
                                  self->pump_down();
                              });
          });
    }
  };

  void accept() {
    _acceptor.async_accept([this](boost::system::error_code ec, asio_tcp::socket s) {
      if (ec)
        return;
      std::make_shared<session>(*this, std::move(s))->start();
      accept();
    });
  }

  // Records what the client offers, and takes http/1.1 when it is offered.
  static int select_alpn(SSL *, const unsigned char **out, unsigned char *outlen,
                         const unsigned char *in, unsigned int inlen, void *arg) {
    auto *self = static_cast<WssProxy *>(arg);
    int picked = SSL_TLSEXT_ERR_NOACK;
    for (unsigned int i = 0; i < inlen;) {
      const unsigned int n = in[i];
      const std::string p(reinterpret_cast<const char *>(in + i + 1), n);
      {
        std::lock_guard<std::mutex> lk(self->_mu);
        self->_alpn.push_back(p);
      }
      if (p == "http/1.1") {
        *out = in + i + 1;
        *outlen = static_cast<unsigned char>(n);
        picked = SSL_TLSEXT_ERR_OK;
      }
      i += 1 + n;
    }
    return picked;
  }

  asio::ssl::context _tls; // before _io: its sessions' streams hold it
  asio::io_context _io;
  unsigned short _backend;
  std::string _path;
  bool _silent;
  asio_tcp::acceptor _acceptor;
  std::thread _thread;
  mutable std::mutex _mu;
  std::vector<std::string> _lines, _hosts, _alpn;
};

// A build that can't dial wss:// (no libcurl 7.77+ with TLS) skips these; under CVC_REQUIRE_WSS
// (CI's lanes, which have one) that fails instead.
#ifdef CVC_REQUIRE_WSS
#define WSS_OR_SKIP()                                                                              \
  if (!cvc::state_transport_ws::dials_wss())                                                       \
  FAIL() << "CVC_REQUIRE_WSS, and this build does not dial wss://"
#else
#define WSS_OR_SKIP()                                                                              \
  if (!cvc::state_transport_ws::dials_wss())                                                       \
  GTEST_SKIP() << "this build has no libcurl TLS for wss://"
#endif

std::string wss_url(const WssProxy &p, const std::string &path, const char *host = "localhost") {
  return std::string("wss://") + host + ":" + std::to_string(p.port()) + path;
}

unsigned short port_of(const std::string &listen_address) {
  return static_cast<unsigned short>(
      std::stoi(listen_address.substr(listen_address.rfind(':') + 1)));
}

} // namespace

// A client that trusts the relay's CA (as --relay-ca does) joins at the URL's path and the tree
// crosses both ways, as over ws://. The proxy saw the path, the Host a browser sends, and an
// offer of http/1.1 alone (so a site that speaks HTTP/2 too still takes the upgrade).
TEST(StateTransportWsTest, AWssClientThatTrustsTheRelaysCaJoinsAtItsPathAndExchangesState) {
  WSS_OR_SKIP();
  const cvc_test::TlsIdentity id = cvc_test::make_localhost_identity();
  cvc::app aA, aB;
  cvc::state_transport_ws tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  WssProxy proxy(id, port_of(tA.listen_address()), "/relay-ws");

  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);

  tB.set_tls_config({id.ca_pem});
  ASSERT_TRUE(tB.connect_to_peer(wss_url(proxy, "/relay-ws"), std::chrono::milliseconds(5000)))
      << tB.dial_error();
  EXPECT_EQ(tB.dial_error(), "");
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(3000)));

  cvc::state::instance(aA)("live.down").value(std::string("from A"));
  EXPECT_GT(tA.pump_all(), 0u);
  tA.flush();
  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aB)("live.down").value() == "from A"; },
                         std::chrono::milliseconds(3000)));

  cvc::state::instance(aB)("live.up").value(std::string("from B"));
  EXPECT_GT(tB.pump_all(), 0u);
  tB.flush();
  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aA)("live.up").value() == "from B"; },
                         std::chrono::milliseconds(3000)));

  EXPECT_EQ(proxy.request_lines(), std::vector<std::string>{"GET /relay-ws HTTP/1.1"});
  EXPECT_EQ(proxy.hosts(), std::vector<std::string>{"localhost:" + std::to_string(proxy.port())});
  EXPECT_EQ(proxy.alpn_offered(), std::vector<std::string>{"http/1.1"});

  tB.stop();
  tA.stop();
}

// A wss:// client's quiet allowance rides its Pings through libcurl's TLS as a ws:// one's does
// (AClientsQuietAllowanceRidesItsPings): a change goes out at once, and the relay holds it.
TEST(StateTransportWsTest, AWssClientsQuietAllowanceRidesItsPings) {
  WSS_OR_SKIP();
  const cvc_test::TlsIdentity id = cvc_test::make_localhost_identity();
  cvc::app aA;
  cvc::state_transport_ws S, tA;
  S.set_ping_interval(std::chrono::milliseconds(0));
  tA.set_ping_interval(std::chrono::seconds(30)); // the first Ping, then only a changed ask
  S.start("127.0.0.1:0", "S", "C");
  S.set_relay(true);
  WssProxy proxy(id, port_of(S.listen_address()), "/relay-ws");
  cvc::state_cluster_shard sA(aA, "C", "A");
  sA.attach();
  tA.register_shard(&sA);
  tA.set_tls_config({id.ca_pem});
  ASSERT_TRUE(tA.connect_to_peer(wss_url(proxy, "/relay-ws"), std::chrono::milliseconds(5000)))
      << tA.dial_error();
  ASSERT_TRUE(wait_identified(S, 1, std::chrono::milliseconds(3000)));
  const auto quiet_at_relay = [&] {
    const auto links = S.link_reports();
    return links.size() == 1 ? links[0].quiet_s : -1.0;
  };
  EXPECT_EQ(quiet_at_relay(), 0.0) << "no ask until one is made";
  tA.set_quiet_allowance(std::chrono::seconds(7));
  EXPECT_TRUE(wait_until([&] { return quiet_at_relay() == 7.0; }, std::chrono::milliseconds(3000)))
      << "a changed ask goes out at once, over wss:// too: " << quiet_at_relay();
  tA.set_quiet_allowance(std::chrono::milliseconds(0));
  EXPECT_TRUE(wait_until([&] { return quiet_at_relay() == 0.0; }, std::chrono::milliseconds(3000)))
      << quiet_at_relay();
  tA.stop();
  S.stop();
}

// The URL's userinfo never reaches the Host header or libcurl's URL; a query is sent, as "/?q" when
// there is no path; a fragment is not.
TEST(StateTransportWsTest, AWssUrlsUserinfoQueryAndFragmentAreHandledAsABrowserWould) {
  WSS_OR_SKIP();
  const cvc_test::TlsIdentity id = cvc_test::make_localhost_identity();
  cvc::state_transport_ws relay;
  relay.start("127.0.0.1:0", "S", "C");
  for (const auto &[path, url_tail, request] :
       {std::tuple<const char *, const char *, const char *>{"/relay-ws", "/relay-ws?room=a#top",
                                                             "GET /relay-ws?room=a HTTP/1.1"},
        {"/", "?room=b", "GET /?room=b HTTP/1.1"},
        {"/", "#top", "GET / HTTP/1.1"}}) {
    WssProxy proxy(id, port_of(relay.listen_address()), path);
    cvc::state_transport_ws c;
    c.set_tls_config({id.ca_pem});
    const std::string url =
        "wss://someone:secret@localhost:" + std::to_string(proxy.port()) + url_tail;
    EXPECT_TRUE(c.connect_to_peer(url, std::chrono::milliseconds(5000)))
        << url << ": " << c.dial_error();
    EXPECT_EQ(proxy.request_lines(), std::vector<std::string>{request}) << url;
    EXPECT_EQ(proxy.hosts(), std::vector<std::string>{"localhost:" + std::to_string(proxy.port())})
        << url;
    c.stop();
  }
  relay.stop();
}

// A large frame (bigger than a TLS record and a socket buffer) crosses whole, both ways.
TEST(StateTransportWsTest, AWssLinkCarriesALargeFrameWhole) {
  WSS_OR_SKIP();
  const cvc_test::TlsIdentity id = cvc_test::make_localhost_identity();
  cvc::app aA, aB;
  cvc::state_transport_ws tA, tB;
  tA.start("127.0.0.1:0", "A", "C");
  WssProxy proxy(id, port_of(tA.listen_address()), "/");
  cvc::state_cluster_shard sA(aA, "C", "A");
  cvc::state_cluster_shard sB(aB, "C", "B");
  sA.attach();
  sB.attach();
  tA.register_shard(&sA);
  tB.register_shard(&sB);
  tB.set_tls_config({id.ca_pem});
  ASSERT_TRUE(tB.connect_to_peer(wss_url(proxy, "/"), std::chrono::milliseconds(5000)))
      << tB.dial_error();
  ASSERT_TRUE(wait_connected(tA, tB, std::chrono::milliseconds(3000)));

  std::string big(3u << 20, '\0');
  for (std::size_t i = 0; i < big.size(); ++i)
    big[i] = static_cast<char>('a' + (i * 7919) % 26);
  cvc::state::instance(aA)("big.down").value(big);
  tA.pump_all();
  tA.flush();
  cvc::state::instance(aB)("big.up").value(big);
  tB.pump_all();
  tB.flush();
  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aB)("big.down").value() == big; },
                         std::chrono::milliseconds(10000)));
  EXPECT_TRUE(wait_until([&] { return cvc::state::instance(aA)("big.up").value() == big; },
                         std::chrono::milliseconds(10000)));
  tB.stop();
  tA.stop();
}

// A certificate the client does not trust (the system's roots, or another CA) is refused before
// the upgrade, and dial_error() says why. Nothing reaches the relay.
TEST(StateTransportWsTest, AWssRelaysUntrustedCertificateIsRefusedWithTheReason) {
  WSS_OR_SKIP();
  const cvc_test::TlsIdentity id = cvc_test::make_localhost_identity();
  cvc::state_transport_ws relay;
  relay.start("127.0.0.1:0", "S", "C");
  WssProxy proxy(id, port_of(relay.listen_address()), "/relay-ws");
  {
    cvc::state_transport_ws c; // the system's roots: they never signed a test's CA
    EXPECT_FALSE(c.connect_to_peer(wss_url(proxy, "/relay-ws"), std::chrono::milliseconds(5000)));
    EXPECT_NE(c.dial_error().find("the relay's certificate failed verification: "),
              std::string::npos)
        << c.dial_error();
    EXPECT_EQ(c.refusal(), "");
  }
  {
    cvc::state_transport_ws c;
    c.set_tls_config({cvc_test::make_localhost_identity().ca_pem}); // another CA alone
    EXPECT_FALSE(c.connect_to_peer(wss_url(proxy, "/relay-ws"), std::chrono::milliseconds(5000)));
    EXPECT_NE(c.dial_error().find("the relay's certificate failed verification: "),
              std::string::npos)
        << c.dial_error();
  }
  EXPECT_TRUE(proxy.request_lines().empty()) << "no request went past the TLS handshake";
  EXPECT_EQ(relay.connection_count(), 0u);
  relay.stop();
}

// Where libcurl's TLS can't take a CA from memory, a dial with the relay's own CA fails, saying
// why, before anything reaches the relay: it never verifies against the default roots instead.
// ctest state_transport_ws_gnutls_ca runs it with the system's GnuTLS libcurl in place of the
// build's (with_gnutls_curl.py); a GnuTLS libcurl that does take one must keep it the CA alone.
TEST(StateTransportWsTest, AWssDialWithItsOwnCaFailsWhereLibcurlCantTakeIt) {
  if (!std::getenv("CVC_TEST_CURL_CANT_TAKE_CA"))
    GTEST_SKIP() << "run by ctest state_transport_ws_gnutls_ca (with_gnutls_curl.py)";
  WSS_OR_SKIP();
  const cvc_test::TlsIdentity id = cvc_test::make_localhost_identity();
  cvc::state_transport_ws relay;
  relay.start("127.0.0.1:0", "S", "C");
  WssProxy proxy(id, port_of(relay.listen_address()), "/relay-ws");
  cvc::state_transport_ws c;
  c.set_tls_config({id.ca_pem});
  if (!c.connect_to_peer(wss_url(proxy, "/relay-ws"), std::chrono::milliseconds(5000))) {
    EXPECT_NE(c.dial_error().find("can't verify against a relay's own CA; dial grpcs://"),
              std::string::npos)
        << c.dial_error();
    EXPECT_TRUE(proxy.request_lines().empty()) << "it failed before it connected";
  } else {
    std::printf("this libcurl takes a CA from memory: checking it is the CA alone\n");
    c.stop();
    cvc::state_transport_ws other;
    other.set_tls_config({cvc_test::make_localhost_identity().ca_pem});
    EXPECT_FALSE(
        other.connect_to_peer(wss_url(proxy, "/relay-ws"), std::chrono::milliseconds(5000)));
  }
  relay.stop();
}

// A certificate from a CA the client trusts, for another host, is refused for its name.
TEST(StateTransportWsTest, AWssCertificateForAnotherHostIsRefused) {
  WSS_OR_SKIP();
  const cvc_test::TlsIdentity id = cvc_test::make_identity("relay.example", "DNS:relay.example");
  cvc::state_transport_ws relay;
  relay.start("127.0.0.1:0", "S", "C");
  WssProxy proxy(id, port_of(relay.listen_address()), "/relay-ws");
  for (const char *host : {"localhost", "127.0.0.1"}) {
    cvc::state_transport_ws c;
    c.set_tls_config({id.ca_pem});
    EXPECT_FALSE(
        c.connect_to_peer(wss_url(proxy, "/relay-ws", host), std::chrono::milliseconds(5000)))
        << host;
    const std::string why = c.dial_error();
    EXPECT_NE(why.find("the relay's certificate failed verification: "), std::string::npos) << why;
    EXPECT_NE(why.find(host), std::string::npos) << "names the host it was dialed as: " << why;
  }
  EXPECT_TRUE(proxy.request_lines().empty());
  relay.stop();
}

// Past the TLS handshake the WebSocket is the same as ws://'s: a path the site does not serve is
// no upgrade; a room token's refusal is the relay's 401 body (refusal()); and a server that takes
// TLS and never answers the upgrade fails the dial at its timeout rather than holding it.
TEST(StateTransportWsTest, AWssUpgradeIsRefusedOrTimedOutAsAWsOneIs) {
  WSS_OR_SKIP();
  const cvc_test::TlsIdentity id = cvc_test::make_localhost_identity();
  cvc::state_transport_ws relay;
  relay.set_auth_config({"room-token-0123456789", ""});
  relay.start("127.0.0.1:0", "S", "C");
  WssProxy proxy(id, port_of(relay.listen_address()), "/relay-ws");
  {
    cvc::state_transport_ws c;
    c.set_tls_config({id.ca_pem});
    c.set_auth_config({"", "room-token-0123456789"});
    EXPECT_FALSE(c.connect_to_peer(wss_url(proxy, "/elsewhere"), std::chrono::milliseconds(5000)));
    EXPECT_EQ(c.dial_error(), "") << "TLS was fine";
    EXPECT_EQ(c.refusal(), "") << "a 404 is no relay's refusal";
    EXPECT_EQ(proxy.request_lines(), std::vector<std::string>{"GET /elsewhere HTTP/1.1"});
  }
  {
    cvc::state_transport_ws c;
    c.set_tls_config({id.ca_pem});
    c.set_auth_config({"", "room-token-9876543210"});
    EXPECT_FALSE(c.connect_to_peer(wss_url(proxy, "/relay-ws"), std::chrono::milliseconds(5000)));
    EXPECT_EQ(c.refusal(), "room token required");
  }
  EXPECT_EQ(relay.total_auth_rejected(), 1u);
  {
    WssProxy silent(id, port_of(relay.listen_address()), "/relay-ws", /*silent=*/true);
    cvc::state_transport_ws c;
    c.set_tls_config({id.ca_pem});
    const auto t0 = std::chrono::steady_clock::now();
    EXPECT_FALSE(c.connect_to_peer(wss_url(silent, "/relay-ws"), std::chrono::milliseconds(1000)));
    const auto took = std::chrono::steady_clock::now() - t0;
    EXPECT_LT(took, std::chrono::seconds(5)) << "the upgrade's deadline holds";
    EXPECT_EQ(silent.request_lines().size(), 1u);
  }
  relay.stop();
}

// stop() ends a wss:// link's reader, which waits on the socket in slices, at once.
TEST(StateTransportWsTest, StopEndsAWssLinkPromptly) {
  WSS_OR_SKIP();
  const cvc_test::TlsIdentity id = cvc_test::make_localhost_identity();
  cvc::state_transport_ws relay, c;
  relay.start("127.0.0.1:0", "S", "C");
  WssProxy proxy(id, port_of(relay.listen_address()), "/");
  c.set_tls_config({id.ca_pem});
  ASSERT_TRUE(c.connect_to_peer(wss_url(proxy, "/"), std::chrono::milliseconds(5000)))
      << c.dial_error();
  ASSERT_TRUE(wait_connected(relay, c, std::chrono::milliseconds(3000)));
  const auto t0 = std::chrono::steady_clock::now();
  c.stop();
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(2));
  EXPECT_EQ(c.connection_count(), 0u);
  relay.stop();
}
#endif // CVC_WS_TEST_TLS

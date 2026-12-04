/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// state_transport_pipe (docs/roadmap/ARIADNE_SHELL_SH17.md 4.10, SH17b): the state transport over
// one private pipe. The suite the gRPC and WebSocket transports pass (state_transport_ws_test,
// state_transport_grpc_test), for what a pipe between two processes has: live mutations and
// messages both ways, deletes, a snapshot pushed and one asked for, chunks by digest, the link
// probe at both ends, the read scope, the inbound gate and its origin rule, a peer whose pipe
// takes no more, and the push-then-publish order. A relay's cases (fan-out, bridges, rooms, tokens,
// device keys, media, admission holds) have no pipe counterpart. Then the pipe's own rules: its
// framing, its 4 MiB cap, the Frame kinds it takes, Hello first and once, and the held queue.
//
// The two ends are wired back to back here, each end's frames queued for the other, and delivered
// by deliver() on this thread; ariadne_sandbox_replica_test runs them across a real pipe.

#include <atomic>
#include <chrono>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_blob_store.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_inbound_gate.h>
#include <cvc/state/state_peer_registry.h>
#include <cvc/state/state_transport_pipe.h>
#include <deque>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

std::string val(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? n->value() : std::string();
}

bool has(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app).findDescendant(path) != nullptr;
}

// Two ends of one pipe: a (the shell's side) and b (the child's), each with a shard over its own
// app, rooted at "m".
struct Pipe {
  std::mutex mu;
  std::deque<std::string> to_a, to_b; // framed bytes on their way
  bool a_open = true, b_open = true;
  std::string a_closed, b_closed;
  cvc::app app_a, app_b;
  std::unique_ptr<cvc::state_transport_pipe> a, b;
  std::unique_ptr<cvc::state_cluster_shard> shard_a, shard_b;

  explicit Pipe(bool hello = true, const std::string &root = "m") {
    a = std::make_unique<cvc::state_transport_pipe>(
        "shell", "c",
        [this](std::string f) {
          std::lock_guard<std::mutex> l(mu);
          if (!b_open)
            return false;
          to_b.push_back(std::move(f));
          return true;
        },
        [this](const std::string &why) { a_closed = why; });
    b = std::make_unique<cvc::state_transport_pipe>(
        "child", "c",
        [this](std::string f) {
          std::lock_guard<std::mutex> l(mu);
          if (!a_open)
            return false;
          to_a.push_back(std::move(f));
          return true;
        },
        [this](const std::string &why) { b_closed = why; });
    shard_a = std::make_unique<cvc::state_cluster_shard>(app_a, "c", "shell", root);
    shard_b = std::make_unique<cvc::state_cluster_shard>(app_b, "c", "child", root);
    for (auto [t, s] : {std::pair{a.get(), shard_a.get()}, std::pair{b.get(), shard_b.get()}}) {
      t->register_shard(s);
      s->set_transport(t);
      s->adapter().attach();
    }
    if (hello)
      hellos();
  }
  ~Pipe() {
    a->unregister_shard(shard_a.get());
    b->unregister_shard(shard_b.get());
  }
  void hellos() {
    cvc::state_pipe_hello ha, hb;
    ha.node_id = "shell";
    ha.cluster_id = "c";
    hb.node_id = "child";
    hb.cluster_id = "c";
    a->send_hello(ha);
    b->send_hello(hb);
    deliver();
  }
  // Every frame on its way, both directions, until none is left.
  void deliver() {
    for (;;) {
      std::string f;
      bool to_child = false;
      {
        std::lock_guard<std::mutex> l(mu);
        if (!to_b.empty()) {
          f = std::move(to_b.front());
          to_b.pop_front();
          to_child = true;
        } else if (!to_a.empty()) {
          f = std::move(to_a.front());
          to_a.pop_front();
        } else {
          return;
        }
      }
      (to_child ? b : a)->feed(f.data(), f.size());
    }
  }
  void pump() {
    a->pump_all();
    b->pump_all();
    deliver();
  }
};

cvc::state_pipe_frame frame(int kind) {
  cvc::state_pipe_frame f;
  f.kind = kind;
  return f;
}

std::string framed(const std::string &body) {
  std::string out;
  const auto n = static_cast<std::uint32_t>(body.size());
  for (int i = 0; i < 4; ++i)
    out.push_back(static_cast<char>((n >> (8 * i)) & 0xffu));
  return out + body;
}

} // namespace

// ── The suite the gRPC and WS transports pass ──

TEST(StateTransportPipeTest, LiveMutationCrossesBothWays) {
  Pipe p;
  cvc::state::instance(p.app_a)("m.x").value("from the shell");
  p.pump();
  EXPECT_EQ(val(p.app_b, "m.x"), "from the shell");
  cvc::state::instance(p.app_b)("m.y").value("from the child");
  p.pump();
  EXPECT_EQ(val(p.app_a, "m.y"), "from the child");
  EXPECT_GT(p.a->frames_out(), 0u);
  EXPECT_GT(p.a->frames_in(), 0u);
  EXPECT_EQ(p.a->frames_unsent(), 0u);
}

TEST(StateTransportPipeTest, MessagesCrossBothWays) {
  Pipe p;
  std::vector<std::string> got_a, got_b;
  // Each shard's own message reaches its own bus too: only the other end's are counted.
  p.shard_a->message_bus().subscribe("m.inbox", [&](const cvc::state_message &m) {
    if (m.origin_node_id == "child")
      got_a.push_back(m.string_value);
  });
  p.shard_b->message_bus().subscribe("m.inbox", [&](const cvc::state_message &m) {
    if (m.origin_node_id == "shell")
      got_b.push_back(m.string_value);
  });
  p.shard_a->send_message(cvc::state_message::make_text("m.inbox", "to the child"));
  p.shard_b->send_message(cvc::state_message::make_text("m.inbox", "to the shell"));
  p.deliver();
  ASSERT_EQ(got_b.size(), 1u);
  EXPECT_EQ(got_b[0], "to the child");
  ASSERT_EQ(got_a.size(), 1u);
  EXPECT_EQ(got_a[0], "to the shell");
}

TEST(StateTransportPipeTest, ADeleteReachesThePeer) {
  Pipe p;
  cvc::state::instance(p.app_a)("m.gone.leaf").value("1");
  p.pump();
  ASSERT_TRUE(has(p.app_b, "m.gone.leaf"));
  cvc::state::instance(p.app_a)("m").removeChild("gone");
  p.pump();
  EXPECT_FALSE(has(p.app_b, "m.gone"));
}

// The pipe's late joiner is the child at open: the snapshot pushed to it brings what was written
// before it was there, data() and metadata included.
TEST(StateTransportPipeTest, APushedSnapshotBringsWhatWasWrittenBefore) {
  Pipe p;
  cvc::state::instance(p.app_a)("m.before").value("kept");
  cvc::state::instance(p.app_a)("m.before").comment("a note");
  (void)p.shard_a->drain_local(); // as if no one was there to hear it
  EXPECT_FALSE(has(p.app_b, "m.before"));
  EXPECT_EQ(p.a->push_snapshot_to("child", p.shard_a->snapshot("m")), 1u);
  p.deliver();
  EXPECT_EQ(val(p.app_b, "m.before"), "kept");
  EXPECT_EQ(cvc::state::instance(p.app_b)("m.before").comment(), "a note");
}

TEST(StateTransportPipeTest, PushSnapshotToReachesOnlyTheNamedPeer) {
  Pipe p;
  cvc::state_transport::snapshot_entry e;
  e.path = "m.pushed";
  e.string_value = "1";
  EXPECT_EQ(p.a->push_snapshot_to("someone else", {e}), 0u);
  p.deliver();
  EXPECT_FALSE(has(p.app_b, "m.pushed"));
  EXPECT_EQ(p.a->push_snapshot_to("child", {e}), 1u);
  p.deliver();
  EXPECT_EQ(val(p.app_b, "m.pushed"), "1");
}

TEST(StateTransportPipeTest, PushThenPublishKeepsOrder) {
  Pipe p;
  cvc::state_transport::snapshot_entry e;
  e.path = "m.k";
  e.string_value = "old";
  p.a->push_snapshot_to("child", {e});
  cvc::state::instance(p.app_a)("m.k").value("new");
  p.a->pump_all();
  p.deliver();
  EXPECT_EQ(val(p.app_b, "m.k"), "new");
}

TEST(StateTransportPipeTest, ASnapshotRequestIsAnswered) {
  Pipe p;
  cvc::state::instance(p.app_a)("m.s.one").value("1");
  cvc::state::instance(p.app_a)("m.s.two").value("2");
  std::vector<cvc::state_transport::snapshot_entry> got;
  bool final = false;
  ASSERT_TRUE(p.b->request_snapshot(
      "c", "m.s", [&](const std::vector<cvc::state_transport::snapshot_entry> &es, bool f) {
        got.insert(got.end(), es.begin(), es.end());
        final = f;
      }));
  p.deliver();
  EXPECT_TRUE(final);
  std::set<std::string> paths;
  for (const auto &e : got)
    paths.insert(e.path);
  EXPECT_TRUE(paths.count("m.s.one"));
  EXPECT_TRUE(paths.count("m.s.two"));
}

TEST(StateTransportPipeTest, AChunkIsFetchedByDigest) {
  Pipe p;
  cvc::memory_state_blob_store store;
  const std::vector<unsigned char> bytes = {1, 2, 3, 4, 5};
  const std::string digest = store.put(bytes).digest;
  p.shard_a->set_blob_store(&store);
  std::atomic<bool> stop{false};
  std::thread pumper([&] { // the fetch waits for its answer, which another thread delivers
    while (!stop) {
      p.deliver();
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  });
  std::vector<unsigned char> got;
  const bool found = p.b->fetch_chunk(
      digest, [&](const std::string &, const std::vector<unsigned char> &b) { got = b; });
  const bool missing = p.b->fetch_chunk(std::string(64, '0'), nullptr);
  stop = true;
  pumper.join();
  EXPECT_TRUE(found);
  EXPECT_EQ(got, bytes);
  EXPECT_FALSE(missing);
}

TEST(StateTransportPipeTest, TheLinkProbeMeasuresTheRoundTripAtBothEnds) {
  Pipe p;
  std::uint64_t pong_a = 0, pong_b = 0;
  p.a->set_on_pong([&](std::uint64_t seq, std::int64_t rtt) {
    pong_a = seq;
    EXPECT_GE(rtt, 0);
  });
  p.b->set_on_pong([&](std::uint64_t seq, std::int64_t) { pong_b = seq; });
  EXPECT_TRUE(p.a->send_ping(5));
  EXPECT_TRUE(p.b->send_ping(9));
  p.deliver();
  EXPECT_EQ(pong_a, 5u);
  EXPECT_EQ(pong_b, 9u);
  const std::vector<cvc::state_link_report> r = p.a->link_reports();
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r[0].transport, "pipe");
  EXPECT_EQ(r[0].remote_node_id, "child");
  EXPECT_GE(r[0].stats.rtt_ms, 0.0);
  EXPECT_EQ(r[0].stats.pongs_received, 1u);
}

// A peer whose pipe takes no more (its writer refuses) costs a dropped frame, counted, not a hang.
TEST(StateTransportPipeTest, AWriteToAPipeThatTakesNoMoreIsDroppedNotHung) {
  Pipe p;
  {
    std::lock_guard<std::mutex> l(p.mu);
    p.b_open = false;
  }
  cvc::state::instance(p.app_a)("m.lost").value("1");
  EXPECT_EQ(p.a->pump_all(), 1u);
  EXPECT_EQ(p.a->frames_unsent(), 1u);
}

// The read scope keeps what is outside it off the pipe: the live stream, messages, pushed
// snapshots and snapshot answers.
TEST(StateTransportPipeTest, AReadScopeBoundsWhatThePeerReads) {
  Pipe p(false, "");
  p.a->set_read_scope([](const std::string &, const std::string &node) {
    EXPECT_EQ(node, "child");
    return std::make_shared<const cvc::state_prefix_filter>(std::vector<std::string>{"m"});
  });
  cvc::state::instance(p.app_a)("before.hello").value("1");
  p.a->pump_all();
  p.deliver();
  EXPECT_FALSE(has(p.app_b, "before.hello")) << "no tree state before the peer's Hello";
  p.hellos();
  cvc::state::instance(p.app_a)("m.in").value("1");
  cvc::state::instance(p.app_a)("out.side").value("1");
  p.pump();
  EXPECT_EQ(val(p.app_b, "m.in"), "1");
  EXPECT_FALSE(has(p.app_b, "out.side"));
  std::vector<std::string> got;
  p.shard_b->message_bus().subscribe("",
                                     [&](const cvc::state_message &m) { got.push_back(m.path); });
  p.shard_a->send_message(cvc::state_message::make_text("out.box", "x"));
  p.shard_a->send_message(cvc::state_message::make_text("m.box", "x"));
  p.deliver();
  EXPECT_EQ(got, std::vector<std::string>{"m.box"});
  cvc::state_transport::snapshot_entry in, out;
  in.path = "m.pushed";
  out.path = "out.pushed";
  p.a->push_snapshot_to("", {in, out});
  p.deliver();
  EXPECT_TRUE(has(p.app_b, "m.pushed"));
  EXPECT_FALSE(has(p.app_b, "out.pushed"));
  std::vector<std::string> answered;
  p.b->request_snapshot("c", "",
                        [&](const std::vector<cvc::state_transport::snapshot_entry> &es, bool) {
                          for (const auto &e : es)
                            answered.push_back(e.path);
                        });
  p.deliver();
  for (const std::string &path : answered)
    EXPECT_EQ(path.rfind("m", 0), 0u) << path;
}

namespace {
struct OnlyUnderM : cvc::state_inbound_gate {
  bool admit(const std::string &, const cvc::state_mutation &m) const override {
    return m.path.rfind("m.", 0) == 0;
  }
  bool admit(const std::string &, const cvc::state_message &m) const override {
    return m.path.rfind("m.", 0) == 0;
  }
};
} // namespace

// The peer speaks as the node id of its Hello: what it sends must name that id as its origin, and
// the gate decides each write.
TEST(StateTransportPipeTest, TheInboundGateTakesOnlyWhatThePeerMayWriteAsItself) {
  Pipe p(false, "");
  p.a->set_inbound_gate(std::make_shared<OnlyUnderM>());
  std::vector<std::string> refused;
  p.a->set_on_refused(
      [&](const cvc::state_mutation *m, const cvc::state_message *, const std::string &why) {
        if (m)
          refused.push_back(m->path + ": " + why);
      });
  p.hellos();
  cvc::state::instance(p.app_b)("m.ok").value("1");
  cvc::state::instance(p.app_b)("elsewhere").value("1");
  p.pump();
  EXPECT_EQ(val(p.app_a, "m.ok"), "1");
  EXPECT_FALSE(has(p.app_a, "elsewhere"));
  // Another origin, even under m: refused.
  cvc::state_pipe_frame f = frame(2);
  f.mutation.origin_node_id = "someone";
  f.mutation.sequence = 1;
  f.mutation.path = "m.spoofed";
  f.mutation.string_value = "1";
  EXPECT_TRUE(p.a->feed_frame(cvc::encode_state_pipe_frame(f)));
  EXPECT_FALSE(has(p.app_a, "m.spoofed"));
  EXPECT_EQ(p.a->total_inbound_rejected(), 2u);
  ASSERT_EQ(refused.size(), 2u);
  EXPECT_EQ(refused[1], "m.spoofed: it names another origin");
}

// A peer whose Hello claims this end's own node id never speaks.
TEST(StateTransportPipeTest, TheInboundGateRefusesThisEndsOwnId) {
  Pipe p(false, "");
  p.a->set_inbound_gate(std::make_shared<cvc::state_inbound_gate>());
  cvc::state_pipe_hello h;
  h.node_id = "shell";
  h.cluster_id = "c";
  cvc::state_pipe_frame f = frame(1);
  f.hello = h;
  ASSERT_TRUE(p.a->feed_frame(cvc::encode_state_pipe_frame(f)));
  cvc::state_pipe_frame m = frame(2);
  m.mutation.origin_node_id = "shell";
  m.mutation.sequence = 1;
  m.mutation.path = "m.x";
  m.mutation.string_value = "1";
  EXPECT_TRUE(p.a->feed_frame(cvc::encode_state_pipe_frame(m)));
  EXPECT_FALSE(has(p.app_a, "m.x"));
  EXPECT_EQ(p.a->total_inbound_rejected(), 1u);
}

// ── The pipe's own rules ──

TEST(StateTransportPipeTest, FramesArriveInAnyPieces) {
  Pipe p(false);
  cvc::state_pipe_frame h = frame(1);
  h.hello.node_id = "child";
  cvc::state_pipe_frame m = frame(2);
  m.mutation.origin_node_id = "child";
  m.mutation.sequence = 1;
  m.mutation.path = "m.bytewise";
  m.mutation.string_value = "1";
  const std::string bytes =
      framed(cvc::encode_state_pipe_frame(h)) + framed(cvc::encode_state_pipe_frame(m));
  for (char c : bytes)
    ASSERT_TRUE(p.a->feed(&c, 1));
  EXPECT_EQ(val(p.app_a, "m.bytewise"), "1");
  EXPECT_EQ(p.a->frames_in(), 2u);
}

TEST(StateTransportPipeTest, AFrameLargerThan4MiBClosesThePipe) {
  Pipe p;
  const std::string len = {'\x01', '\x00', '\x40', '\x00'}; // 4 MiB + 1: refused from its length
  EXPECT_FALSE(p.a->feed(len.data(), len.size()));
  EXPECT_TRUE(p.a->closed());
  EXPECT_EQ(p.a_closed, "a frame larger than 4 MiB (4194305 bytes)");
  // Nothing more is taken, or sent.
  cvc::state::instance(p.app_a)("m.after").value("1");
  p.a->pump_all();
  EXPECT_GT(p.a->frames_unsent(), 0u);
}

TEST(StateTransportPipeTest, EveryUnlistedFrameKindClosesThePipe) {
  for (const auto &[kind, name] : std::vector<std::pair<int, std::string>>{{0, "none"},
                                                                           {8, "heartbeat"},
                                                                           {9, "media"},
                                                                           {12, "device proof"},
                                                                           {13, "pose snapshot"},
                                                                           {40, "none"}}) {
    Pipe p;
    EXPECT_FALSE(p.a->feed_frame(cvc::encode_state_pipe_frame(frame(kind)))) << name;
    EXPECT_EQ(p.a_closed, "a frame the pipe does not take (" + name + ")") << kind;
  }
  Pipe garbage;
  EXPECT_FALSE(garbage.a->feed_frame(std::string("\xff\xff\xff\xff", 4)));
  EXPECT_EQ(garbage.a_closed, "a frame that is not a Frame");
}

TEST(StateTransportPipeTest, HelloComesFirstAndOnce) {
  {
    Pipe p(false);
    EXPECT_FALSE(p.a->feed_frame(cvc::encode_state_pipe_frame(frame(10))));
    EXPECT_EQ(p.a_closed, "a frame before its Hello (ping)");
  }
  {
    Pipe p;
    cvc::state_pipe_frame h = frame(1);
    h.hello.node_id = "child";
    EXPECT_FALSE(p.a->feed_frame(cvc::encode_state_pipe_frame(h)));
    EXPECT_EQ(p.a_closed, "a second Hello");
  }
  {
    Pipe p(false);
    p.a->set_on_hello([](const cvc::state_pipe_hello &h, std::string &why) {
      why = "not you (" + h.node_id + ")";
      return false;
    });
    cvc::state_pipe_frame h = frame(1);
    h.hello.node_id = "child";
    EXPECT_FALSE(p.a->feed_frame(cvc::encode_state_pipe_frame(h)));
    EXPECT_EQ(p.a_closed, "not you (child)");
  }
}

TEST(StateTransportPipeTest, TheSandboxsHelloFieldsCross) {
  Pipe p(false);
  cvc::state_pipe_hello h;
  h.node_id = "child";
  h.cluster_id = "c";
  h.sandbox = true;
  h.protocol = 1;
  h.build_id = "b";
  h.capabilities = {"state_exec", "test"};
  h.app = "fe";
  h.pid_base = 3 << 24;
  h.warm_pid = (3 << 24) + 1;
  p.b->send_hello(h);
  p.deliver();
  ASSERT_TRUE(p.a->have_peer_hello());
  const cvc::state_pipe_hello got = p.a->peer_hello();
  EXPECT_TRUE(got.sandbox);
  EXPECT_EQ(got.protocol, 1u);
  EXPECT_EQ(got.build_id, "b");
  EXPECT_EQ(got.capabilities, h.capabilities);
  EXPECT_EQ(got.app, "fe");
  EXPECT_EQ(got.pid_base, 3 << 24);
  EXPECT_EQ(got.warm_pid, (3 << 24) + 1);
}

// Control messages ("@sandbox." paths) go to the control handler, never to the shard; with none,
// they close the pipe.
TEST(StateTransportPipeTest, ControlMessagesGoToTheirHandler) {
  Pipe p;
  std::vector<std::string> kinds;
  p.b->set_on_control([&](const std::string &kind, const cvc::state_message &m, std::string &) {
    kinds.push_back(kind + ":" + std::string(m.bytes.begin(), m.bytes.end()));
    return true;
  });
  EXPECT_TRUE(p.a->send_control("open", {'x'}));
  p.deliver();
  EXPECT_EQ(kinds, std::vector<std::string>{"open:x"});
  EXPECT_TRUE(p.b->send_control("anything", {}));
  p.deliver();
  EXPECT_TRUE(p.a->closed());
  EXPECT_EQ(p.a_closed, "a control message the pipe does not take (anything)");
  // publish_message never sends one.
  cvc::state_message m = cvc::state_message::make_text("@sandbox.close", "x");
  EXPECT_EQ(p.b->publish_message(m).peers, 0u);
}

// Held: what the gate admits waits for take_inbound; one past the backlog limit closes the pipe.
TEST(StateTransportPipeTest, HeldWritesWaitAndTheBacklogLimitClosesThePipe) {
  Pipe p(false, "");
  p.a->set_inbound_gate(std::make_shared<cvc::state_inbound_gate>());
  p.a->set_hold_inbound(3);
  p.hellos();
  for (int i = 0; i < 3; ++i)
    cvc::state::instance(p.app_b)("m.k" + std::to_string(i)).value("v");
  p.pump();
  EXPECT_FALSE(has(p.app_a, "m.k0")) << "held, not applied";
  EXPECT_EQ(p.a->inbound_backlog(), 3u);
  const std::vector<cvc::state_mutation> two = p.a->take_inbound(2);
  ASSERT_EQ(two.size(), 2u);
  EXPECT_EQ(two[0].path, "m.k0");
  EXPECT_EQ(p.a->inbound_backlog(), 1u);
  for (int i = 3; i < 6; ++i)
    cvc::state::instance(p.app_b)("m.k" + std::to_string(i)).value("v");
  p.pump();
  EXPECT_TRUE(p.a->closed());
  EXPECT_EQ(p.a_closed, "more than 3 changes the shell had not applied yet");
}

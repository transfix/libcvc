/*
  state_exec_coordinator_test.cpp — Phase 6 integration tests
  Steps 28-33: coordinator election, submission, migration,
  observation, admin controls, and end-to-end scenarios.
*/

#include <atomic>
#include <chrono>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/exec_coordinator.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/lock_manager.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/resource_policy.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/state_value_codec.h>
#include <cvc/state/state_message.h>
#include <cvc/state/state_message_bus.h>
#include <cvc/state/state_transport.h>
#include <deque>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::state_exec;
using cvc::state_message;
using cvc::state_message_bus;

// ===========================================================================
// Fixture: single-node coordinator
// ===========================================================================

class CoordinatorTest : public ::testing::Test {
protected:
  cvc::app app_ctx;
  state_message_bus bus;
  scheduler sched;
  exec_coordinator coord;

  void SetUp() override {
    coord.set_node_id("node-A");
    coord.set_cluster_id("cluster-1");
    coord.attach_scheduler(&sched);
    coord.attach_message_bus(&bus);
  }

  void TearDown() override {
    if (coord.is_running())
      coord.stop();
  }
};

// ===========================================================================
// Step 28: Election, heartbeat, handoff
// ===========================================================================

TEST_F(CoordinatorTest, StartRequiresBus) {
  exec_coordinator c;
  c.set_node_id("x");
  c.set_cluster_id("c");
  c.attach_scheduler(&sched);
  // No bus attached
  EXPECT_THROW(c.start(), std::runtime_error);
}

TEST_F(CoordinatorTest, StartRequiresScheduler) {
  exec_coordinator c;
  c.set_node_id("x");
  c.set_cluster_id("c");
  c.attach_message_bus(&bus);
  // No scheduler attached
  EXPECT_THROW(c.start(), std::runtime_error);
}

TEST_F(CoordinatorTest, StartStopLifecycle) {
  EXPECT_FALSE(coord.is_running());
  coord.start();
  EXPECT_TRUE(coord.is_running());
  coord.stop();
  EXPECT_FALSE(coord.is_running());
}

TEST_F(CoordinatorTest, DoubleStartNoop) {
  coord.start();
  coord.start(); // should not throw
  EXPECT_TRUE(coord.is_running());
}

TEST_F(CoordinatorTest, DoubleStopNoop) {
  coord.start();
  coord.stop();
  coord.stop(); // should not throw
  EXPECT_FALSE(coord.is_running());
}

TEST_F(CoordinatorTest, SingleNodeBecomesLeader) {
  // With no other nodes, election timeout should make us leader
  exec_coordinator::config cfg;
  cfg.election_timeout = std::chrono::milliseconds(50);
  coord.set_config(cfg);
  coord.start();

  // Simulate election timeout via heartbeat handler
  // The election starts on start(). Send ourselves a heartbeat
  // after the timeout to trigger the victory check.
  std::this_thread::sleep_for(std::chrono::milliseconds(60));
  coord.emit_heartbeat();

  // Now check — election timeout should have triggered victory
  // (but since we're the only node and no alive response came)
  // We need to trigger the heartbeat handler which checks the timeout
  auto hb = state_message::make_text("__state_exec.cluster-1.heartbeat",
                                     "{\"node_id\":\"dummy\",\"is_leader\":false,\"stats\":\"{}\"}",
                                     MIME_EXEC_HEARTBEAT);
  hb.cluster_id = "cluster-1";
  hb.origin_node_id = "dummy";
  coord.on_message(hb);

  EXPECT_TRUE(coord.is_leader());
  EXPECT_EQ(coord.leader_node_id(), "node-A");
}

TEST_F(CoordinatorTest, ElectionVictoryMessage) {
  coord.start();

  // Receive a victory message from another node
  auto msg = state_message::make_text("__state_exec.cluster-1.election",
                                      "{\"type\":\"election-victory\",\"node_id\":\"node-B\"}",
                                      MIME_EXEC_ELECTION);
  msg.cluster_id = "cluster-1";
  msg.origin_node_id = "node-B";

  coord.on_message(msg);

  EXPECT_FALSE(coord.is_leader());
  EXPECT_EQ(coord.leader_node_id(), "node-B");
}

// The bus hands a message to its subscribers on the thread that admits it, with the bus's lock
// held, and a subscriber may answer at once. Here one answers start()'s election with a victory
// for node-B, which reaches accept_leader, and so leader_mu_, from inside start(). start() used
// to hold leader_mu_ across its announcement, so this relocked it: glibc deadlocks, and MSVC
// throws, which the bus swallows along with the victory. Across two threads (one in start(),
// one admitting a victory) it was a lock-order inversion with the bus's lock.
TEST_F(CoordinatorTest, StartAcceptsAVictoryAnsweredDuringItsElection) {
  auto answer = bus.subscribe("__state_exec.cluster-1.election", [this](const state_message &m) {
    if (m.string_value.find("\"election-start\"") == std::string::npos)
      return;
    auto victory = state_message::make_text(
        "__state_exec.cluster-1.election", "{\"type\":\"election-victory\",\"node_id\":\"node-B\"}",
        MIME_EXEC_ELECTION);
    victory.cluster_id = "cluster-1";
    bus.admit(victory);
  });

  coord.start();
  bus.unsubscribe(answer);

  EXPECT_FALSE(coord.is_leader());
  EXPECT_EQ(coord.leader_node_id(), "node-B");
}

TEST_F(CoordinatorTest, ElectionBullyHigherIdWins) {
  coord.start();

  // Send election-start from node-Z (higher ID than node-A)
  auto msg = state_message::make_text(
      "__state_exec.cluster-1.election",
      "{\"type\":\"election-start\",\"node_id\":\"node-Z\",\"priority\":0,\"timestamp\":0}",
      MIME_EXEC_ELECTION);
  msg.cluster_id = "cluster-1";
  msg.origin_node_id = "node-Z";

  // node-A should NOT send alive since node-Z has higher ID
  // (bully protocol: higher wins)
  coord.on_message(msg);
  // node-A should stop its election
  EXPECT_FALSE(coord.is_leader());
}

TEST_F(CoordinatorTest, ElectionBullyLowerIdLoses) {
  coord.start();

  // node-A should beat a node with lower ID
  // First, capture messages sent by coord
  std::vector<state_message> captured;
  bus.subscribe("", [&](const state_message &m) { captured.push_back(m); });

  auto msg = state_message::make_text(
      "__state_exec.cluster-1.election",
      "{\"type\":\"election-start\",\"node_id\":\"node-0\",\"priority\":0,\"timestamp\":0}",
      MIME_EXEC_ELECTION);
  msg.cluster_id = "cluster-1";
  msg.origin_node_id = "node-0";

  coord.on_message(msg);

  // node-A should have sent an alive message since A > 0
  bool found_alive = false;
  for (const auto &c : captured) {
    if (c.string_value.find("election-alive") != std::string::npos) {
      found_alive = true;
      break;
    }
  }
  EXPECT_TRUE(found_alive);
}

TEST_F(CoordinatorTest, ElectionPriorityOverridesId) {
  exec_coordinator::config cfg;
  cfg.election_priority = 10;
  coord.set_config(cfg);
  coord.start();

  // node-Z has higher ID but lower priority
  auto msg = state_message::make_text(
      "__state_exec.cluster-1.election",
      "{\"type\":\"election-start\",\"node_id\":\"node-Z\",\"priority\":5,\"timestamp\":0}",
      MIME_EXEC_ELECTION);
  msg.cluster_id = "cluster-1";
  msg.origin_node_id = "node-Z";

  std::vector<state_message> captured;
  bus.subscribe("", [&](const state_message &m) { captured.push_back(m); });

  coord.on_message(msg);

  // node-A (priority 10) should beat node-Z (priority 5)
  bool found_alive = false;
  for (const auto &c : captured) {
    if (c.string_value.find("election-alive") != std::string::npos) {
      found_alive = true;
      break;
    }
  }
  EXPECT_TRUE(found_alive);
}

TEST_F(CoordinatorTest, Handoff) {
  coord.start();
  // Make ourselves leader first
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);
  EXPECT_TRUE(coord.is_leader());

  // Handoff to node-B
  EXPECT_TRUE(coord.admin_handoff("node-B"));
  EXPECT_FALSE(coord.is_leader());
  EXPECT_EQ(coord.leader_node_id(), "node-B");
}

TEST_F(CoordinatorTest, HandoffRequiresLeader) {
  coord.start();
  EXPECT_FALSE(coord.admin_handoff("node-B"));
}

TEST_F(CoordinatorTest, MembershipDeadTriggersReelection) {
  coord.start();

  // Set leader to node-B
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-B\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);
  EXPECT_EQ(coord.leader_node_id(), "node-B");

  // Simulate node-B dying
  coord.on_membership_event(2, "node-B"); // 2 = dead

  // Election should have been started
  auto s = coord.stats();
  EXPECT_GE(s.elections_initiated, 1u);
}

TEST_F(CoordinatorTest, HeartbeatEmitAndReceive) {
  coord.start();

  // Emit heartbeat
  coord.emit_heartbeat();
  auto s = coord.stats();
  EXPECT_EQ(s.heartbeats_sent, 1u);

  // Receive heartbeat from another node
  auto hb =
      state_message::make_text("__state_exec.cluster-1.heartbeat",
                               "{\"node_id\":\"node-B\",\"is_leader\":false,\"stats\":\"{\\\"total_"
                               "processes\\\":3,\\\"running\\\":2,\\\"ready\\\":1,\\\"paused\\\":0,"
                               "\\\"terminated\\\":0,\\\"killed\\\":0,\\\"total_steps\\\":100}\"}",
                               MIME_EXEC_HEARTBEAT);
  hb.cluster_id = "cluster-1";
  hb.origin_node_id = "node-B";
  coord.on_message(hb);

  s = coord.stats();
  EXPECT_EQ(s.heartbeats_received, 1u);
}

TEST_F(CoordinatorTest, ElectionStats) {
  coord.start();
  coord.request_election();

  auto s = coord.stats();
  // start() triggers one election, request_election() triggers another
  EXPECT_GE(s.elections_initiated, 2u);
}

// CB-1: start_election writes the election's start time from the host, the membership callback or
// a bus thread, and handle_heartbeat reads it on a bus thread. Elections started on this thread
// while another delivers heartbeats were a data race on that time (the TSan legs report it) until
// it became atomic. The timeout is an hour, so no heartbeat may declare a victory.
TEST_F(CoordinatorTest, CB01_ElectionsAndHeartbeatsOnTwoThreads) {
  exec_coordinator::config cfg;
  cfg.election_timeout = std::chrono::hours(1);
  coord.set_config(cfg);
  coord.start();

  auto hb = state_message::make_text(
      "__state_exec.cluster-1.heartbeat",
      "{\"node_id\":\"node-B\",\"is_leader\":false,\"stats\":\"{}\"}", MIME_EXEC_HEARTBEAT);
  hb.cluster_id = "cluster-1";
  hb.origin_node_id = "node-B";

  constexpr int kRounds = 2000;
  std::atomic<bool> go{false};
  std::thread bus_thread([&] {
    while (!go.load())
      std::this_thread::yield();
    for (int i = 0; i < kRounds; ++i)
      coord.on_message(hb);
  });
  go = true;
  for (int i = 0; i < kRounds; ++i)
    coord.request_election();
  bus_thread.join();

  EXPECT_FALSE(coord.is_leader());
  EXPECT_EQ(coord.stats().heartbeats_received, static_cast<std::uint64_t>(kRounds));
}

// ===========================================================================
// Step 29: Process submission
// ===========================================================================

TEST_F(CoordinatorTest, SubmitLocalAsLeader) {
  coord.start();
  // Become leader
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);
  EXPECT_TRUE(coord.is_leader());

  auto result = coord.submit("(+ 1 2)");
  EXPECT_TRUE(result.accepted);
  EXPECT_GE(result.pid, 1);
  EXPECT_EQ(result.node_id, "node-A");
}

TEST_F(CoordinatorTest, SubmitWithPolicyValidation) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  resource_policy policy;
  policy.max_time_max = 30.0;
  policy.max_time_default = 10.0;
  policy.enforce = resource_policy::mode::clamp;
  coord.set_resource_policy(policy);

  execute_options opts;
  opts.max_time = 999.0; // exceeds max
  auto result = coord.submit("(+ 1 2)", opts);
  EXPECT_TRUE(result.accepted);
  // Time was clamped to max_time_max by resource_policy
}

TEST_F(CoordinatorTest, SubmitProcessCountLimit) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  resource_policy policy;
  policy.max_processes = 2;
  coord.set_resource_policy(policy);

  auto r1 = coord.submit("(+ 1 2)");
  EXPECT_TRUE(r1.accepted);

  auto r2 = coord.submit("(+ 3 4)");
  EXPECT_TRUE(r2.accepted);

  auto r3 = coord.submit("(+ 5 6)");
  EXPECT_FALSE(r3.accepted);
  EXPECT_EQ(r3.error, "max_processes limit reached");
}

TEST_F(CoordinatorTest, SubmitForwardWhenNotLeader) {
  coord.start();
  // Set leader to node-B
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-B\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);
  EXPECT_FALSE(coord.is_leader());

  auto result = coord.submit("(+ 1 2)");
  // Should be forwarded (accepted but no local pid)
  EXPECT_TRUE(result.accepted);
  EXPECT_EQ(result.pid, -1);
  EXPECT_EQ(result.node_id, "node-B");
}

TEST_F(CoordinatorTest, SubmitNoScheduler) {
  exec_coordinator c;
  c.set_node_id("x");
  c.set_cluster_id("c");
  auto result = c.submit("(+ 1 2)");
  EXPECT_FALSE(result.accepted);
  EXPECT_EQ(result.error, "no scheduler attached");
}

TEST_F(CoordinatorTest, SubmitViaMessage) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  // Simulate a remote submission message
  auto msg = state_message::make_text(
      "__state_exec.cluster-1.submit",
      "{\"action\":\"submit\",\"script\":\"(+ 10 20)\",\"name\":\"remote-proc\","
      "\"priority\":5,\"uid\":\"user1\",\"gid\":\"group1\","
      "\"max_steps\":1000,\"max_time\":30.0,\"max_memory\":0,"
      "\"max_messages\":0,\"reply_node\":\"node-C\"}",
      MIME_EXEC_SUBMIT);
  msg.cluster_id = "cluster-1";
  msg.origin_node_id = "node-C";

  coord.on_message(msg);
  // The submission is posted: it runs at the scheduler's next step, not on the bus's thread.
  EXPECT_EQ(sched.process_count(), 0);
  sched.step();

  auto s = coord.stats();
  EXPECT_EQ(s.submissions_received, 1u);
  EXPECT_EQ(s.submissions_accepted, 1u);

  // Verify process was created
  EXPECT_EQ(sched.process_count(), 1);
}

// A posted entry must not throw (post_control): a script that doesn't parse is a rejected
// submission, answered as one, and the step that ran it goes on.
TEST_F(CoordinatorTest, SubmitViaMessageThatDoesNotParseIsRejected) {
  coord.start();
  coord.on_message(state_message::make_text(
      "__state_exec.cluster-1.election", "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
      MIME_EXEC_ELECTION));
  std::vector<state_message> replies;
  bus.subscribe("__state_exec.cluster-1.submit.reply.node-C",
                [&](const state_message &m) { replies.push_back(m); });

  auto msg = state_message::make_text("__state_exec.cluster-1.submit",
                                      "{\"action\":\"submit\",\"script\":\"(+ 1\","
                                      "\"reply_node\":\"node-C\"}",
                                      MIME_EXEC_SUBMIT);
  msg.cluster_id = "cluster-1";
  coord.on_message(msg);
  EXPECT_NO_THROW(sched.step());

  auto s = coord.stats();
  EXPECT_EQ(s.submissions_received, 1u);
  EXPECT_EQ(s.submissions_rejected, 1u);
  EXPECT_EQ(s.submissions_accepted, 0u);
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_NE(replies[0].string_value.find("\"accepted\":false"), std::string::npos);
}

TEST_F(CoordinatorTest, SubmitStats) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  coord.submit("(+ 1 2)");
  coord.submit("(+ 3 4)");

  auto s = coord.stats();
  EXPECT_EQ(s.submissions_received, 2u);
  EXPECT_EQ(s.submissions_accepted, 2u);
}

TEST_F(CoordinatorTest, SubmitExpr) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  // Direct expression submission
  auto expr = value_t(std::make_shared<std::vector<value_t>>(
      std::vector<value_t>{value_t(std::string("+")), value_t(int64_t(10)), value_t(int64_t(20))}));
  auto result = coord.submit(expr);
  EXPECT_TRUE(result.accepted);
  EXPECT_GE(result.pid, 1);
}

// ===========================================================================
// Step 30: Process migration
// ===========================================================================

TEST_F(CoordinatorTest, MigrateToSelfFails) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  coord.submit("(+ 1 2)");
  auto result = coord.migrate(1, "node-A");
  EXPECT_FALSE(result.success);
  EXPECT_EQ(result.error, "cannot migrate to self");
}

// migrate() only requests the migration: the pause fails on the scheduler's thread, at its next
// step, and the failure shows in the stats.
TEST_F(CoordinatorTest, MigrateNonexistentProcess) {
  coord.start();
  auto result = coord.migrate(999, "node-B");
  EXPECT_TRUE(result.success);
  EXPECT_EQ(result.new_pid, -1);
  EXPECT_EQ(result.target_node, "node-B");
  EXPECT_EQ(result.error, "");
  EXPECT_EQ(coord.stats().migrations_failed, 0u);
  sched.step();
  auto s = coord.stats();
  EXPECT_EQ(s.migrations_failed, 1u);
  EXPECT_EQ(s.migrations_initiated, 0u);
}

TEST_F(CoordinatorTest, MigrateNoScheduler) {
  exec_coordinator c;
  c.set_node_id("x");
  c.set_cluster_id("c");
  auto result = c.migrate(1, "node-B");
  EXPECT_FALSE(result.success);
  EXPECT_EQ(result.error, "no scheduler");
}

TEST_F(CoordinatorTest, MigrateRunningProcess) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  // Submit and partially run a process
  auto sr = coord.submit("(begin (+ 1 2) (+ 3 4) (+ 5 6))");
  EXPECT_TRUE(sr.accepted);
  int pid = sr.pid;

  // Capture migration message
  std::vector<state_message> captured;
  bus.subscribe("__state_exec.cluster-1.migrate",
                [&](const state_message &m) { captured.push_back(m); });

  auto result = coord.migrate(pid, "node-B");
  EXPECT_TRUE(result.success);
  EXPECT_EQ(result.target_node, "node-B");
  sched.step(); // the migration runs on the scheduler's thread

  auto s = coord.stats();
  EXPECT_EQ(s.migrations_initiated, 1u);
}

TEST_F(CoordinatorTest, MigrateReceiveOnTarget) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  // Simulate receiving a migration request
  auto msg = state_message::make_text(
      "__state_exec.cluster-1.migrate.node-A",
      "{\"action\":\"migrate-request\",\"source_node\":\"node-B\","
      "\"source_pid\":42,"
      "\"process_data\":\"{\\\"name\\\":\\\"migrated-proc\\\","
      "\\\"priority\\\":3,\\\"uid\\\":\\\"user1\\\",\\\"gid\\\":\\\"g1\\\","
      "\\\"max_memory\\\":1024,\\\"max_time\\\":60.0,\\\"max_messages\\\":100}\"}",
      MIME_EXEC_MIGRATE);
  msg.cluster_id = "cluster-1";
  msg.origin_node_id = "node-B";

  coord.on_message(msg);
  sched.step(); // the ingest is posted: it runs at the scheduler's next step

  // A new process should have been created
  EXPECT_GE(sched.process_count(), 1);

  auto s = coord.stats();
  EXPECT_EQ(s.migrations_completed, 1u);
}

TEST_F(CoordinatorTest, MigrateAckReceived) {
  coord.start();

  // Simulate receiving a migration ack
  auto msg = state_message::make_text("__state_exec.cluster-1.migrate.node-A",
                                      "{\"action\":\"migrate-ack\",\"source_pid\":1,\"new_pid\":5,"
                                      "\"target_node\":\"node-B\",\"success\":true}",
                                      MIME_EXEC_MIGRATE);
  msg.cluster_id = "cluster-1";
  msg.origin_node_id = "node-B";

  coord.on_message(msg);

  auto s = coord.stats();
  EXPECT_EQ(s.migrations_completed, 1u);
}

namespace {

// A transport whose migrate-requests fail: publish_message throws for them, as a transport that
// loses its peers may.
struct migrate_refusing_transport : cvc::state_transport {
  void register_shard(cvc::state_cluster_shard *) override {}
  void unregister_shard(cvc::state_cluster_shard *) override {}
  publish_stats publish(const cvc::state_mutation &) override { return {}; }
  publish_message_stats publish_message(const state_message &m) override {
    if (m.string_value.find("\"migrate-request\"") != std::string::npos)
      throw std::runtime_error("transport down");
    return {};
  }
  std::size_t pump_shard(cvc::state_cluster_shard &) override { return 0; }
  std::size_t pump_all() override { return 0; }
  void flush() override {}
};

} // namespace

// A migration whose send throws fails as a whole: its entry resumes the process, which runs on
// here, and counts one failed migration and none initiated. It used to leave the process paused
// for good, counted both initiated and failed.
TEST_F(CoordinatorTest, AMigrationWhoseSendThrowsResumesItsProcess) {
  migrate_refusing_transport transport;
  cvc::state_cluster_shard shard(app_ctx, "cluster_1", "node_C"); // C identifiers
  shard.set_transport(&transport);
  exec_coordinator c;
  c.set_node_id("node_C");
  c.set_cluster_id("cluster_1");
  c.attach_scheduler(&sched);
  c.attach_shard(&shard);
  c.attach_message_bus(&shard.message_bus());
  c.start();

  const int pid = sched.execute(std::string("(while #t nil)"));
  const uint64_t steps = sched.get_process_info(pid)->step_count;
  EXPECT_TRUE(c.migrate(pid, "node-B").success); // requested
  sched.step(); // the migration fails, then the process takes a step
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::ready);
  EXPECT_GT(sched.get_process_info(pid)->step_count, steps); // it ran: not paused
  auto s = c.stats();
  EXPECT_EQ(s.migrations_failed, 1u);
  EXPECT_EQ(s.migrations_initiated, 0u);
  c.stop();
}

// IO-1: a process whose chroot has channel state (a policy, an end or a parked sender) is not
// migrated, since the process codec carries none of it yet (channel_flow.h): the migration fails,
// and the process runs on here.
TEST_F(CoordinatorTest, AProcessWithChannelStateIsNotMigrated) {
  coord.start();
  execute_options opts;
  opts.root_path = "doc";
  const int pid = sched.execute(std::string("(while #t nil)"), opts);
  ASSERT_EQ(sched.close_channel("doc.channels.out", "done", ""), 1);
  EXPECT_NE(sched.channel_move_refusal(pid), "");
  EXPECT_TRUE(coord.migrate(pid, "node-B").success); // requested
  sched.step();
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::ready);
  auto s = coord.stats();
  EXPECT_EQ(s.migrations_failed, 1u);
  EXPECT_EQ(s.migrations_initiated, 0u);
}

// IO-9b: a process with a live program of the host's (host_handles.h), its own or one whose
// channels are under its chroot, is not migrated (IO-P7). Once the program is over it is.
TEST_F(CoordinatorTest, AProcessWithALiveProgramIsNotMigrated) {
  coord.start();
  execute_options opts;
  opts.root_path = "doc";
  const int pid = sched.execute(std::string("(while #t nil)"), opts);
  ASSERT_TRUE(sched.hold_handle({"proc:1", -1, {"doc.channels.proc.1.stdout"}}));
  EXPECT_TRUE(coord.migrate(pid, "node-B").success); // requested
  sched.step();
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::ready);
  EXPECT_EQ(coord.stats().migrations_failed, 1u);
  EXPECT_EQ(coord.stats().migrations_initiated, 0u);
  ASSERT_TRUE(sched.drop_handle("proc:1"));
  EXPECT_TRUE(coord.migrate(pid, "node-B").success);
  sched.step();
  EXPECT_EQ(coord.stats().migrations_initiated, 1u);
}

// A sent migration whose source process can't be killed: its kill is made to throw before it
// kills, by marking the scheduler's thread as running an async kernel from the send on (every
// scheduler mutator refuses a kernel). The entry tries the kill once more, then leaves the process
// paused, never resumed, so it doesn't run here as well as on the target, and counts it.
TEST_F(CoordinatorTest, AMigrationWhoseKillThrowsLeavesItsProcessPaused) {
  coord.start();
  const int pid = sched.execute(std::string("(while #t nil)"));
  std::unique_ptr<scheduler_base::kernel_thread_scope> kernel;
  bus.subscribe("__state_exec.cluster-1.migrate.node-B", [&](const state_message &) {
    // until the step is over
    kernel = std::make_unique<scheduler_base::kernel_thread_scope>(&sched);
  });
  EXPECT_TRUE(coord.migrate(pid, "node-B").success); // requested
  EXPECT_NO_THROW(sched.step());
  ASSERT_TRUE(kernel) << "the request was never sent";
  kernel.reset();
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::paused);
  auto s = coord.stats();
  EXPECT_EQ(s.migrations_initiated, 1u);
  EXPECT_EQ(s.migrations_kill_failed, 1u);
  EXPECT_EQ(s.migrations_failed, 0u);
  sched.step(); // nothing resumes it
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::paused);
}

// ===========================================================================
// Step 31: Cross-cluster observation
// ===========================================================================

TEST_F(CoordinatorTest, PsAllLocalOnly) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  coord.submit("(+ 1 2)");
  coord.submit("(+ 3 4)");

  auto procs = coord.ps_all();
  EXPECT_EQ(procs.size(), 2u);
  for (const auto &p : procs) {
    EXPECT_EQ(p.node_id, "node-A");
  }
}

TEST_F(CoordinatorTest, PsAllWithRemote) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  coord.submit("(+ 1 2)");

  // Receive status broadcast from remote node
  auto status = state_message::make_text(
      "__state_exec.cluster-1.status",
      "{\"node_id\":\"node-B\","
      "\"processes\":\"[{\\\"pid\\\":1,\\\"name\\\":\\\"remote-proc\\\","
      "\\\"status\\\":\\\"running\\\",\\\"priority\\\":0,\\\"uid\\\":\\\"\\\","
      "\\\"gid\\\":\\\"\\\",\\\"step_count\\\":50,\\\"elapsed_time\\\":1.5,"
      "\\\"current_memory\\\":0,\\\"peak_memory\\\":0,\\\"max_memory\\\":0,"
      "\\\"max_time\\\":0,\\\"message_count\\\":0,\\\"max_messages\\\":0,"
      "\\\"parent_pid\\\":-1}]\","
      "\"stats\":\"{\\\"total_processes\\\":1,\\\"running\\\":1,\\\"ready\\\":0,"
      "\\\"paused\\\":0,\\\"terminated\\\":0,\\\"killed\\\":0,\\\"total_steps\\\":50}\"}",
      MIME_EXEC_STATUS);
  status.cluster_id = "cluster-1";
  status.origin_node_id = "node-B";
  coord.on_message(status);

  auto procs = coord.ps_all();
  EXPECT_EQ(procs.size(), 2u);

  bool found_local = false, found_remote = false;
  for (const auto &p : procs) {
    if (p.node_id == "node-A")
      found_local = true;
    if (p.node_id == "node-B")
      found_remote = true;
  }
  EXPECT_TRUE(found_local);
  EXPECT_TRUE(found_remote);
}

TEST_F(CoordinatorTest, ClusterStatsLocalOnly) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  coord.submit("(+ 1 2)");

  auto cs = coord.cluster_stats();
  EXPECT_EQ(cs.total_processes, 1);
  EXPECT_TRUE(cs.per_node.empty()); // no remote nodes
}

TEST_F(CoordinatorTest, ClusterStatsWithRemote) {
  coord.start();

  // Receive heartbeat from remote
  auto hb = state_message::make_text("__state_exec.cluster-1.heartbeat",
                                     "{\"node_id\":\"node-B\",\"is_leader\":false,"
                                     "\"stats\":\"{\\\"total_processes\\\":5,\\\"running\\\":3,"
                                     "\\\"ready\\\":2,\\\"paused\\\":0,\\\"terminated\\\":0,"
                                     "\\\"killed\\\":0,\\\"total_steps\\\":200}\"}",
                                     MIME_EXEC_HEARTBEAT);
  hb.cluster_id = "cluster-1";
  hb.origin_node_id = "node-B";
  coord.on_message(hb);

  auto cs = coord.cluster_stats();
  EXPECT_EQ(cs.per_node.size(), 1u);
  EXPECT_EQ(cs.per_node.at("node-B").total_processes, 5);
  EXPECT_EQ(cs.per_node.at("node-B").running, 3);
  EXPECT_EQ(cs.total_processes, 5); // local has 0, remote has 5
  EXPECT_EQ(cs.total_running, 3);
}

TEST_F(CoordinatorTest, StatusBroadcast) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  coord.submit("(+ 1 2)");
  coord.emit_status_broadcast();

  auto s = coord.stats();
  EXPECT_EQ(s.status_broadcasts, 1u);
}

// ===========================================================================
// Step 32: Admin controls
// ===========================================================================

TEST_F(CoordinatorTest, AdminPauseLocal) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  auto sr = coord.submit("(begin (+ 1 2) (+ 3 4))");
  int pid = sr.pid;

  EXPECT_TRUE(coord.admin_pause(pid));
  // Posted: applied at the scheduler's next step.
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::ready);
  sched.step();

  auto pi = sched.get_process_info(pid);
  ASSERT_TRUE(pi.has_value());
  EXPECT_EQ(pi->status, process_status::paused);
}

TEST_F(CoordinatorTest, AdminResumeLocal) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  auto sr = coord.submit("(begin (+ 1 2) (+ 3 4))");
  int pid = sr.pid;

  EXPECT_TRUE(coord.admin_pause(pid));
  EXPECT_TRUE(coord.admin_resume(pid));
  sched.step(); // both applied, in order; then the process takes a step

  auto pi = sched.get_process_info(pid);
  ASSERT_TRUE(pi.has_value());
  EXPECT_EQ(pi->status, process_status::ready);
}

TEST_F(CoordinatorTest, AdminKillLocal) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  auto sr = coord.submit("(begin (+ 1 2) (+ 3 4))");
  int pid = sr.pid;

  EXPECT_TRUE(coord.admin_kill(pid));
  sched.step();

  auto pi = sched.get_process_info(pid);
  ASSERT_TRUE(pi.has_value());
  EXPECT_EQ(pi->status, process_status::killed);
}

TEST_F(CoordinatorTest, AdminControlRemote) {
  coord.start();

  std::vector<state_message> captured;
  bus.subscribe("__state_exec.cluster-1.control",
                [&](const state_message &m) { captured.push_back(m); });

  // Send pause to remote node
  EXPECT_TRUE(coord.admin_pause(42, "node-B"));

  // Should have sent a control message
  bool found = false;
  for (const auto &m : captured) {
    if (m.string_value.find("\"pause\"") != std::string::npos) {
      found = true;
      break;
    }
  }
  EXPECT_TRUE(found);
}

TEST_F(CoordinatorTest, AdminSetPolicy) {
  coord.start();

  resource_policy policy;
  policy.max_processes = 10;
  policy.max_time_max = 60.0;
  policy.enforce = resource_policy::mode::strict;

  EXPECT_TRUE(coord.admin_set_policy(policy));

  auto s = coord.stats();
  EXPECT_EQ(s.admin_commands, 1u);
}

TEST_F(CoordinatorTest, ReceiveControlMessage) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  auto sr = coord.submit("(begin (+ 1 2) (+ 3 4))");
  int pid = sr.pid;

  // Simulate receiving a remote pause command
  auto msg = state_message::make_text("__state_exec.cluster-1.control.node-A",
                                      "{\"command\":\"pause\",\"pid\":" + std::to_string(pid) +
                                          ",\"from\":\"node-B\"}",
                                      MIME_EXEC_CONTROL);
  msg.cluster_id = "cluster-1";
  msg.origin_node_id = "node-B";
  coord.on_message(msg);
  sched.step(); // the command is posted: applied at the scheduler's next step

  auto pi = sched.get_process_info(pid);
  ASSERT_TRUE(pi.has_value());
  EXPECT_EQ(pi->status, process_status::paused);
}

TEST_F(CoordinatorTest, ReceivePolicyMessage) {
  coord.start();

  auto msg =
      state_message::make_text("__state_exec.cluster-1.policy",
                               "{\"from\":\"node-B\","
                               "\"policy\":\"{\\\"max_processes\\\":20,\\\"max_time_max\\\":120.0,"
                               "\\\"enforce\\\":0}\"}",
                               MIME_EXEC_POLICY);
  msg.cluster_id = "cluster-1";
  msg.origin_node_id = "node-B";
  coord.on_message(msg);

  // Policy was updated — verify by trying to submit with the new limits
  // (we can't directly read the policy, but it's applied on next submit)
}

TEST_F(CoordinatorTest, ReceiveKillCommand) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  auto sr = coord.submit("(begin (+ 1 2) (+ 3 4))");

  auto msg = state_message::make_text("__state_exec.cluster-1.control.node-A",
                                      "{\"command\":\"kill\",\"pid\":" + std::to_string(sr.pid) +
                                          ",\"from\":\"node-B\"}",
                                      MIME_EXEC_CONTROL);
  msg.cluster_id = "cluster-1";
  msg.origin_node_id = "node-B";
  coord.on_message(msg);
  sched.step();

  auto pi = sched.get_process_info(sr.pid);
  ASSERT_TRUE(pi.has_value());
  EXPECT_EQ(pi->status, process_status::killed);
}

// A bus thread's control waits for the scheduler's next step (td 8.1, 4.12): a pause, and a kill,
// that a bus thread sends while the scheduler's thread is held between steps (inside a posted
// query) leave the process as it is there, and the next step applies them. A coordinator that
// applied them on the bus thread would show the process paused or killed inside the query.
TEST_F(CoordinatorTest, ABusThreadsControlWaitsForTheSchedulersNextStep) {
  using clock_type = std::chrono::steady_clock;
  coord.start();
  // Bounds a hang only: nothing is timed.
  const auto deadline = clock_type::now() + std::chrono::seconds(30);
  for (const std::string command : {"pause", "kill"}) {
    SCOPED_TRACE(command);
    const int p = sched.execute(std::string("(while #t nil)"));
    std::atomic<bool> in_query{false}, bus_done{false};
    process_status seen = process_status::terminated;
    control_cmd hold;
    hold.what = control_cmd::kind::query;
    hold.query = [&](scheduler_base &s) {
      in_query.store(true);
      while (!bus_done.load() && clock_type::now() < deadline)
        std::this_thread::yield();
      seen = s.get_process_info(p)->status;
    };
    ASSERT_TRUE(sched.post_control(-1, std::move(hold)));
    std::thread pump([&] { sched.step(); });
    while (!in_query.load() && clock_type::now() < deadline)
      std::this_thread::yield();
    std::thread bus_thread([&] {
      auto msg = state_message::make_text(
          "__state_exec.cluster-1.control.node-A",
          "{\"command\":\"" + command + "\",\"pid\":" + std::to_string(p) + ",\"from\":\"node-B\"}",
          MIME_EXEC_CONTROL);
      msg.cluster_id = "cluster-1";
      msg.origin_node_id = "node-B";
      coord.on_message(msg);
      bus_done.store(true);
    });
    bus_thread.join();
    pump.join();
    ASSERT_TRUE(in_query.load()) << "the held query never ran";
    EXPECT_EQ(seen, process_status::ready); // between steps, before the command applies
    sched.step();
    EXPECT_EQ(sched.get_process_info(p)->status,
              command == "pause" ? process_status::paused : process_status::killed);
  }
}

TEST_F(CoordinatorTest, AdminCommandStats) {
  coord.start();

  coord.admin_pause(1);
  coord.admin_resume(1);
  coord.admin_kill(1);

  auto s = coord.stats();
  EXPECT_EQ(s.admin_commands, 3u);
}

// What the coordinator posts can outlive it (the tests and the CLI destroy it before its
// scheduler): each entry holds the coordinator's token weakly, so a submission, an ingest or a
// migration still queued once it is gone does nothing when the scheduler applies it.
TEST_F(CoordinatorTest, PostedEntriesOutliveTheCoordinator) {
  const int pid = sched.execute(std::string("(begin (+ 1 2) (+ 3 4))"));
  {
    exec_coordinator c;
    c.set_node_id("node-C");
    c.set_cluster_id("cluster-1");
    c.attach_scheduler(&sched);
    c.attach_message_bus(&bus);
    c.start();
    c.on_message(state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-C\"}",
                                          MIME_EXEC_ELECTION));
    c.on_message(state_message::make_text(
        "__state_exec.cluster-1.submit",
        "{\"action\":\"submit\",\"script\":\"(+ 10 20)\",\"reply_node\":\"node-D\"}",
        MIME_EXEC_SUBMIT));
    c.on_message(state_message::make_text(
        "__state_exec.cluster-1.migrate.node-C",
        "{\"action\":\"migrate-request\",\"source_node\":\"node-B\",\"source_pid\":42,"
        "\"process_data\":\"{\\\"name\\\":\\\"migrated-proc\\\"}\"}",
        MIME_EXEC_MIGRATE));
    EXPECT_TRUE(c.migrate(pid, "node-B").success);
  }
  EXPECT_TRUE(sched.has_pending_control());
  EXPECT_EQ(sched.step(), 1); // the entries, then a step of `pid`
  EXPECT_EQ(sched.process_count(), 1);
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::ready);
}

// ===========================================================================
// Step 33: End-to-end integration scenarios
// ===========================================================================

TEST_F(CoordinatorTest, E2E_SubmitRunAndObserve) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  // Submit multiple processes
  auto r1 = coord.submit("(+ 1 2)");
  auto r2 = coord.submit("(+ 3 4)");
  auto r3 = coord.submit("(+ 5 6)");
  EXPECT_TRUE(r1.accepted);
  EXPECT_TRUE(r2.accepted);
  EXPECT_TRUE(r3.accepted);

  // Run all processes to completion
  sched.run();

  // Observe cluster state
  auto procs = coord.ps_all();
  EXPECT_EQ(procs.size(), 3u);

  auto cs = coord.cluster_stats();
  EXPECT_EQ(cs.total_processes, 3);

  // Check results
  auto result1 = sched.get_result(r1.pid);
  ASSERT_TRUE(result1.has_value());
  EXPECT_EQ(std::get<int64_t>(result1->v), 3);
}

TEST_F(CoordinatorTest, E2E_SubmitWithResourceLimits) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  // Set strict policy
  resource_policy policy;
  policy.max_steps_max = 100;
  policy.max_steps_default = 50;
  policy.enforce = resource_policy::mode::clamp;
  coord.set_resource_policy(policy);

  execute_options opts;
  opts.max_steps = 999; // will be clamped to 100

  auto r = coord.submit("(+ 1 2)", opts);
  EXPECT_TRUE(r.accepted);

  // Run and verify it completed (simple expr, well within 100 steps)
  sched.run();
  auto result = sched.get_result(r.pid);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(std::get<int64_t>(result->v), 3);
}

TEST_F(CoordinatorTest, E2E_ForkAndObserve) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  auto r = coord.submit("(+ 10 20)");
  EXPECT_TRUE(r.accepted);

  // Fork the process
  int child_pid = sched.fork(r.pid);
  EXPECT_GT(child_pid, 0);

  auto procs = coord.ps_all();
  EXPECT_EQ(procs.size(), 2u);
}

TEST_F(CoordinatorTest, E2E_PauseResumeKill) {
  coord.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord.on_message(victory);

  auto r = coord.submit("(begin (+ 1 2) (+ 3 4) (+ 5 6))");
  int pid = r.pid;

  // Each command is posted, and applied at the scheduler's next step.
  // Pause
  EXPECT_TRUE(coord.admin_pause(pid));
  sched.step();
  auto pi = sched.get_process_info(pid);
  EXPECT_EQ(pi->status, process_status::paused);

  // Resume (the step then runs the process)
  EXPECT_TRUE(coord.admin_resume(pid));
  sched.step();
  pi = sched.get_process_info(pid);
  EXPECT_EQ(pi->status, process_status::ready);

  // Kill
  EXPECT_TRUE(coord.admin_kill(pid));
  sched.step();
  pi = sched.get_process_info(pid);
  EXPECT_EQ(pi->status, process_status::killed);
}

TEST_F(CoordinatorTest, E2E_MultiNodeHeartbeatAggregation) {
  coord.start();

  // Simulate heartbeats from 3 remote nodes
  for (int i = 1; i <= 3; ++i) {
    std::string nid = "node-" + std::to_string(i);
    std::ostringstream stats_json;
    stats_json << "{\\\"total_processes\\\":" << i * 2 << ",\\\"running\\\":" << i
               << ",\\\"ready\\\":" << i << ",\\\"paused\\\":0,\\\"terminated\\\":0"
               << ",\\\"killed\\\":0,\\\"total_steps\\\":" << i * 100 << "}";

    auto hb = state_message::make_text("__state_exec.cluster-1.heartbeat",
                                       "{\"node_id\":\"" + nid +
                                           "\",\"is_leader\":false,"
                                           "\"stats\":\"" +
                                           stats_json.str() + "\"}",
                                       MIME_EXEC_HEARTBEAT);
    hb.cluster_id = "cluster-1";
    hb.origin_node_id = nid;
    coord.on_message(hb);
  }

  auto cs = coord.cluster_stats();
  EXPECT_EQ(cs.per_node.size(), 3u);
  // Total: 2+4+6 = 12 processes, 1+2+3 = 6 running
  EXPECT_EQ(cs.total_processes, 12);
  EXPECT_EQ(cs.total_running, 6);
}

TEST_F(CoordinatorTest, E2E_DeadNodeCleanup) {
  coord.start();

  // Add remote node via heartbeat
  auto hb = state_message::make_text("__state_exec.cluster-1.heartbeat",
                                     "{\"node_id\":\"node-B\",\"is_leader\":false,"
                                     "\"stats\":\"{\\\"total_processes\\\":5}\"}",
                                     MIME_EXEC_HEARTBEAT);
  hb.cluster_id = "cluster-1";
  hb.origin_node_id = "node-B";
  coord.on_message(hb);

  auto cs = coord.cluster_stats();
  EXPECT_EQ(cs.per_node.size(), 1u);

  // Simulate node-B dying
  coord.on_membership_event(3, "node-B"); // 3 = evicted

  cs = coord.cluster_stats();
  EXPECT_EQ(cs.per_node.size(), 0u);
}

// ===========================================================================
// Serialization round-trip tests
// ===========================================================================

TEST_F(CoordinatorTest, SerializeSchedulerStats) {
  scheduler_stats s;
  s.total_processes = 10;
  s.running = 3;
  s.ready = 2;
  s.paused = 1;
  s.terminated = 3;
  s.killed = 1;
  s.total_steps = 5000;

  auto json = exec_coordinator::serialize_scheduler_stats(s);
  scheduler_stats s2{};
  EXPECT_TRUE(exec_coordinator::deserialize_scheduler_stats(json, s2));
  EXPECT_EQ(s2.total_processes, 10);
  EXPECT_EQ(s2.running, 3);
  EXPECT_EQ(s2.ready, 2);
  EXPECT_EQ(s2.paused, 1);
  EXPECT_EQ(s2.terminated, 3);
  EXPECT_EQ(s2.killed, 1);
  EXPECT_EQ(s2.total_steps, 5000u);
}

TEST_F(CoordinatorTest, SerializeProcessInfo) {
  process_info pi{};
  pi.pid = 42;
  pi.name = "test-proc";
  pi.status = process_status::running;
  pi.priority = 5;
  pi.uid = "user1";
  pi.gid = "group1";
  pi.step_count = 100;
  pi.elapsed_time = 2.5;
  pi.current_memory = 1024;
  pi.peak_memory = 2048;
  pi.max_memory = 4096;
  pi.max_time = 60.0;
  pi.message_count = 10;
  pi.max_messages = 100;
  pi.parent_pid = -1;

  auto json = exec_coordinator::serialize_process_info(pi);
  process_info pi2{};
  EXPECT_TRUE(exec_coordinator::deserialize_process_info(json, pi2));
  EXPECT_EQ(pi2.pid, 42);
  EXPECT_EQ(pi2.name, "test-proc");
  EXPECT_EQ(pi2.status, process_status::running);
  EXPECT_EQ(pi2.priority, 5);
  EXPECT_EQ(pi2.uid, "user1");
  EXPECT_EQ(pi2.gid, "group1");
  EXPECT_EQ(pi2.step_count, 100u);
  EXPECT_DOUBLE_EQ(pi2.elapsed_time, 2.5);
  EXPECT_EQ(pi2.current_memory, 1024u);
  EXPECT_EQ(pi2.peak_memory, 2048u);
  EXPECT_EQ(pi2.max_memory, 4096u);
  EXPECT_DOUBLE_EQ(pi2.max_time, 60.0);
  EXPECT_EQ(pi2.message_count, 10u);
  EXPECT_EQ(pi2.max_messages, 100u);
  EXPECT_EQ(pi2.parent_pid, -1);
}

// The priority and lock fields cross the status broadcast too (ps_all() of a remote process),
// and an entry from a node that sends none reads as unboosted, its floor its priority.
TEST_F(CoordinatorTest, SerializeProcessInfoPriorityAndLocks) {
  process_info pi{};
  pi.pid = 7;
  pi.priority = 10;
  pi.effective_priority = -10;
  pi.priority_floor = 3;
  pi.locks_held = 2;
  pi.waiting_on = "lock /a.b";
  process_info pi2{};
  ASSERT_TRUE(exec_coordinator::deserialize_process_info(
      exec_coordinator::serialize_process_info(pi), pi2));
  EXPECT_EQ(pi2.priority, 10);
  EXPECT_EQ(pi2.effective_priority, -10);
  EXPECT_EQ(pi2.priority_floor, 3);
  EXPECT_EQ(pi2.locks_held, 2u);
  ASSERT_TRUE(pi2.waiting_on.has_value());
  EXPECT_EQ(*pi2.waiting_on, "lock /a.b");

  process_info old{};
  ASSERT_TRUE(exec_coordinator::deserialize_process_info(
      R"({"pid": 8, "name": "old", "status": "ready", "priority": 10})", old));
  EXPECT_EQ(old.effective_priority, 10);
  EXPECT_EQ(old.priority_floor, 10);
  EXPECT_EQ(old.locks_held, 0u);
  EXPECT_FALSE(old.waiting_on.has_value());
}

// A brace inside a string (a name, or a waiting_on such as "msg <channel>") is not an entry's end.
TEST_F(CoordinatorTest, SerializeProcessListBracesInStrings) {
  std::vector<process_info> procs(3);
  procs[0].pid = 1;
  procs[0].name = "a{b";
  procs[1].pid = 2;
  procs[1].waiting_on = "msg chan}x{";
  procs[2].pid = 3;
  procs[2].name = "plain \"quoted\" }";
  std::vector<process_info> back;
  ASSERT_TRUE(exec_coordinator::deserialize_process_list(
      exec_coordinator::serialize_process_list(procs), back));
  ASSERT_EQ(back.size(), 3u);
  EXPECT_EQ(back[0].name, "a{b");
  ASSERT_TRUE(back[1].waiting_on.has_value());
  EXPECT_EQ(*back[1].waiting_on, "msg chan}x{");
  EXPECT_EQ(back[2].pid, 3);
  EXPECT_EQ(back[2].name, "plain \"quoted\" }");
}

TEST_F(CoordinatorTest, SerializeProcessList) {
  std::vector<process_info> procs;
  process_info p1{};
  p1.pid = 1;
  p1.name = "proc-1";
  p1.status = process_status::ready;
  procs.push_back(p1);

  process_info p2{};
  p2.pid = 2;
  p2.name = "proc-2";
  p2.status = process_status::running;
  procs.push_back(p2);

  auto json = exec_coordinator::serialize_process_list(procs);
  std::vector<process_info> procs2;
  EXPECT_TRUE(exec_coordinator::deserialize_process_list(json, procs2));
  EXPECT_EQ(procs2.size(), 2u);
  EXPECT_EQ(procs2[0].pid, 1);
  EXPECT_EQ(procs2[0].name, "proc-1");
  EXPECT_EQ(procs2[1].pid, 2);
  EXPECT_EQ(procs2[1].name, "proc-2");
}

TEST_F(CoordinatorTest, SerializeResourcePolicy) {
  resource_policy p;
  p.max_time_min = 1.0;
  p.max_time_max = 60.0;
  p.max_time_default = 10.0;
  p.max_memory_max = 1024 * 1024;
  p.max_processes = 50;
  p.enforce = resource_policy::mode::strict;

  auto json = exec_coordinator::serialize_resource_policy(p);
  resource_policy p2;
  EXPECT_TRUE(exec_coordinator::deserialize_resource_policy(json, p2));
  EXPECT_DOUBLE_EQ(p2.max_time_min, 1.0);
  EXPECT_DOUBLE_EQ(p2.max_time_max, 60.0);
  EXPECT_DOUBLE_EQ(p2.max_time_default, 10.0);
  EXPECT_EQ(p2.max_memory_max, 1024u * 1024u);
  EXPECT_EQ(p2.max_processes, 50);
  EXPECT_EQ(p2.enforce, resource_policy::mode::strict);
}

TEST_F(CoordinatorTest, SerializeEmptyList) {
  std::vector<process_info> empty;
  auto json = exec_coordinator::serialize_process_list(empty);
  EXPECT_EQ(json, "[]");

  std::vector<process_info> out;
  EXPECT_TRUE(exec_coordinator::deserialize_process_list(json, out));
  EXPECT_TRUE(out.empty());
}

TEST_F(CoordinatorTest, DeserializeInvalidJson) {
  scheduler_stats s{};
  EXPECT_FALSE(exec_coordinator::deserialize_scheduler_stats("", s));

  process_info pi{};
  EXPECT_FALSE(exec_coordinator::deserialize_process_info("", pi));

  std::vector<process_info> procs;
  EXPECT_FALSE(exec_coordinator::deserialize_process_list("", procs));
  EXPECT_FALSE(exec_coordinator::deserialize_process_list("not-json", procs));

  resource_policy p;
  EXPECT_FALSE(exec_coordinator::deserialize_resource_policy("", p));
}

// ===========================================================================
// Ignoring own messages
// ===========================================================================

TEST_F(CoordinatorTest, IgnoresOwnElection) {
  coord.start();

  auto msg = state_message::make_text(
      "__state_exec.cluster-1.election",
      "{\"type\":\"election-start\",\"node_id\":\"node-A\",\"priority\":0,\"timestamp\":0}",
      MIME_EXEC_ELECTION);
  msg.cluster_id = "cluster-1";
  msg.origin_node_id = "node-A";

  // Should not change leader
  coord.on_message(msg);
}

TEST_F(CoordinatorTest, IgnoresOwnHeartbeat) {
  coord.start();

  auto hb = state_message::make_text("__state_exec.cluster-1.heartbeat",
                                     "{\"node_id\":\"node-A\",\"is_leader\":true,\"stats\":\"{}\"}",
                                     MIME_EXEC_HEARTBEAT);
  hb.cluster_id = "cluster-1";
  hb.origin_node_id = "node-A";
  coord.on_message(hb);

  // Should not add self to remote stats
  auto cs = coord.cluster_stats();
  EXPECT_TRUE(cs.per_node.empty());
}

TEST_F(CoordinatorTest, IgnoresMessageWhenStopped) {
  // Don't start the coordinator
  auto msg = state_message::make_text("__state_exec.cluster-1.election",
                                      "{\"type\":\"election-victory\",\"node_id\":\"node-B\"}",
                                      MIME_EXEC_ELECTION);

  coord.on_message(msg);
  // Should not crash, and leader should not be set
  EXPECT_TRUE(coord.leader_node_id().empty());
}

// ===========================================================================
// Two-coordinator simulation
// ===========================================================================

class TwoCoordinatorTest : public ::testing::Test {
protected:
  cvc::app app1, app2;
  state_message_bus shared_bus;
  scheduler sched1, sched2;
  exec_coordinator coord1, coord2;

  void SetUp() override {
    coord1.set_node_id("node-A");
    coord1.set_cluster_id("cluster-1");
    coord1.attach_scheduler(&sched1);
    coord1.attach_message_bus(&shared_bus);

    coord2.set_node_id("node-B");
    coord2.set_cluster_id("cluster-1");
    coord2.attach_scheduler(&sched2);
    coord2.attach_message_bus(&shared_bus);
  }

  void TearDown() override {
    if (coord1.is_running())
      coord1.stop();
    if (coord2.is_running())
      coord2.stop();
  }
};

TEST_F(TwoCoordinatorTest, ElectionHigherIdWins) {
  exec_coordinator::config cfg;
  cfg.election_timeout = std::chrono::milliseconds(50);
  coord1.set_config(cfg);
  coord2.set_config(cfg);

  coord1.start();
  coord2.start();

  // Simulate node-B sending election victory (B > A in string order)
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-B\"}",
                                          MIME_EXEC_ELECTION);
  victory.cluster_id = "cluster-1";
  victory.origin_node_id = "node-B";

  coord1.on_message(victory);
  coord2.on_message(victory);

  EXPECT_FALSE(coord1.is_leader());
  EXPECT_TRUE(coord2.is_leader());
  EXPECT_EQ(coord1.leader_node_id(), "node-B");
  EXPECT_EQ(coord2.leader_node_id(), "node-B");
}

TEST_F(TwoCoordinatorTest, CrossNodeControlCommands) {
  coord1.start();
  coord2.start();

  // Make node-A leader
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord1.on_message(victory);
  coord2.on_message(victory);

  // Submit on node-A
  auto r = coord1.submit("(+ 1 2)");
  EXPECT_TRUE(r.accepted);

  // Node-B sends kill command to node-A via message
  auto ctrl = state_message::make_text("__state_exec.cluster-1.control.node-A",
                                       "{\"command\":\"kill\",\"pid\":" + std::to_string(r.pid) +
                                           ",\"from\":\"node-B\"}",
                                       MIME_EXEC_CONTROL);
  ctrl.cluster_id = "cluster-1";
  ctrl.origin_node_id = "node-B";
  coord1.on_message(ctrl);
  sched1.step(); // the kill is posted: applied at node-A's next step

  auto pi = sched1.get_process_info(r.pid);
  ASSERT_TRUE(pi.has_value());
  EXPECT_EQ(pi->status, process_status::killed);
}

TEST_F(TwoCoordinatorTest, HandoffBetweenNodes) {
  coord1.start();
  coord2.start();

  // Make node-A leader
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord1.on_message(victory);
  coord2.on_message(victory);
  EXPECT_TRUE(coord1.is_leader());
  EXPECT_FALSE(coord2.is_leader());

  // Handoff from A to B
  EXPECT_TRUE(coord1.admin_handoff("node-B"));

  // Node-A receives the handoff victory message via bus
  // (in real system, the bus distributes it)
  auto handoff_victory = state_message::make_text(
      "__state_exec.cluster-1.election", "{\"type\":\"election-victory\",\"node_id\":\"node-B\"}",
      MIME_EXEC_ELECTION);
  coord2.on_message(handoff_victory);

  EXPECT_FALSE(coord1.is_leader());
  EXPECT_TRUE(coord2.is_leader());
}

// CB-2: a coordinator subscribes to the whole prefix, so on a shared bus it saw the control and
// migrate messages addressed to other nodes, and applied them too. A kill sent to node-B also
// killed the process with that pid on node-A, and node-A ingested its own migration to node-B, so
// the process ran on both. Each now acts only on messages addressed to its own node.
TEST_F(TwoCoordinatorTest, CB02_ControlAndMigrateReachOnlyTheirNode) {
  coord1.start();
  coord2.start();
  auto victory = state_message::make_text("__state_exec.cluster-1.election",
                                          "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                                          MIME_EXEC_ELECTION);
  coord1.on_message(victory);
  coord2.on_message(victory);

  // Each scheduler counts its own pids, so one pid names a process on each node.
  const int a = sched1.execute(std::string("(while #t nil)"));
  const int b = sched2.execute(std::string("(while #t nil)"));
  ASSERT_EQ(a, b);
  ASSERT_TRUE(coord1.admin_kill(b, "node-B"));
  sched1.step();
  sched2.step();
  EXPECT_EQ(sched2.get_process_info(b)->status, process_status::killed);
  EXPECT_NE(sched1.get_process_info(a)->status, process_status::killed);

  // A migration from node-A to node-B is ingested by node-B alone.
  execute_options opts;
  opts.name = "mover";
  const int m = sched1.execute(std::string("(while #t nil)"), opts);
  ASSERT_TRUE(coord1.migrate(m, "node-B").success);
  sched1.step(); // pause, send (both coordinators see it on this thread), kill
  sched2.step(); // node-B's ingest, and its ack to node-A
  sched1.step(); // anything node-A posted for itself
  // Today's migration ships metadata, and the copy runs nil (td 4.12), so it may have ended: count
  // the processes of that name, whatever their status.
  const auto movers = [](const scheduler &s) {
    int n = 0;
    for (const process_info &pi : s.list_processes())
      if (pi.name == "mover")
        ++n;
    return n;
  };
  EXPECT_EQ(movers(sched2), 1);                                          // the copy
  EXPECT_EQ(movers(sched1), 1);                                          // the source, killed
  EXPECT_EQ(sched1.get_process_info(m)->status, process_status::killed); // and no copy here
  EXPECT_EQ(coord1.stats().migrations_completed, 1u);                    // node-B's ack
  EXPECT_EQ(coord2.stats().migrations_completed, 1u);                    // its ingest
}

// ===========================================================================
// with-lock and migrate (docs/STATE_EXEC_LOCKS.md 5.6, 10; locks plan L1 section 3, LW-8)
// ===========================================================================

namespace {

void set_env_var_for_locks(const char *name, const char *value) {
#ifdef _WIN32
  _putenv_s(name, value);
#else
  setenv(name, value, 1);
#endif
}

// Every lock manager operation checks the manager's invariants (gap G-4); the library reads the
// variable once, when the first manager is made.
[[maybe_unused]] const bool g_lock_self_check = [] {
  set_env_var_for_locks("CVC_STATE_EXEC_CHECK", "1");
  return true;
}();

} // namespace

// LW-8: today's migrate moves metadata only and kills the source process: the kill releases an X
// holder's lock, and the next X grant on the key reports it abandoned.
TEST_F(CoordinatorTest, LW08_MetadataMigrateReleases) {
  coord.start();
  coord.on_message(state_message::make_text(
      "__state_exec.cluster-1.election", "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
      MIME_EXEC_ELECTION));
  std::deque<intrinsics_context> contexts;
  const auto env_of = [&]() {
    intrinsics_context &ctx = contexts.emplace_back();
    ctx.sched = &sched;
    ctx.root = &cvc::state::instance(app_ctx);
    ctx.proc = make_process();
    environment_ptr env = builtins::make_default_environment();
    register_intrinsics(env, &ctx);
    return env;
  };
  execute_options opts;
  opts.env = env_of();
  // A holder running inside its section (migrate pauses it first: it must be ready or running).
  const auto sr = coord.submit(
      "(with-lock \"k\" (begin (state-set \"in\" \"1\") (while t (set i (+ 1 1)))))", opts);
  ASSERT_TRUE(sr.accepted);
  const int pid = sr.pid;
  for (int i = 0; i < 10000 && sched.get_process_info(pid)->locks_held == 0; ++i)
    sched.step();
  ASSERT_EQ(sched.get_process_info(pid)->locks_held, 1u);

  const auto r = coord.migrate(pid, "node-B");
  EXPECT_TRUE(r.success) << r.error;
  sched.step(); // the migration runs on the scheduler's thread
  const auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::killed);
  EXPECT_EQ(info->locks_held, 0u);
  EXPECT_TRUE(sched.locks()->manager().query("", nullptr, "").held.empty());

  // The next X grant on k reports the abandoned section, once.
  const auto abandoned = [&] {
    execute_options o;
    o.env = env_of();
    const int p =
        sched.execute(std::string("(with-lock \"k\" :as g (get-attr g \"abandoned\"))"), o);
    for (int i = 0; i < 10000 && !is_finished(sched.get_process_info(p)->status); ++i)
      sched.step();
    const auto v = sched.get_result(p);
    return v && std::holds_alternative<bool>(v->v) && std::get<bool>(v->v);
  };
  EXPECT_TRUE(abandoned());
  EXPECT_FALSE(abandoned());
  EXPECT_NO_THROW(sched.locks()->manager().check());
  EXPECT_TRUE(sched.locks()->manager().table().empty());
}

// ===========================================================================
// Priorities (docs/STATE_EXEC_LOCKS.md 7.2, 7.4; locks plan L2.6)
// ===========================================================================

class Priority : public CoordinatorTest {
protected:
  void lead() {
    coord.start();
    auto victory = state_message::make_text(
        "__state_exec.cluster-1.election", "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
        MIME_EXEC_ELECTION);
    coord.on_message(victory);
  }

  // A process of many steps (builtins only: the coordinator's processes get no environment).
  int submit_long(execute_options opts = {}) {
    const submit_result r =
        coord.submit("(begin (set i 0) (while (< i 100000) (set i (+ i 1))) i)", opts);
    EXPECT_TRUE(r.accepted) << r.error;
    return r.pid;
  }

  int base_of(int pid) { return sched.get_priority(pid).value().base; }
  int floor_of(int pid) { return sched.get_priority(pid).value().floor; }
  bool floor_explicit(int pid) { return sched.get_priority(pid).value().floor_explicit; }

  int pid_named(const std::string &name) {
    for (const process_info &pi : sched.list_processes())
      if (pi.name == name)
        return pi.pid;
    return -1;
  }

  // A migration request from node-B, as migrate() sends it: process_data is the metadata JSON.
  // Without `floor_explicit`, as a source older than the flag sends it. The ingest is posted, so
  // a step follows.
  void receive_migration(const std::string &name, int priority, int floor,
                         std::optional<bool> floor_explicit = std::nullopt) {
    std::string data = "{\\\"name\\\":\\\"" + name +
                       "\\\",\\\"priority\\\":" + std::to_string(priority) +
                       ",\\\"priority_floor\\\":" + std::to_string(floor);
    if (floor_explicit)
      data +=
          std::string(",\\\"priority_floor_explicit\\\":") + (*floor_explicit ? "true" : "false");
    data += "}";
    auto msg = state_message::make_text(
        "__state_exec.cluster-1.migrate.node-A",
        "{\"action\":\"migrate-request\",\"source_node\":\"node-B\",\"source_pid\":42,"
        "\"process_data\":\"" +
            data + "\"}",
        MIME_EXEC_MIGRATE);
    msg.cluster_id = "cluster-1";
    msg.origin_node_id = "node-B";
    coord.on_message(msg);
    sched.step();
  }
};

// PR-8, the coordinator's control: set_priority from a control message (a bus thread) or from
// admin_set_priority is posted to the scheduler (post_control) and applied between its steps, as
// the host's change (unchecked); remotely it is a control message.
TEST_F(Priority, PR08_CoordinatorSetPriority) {
  lead();
  const int pid = submit_long();
  ASSERT_GE(pid, 0);
  sched.step();

  // From another thread, as a bus thread delivers it: posted, applied at the next step.
  std::thread bus_thread([&] {
    auto msg =
        state_message::make_text("__state_exec.cluster-1.control.node-A",
                                 "{\"command\":\"set_priority\",\"pid\":" + std::to_string(pid) +
                                     ",\"priority\":7,\"from\":\"node-B\"}",
                                 MIME_EXEC_CONTROL);
    msg.cluster_id = "cluster-1";
    msg.origin_node_id = "node-B";
    coord.on_message(msg);
  });
  bus_thread.join();
  EXPECT_EQ(base_of(pid), 0); // not on the bus thread
  sched.step();
  EXPECT_EQ(base_of(pid), 7);
  EXPECT_EQ(sched.get_process_info(pid)->priority, 7);
  EXPECT_EQ(floor_of(pid), 0); // a host's change is unchecked, and leaves the floor

  // A control without a priority is ignored.
  auto bare = state_message::make_text(
      "__state_exec.cluster-1.control.node-A",
      "{\"command\":\"set_priority\",\"pid\":" + std::to_string(pid) + ",\"from\":\"node-B\"}",
      MIME_EXEC_CONTROL);
  bare.cluster_id = "cluster-1";
  bare.origin_node_id = "node-B";
  coord.on_message(bare);
  sched.step();
  EXPECT_EQ(base_of(pid), 7);

  // admin_set_priority on this node (empty or its own id): the same post.
  EXPECT_TRUE(coord.admin_set_priority(pid, "", 3));
  EXPECT_EQ(base_of(pid), 7);
  sched.step();
  EXPECT_EQ(base_of(pid), 3);
  EXPECT_TRUE(coord.admin_set_priority(pid, "node-A", -2));
  sched.step();
  EXPECT_EQ(base_of(pid), -2);
  // An unknown pid is found, and ignored, when the scheduler applies it.
  EXPECT_TRUE(coord.admin_set_priority(9999, "", 1));
  EXPECT_EQ(sched.step(), 1);

  // Another node: a control message naming the command, the pid and the priority.
  std::vector<state_message> captured;
  bus.subscribe("__state_exec.cluster-1.control",
                [&](const state_message &m) { captured.push_back(m); });
  EXPECT_TRUE(coord.admin_set_priority(pid, "node-B", 5));
  ASSERT_EQ(captured.size(), 1u);
  EXPECT_EQ(captured[0].path, "__state_exec.cluster-1.control.node-B");
  EXPECT_NE(captured[0].string_value.find("\"command\":\"set_priority\""), std::string::npos);
  EXPECT_NE(captured[0].string_value.find("\"priority\":5"), std::string::npos);
  EXPECT_EQ(coord.stats().admin_commands, 4u);

  // No scheduler: nothing to post to.
  exec_coordinator lone;
  EXPECT_FALSE(lone.admin_set_priority(pid, "", 1));
}

// PR-8 across two nodes: node-A's admin_set_priority reaches node-B's scheduler over the bus.
TEST_F(TwoCoordinatorTest, PR08_SetPriorityOnAnotherNode) {
  coord1.start();
  coord2.start();
  const int pid =
      sched2.execute(std::string("(begin (set i 0) (while (< i 1000) (set i (+ i 1))))"));
  EXPECT_TRUE(coord1.admin_set_priority(pid, "node-B", 6));
  EXPECT_EQ(sched2.get_priority(pid)->base, 0);
  sched2.step();
  EXPECT_EQ(sched2.get_priority(pid)->base, 6);
}

// PR-11: the floor goes with the base in the migration metadata, and the target applies its own
// resource_policy::priority_floor over it: a target with floor 3 that receives base 5 floor 0
// keeps base 5, at floor 3; base 1 is clamped to 3, and counted (the count is the record:
// state_exec has no log of its own, gap G-5). Local submits, forwarded submits and the policy's
// broadcast carry the floor too.
TEST_F(Priority, PR11_FloorInMetadata) {
  lead();

  // The source writes the floor beside the base.
  execute_options src_opts;
  src_opts.name = "src";
  src_opts.priority = 4;
  src_opts.priority_floor = 2;
  const int src = submit_long(src_opts);
  EXPECT_EQ(floor_of(src), 2);
  std::vector<state_message> sent;
  bus.subscribe("__state_exec.cluster-1.migrate.node-B",
                [&](const state_message &m) { sent.push_back(m); });
  ASSERT_TRUE(coord.migrate(src, "node-B").success);
  EXPECT_TRUE(sent.empty()); // requested: it runs at the scheduler's next step
  sched.step();
  ASSERT_EQ(sent.size(), 1u);
  EXPECT_NE(sent[0].string_value.find("\\\"priority\\\":4"), std::string::npos)
      << sent[0].string_value;
  EXPECT_NE(sent[0].string_value.find("\\\"priority_floor\\\":2"), std::string::npos)
      << sent[0].string_value;
  EXPECT_NE(sent[0].string_value.find("\\\"priority_floor_explicit\\\":true"), std::string::npos)
      << sent[0].string_value;
  // A floor no host gave goes as such: a process that lowered itself from 0 to 6.
  const int own = submit_long();
  ASSERT_TRUE(sched.set_priority(own, 6));
  sent.clear();
  ASSERT_TRUE(coord.migrate(own, "node-B").success);
  sched.step();
  ASSERT_EQ(sent.size(), 1u);
  EXPECT_NE(sent[0].string_value.find("\\\"priority_floor\\\":0"), std::string::npos)
      << sent[0].string_value;
  EXPECT_NE(sent[0].string_value.find("\\\"priority_floor_explicit\\\":false"), std::string::npos)
      << sent[0].string_value;

  // The target with no floor of its own keeps whether a host gave the floor: one that none gave
  // stays one the process may come back to without clamping its spawns under round_robin.
  receive_migration("own", 6, 0, false);
  EXPECT_EQ(base_of(pid_named("own")), 6);
  EXPECT_EQ(floor_of(pid_named("own")), 0);
  EXPECT_FALSE(floor_explicit(pid_named("own")));
  receive_migration("hosts", 6, 0, true);
  EXPECT_TRUE(floor_explicit(pid_named("hosts")));
  receive_migration("older", 6, 0); // a source older than the flag sent a host's floor
  EXPECT_TRUE(floor_explicit(pid_named("older")));

  // The target, with a floor of 3.
  resource_policy policy;
  policy.priority_floor = 3;
  coord.set_resource_policy(policy);
  receive_migration("m5", 5, 0);
  const int m5 = pid_named("m5");
  ASSERT_GE(m5, 0);
  EXPECT_EQ(base_of(m5), 5);
  EXPECT_EQ(floor_of(m5), 3);
  EXPECT_EQ(coord.stats().priority_clamped, 0u);
  receive_migration("m1", 1, 0);
  const int m1 = pid_named("m1");
  ASSERT_GE(m1, 0);
  EXPECT_EQ(base_of(m1), 3);
  EXPECT_EQ(floor_of(m1), 3);
  EXPECT_EQ(coord.stats().priority_clamped, 1u);
  // A stricter floor the process came with stays.
  receive_migration("m6", 6, 4);
  EXPECT_EQ(floor_of(pid_named("m6")), 4);
  EXPECT_EQ(coord.stats().priority_clamped, 1u);

  // A local submit is held to the policy's floor the same way.
  execute_options better;
  better.priority = -5;
  const int clamped = submit_long(better);
  EXPECT_EQ(base_of(clamped), 3);
  EXPECT_EQ(floor_of(clamped), 3);
  EXPECT_EQ(coord.stats().priority_clamped, 2u);
  const int plain = submit_long();
  EXPECT_EQ(base_of(plain), 3);
  EXPECT_EQ(coord.stats().priority_clamped, 3u);

  // A forwarded submit carries the submitter's floor: node-A forwards once node-B leads.
  auto other = state_message::make_text("__state_exec.cluster-1.election",
                                        "{\"type\":\"election-victory\",\"node_id\":\"node-B\"}",
                                        MIME_EXEC_ELECTION);
  coord.on_message(other);
  std::vector<state_message> forwarded;
  bus.subscribe("__state_exec.cluster-1.submit",
                [&](const state_message &m) { forwarded.push_back(m); });
  execute_options fwd;
  fwd.priority = 2;
  fwd.priority_floor = 1;
  coord.submit("1", fwd);
  ASSERT_FALSE(forwarded.empty());
  EXPECT_NE(forwarded[0].string_value.find("\"priority_floor\":1"), std::string::npos);

  // The policy's floor crosses the bus with the rest of it; a policy without one has none.
  resource_policy back;
  ASSERT_TRUE(exec_coordinator::deserialize_resource_policy(
      exec_coordinator::serialize_resource_policy(policy), back));
  EXPECT_EQ(back.priority_floor, std::optional<int>(3));
  resource_policy none;
  EXPECT_EQ(exec_coordinator::serialize_resource_policy(none).find("priority_floor"),
            std::string::npos);
  resource_policy none_back;
  ASSERT_TRUE(exec_coordinator::deserialize_resource_policy(
      exec_coordinator::serialize_resource_policy(none), none_back));
  EXPECT_FALSE(none_back.priority_floor.has_value());
}

// --- Stage 0 hazards (td 8.1) ---

namespace {

// What a query posted between the controls saw, on the scheduler's thread.
struct hz09_seen {
  int current_pid = -2;
  std::optional<process_info> p, q;
};

} // namespace

// HZ-9 (td 8.1, S0.7, S0.8; TSan): the coordinator's control messages arrive on a bus thread while
// a pump thread steps the scheduler. The bus thread sends, in order: pause P, a query, (once the
// pump has stepped Q a while) a second query, resume P, a query, set P's priority to 7, SIGKILL to
// Q, kill P, and a last query. Each is applied between steps, in that order: the queries see P
// paused, then ready, with no process stepping; P takes no step while it is paused; at the end P
// was killed by the user, Q by SIGKILL, P's priority is 7, and the tables hold.
TEST_F(Priority, HZ09_BusThreadControlAppliesBetweenSteps) {
  using clock_type = std::chrono::steady_clock;
  lead();
  const auto forever = [&] {
    const submit_result r = coord.submit("(while #t nil)");
    EXPECT_TRUE(r.accepted) << r.error;
    return r.pid;
  };
  const int p = forever();
  const int q = forever();
  ASSERT_GE(p, 0);
  ASSERT_GE(q, 0);

  std::vector<hz09_seen> seen(4);
  std::atomic<int> answered{0};
  std::atomic<uint64_t> stepped{0};
  const auto t0 = clock_type::now();
  const auto deadline = t0 + std::chrono::seconds(30);
  std::thread pump([&] {
    while (answered.load(std::memory_order_acquire) < 4 && clock_type::now() < deadline)
      if (sched.step() != 0)
        stepped.fetch_add(1, std::memory_order_relaxed);
  });

  const auto control = [&](const std::string &command, int pid, const std::string &extra = "") {
    auto msg =
        state_message::make_text("__state_exec.cluster-1.control.node-A",
                                 "{\"command\":\"" + command + "\",\"pid\":" + std::to_string(pid) +
                                     extra + ",\"from\":\"node-B\"}",
                                 MIME_EXEC_CONTROL);
    msg.cluster_id = "cluster-1";
    msg.origin_node_id = "node-B";
    coord.on_message(msg);
  };
  const auto query = [&](std::size_t k) {
    control_cmd cmd;
    cmd.what = control_cmd::kind::query;
    cmd.query = [&, k](scheduler_base &s) {
      seen[k].current_pid = s.current_pid();
      seen[k].p = s.get_process_info(p);
      seen[k].q = s.get_process_info(q);
      answered.fetch_add(1, std::memory_order_release);
    };
    EXPECT_TRUE(sched.post_control(-1, std::move(cmd)));
  };
  const auto wait_for = [&](const auto &done) {
    while (!done() && clock_type::now() < deadline)
      std::this_thread::yield();
    return done();
  };

  std::thread bus([&] {
    control("pause", p);
    query(0);
    // While P is paused the pump goes on stepping Q.
    ASSERT_TRUE(wait_for([&] { return answered.load(std::memory_order_acquire) >= 1; }));
    const uint64_t at_pause = stepped.load(std::memory_order_relaxed);
    ASSERT_TRUE(
        wait_for([&] { return stepped.load(std::memory_order_relaxed) >= at_pause + 200; }));
    query(1);
    control("resume", p);
    query(2);
    control("set_priority", p, ",\"priority\":7");
    control("send_signal", q, ",\"signal\":\"SIGKILL\"");
    control("kill", p);
    query(3);
  });
  bus.join();
  pump.join();
  std::printf("HZ-9: %llu steps, %.3f s\n",
              static_cast<unsigned long long>(stepped.load(std::memory_order_relaxed)),
              std::chrono::duration<double>(clock_type::now() - t0).count());
  ASSERT_EQ(answered.load(std::memory_order_acquire), 4) << "a query was never applied";

  for (const hz09_seen &s : seen) {
    EXPECT_EQ(s.current_pid, -1); // between steps
    ASSERT_TRUE(s.p.has_value());
    ASSERT_TRUE(s.q.has_value());
  }
  EXPECT_EQ(seen[0].p->status, process_status::paused);
  EXPECT_EQ(seen[1].p->status, process_status::paused);
  EXPECT_EQ(seen[1].p->step_count, seen[0].p->step_count); // no step while paused
  EXPECT_GT(seen[1].q->step_count, seen[0].q->step_count); // while Q stepped on
  EXPECT_EQ(seen[2].p->status, process_status::ready);
  EXPECT_EQ(seen[3].p->status, process_status::killed);
  EXPECT_EQ(seen[3].p->exit_error.value_or(""), "killed_by_user");
  EXPECT_EQ(seen[3].p->priority, 7);
  EXPECT_EQ(seen[3].q->status, process_status::killed);
  EXPECT_EQ(seen[3].q->exit_error.value_or(""), "SIGKILL");

  EXPECT_EQ(sched.get_process_info(p)->priority, 7);
  EXPECT_EQ(sched.get_process_info(p)->status, process_status::killed);
  EXPECT_EQ(sched.get_process_info(q)->exit_error.value_or(""), "SIGKILL");
  EXPECT_TRUE(sched.check_tables());
}

// --- S2c (O) ---
// S2c.5 (S2-Q14, td 4.12, AR-7; S2c-report-1 D2): the coordinator on the app's pool. Its jobs run
// under owner "coordinator:node-A" in job groups (a spawn set attached on the test's thread) or in
// groups of their own; any thread submits, controls and reads; migrate is refused by name. Each
// wait is for an event, with a ceiling only as a hang guard (rule 7).

#include <algorithm>
#include <cvc/core/exec_pool.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/exec_router.h>
#include <functional>
#include <map>
#include <mutex>

namespace {

constexpr auto kOCeiling = std::chrono::seconds(60); // a hang guard only

// The ends of the jobs given its hook, by pid: their statuses, on the threads that end them.
struct o_ends {
  std::mutex m;
  std::map<int, process_status> ended;
  std::map<int, std::string> errors; // a failed one's exit_error
  std::function<void(const process &)> hook() {
    return [this](const process &p) {
      std::lock_guard<std::mutex> lock(m);
      ended[p.pid] = p.status;
      if (p.exit_error)
        errors[p.pid] = *p.exit_error;
    };
  }
  std::size_t count() {
    std::lock_guard<std::mutex> lock(m);
    return ended.size();
  }
  std::optional<process_status> status(int pid) {
    std::lock_guard<std::mutex> lock(m);
    const auto it = ended.find(pid);
    return it == ended.end() ? std::nullopt : std::optional<process_status>(it->second);
  }
};

// An app whose pool has `threads` workers and a shared lock manager, its group 0 built (the jobs'
// channel keys are homed there), a bus, and a coordinator node-A of cluster-1 with neither a
// scheduler nor a pool. The coordinator goes first: its destructor detaches its pool here.
struct o_world {
  cvc::app app;
  state_message_bus bus;
  o_ends ends;
  exec_coordinator coord;

  explicit o_world(unsigned threads) {
    app.root()("state_exec.locks.threading").value(std::string("shared"));
    cvc::pool_options po;
    po.threads = threads;
    app.exec_pool(po);
    app.exec_scheduler();
    coord.set_node_id("node-A");
    coord.set_cluster_id("cluster-1");
    coord.attach_message_bus(&bus);
  }
  cvc::exec_pool &pool() { return app.exec_pool(); }
  unsigned attached() { return pool().stats().attached; }
  bool in_directory(int pid) { return app.exec_router().directory().find(pid).has_value(); }
  execute_options job(const std::string &name) {
    execute_options o;
    o.name = name;
    o.on_end = ends.hook();
    return o;
  }
  // The test's thread drives: service_jobs, then a short wait for work, until `done` (false at
  // the ceiling).
  bool until(const std::function<bool()> &done) {
    const auto end = std::chrono::steady_clock::now() + kOCeiling;
    while (!done()) {
      if (std::chrono::steady_clock::now() >= end)
        return false;
      coord.service_jobs();
      pool().wait_for_work(0.0005);
    }
    return true;
  }
  // What a failed wait saw: ps_all's rows (pid, status, owner, wait), the ends, the groups.
  std::string seen() {
    std::string out = "ps_all:";
    for (const cluster_process_info &c : coord.ps_all())
      out += " [" + std::to_string(c.info.pid) + " " +
             std::to_string(static_cast<int>(c.info.status)) + " " + c.info.owner + " " +
             c.info.waiting_on.value_or("-") + "]";
    out += "; ended:";
    {
      std::lock_guard<std::mutex> lock(ends.m);
      for (const auto &[pid, status] : ends.ended) {
        out += " " + std::to_string(pid) + "=" + std::to_string(static_cast<int>(status));
        if (const auto e = ends.errors.find(pid); e != ends.errors.end())
          out += " (" + e->second + ")";
      }
    }
    out += "; directory " + std::to_string(app.exec_router().directory().size()) + ", attached " +
           std::to_string(attached());
    return out;
  }
  // This node's jobs in ps_all, waiting (parked in msg-recv), by pid.
  std::vector<int> waiting() {
    std::vector<int> out;
    for (const cluster_process_info &c : coord.ps_all())
      if (c.node_id == "node-A" && c.info.status == process_status::waiting)
        out.push_back(c.info.pid);
    return out;
  }
};

const char *const kOCount = "(begin (set i 0) (while (< i 20) (set i (+ i 1))) i)";

// A job that parks in msg-recv on `key` (a suspend needs an enclosing expression).
std::string o_recv(const std::string &key) {
  return "(get-attr (msg-recv \"" + key + "\") \"payload\")";
}

state_message o_message(const std::string &suffix, const std::string &json, const char *mime) {
  auto m = state_message::make_text("__state_exec.cluster-1." + suffix, json, mime);
  m.cluster_id = "cluster-1";
  m.origin_node_id = "node-B";
  return m;
}

} // namespace

// attach_pool and attach_scheduler exclude each other, and a pool is attached once.
TEST(CoordinatorPool, AttachPoolIsExclusiveAndOnce) {
  {
    scheduler sched;
    o_world w(0);
    ASSERT_NO_THROW(w.coord.attach_pool(w.app, 1));
    EXPECT_TRUE(w.coord.pool_attached());
    EXPECT_THROW(w.coord.attach_scheduler(&sched), std::logic_error);
    EXPECT_THROW(w.coord.attach_pool(w.app, 1), std::logic_error);
    EXPECT_TRUE(w.coord.pool_attached());
    EXPECT_EQ(w.attached(), 1u); // the job group
  }
  {
    scheduler sched;
    o_world w(0);
    w.coord.attach_scheduler(&sched);
    EXPECT_THROW(w.coord.attach_pool(w.app, 1), std::logic_error);
    EXPECT_FALSE(w.coord.pool_attached());
    EXPECT_EQ(w.attached(), 0u);
  }
}

// Jobs submitted on the attaching thread and on another thread all run (each one's end hook sees
// it terminated) and are reaped by service_jobs (none left in the directory), at threads 0 and 2.
TEST(CoordinatorPool, JobsFromTwoThreadsRunAndAreReaped) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    o_world w(threads);
    w.coord.attach_pool(w.app, 2);
    std::vector<int> pids;
    std::mutex m;
    const auto submit_four = [&](const std::string &who) {
      for (int k = 0; k < 4; ++k) {
        const submit_result r = w.coord.submit(kOCount, w.job(who + std::to_string(k)));
        EXPECT_TRUE(r.accepted) << r.error;
        EXPECT_EQ(r.node_id, "node-A");
        std::lock_guard<std::mutex> lock(m);
        pids.push_back(r.pid);
      }
    };
    submit_four("here");
    std::thread other([&] { submit_four("there"); });
    other.join();
    ASSERT_EQ(pids.size(), 8u);
    for (const int pid : pids)
      ASSERT_GE(pid, 0);
    EXPECT_TRUE(w.until([&] {
      if (w.ends.count() < pids.size())
        return false;
      return std::none_of(pids.begin(), pids.end(), [&](int pid) { return w.in_directory(pid); });
    })) << "the jobs never all ended and were reaped";
    for (const int pid : pids)
      EXPECT_EQ(w.ends.status(pid), process_status::terminated) << "pid " << pid;
    const coordinator_stats s = w.coord.stats();
    EXPECT_EQ(s.submissions_received, 8u);
    EXPECT_EQ(s.submissions_accepted, 8u);
    EXPECT_EQ(w.attached(), 2u); // the job groups only
  }
}

// A job in a group of its own runs there (a group made for it, attached, apart from the job
// groups and from another own group), and its group is gone once it ended and was reaped. One
// submitted off the attaching thread is queued (pid -1, accepted) and runs at the next
// service_jobs, in a group of its own too.
TEST(CoordinatorPool, AnOwnGroupJobRunsAloneAndItsGroupGoes) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    o_world w(threads);
    w.coord.attach_pool(w.app, 1);
    ASSERT_EQ(w.attached(), 1u);
    using jg = exec_coordinator::job_group;
    const submit_result a = w.coord.submit(kOCount, w.job("a"), jg::own);
    const submit_result b = w.coord.submit(kOCount, w.job("b"), jg::own);
    const submit_result c = w.coord.submit(kOCount, w.job("c"), jg::shared);
    ASSERT_TRUE(a.accepted && b.accepted && c.accepted);
    ASSERT_GE(a.pid, 0);
    ASSERT_GE(b.pid, 0);
    ASSERT_GE(c.pid, 0);
    EXPECT_EQ(w.attached(), 3u); // a's and b's groups, made now
    std::vector<group_ref> where;
    for (const int pid : {a.pid, b.pid, c.pid}) {
      const std::optional<directory_entry> e = w.app.exec_router().directory().find(pid);
      ASSERT_TRUE(e.has_value());
      EXPECT_EQ(e->owner, "coordinator:node-A");
      where.push_back(e->group);
    }
    EXPECT_NE(where[0], where[1]);
    EXPECT_NE(where[0], where[2]);
    EXPECT_NE(where[1], where[2]);

    submit_result d;
    std::thread other([&] { d = w.coord.submit(kOCount, w.job("d"), jg::own); });
    other.join();
    EXPECT_TRUE(d.accepted);
    EXPECT_EQ(d.pid, -1); // queued for the next service_jobs
    EXPECT_EQ(d.node_id, "node-A");
    EXPECT_EQ(w.attached(), 3u);

    EXPECT_TRUE(w.until([&] {
      return w.ends.count() == 4 && w.attached() == 1u && !w.in_directory(a.pid) &&
             !w.in_directory(b.pid) && !w.in_directory(c.pid);
    })) << "the jobs never ended, or their own groups stayed";
    for (const int pid : {a.pid, b.pid, c.pid})
      EXPECT_EQ(w.ends.status(pid), process_status::terminated) << "pid " << pid;
    {
      std::lock_guard<std::mutex> lock(w.ends.m);
      int seen = 0;
      for (const auto &[pid, status] : w.ends.ended)
        if (pid != a.pid && pid != b.pid && pid != c.pid) {
          ++seen; // d's
          EXPECT_EQ(status, process_status::terminated);
          EXPECT_FALSE(w.in_directory(pid));
        }
      EXPECT_EQ(seen, 1);
    }
    EXPECT_TRUE(where[0].closed()); // a's group was torn down
    EXPECT_TRUE(where[1].closed());
    EXPECT_FALSE(where[2].closed()); // the job group stays
    EXPECT_EQ(w.coord.stats().submissions_accepted, 4u);
  }
}

// max_processes counts the live jobs of every group, the own groups' and the queued included.
TEST(CoordinatorPool, MaxProcessesRefuses) {
  o_world w(0);
  resource_policy policy;
  policy.max_processes = 3;
  w.coord.set_resource_policy(policy);
  w.coord.attach_pool(w.app, 2);
  using jg = exec_coordinator::job_group;
  EXPECT_TRUE(w.coord.submit(o_recv("s2co.mp"), w.job("1")).accepted);
  EXPECT_TRUE(w.coord.submit(o_recv("s2co.mp"), w.job("2"), jg::own).accepted);
  submit_result queued;
  std::thread other([&] { queued = w.coord.submit(o_recv("s2co.mp"), w.job("3"), jg::own); });
  other.join();
  EXPECT_TRUE(queued.accepted);
  const submit_result over = w.coord.submit(o_recv("s2co.mp"), w.job("4"));
  EXPECT_FALSE(over.accepted);
  EXPECT_EQ(over.error, "max_processes limit reached");
  submit_result over_there;
  std::thread another([&] { over_there = w.coord.submit(o_recv("s2co.mp"), w.job("5"), jg::own); });
  another.join();
  EXPECT_FALSE(over_there.accepted);
  const coordinator_stats s = w.coord.stats();
  EXPECT_EQ(s.submissions_accepted, 3u);
  EXPECT_EQ(s.submissions_rejected, 2u);
}

// migrate() on a pool is refused by name, counted failed (D2, SM2-Q10).
TEST(CoordinatorPool, MigrateIsRefusedByName) {
  o_world w(0);
  w.coord.attach_pool(w.app, 1);
  const submit_result r = w.coord.submit(o_recv("s2co.mg"), w.job("m"));
  ASSERT_TRUE(r.accepted);
  const migrate_result m = w.coord.migrate(r.pid, "node-B");
  EXPECT_FALSE(m.success);
  EXPECT_EQ(m.new_pid, -1);
  EXPECT_EQ(m.target_node, "node-B");
  EXPECT_EQ(m.error, "migrate is not supported on a pool-attached coordinator");
  const coordinator_stats s = w.coord.stats();
  EXPECT_EQ(s.migrations_failed, 1u);
  EXPECT_EQ(s.migrations_initiated, 0u);
  EXPECT_TRUE(w.in_directory(r.pid)); // the job stays here
}

// An incoming migrate on a pool-attached node is refused by name: nothing ingested, counted, and
// the source hears a failed migrate-ack with the reason.
TEST(CoordinatorPool, AnIncomingMigrateIsRefused) {
  o_world w(0);
  w.coord.attach_pool(w.app, 1);
  w.coord.start();
  std::vector<std::string> acks;
  w.bus.subscribe("__state_exec.cluster-1.migrate.node-B",
                  [&](const state_message &m) { acks.push_back(m.string_value); });
  const std::size_t before = w.app.exec_router().directory().size();
  w.coord.on_message(
      o_message("migrate.node-A",
                "{\"action\":\"migrate-request\",\"source_node\":\"node-B\","
                "\"source_pid\":42,\"process_data\":\"{\\\"name\\\":\\\"moved\\\"}\"}",
                MIME_EXEC_MIGRATE));
  ASSERT_EQ(acks.size(), 1u);
  EXPECT_NE(acks[0].find("\"action\":\"migrate-ack\""), std::string::npos) << acks[0];
  EXPECT_NE(acks[0].find("\"success\":false"), std::string::npos) << acks[0];
  EXPECT_NE(acks[0].find("\"source_pid\":42"), std::string::npos) << acks[0];
  EXPECT_NE(acks[0].find("\"new_pid\":-1"), std::string::npos) << acks[0];
  EXPECT_NE(acks[0].find("migrate is not supported on a pool-attached coordinator"),
            std::string::npos)
      << acks[0];
  w.coord.service_jobs();
  EXPECT_EQ(w.app.exec_router().directory().size(), before);
  EXPECT_TRUE(w.coord.ps_all().empty());
  const coordinator_stats s = w.coord.stats();
  EXPECT_EQ(s.migrations_failed, 1u);
  EXPECT_EQ(s.migrations_completed, 0u);
}

// admin_kill, and a control message delivered on another thread (on_message, as a bus thread),
// kill jobs blocked in msg-recv, in a job group and in an own group; they are routed through the
// app's directory. A pid that is not this node's job is not reached.
TEST(CoordinatorPool, ControlsKillJobsBlockedInMsgRecv) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    o_world w(threads);
    w.coord.attach_pool(w.app, 2);
    w.coord.start();
    const submit_result p = w.coord.submit(o_recv("s2co.k"), w.job("p"));
    const submit_result q =
        w.coord.submit(o_recv("s2co.k"), w.job("q"), exec_coordinator::job_group::own);
    ASSERT_TRUE(p.accepted && q.accepted);
    ASSERT_TRUE(w.until([&] { return w.waiting().size() == 2; }))
        << "the jobs never parked; " << w.seen();
    const int stranger = w.app.exec_scheduler().execute(o_recv("s2co.k")); // group 0's, unowned
    EXPECT_FALSE(w.coord.admin_kill(stranger));
    EXPECT_FALSE(w.coord.admin_kill(987654));
    EXPECT_TRUE(w.coord.admin_kill(p.pid));
    std::thread bus_thread([&] {
      w.coord.on_message(o_message("control.node-A",
                                   "{\"command\":\"kill\",\"pid\":" + std::to_string(q.pid) +
                                       ",\"from\":\"node-B\"}",
                                   MIME_EXEC_CONTROL));
    });
    bus_thread.join();
    EXPECT_TRUE(w.until([&] {
      return w.ends.count() == 2 && !w.in_directory(p.pid) && !w.in_directory(q.pid) &&
             w.attached() == 2u;
    })) << "the jobs were never killed and reaped";
    EXPECT_EQ(w.ends.status(p.pid), process_status::killed);
    EXPECT_EQ(w.ends.status(q.pid), process_status::killed);
    const std::optional<process_info> left = w.app.exec_scheduler().get_process_info(stranger);
    ASSERT_TRUE(left.has_value()); // group 0's (this thread's), untouched
    EXPECT_FALSE(is_finished(left->status));
  }
}

// ps_all and cluster_stats count the jobs from their groups' published rows, on any thread; the
// heartbeat carries the same figures.
TEST(CoordinatorPool, PsAllAndClusterStatsCountTheJobs) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    o_world w(threads);
    w.coord.attach_pool(w.app, 2);
    std::vector<int> pids;
    for (int k = 0; k < 3; ++k)
      pids.push_back(w.coord.submit(o_recv("s2co.ps"), w.job("s" + std::to_string(k))).pid);
    pids.push_back(
        w.coord.submit(o_recv("s2co.ps"), w.job("own"), exec_coordinator::job_group::own).pid);
    std::sort(pids.begin(), pids.end());
    ASSERT_TRUE(w.until([&] { return w.waiting().size() == 4; }))
        << "the jobs never parked; " << w.seen();
    const std::vector<cluster_process_info> all = w.coord.ps_all();
    ASSERT_EQ(all.size(), 4u);
    std::vector<int> listed;
    for (const cluster_process_info &c : all) {
      listed.push_back(c.info.pid);
      EXPECT_EQ(c.node_id, "node-A");
      EXPECT_EQ(c.info.owner, "coordinator:node-A");
      EXPECT_EQ(c.info.waiting_on.value_or(""), "msg " + resolve_channel_key("", "s2co.ps"));
    }
    EXPECT_EQ(listed, pids); // in pid order
    const cluster_exec_stats cs = w.coord.cluster_stats();
    EXPECT_EQ(cs.local.total_processes, 4);
    EXPECT_EQ(cs.total_processes, 4);
    EXPECT_EQ(cs.total_running, 0);
    std::size_t there = 0;
    int there_total = 0;
    std::thread reader([&] {
      there = w.coord.ps_all().size();
      there_total = w.coord.cluster_stats().total_processes;
    });
    reader.join();
    EXPECT_EQ(there, 4u);
    EXPECT_EQ(there_total, 4);

    w.coord.start();
    std::vector<std::string> beats;
    w.bus.subscribe("__state_exec.cluster-1.heartbeat",
                    [&](const state_message &m) { beats.push_back(m.string_value); });
    w.coord.emit_heartbeat();
    ASSERT_EQ(beats.size(), 1u);
    EXPECT_NE(beats[0].find("\\\"total_processes\\\":4"), std::string::npos) << beats[0];
  }
}

// detach_pool kills and reaps every job and tears down every group it made; the coordinator then
// has nothing attached.
TEST(CoordinatorPool, DetachPoolLeavesNoJobAndNoGroup) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    o_world w(threads);
    w.coord.attach_pool(w.app, 2);
    using jg = exec_coordinator::job_group;
    std::vector<int> pids;
    pids.push_back(w.coord.submit(o_recv("s2co.d"), w.job("s1")).pid);
    pids.push_back(w.coord.submit(o_recv("s2co.d"), w.job("s2")).pid);
    pids.push_back(w.coord.submit(o_recv("s2co.d"), w.job("own"), jg::own).pid);
    std::thread other([&] { w.coord.submit(o_recv("s2co.d"), w.job("queued"), jg::own); });
    other.join();
    ASSERT_TRUE(w.until([&] { return w.waiting().size() == 4; }))
        << "the jobs never parked; " << w.seen();
    EXPECT_EQ(w.attached(), 4u);
    w.coord.detach_pool();
    EXPECT_FALSE(w.coord.pool_attached());
    EXPECT_EQ(w.attached(), 0u);
    EXPECT_EQ(w.app.exec_router().directory().size(), 0u);
    EXPECT_EQ(w.ends.count(), 4u);
    for (const int pid : pids)
      EXPECT_EQ(w.ends.status(pid), process_status::killed) << "pid " << pid;
    EXPECT_TRUE(w.coord.ps_all().empty());
    EXPECT_FALSE(w.coord.service_jobs());
    const submit_result after = w.coord.submit(kOCount, w.job("after"));
    EXPECT_FALSE(after.accepted);
    EXPECT_EQ(after.error, "no scheduler attached");
  }
}

// An expression is refused by name on a pool; a non-leader forwards an own-group submission with
// "own_group": true, and a pool-attached leader runs one that arrives on a bus thread in a group
// of its own, at its next service_jobs.
TEST(CoordinatorPool, ExpressionsAreRefusedAndOwnGroupSubmissionsForward) {
  o_world w(0);
  w.coord.attach_pool(w.app, 1);
  const submit_result e = w.coord.submit(value_t(int64_t{1}));
  EXPECT_FALSE(e.accepted);
  EXPECT_EQ(e.error, "expression submission is not supported on a pool-attached coordinator");
  EXPECT_EQ(w.coord.stats().submissions_rejected, 1u);

  w.coord.start();
  std::vector<std::string> sent;
  w.bus.subscribe("__state_exec.cluster-1.submit",
                  [&](const state_message &m) { sent.push_back(m.string_value); });
  w.coord.on_message(o_message("election", "{\"type\":\"election-victory\",\"node_id\":\"node-B\"}",
                               MIME_EXEC_ELECTION));
  ASSERT_FALSE(w.coord.is_leader());
  const submit_result fwd =
      w.coord.submit("(+ 1 2)", execute_options{}, exec_coordinator::job_group::own);
  EXPECT_TRUE(fwd.accepted);
  EXPECT_EQ(fwd.pid, -1);
  EXPECT_EQ(fwd.node_id, "node-B");
  const submit_result shared_fwd = w.coord.submit("(+ 1 2)");
  EXPECT_TRUE(shared_fwd.accepted);
  ASSERT_EQ(sent.size(), 2u);
  EXPECT_NE(sent[0].find("\"own_group\":true"), std::string::npos) << sent[0];
  EXPECT_EQ(sent[1].find("own_group"), std::string::npos) << sent[1];

  // Leader again: a forwarded own-group submission, on a bus thread.
  w.coord.on_message(o_message("election", "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
                               MIME_EXEC_ELECTION));
  ASSERT_TRUE(w.coord.is_leader());
  std::vector<std::string> replies;
  w.bus.subscribe("__state_exec.cluster-1.submit.reply.node-B",
                  [&](const state_message &m) { replies.push_back(m.string_value); });
  std::thread bus_thread([&] {
    w.coord.on_message(
        o_message("submit",
                  "{\"action\":\"submit\",\"script\":\"(begin (msg-recv \\\"s2co.f\\\"))\","
                  "\"name\":\"forwarded\",\"reply_node\":\"node-B\","
                  "\"own_group\":true}",
                  MIME_EXEC_SUBMIT));
  });
  bus_thread.join();
  ASSERT_EQ(replies.size(), 1u);
  EXPECT_NE(replies[0].find("\"accepted\":true"), std::string::npos) << replies[0];
  EXPECT_NE(replies[0].find("\"pid\":-1"), std::string::npos) << replies[0];
  EXPECT_EQ(w.attached(), 1u); // queued
  ASSERT_TRUE(w.until([&] { return w.waiting().size() == 1; })) << "it never ran; " << w.seen();
  EXPECT_EQ(w.attached(), 2u); // in a group of its own
  EXPECT_EQ(w.coord.ps_all()[0].info.name, "forwarded");
}

// --- S2c (F1) ---
// The review fixes for the coordinator on the pool (reviews R2a and R2b), each test naming its
// finding. Counts and outcomes only; each wait is a hang guard.

#include <condition_variable>
#include <cstring>

// pool_test_point_for_test (a friend of the coordinator's, exec_coordinator.cpp) places an
// interleaving at a named point, and its exclusive hold of pool_mu_ probes for a shared one.
namespace {

// Wait for `flag` under `m`: whether it was set within a 30 s hang guard.
bool f1_wait(std::mutex &m, std::condition_variable &cv, const bool &flag) {
  std::unique_lock<std::mutex> lock(m);
  return cv.wait_for(lock, std::chrono::seconds(30), [&] { return flag; });
}

void f1_set(std::mutex &m, std::condition_variable &cv, bool &flag) {
  {
    std::lock_guard<std::mutex> lock(m);
    flag = true;
  }
  cv.notify_all();
}

} // namespace

// R2a SF-1 and note 2: an own job's on_complete that submits an own-group job runs on the
// attaching thread in pool work (inline in service_jobs' pump at threads 0, a host entry at threads
// 2), so its submission is queued ({-1, accepted, node-A}) and starts at a later service_jobs.
// Started inline it threw K-2 out of service_jobs (threads 0), or pushed to the own groups while
// service_jobs went through them (threads 2). A chain of 6 such jobs, with 4 own-group jobs from
// another thread meanwhile: all end terminated, and no own group is left.
TEST(CoordinatorPool, CallbackOwnGroupSubmissionsAreQueued) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    using jg = exec_coordinator::job_group;
    constexpr std::size_t kChain = 6;
    constexpr std::size_t kOther = 4;
    std::mutex m;
    std::vector<submit_result> from_callbacks;
    int off_thread = 0; // callbacks run off the attaching thread
    std::function<execute_options(std::size_t)> link;
    const std::thread::id attaching = std::this_thread::get_id();
    o_world w(threads); // after what its jobs' callbacks use, so it goes first
    link = [&](std::size_t k) {
      execute_options o = w.job("chain" + std::to_string(k));
      if (k + 1 < kChain)
        o.on_complete = [&, k](value_t) {
          const submit_result r = w.coord.submit(kOCount, link(k + 1), jg::own);
          std::lock_guard<std::mutex> lock(m);
          from_callbacks.push_back(r);
          if (std::this_thread::get_id() != attaching)
            ++off_thread;
        };
      return o;
    };
    w.coord.attach_pool(w.app, 1);
    const submit_result first = w.coord.submit(kOCount, link(0), jg::own);
    ASSERT_TRUE(first.accepted) << first.error;
    ASSERT_GE(first.pid, 0);
    std::thread other([&] {
      for (std::size_t k = 0; k < kOther; ++k)
        w.coord.submit(kOCount, w.job("other" + std::to_string(k)), jg::own);
    });
    const auto settled = [&] {
      std::lock_guard<std::mutex> lock(m);
      return from_callbacks.size() == kChain - 1 && w.ends.count() == kChain + kOther &&
             w.attached() == 1u;
    };
    std::string thrown;
    const auto end = std::chrono::steady_clock::now() + kOCeiling;
    while (!settled() && std::chrono::steady_clock::now() < end) {
      try {
        w.coord.service_jobs();
        w.pool().wait_for_work(0.0005);
      } catch (const std::exception &e) {
        thrown = e.what();
        break;
      }
    }
    other.join();
    EXPECT_EQ(thrown, "") << "service_jobs threw";
    EXPECT_TRUE(settled()) << "the chain never ran to its end; " << w.seen();
    {
      std::lock_guard<std::mutex> lock(m);
      EXPECT_EQ(off_thread, 0);
      for (const submit_result &r : from_callbacks) {
        EXPECT_TRUE(r.accepted) << r.error;
        EXPECT_EQ(r.pid, -1) << "a callback's own-group job started inline";
        EXPECT_EQ(r.node_id, "node-A");
      }
    }
    {
      std::lock_guard<std::mutex> lock(w.ends.m);
      for (const auto &[pid, status] : w.ends.ended)
        EXPECT_EQ(status, process_status::terminated) << "pid " << pid;
    }
    EXPECT_EQ(w.coord.stats().submissions_accepted, kChain + kOther);
  }
}

// R2a SF-2: max_processes counts a job that start_own is starting once, whether its group's handle
// is listed yet or not. The test point places it: the attaching thread's own-group job has
// executed, its group not listed ("own_started"); another thread's check takes its snapshot
// ("admission") and waits; the attaching thread lists the group; the check goes on. With
// max_processes 1 the second job is refused. Read under two holds of mu, the job was counted 0
// times and a second admitted.
TEST(CoordinatorPool, MaxProcessesCountsAJobBeingStartedOnce) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    std::mutex m;
    std::condition_variable cv;
    bool admitting = false;
    bool listed = false;
    bool saw_admitting = false;
    submit_result there;
    std::thread checker;
    o_world w(threads);
    resource_policy policy;
    policy.max_processes = 1;
    w.coord.set_resource_policy(policy);
    w.coord.attach_pool(w.app, 1);
    const std::thread::id attaching = std::this_thread::get_id();
    pool_test_point_for_test(w.coord, [&](const char *point) {
      const bool here = std::this_thread::get_id() == attaching;
      if (here && std::strcmp(point, "own_started") == 0) {
        checker = std::thread([&] { there = w.coord.submit(o_recv("s2co.sf2"), w.job("there")); });
        saw_admitting = f1_wait(m, cv, admitting);
      } else if (!here && std::strcmp(point, "admission") == 0) {
        f1_set(m, cv, admitting);
        f1_wait(m, cv, listed);
      }
    });
    const submit_result own =
        w.coord.submit(o_recv("s2co.sf2"), w.job("own"), exec_coordinator::job_group::own);
    f1_set(m, cv, listed);
    if (checker.joinable())
      checker.join();
    pool_test_point_for_test(w.coord, nullptr);
    EXPECT_TRUE(own.accepted) << own.error;
    EXPECT_GE(own.pid, 0);
    EXPECT_TRUE(saw_admitting) << "the other thread's check never took its snapshot";
    EXPECT_FALSE(there.accepted) << "the job being started was counted 0 times: a second admitted";
    EXPECT_EQ(there.error, "max_processes limit reached");
  }
}

// R2a N-1: start_own runs once the submission released pool_mu_, so a host callback in its execute
// that calls in again takes no second shared hold. While it runs ("own_started"), another
// thread's exclusive hold (pool_test_point_for_test, which keeps the point set) is not kept
// waiting; under the shared hold it waited until the submission returned.
TEST(CoordinatorPool, StartOwnRunsOutsidePoolMu) {
  std::mutex m;
  std::condition_variable cv;
  bool probed = false;
  bool probed_inside = false;
  std::thread prober;
  o_world w(0);
  w.coord.attach_pool(w.app, 1);
  pool_test_point_for_test(w.coord, [&](const char *point) {
    if (std::strcmp(point, "own_started") != 0 || prober.joinable())
      return;
    prober = std::thread([&] {
      pool_test_point_for_test(w.coord, [](const char *) {});
      f1_set(m, cv, probed);
    });
    probed_inside = f1_wait(m, cv, probed);
  });
  const submit_result r =
      w.coord.submit(o_recv("s2co.n1"), w.job("own"), exec_coordinator::job_group::own);
  if (prober.joinable())
    prober.join();
  pool_test_point_for_test(w.coord, nullptr);
  EXPECT_TRUE(r.accepted) << r.error;
  EXPECT_GE(r.pid, 0);
  EXPECT_TRUE(probed_inside) << "start_own ran under pool_mu_: an exclusive hold waited for it";
}

// R2a N-2: a routed control is posted once pool_mu_ is released, so a moved-away pid's forwarder
// (a host callback, MC.8) that calls in again takes no second shared hold. While the forwarder
// runs, another thread's exclusive hold (pool_test_point_for_test) is not kept waiting; under the
// shared hold it waited until admin_kill returned.
TEST(CoordinatorPool, ARoutedControlIsPostedOutsidePoolMu) {
  std::mutex m;
  std::condition_variable cv;
  bool probed = false;
  bool probed_inside = false;
  int forwarded = 0;
  std::thread prober;
  o_world w(0);
  w.coord.attach_pool(w.app, 1);
  const submit_result r = w.coord.submit(o_recv("s2co.n2"), w.job("moved"));
  ASSERT_TRUE(r.accepted) << r.error;
  ASSERT_TRUE(w.until([&] { return w.waiting().size() == 1; })) << "it never parked; " << w.seen();
  exec_router &router = w.app.exec_router();
  ASSERT_TRUE(router.directory().move_away(r.pid, "elsewhere", 7));
  router.set_moved_away_forwarder([&](const directory_entry &, const control_cmd &) {
    ++forwarded;
    prober = std::thread([&] {
      pool_test_point_for_test(w.coord, nullptr);
      f1_set(m, cv, probed);
    });
    probed_inside = f1_wait(m, cv, probed);
    return true;
  });
  EXPECT_TRUE(w.coord.admin_kill(r.pid));
  if (prober.joinable())
    prober.join();
  router.set_moved_away_forwarder(nullptr);
  EXPECT_EQ(forwarded, 1);
  EXPECT_TRUE(probed_inside) << "the post ran under pool_mu_: an exclusive hold waited for it";
  w.coord.detach_pool();
  router.directory().forget_moved_away(r.pid);
}

// R2a N-7 and U-1: detach_pool from a job's callback (pool work: inline in service_jobs' pump at
// threads 0, a host entry at threads 2) is refused with std::logic_error before anything is torn
// down; the pool stays attached and runs the next job, and detach_pool outside pool work leaves
// nothing attached. It used to tear the job's own group down inside its own callback (an abort).
TEST(CoordinatorPool, DetachPoolFromACallbackIsRefused) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    std::string refused;
    bool attached_inside = false;
    int calls = 0;
    o_world w(threads);
    w.coord.attach_pool(w.app, 1);
    execute_options o = w.job("detacher");
    o.on_complete = [&](value_t) {
      ++calls;
      try {
        w.coord.detach_pool();
      } catch (const std::logic_error &e) {
        refused = e.what();
      }
      attached_inside = w.coord.pool_attached();
    };
    const submit_result r = w.coord.submit(kOCount, o, exec_coordinator::job_group::own);
    ASSERT_TRUE(r.accepted) << r.error;
    ASSERT_GE(r.pid, 0);
    EXPECT_TRUE(w.until([&] { return calls == 1 && !w.in_directory(r.pid) && w.attached() == 1u; }))
        << "the job never ended, or its group stayed; " << w.seen();
    EXPECT_NE(refused.find("detach_pool"), std::string::npos)
        << "detach_pool in a job's callback was not refused";
    EXPECT_TRUE(attached_inside);
    EXPECT_TRUE(w.coord.pool_attached());
    const submit_result next = w.coord.submit(kOCount, w.job("next"));
    ASSERT_TRUE(next.accepted) << next.error;
    EXPECT_TRUE(w.until([&] { return w.ends.status(next.pid) == process_status::terminated; }))
        << w.seen();
    w.coord.detach_pool();
    EXPECT_FALSE(w.coord.pool_attached());
    EXPECT_EQ(w.attached(), 0u);
  }
}

// R2b SF-3: a peer's view of a pool job (the status broadcast, parsed by another coordinator on the
// bus) has the gid and limits it was submitted with, and its message count (two sends before it
// parks), from its published row. They were defaults: gid "" and limits 0, which read as
// unlimited. (peak_memory is copied too, but no script charges the memory tracker.)
TEST(CoordinatorPool, PeersSeeTheJobsGidAndLimits) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    o_world w(threads);
    w.coord.attach_pool(w.app, 1);
    execute_options o = w.job("limited");
    o.gid = "g1";
    o.max_memory = std::uint64_t{64} << 20;
    o.max_time = 600.0;
    o.max_messages = 7;
    const submit_result r = w.coord.submit(
        "(begin (msg-send \"s2co.lim.out\" \"a\") (msg-send \"s2co.lim.out\" \"b\") " +
            o_recv("s2co.lim") + ")",
        o);
    ASSERT_TRUE(r.accepted) << r.error;
    ASSERT_TRUE(w.until([&] { return w.waiting().size() == 1; }))
        << "it never parked; " << w.seen();
    scheduler peer_sched;
    exec_coordinator peer;
    peer.set_node_id("node-B");
    peer.set_cluster_id("cluster-1");
    peer.attach_message_bus(&w.bus);
    peer.attach_scheduler(&peer_sched);
    peer.start();
    w.coord.emit_status_broadcast();
    std::optional<process_info> seen;
    for (const cluster_process_info &c : peer.ps_all())
      if (c.node_id == "node-A" && c.info.pid == r.pid)
        seen = c.info;
    peer.stop();
    ASSERT_TRUE(seen.has_value()) << "the peer has no row for the job";
    EXPECT_EQ(seen->gid, "g1");
    EXPECT_EQ(seen->max_memory, std::uint64_t{64} << 20);
    EXPECT_EQ(seen->max_time, 600.0);
    EXPECT_EQ(seen->max_messages, 7u);
    EXPECT_EQ(seen->message_count, 2u);
  }
}

// R2b SF-3: cluster_stats' total_steps on a pool is cumulative, as the sync path's get_stats is:
// it doesn't fall when service_jobs reaps an ended job (it used to drop to the rows left), and a
// job that ends later adds its steps to the reaped one's.
TEST(CoordinatorPool, TotalStepsStayCumulativeAcrossReaps) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    o_world w(threads);
    w.coord.attach_pool(w.app, 1);
    // Driven without service_jobs, so an ended job stays unreaped.
    const auto drive = [&](const std::function<bool()> &done) {
      const auto end = std::chrono::steady_clock::now() + kOCeiling;
      while (!done()) {
        if (std::chrono::steady_clock::now() >= end)
          return false;
        if (!w.pool().pump_host(0.0))
          w.pool().wait_for_work(0.0005);
      }
      return true;
    };
    const auto row = [&](int pid) -> std::optional<process_info> {
      for (const cluster_process_info &c : w.coord.ps_all())
        if (c.node_id == "node-A" && c.info.pid == pid)
          return c.info;
      return std::nullopt;
    };
    const auto ended = [&](int pid) {
      const std::optional<process_info> r = row(pid);
      return r && r->status == process_status::terminated;
    };
    const auto total = [&] { return w.coord.cluster_stats().local.total_steps; };

    const submit_result a = w.coord.submit(kOCount, w.job("a"));
    ASSERT_TRUE(a.accepted) << a.error;
    ASSERT_TRUE(drive([&] { return ended(a.pid); })) << "a never ended; " << w.seen();
    const std::uint64_t a_steps = row(a.pid)->step_count;
    ASSERT_GT(a_steps, 0u);
    EXPECT_EQ(total(), a_steps);
    ASSERT_TRUE(w.until([&] { return !w.in_directory(a.pid); })) << "a never reaped; " << w.seen();
    EXPECT_EQ(total(), a_steps) << "total_steps changed when a was reaped";

    const submit_result b = w.coord.submit(kOCount, w.job("b"));
    ASSERT_TRUE(b.accepted) << b.error;
    ASSERT_TRUE(drive([&] { return ended(b.pid); })) << "b never ended; " << w.seen();
    const std::uint64_t b_steps = row(b.pid)->step_count;
    EXPECT_EQ(total(), a_steps + b_steps);
  }
}

// --- S2c (F3) ---
// The coordinator fixes of the skeptic's pass (reviews/skeptic.md), each test naming its finding.
// What a job's callback or the pump hook uses is declared before the world, so it goes last.

#include <cvc/state/state_exec/exec_group.h>

namespace {

// A pump hook (pool_pump_hook_for_test) that throws once in a pump of the group `fail` names, so
// that pump fails (exec_pool::take_failed); a worker's pump may call it.
std::function<void(exec_group &)> f3_fail_once(std::atomic<exec_group *> &fail) {
  return [&fail](exec_group &g) {
    exec_group *armed = &g;
    if (fail.compare_exchange_strong(armed, nullptr))
      throw std::runtime_error("f3: the pump hook throws");
  };
}

// The group the app's directory places `pid` in, or null.
exec_group *f3_group_of(o_world &w, int pid) {
  const std::optional<directory_entry> e = w.app.exec_router().directory().find(pid);
  return e ? e->group.group() : nullptr;
}

// This node's ps_all row for `pid`, if listed.
std::optional<process_info> f3_row(o_world &w, int pid) {
  for (const cluster_process_info &c : w.coord.ps_all())
    if (c.node_id == "node-A" && c.info.pid == pid)
      return c.info;
  return std::nullopt;
}

std::string f3_error(o_world &w, int pid) {
  std::lock_guard<std::mutex> lock(w.ends.m);
  const auto it = w.ends.errors.find(pid);
  return it == w.ends.errors.end() ? std::string() : it->second;
}

} // namespace

// Skeptic F-A: service_jobs called from a job's callback, which runs in pool work (inline in the
// outer service_jobs' pump at threads 0, a host entry at threads 2), does nothing and returns
// false; the outer call, or the next, starts what was queued. Own job J's on_complete has another
// thread queue own job Q, then calls service_jobs. That call took Q (true) and started it inside
// the pump, where its execute threw K-2 (threads 0): Q was lost, with a log line only.
TEST(CoordinatorPool, ServiceJobsFromACallbackLosesNoJob) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    using jg = exec_coordinator::job_group;
    std::optional<bool> nested; // what the callback's service_jobs returned
    std::string nested_threw, outer_threw;
    submit_result q;
    std::atomic<bool> q_done{false};
    o_world w(threads);
    w.coord.attach_pool(w.app, 1);
    execute_options j = w.job("j");
    j.on_complete = [&](value_t) {
      std::thread([&] {
        execute_options o = w.job("q");
        o.on_complete = [&](value_t) { q_done = true; };
        q = w.coord.submit(kOCount, o, jg::own);
      }).join();
      try {
        nested = w.coord.service_jobs();
      } catch (const std::exception &e) {
        nested_threw = e.what();
      }
    };
    const submit_result r = w.coord.submit(kOCount, j, jg::own);
    ASSERT_TRUE(r.accepted) << r.error;
    ASSERT_GE(r.pid, 0);
    const auto end = std::chrono::steady_clock::now() + kOCeiling;
    while (!(w.ends.count() == 2 && q_done) && std::chrono::steady_clock::now() < end) {
      try {
        w.coord.service_jobs();
      } catch (const std::exception &e) {
        outer_threw = e.what();
      }
      w.pool().wait_for_work(0.0005);
    }
    EXPECT_TRUE(q_done) << "Q never ran; " << w.seen();
    ASSERT_TRUE(nested.has_value()) << "the callback's service_jobs threw: " << nested_threw;
    EXPECT_FALSE(*nested) << "the callback's service_jobs did work";
    EXPECT_EQ(outer_threw, "");
    EXPECT_TRUE(q.accepted) << q.error;
    EXPECT_EQ(q.pid, -1) << "Q was not queued";
    EXPECT_TRUE(w.ends.status(r.pid) == process_status::terminated) << w.seen();
    {
      std::lock_guard<std::mutex> lock(w.ends.m);
      EXPECT_EQ(w.ends.ended.size(), 2u);
      for (const auto &[pid, status] : w.ends.ended)
        EXPECT_TRUE(status == process_status::terminated) << pid;
    }
    EXPECT_TRUE(w.until([&] { return w.attached() == 1u; })) << "an own group stayed; " << w.seen();
  }
}

// Skeptic F-C: service_jobs and detach_pool are the attaching thread's calls, refused on any other
// with std::logic_error before anything is touched, in a release build too: they were asserted
// only, so a release build ran the pass, or tore the pool down, on the other thread. The pool works
// on after the refusals: the parked job is where it was, a new one runs to its end, and the
// attaching thread detaches.
TEST(CoordinatorPool, ServiceJobsAndDetachPoolOffTheAttachingThreadThrow) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    std::string service_error, detach_error;
    o_world w(threads);
    w.coord.attach_pool(w.app, 1);
    const submit_result parked = w.coord.submit(o_recv("f3.fc"), w.job("parked"));
    ASSERT_TRUE(parked.accepted) << parked.error;
    ASSERT_TRUE(w.until([&] { return w.waiting().size() == 1; }))
        << "it never parked; " << w.seen();
    std::thread([&] {
      try {
        w.coord.service_jobs();
      } catch (const std::logic_error &e) {
        service_error = e.what();
      }
      try {
        w.coord.detach_pool();
      } catch (const std::logic_error &e) {
        detach_error = e.what();
      }
    }).join();
    EXPECT_NE(service_error.find("service_jobs: not the attaching thread"), std::string::npos)
        << "service_jobs off the attaching thread: \"" << service_error << "\"";
    EXPECT_NE(detach_error.find("detach_pool: not the attaching thread"), std::string::npos)
        << "detach_pool off the attaching thread: \"" << detach_error << "\"";
    ASSERT_TRUE(w.coord.pool_attached());
    EXPECT_EQ(w.attached(), 1u);
    EXPECT_EQ(w.waiting(), std::vector<int>{parked.pid});
    const submit_result next = w.coord.submit(kOCount, w.job("next"));
    ASSERT_TRUE(next.accepted) << next.error;
    EXPECT_TRUE(w.until([&] { return w.ends.status(next.pid) == process_status::terminated; }))
        << w.seen();
    w.coord.detach_pool();
    EXPECT_FALSE(w.coord.pool_attached());
    EXPECT_EQ(w.attached(), 0u);
    EXPECT_TRUE(w.ends.status(parked.pid) == process_status::killed) << w.seen();
  }
}

// Skeptic F-C: the destructor, which can't throw, aborts off the attaching thread with a pool
// attached (detach_pool would throw there), as it does in pool work. It went on to detach the pool
// from that thread.
TEST(CoordinatorPoolDeathTest, DestroyedOffTheAttachingThreadAborts) {
  GTEST_FLAG_SET(death_test_style, "threadsafe");
  EXPECT_DEATH(
      {
        cvc::app app;
        cvc::pool_options po;
        po.threads = 0;
        app.exec_pool(po);
        app.exec_scheduler();
        auto coord = std::make_unique<exec_coordinator>();
        coord->set_node_id("node-A");
        coord->set_cluster_id("cluster-1");
        coord->attach_pool(app, 1);
        std::thread([&] { coord.reset(); }).join();
      },
      "destroyed off its pool's attaching thread");
}

// R2a N-6, through the pump hook (fix briefs round 2, request b): a job group whose pump fails is
// attached again at the next service_jobs; when that attach throws (here the "reattach" test
// point), the group is tried again at each call, and what the set places there meanwhile is
// killed, with N-6's reason, and reaped. Once the attach works the group runs jobs again. The job
// in the failed pump was killed with "internal error", and job_groups_failed counts the failure.
TEST(CoordinatorPool, AJobGroupThatCannotAttachKillsWhatIsPlacedThere) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    std::atomic<exec_group *> fail{nullptr};
    bool reattach_throws = true;
    int reattaches = 0;
    o_world w(threads);
    pool_pump_hook_for_test(w.coord, f3_fail_once(fail));
    w.coord.attach_pool(w.app, 1);
    pool_test_point_for_test(w.coord, [&](const char *point) {
      if (std::strcmp(point, "reattach") != 0)
        return;
      ++reattaches;
      if (reattach_throws)
        throw std::runtime_error("f3: the attach throws");
    });
    const auto gone = [&](int pid) { return w.ends.status(pid) && !w.in_directory(pid); };

    const submit_result a = w.coord.submit(o_recv("f3.n6"), w.job("a"));
    ASSERT_TRUE(a.accepted) << a.error;
    ASSERT_TRUE(w.until([&] { return w.waiting().size() == 1; })) << "a never parked; " << w.seen();
    exec_group *const g = f3_group_of(w, a.pid);
    ASSERT_NE(g, nullptr);
    fail = g;
    ASSERT_TRUE(w.coord.admin_pause(a.pid)); // its group is pumped: the pump fails
    ASSERT_TRUE(w.until([&] { return gone(a.pid); })) << "a was not ended; " << w.seen();
    EXPECT_TRUE(w.ends.status(a.pid) == process_status::killed);
    EXPECT_EQ(f3_error(w, a.pid), "internal error");
    EXPECT_GE(reattaches, 1);
    EXPECT_EQ(w.attached(), 0u) << "the job group was attached";
    EXPECT_EQ(w.coord.stats().job_groups_failed, 1u);

    const submit_result b = w.coord.submit(kOCount, w.job("b"));
    ASSERT_TRUE(b.accepted) << b.error;
    ASSERT_EQ(f3_group_of(w, b.pid), g);
    ASSERT_TRUE(w.until([&] { return gone(b.pid); })) << "b was not ended; " << w.seen();
    EXPECT_TRUE(w.ends.status(b.pid) == process_status::killed);
    EXPECT_NE(f3_error(w, b.pid).find("its job group is not attached"), std::string::npos)
        << f3_error(w, b.pid);
    EXPECT_EQ(w.attached(), 0u);

    reattach_throws = false;
    ASSERT_TRUE(w.until([&] { return w.attached() == 1u; })) << "never attached; " << w.seen();
    const submit_result c = w.coord.submit(kOCount, w.job("c"));
    ASSERT_TRUE(c.accepted) << c.error;
    EXPECT_TRUE(w.until([&] { return w.ends.status(c.pid) == process_status::terminated; }))
        << w.seen();
    EXPECT_EQ(w.coord.stats().job_groups_failed, 1u);
  }
}

// Skeptic F-F: a failed own group's job (killed, then reaped by the group's teardown in drop_own)
// keeps its steps in cluster_stats' total_steps: drop_own counts them, as a reap does. They were
// lost: the high-water mark held total_steps flat until the other jobs' steps made the loss up, and
// it was low by that much from then on. Own job J takes S_J steps and parks; its group's pump
// fails; job K takes S_K < S_J steps and is reaped: total_steps is S_J + S_K (it was S_J).
TEST(CoordinatorPool, AFailedOwnGroupsStepsStayCounted) {
  for (const unsigned threads : {0u, 2u}) {
    SCOPED_TRACE("threads " + std::to_string(threads));
    std::atomic<exec_group *> fail{nullptr};
    o_world w(threads);
    pool_pump_hook_for_test(w.coord, f3_fail_once(fail));
    w.coord.attach_pool(w.app, 1);
    const auto total = [&] { return w.coord.cluster_stats().local.total_steps; };
    // Driven without service_jobs, so an ended job stays unreaped.
    const auto drive = [&](const std::function<bool()> &done) {
      const auto end = std::chrono::steady_clock::now() + kOCeiling;
      while (!done()) {
        if (std::chrono::steady_clock::now() >= end)
          return false;
        if (!w.pool().pump_host(0.0))
          w.pool().wait_for_work(0.0005);
      }
      return true;
    };

    const submit_result j =
        w.coord.submit("(begin (set i 0) (while (< i 60) (set i (+ i 1))) " + o_recv("f3.ff") + ")",
                       w.job("j"), exec_coordinator::job_group::own);
    ASSERT_TRUE(j.accepted) << j.error;
    ASSERT_TRUE(w.until([&] {
      const std::optional<process_info> r = f3_row(w, j.pid);
      return r && r->status == process_status::waiting;
    })) << "j never parked; "
        << w.seen();
    const std::uint64_t j_steps = f3_row(w, j.pid)->step_count;
    ASSERT_EQ(total(), j_steps);
    exec_group *const g = f3_group_of(w, j.pid);
    ASSERT_NE(g, nullptr);
    fail = g;
    ASSERT_TRUE(w.coord.admin_pause(j.pid)); // its group is pumped: the pump fails
    ASSERT_TRUE(w.until([&] {
      return w.ends.status(j.pid) && !w.in_directory(j.pid) && w.attached() == 1u;
    })) << "j's group stayed; "
        << w.seen();
    EXPECT_TRUE(w.ends.status(j.pid) == process_status::killed);
    EXPECT_EQ(total(), j_steps);

    const submit_result k = w.coord.submit(kOCount, w.job("k"));
    ASSERT_TRUE(k.accepted) << k.error;
    ASSERT_TRUE(drive([&] {
      const std::optional<process_info> r = f3_row(w, k.pid);
      return r && r->status == process_status::terminated;
    })) << "k never ended; "
        << w.seen();
    const std::uint64_t k_steps = f3_row(w, k.pid)->step_count;
    ASSERT_LT(k_steps, j_steps);
    ASSERT_TRUE(w.until([&] { return !w.in_directory(k.pid); })) << "k never reaped; " << w.seen();
    EXPECT_EQ(total(), j_steps + k_steps) << "the failed own group's steps were lost";
  }
}

// Skeptic Q8 (K round 2's two passes): a job that moves between two job groups while ps_all reads
// them is listed once. pool_rows reads job group 0 (T) first; at the "rows_read" point after that
// read, P moves there from job group 1 (S) and S publishes again without it, so S is read without
// P: one pass of the groups did not list P. Threads 0: the move drains S on this thread.
TEST(CoordinatorPool, AJobMovedWhilePsAllReadsIsListedOnce) {
  bool fired = false, moved = false;
  exec_group *t = nullptr, *s = nullptr;
  o_world w(0);
  w.coord.attach_pool(w.app, 2);
  const auto listed = [&](int pid) {
    std::size_t n = 0;
    for (const cluster_process_info &c : w.coord.ps_all())
      n += c.node_id == "node-A" && c.info.pid == pid;
    return n;
  };
  const submit_result a = w.coord.submit(o_recv("f3.q8"), w.job("a"));
  ASSERT_TRUE(a.accepted) << a.error;
  ASSERT_TRUE(w.until([&] { return w.waiting().size() == 1; })) << "a never parked; " << w.seen();
  const submit_result p = w.coord.submit("(while #t nil)", w.job("p"));
  ASSERT_TRUE(p.accepted) << p.error;
  ASSERT_TRUE(w.until([&] {
    const std::optional<process_info> r = f3_row(w, p.pid);
    return r && r->status == process_status::ready;
  })) << "p has no row, ready; "
      << w.seen();
  t = f3_group_of(w, a.pid);
  s = f3_group_of(w, p.pid);
  ASSERT_TRUE(t && s && t != s) << "a and p are not in two groups";
  ASSERT_EQ(t->opts().name, "coordinator:node-A.spawn.0") << "a is not in the group read first";
  pool_test_point_for_test(w.coord, [&, pid = p.pid](const char *point) {
    if (fired || std::strcmp(point, "rows_read") != 0)
      return;
    fired = true;
    moved = w.pool().move(pid, *t);
    w.pool().with_group(*s, [&] { s->sched().sync_run_steps(0); });
  });
  EXPECT_EQ(listed(p.pid), 1u) << "a job moved while ps_all read the groups";
  pool_test_point_for_test(w.coord, {});
  EXPECT_TRUE(fired);
  EXPECT_TRUE(moved) << "p did not move";
  EXPECT_EQ(f3_group_of(w, p.pid), t);
  EXPECT_EQ(listed(p.pid), 1u) << "after the move";
}

// --- S2c: across groups (S2.md 4) ---
//
// K's case (S2c.6: AR-7), written against S2c.0's declarations (exec_coordinator::attach_pool,
// service_jobs, detach_pool, pool_attached) before S2c.5. Its coordinator has no scheduler: it runs
// node-A's jobs in job groups on the app's pool, and the test thread, which attached them, services
// them.

#include <algorithm>
#include <cstdio>
#include <cvc/core/exec_pool.h>
#include <cvc/state/state_exec/exec_router.h>
#include <limits>
#include <set>

namespace {

// A job's program: it writes "<i*i> <its owner, as inspect shows it>" under ar7.r<i>, and returns
// i*i.
std::string ar7k_job(int i) {
  const std::string n = std::to_string(i);
  return "(begin (state-set \"ar7.r" + n + "\" (str-concat (str (* " + n + " " + n +
         ")) \" \" (get-attr (inspect (self-pid)) \"owner\"))) (* " + n + " " + n + "))";
}

// A job parked in msg-recv on a key of its own group (a '#' key is never routed); it writes
// ar7.park only if it ever receives.
constexpr const char *kAr7kPark =
    R"((begin (msg-recv "ar7#park") (state-set "ar7.park" "received") "received"))";

double ar7k_since(std::chrono::steady_clock::time_point t) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t).count();
}

// AR-7 at `threads` workers (the cell is skipped when the pool has none at threads above 0).
void ar7k_cell(unsigned threads) {
  const std::string owner = "coordinator:node-A";
  cvc::app app;
  app.root()("state_exec.locks.threading").value(std::string("shared"));
  app.root()("state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("0"));
  cvc::pool_options po;
  po.threads = threads;
  cvc::exec_pool &pool = app.exec_pool(po);
  if (threads > 0 && pool.threads() == 0) {
    std::printf("AR-7 threads %u: the pool has no worker; skipped\n", threads);
    return;
  }
  state_message_bus bus;
  exec_coordinator coord;
  coord.set_node_id("node-A");
  coord.set_cluster_id("cluster-1");
  try {
    coord.attach_pool(app);
  } catch (const std::exception &e) {
    ADD_FAILURE() << "attach_pool threw: " << e.what();
    return;
  }
  ASSERT_TRUE(coord.pool_attached());
  coord.attach_message_bus(&bus);
  coord.start();
  coord.on_message(state_message::make_text(
      "__state_exec.cluster-1.election", "{\"type\":\"election-victory\",\"node_id\":\"node-A\"}",
      MIME_EXEC_ELECTION));
  ASSERT_TRUE(coord.is_leader());
  exec_directory &dir = app.exec_router().directory();

  // The parked job, then 16: 8 from this thread, 8 from another at once (one thread without
  // threads).
  const submit_result park = coord.submit(kAr7kPark);
  ASSERT_TRUE(park.accepted) << park.error;
  ASSERT_EQ(park.node_id, "node-A");
  std::vector<submit_result> jobs(16);
  const auto submit_range = [&](int from, int to) {
    for (int i = from; i < to; ++i)
      jobs[static_cast<std::size_t>(i)] = coord.submit(ar7k_job(i));
  };
  if (threads_compiled_in) {
    std::thread other([&] { submit_range(8, 16); });
    submit_range(0, 8);
    other.join();
  } else {
    submit_range(0, 16);
  }
  std::vector<int> pids{park.pid};
  std::set<std::uint64_t> groups;
  for (int i = 0; i < 16; ++i) {
    const submit_result &r = jobs[static_cast<std::size_t>(i)];
    ASSERT_TRUE(r.accepted) << "job " << i << ": " << r.error;
    ASSERT_GE(r.pid, 0) << "job " << i;
    pids.push_back(r.pid);
  }
  for (const int pid : pids) {
    // Reaped only by service_jobs, which has not run yet: every job is in the directory.
    const std::optional<directory_entry> e = dir.find(pid);
    ASSERT_TRUE(e && e->group) << "pid " << pid << " is in no group";
    EXPECT_FALSE(e->group.is_group0()) << "pid " << pid << " ran in group 0";
    EXPECT_EQ(e->owner, owner) << "pid " << pid;
    groups.insert(e->group.id());
  }
  EXPECT_LE(groups.size(), static_cast<std::size_t>(std::max(1u, pool.threads())))
      << "more job groups than the pool's threads";

  // Service the job groups until every job wrote its key and the parked one waits.
  const auto written = [&] {
    for (int i = 0; i < 16; ++i)
      if (app.root()("ar7.r" + std::to_string(i)).value().empty())
        return false;
    return true;
  };
  const auto status_of = [&](int pid) -> std::optional<process_status> {
    const std::optional<published_process> row = pool.info(pid);
    return row ? std::optional<process_status>(row->status) : std::nullopt;
  };
  const auto t0 = std::chrono::steady_clock::now();
  while (!(written() && status_of(park.pid) == process_status::waiting)) {
    if (ar7k_since(t0) > 60.0) {
      ADD_FAILURE() << "the jobs never all ran (a 60 s hang guard)";
      break;
    }
    if (!coord.service_jobs())
      pool.wait_for_work(0.002);
  }
  for (int i = 0; i < 16; ++i)
    EXPECT_EQ(app.root()("ar7.r" + std::to_string(i)).value(), std::to_string(i * i) + " " + owner)
        << "job " << i;

  // ps_all: the parked job, this node's; every row this node's and one of its jobs.
  {
    bool seen = false;
    for (const cluster_process_info &c : coord.ps_all()) {
      EXPECT_EQ(c.node_id, "node-A") << "pid " << c.info.pid;
      EXPECT_NE(std::find(pids.begin(), pids.end(), c.info.pid), pids.end())
          << "pid " << c.info.pid << " is no job of this node";
      if (c.info.pid == park.pid) {
        seen = true;
        EXPECT_EQ(c.info.status, process_status::waiting);
        EXPECT_EQ(c.info.owner, owner);
      }
    }
    EXPECT_TRUE(seen) << "ps_all does not list the parked job";
  }

  // migrate: refused by name, counted, the job left where it was.
  {
    const std::uint64_t failed = coord.stats().migrations_failed;
    const migrate_result m = coord.migrate(park.pid, "node-B");
    EXPECT_FALSE(m.success);
    EXPECT_EQ(m.new_pid, -1);
    EXPECT_EQ(m.target_node, "node-B");
    EXPECT_EQ(m.error, "migrate is not supported on a pool-attached coordinator");
    EXPECT_EQ(coord.stats().migrations_failed, failed + 1);
    EXPECT_TRUE(status_of(park.pid) == process_status::waiting)
        << "a refused migrate moved the job";
  }

  // A control message from a bus thread kills the parked job: routed to its group, applied at its
  // next drain. Driven without service_jobs until its row says killed, so it is not reaped first.
  {
    state_message kill_msg = state_message::make_text(
        "__state_exec.cluster-1.control.node-A",
        "{\"command\":\"kill\",\"pid\":" + std::to_string(park.pid) + ",\"from\":\"node-B\"}",
        MIME_EXEC_CONTROL);
    kill_msg.cluster_id = "cluster-1";
    kill_msg.origin_node_id = "node-B";
    if (threads_compiled_in) {
      std::thread bus_thread([&] { coord.on_message(kill_msg); });
      bus_thread.join();
    } else {
      coord.on_message(kill_msg);
    }
    const auto t1 = std::chrono::steady_clock::now();
    while (status_of(park.pid) != process_status::killed) {
      if (ar7k_since(t1) > 60.0) {
        ADD_FAILURE() << "the parked job was never killed (a 60 s hang guard)";
        break;
      }
      if (!pool.pump_host(std::numeric_limits<double>::infinity()))
        pool.wait_for_work(0.002);
    }
  }

  // service_jobs reaps them all.
  const auto t2 = std::chrono::steady_clock::now();
  const auto any_left = [&] {
    return std::any_of(pids.begin(), pids.end(),
                       [&](int pid) { return dir.find(pid).has_value(); });
  };
  while (any_left()) {
    if (ar7k_since(t2) > 60.0) {
      ADD_FAILURE() << "service_jobs never reaped every job (a 60 s hang guard)";
      break;
    }
    if (!coord.service_jobs())
      pool.wait_for_work(0.002);
  }
  EXPECT_EQ(app.root()("ar7.park").value(), "") << "the parked job received something";

  // detach_pool: no job group left, nothing listed.
  coord.detach_pool();
  EXPECT_FALSE(coord.pool_attached());
  EXPECT_TRUE(dir.groups_of(owner).empty());
  EXPECT_TRUE(coord.ps_all().empty());
  coord.stop();
}

} // namespace

// AR-7 (td 8.6; S2-Q14, S2.md 4; S2c.5): a coordinator with node id node-A and attach_pool(app)
// runs its jobs in job groups on the app's pool (owner "coordinator:node-A"), at threads 2 and 0.
// 16 jobs, 8 submitted from the test thread and 8 from another std::thread at once, each in a job
// group (its directory entry: not group 0, the coordinator's owner; at most max(1, threads)
// groups), each writing "<i*i> <its owner>" under its own key, all run as the test loops
// service_jobs (a 60 s hang guard); ps_all lists a job parked in msg-recv, with this node's id;
// migrate is refused by name and counted in migrations_failed; a kill control message delivered
// through on_message on another std::thread kills the parked job; service_jobs reaps every job;
// detach_pool leaves no job group and ps_all empty. Counts and outcomes only.
TEST(Coordinator, AR07_JobsInJobGroups) {
  for (const unsigned threads : {2u, 0u}) {
    if (threads > 0 && !threads_compiled_in)
      continue;
    SCOPED_TRACE("threads " + std::to_string(threads));
    ar7k_cell(threads);
  }
}

#include <cvc/state/state_exec/exec_group.h>

namespace {

// This node's rows of `pid` in ps_all.
int ar7k_listed(exec_coordinator &coord, int pid) {
  int n = 0;
  for (const cluster_process_info &c : coord.ps_all())
    n += c.info.pid == pid ? 1 : 0;
  return n;
}

} // namespace

// A coordinator job moved between two of its job groups is listed by ps_all exactly once at each
// point (exec_coordinator::pool_rows, the rule of exec_router::owner_rows). At threads 0, on the
// attaching thread; two looping jobs, one per job group, neither with an on_end (a job with one
// may not move). First pool.move (its wait drains the target too): after it, the target adopted
// the job and the source's row is stale; then the source republished without it (a 0-step pump);
// then the target published it. Then back with pool.post_move, applied at a drain of the source
// alone (under its token): the adopt posted to the target and not drained, the source's row stale;
// the source republished; the target pumped (adopted and published). Each of these points lists
// it once with the old rule too (a row kept only where the directory places it): the target's
// arriving row has it from the move on. The old rule's miss needs a move between pool_rows' reads
// of the two groups (the target read first, then the move and the source's republish, then the
// source), which a test on one thread cannot place.
TEST(Coordinator, S2cAR07b_AJobMidMoveIsListedOnce) {
  o_world w(0);
  w.coord.attach_pool(w.app, 2);
  execute_options eo;
  eo.name = "mover";
  const int mover = w.coord.submit("(while #t nil)", eo).pid;
  eo.name = "stays";
  const int stays = w.coord.submit("(while #t nil)", eo).pid;
  ASSERT_GT(mover, 0);
  ASSERT_GT(stays, 0);
  ASSERT_TRUE(w.until([&] {
    return ar7k_listed(w.coord, mover) == 1 && ar7k_listed(w.coord, stays) == 1;
  })) << "the jobs were never published; "
      << w.seen();
  const exec_directory &dir = w.app.exec_router().directory();
  const std::optional<directory_entry> at_a = dir.find(mover), at_b = dir.find(stays);
  ASSERT_TRUE(at_a && at_b && at_a->group && at_b->group);
  ASSERT_NE(at_a->group, at_b->group) << "the two jobs share a job group";
  exec_group *const a = at_a->group.group();
  exec_group *const b = at_b->group.group();
  ASSERT_TRUE(a && b);
  const pump_budget republish{0, std::numeric_limits<double>::infinity()};
  const auto once = [&](const char *when) {
    EXPECT_EQ(ar7k_listed(w.coord, mover), 1) << when << "; " << w.seen();
    EXPECT_EQ(ar7k_listed(w.coord, stays), 1) << when;
  };

  ASSERT_TRUE(w.pool().move(mover, *b)) << "the move was refused";
  ASSERT_EQ(dir.find(mover)->group, b->route()) << "the directory does not name the target";
  ASSERT_TRUE(a->sched().published_info(mover)) << "the source's row is not stale";
  once("pool.move: the target adopted, the source's row stale");
  a->pump(republish);
  ASSERT_FALSE(a->sched().published_info(mover));
  once("pool.move: the source republished");
  b->pump(republish); // the target publishes it
  ASSERT_TRUE(b->sched().published_info(mover));
  once("pool.move: the target published");

  bool moved = false;
  ASSERT_TRUE(w.pool().post_move(mover, *a, [&moved](bool ok) { moved = ok; }));
  {
    async_scheduler::pump_owner_scope token(b->sched());
    b->sched().drain_ingress();
  }
  ASSERT_TRUE(moved) << "the move back was refused";
  ASSERT_EQ(dir.find(mover)->group, a->route());
  ASSERT_FALSE(a->sched().get_process_info(mover)) << "adopted already";
  ASSERT_TRUE(b->sched().published_info(mover)) << "the source's row is not stale";
  once("post_move: the adopt posted, the source's row stale");
  b->pump(republish);
  ASSERT_FALSE(b->sched().published_info(mover));
  ASSERT_FALSE(a->sched().get_process_info(mover)) << "adopted already";
  once("post_move: the adopt posted, the source republished");
  a->pump(republish);
  ASSERT_TRUE(a->sched().get_process_info(mover));
  once("post_move: the target adopted and published");

  w.coord.detach_pool();
  EXPECT_TRUE(w.coord.ps_all().empty());
}

/// @file state_exec_scheduler_test.cpp
/// @brief Tests for Phase 4: Process, MemoryTracker, Scheduler, AsyncScheduler.

// clang-format off
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h> // thread priorities (WakeupPriorityTest)
#endif
// clang-format on
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_evaluator.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/async_stackless_evaluator.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/evaluator.h>
#include <cvc/state/state_exec/heap.h> // cycle_registry (Stage 1)
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/process_table.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/stdlib.h> // random_stream (Stage 1)
#include <deque>
#include <gtest/gtest.h>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <type_traits>
#include <vector>

// clang-format off
#include "state_exec_alloc_fault.h" // last: on Windows it brings in windows.h
// clang-format on

using namespace cvc::state_exec;

// ===========================================================================
// Serials and reply channels: each scheduler's and host's own, no counter shared
// ===========================================================================

// A scheduler's serial is drawn at random, not from a counter every scheduler shares: two apps'
// schedulers (made in both orders), schedulers made on threads at once, and one made after the
// others are gone all differ, and none is 0 (an awaitable's "no owner").
TEST(SchedulerSerialTest, EachSchedulerDrawsItsOwn) {
  std::mutex m;
  std::set<std::uint64_t> seen;
  std::size_t made = 0;
  const auto note = [&](std::uint64_t serial) {
    std::lock_guard<std::mutex> lock(m);
    seen.insert(serial);
    ++made;
  };
  for (const bool a_first : {true, false}) {
    cvc::app a, b;
    cvc::app &first = a_first ? a : b;
    cvc::app &second = a_first ? b : a;
    note(first.exec_scheduler().serial());
    note(second.exec_scheduler().serial());
  }
  std::vector<std::thread> threads;
  for (int t = 0; t < 4; ++t)
    threads.emplace_back([&] {
      scheduler sync;
      async_scheduler async;
      note(sync.serial());
      note(async.serial());
    });
  for (std::thread &th : threads)
    th.join();
  scheduler later;
  note(later.serial());
  EXPECT_EQ(seen.size(), made) << "two schedulers drew one serial";
  EXPECT_EQ(seen.count(0), 0u);
}

// ===========================================================================
// ProcessStatusTest
// ===========================================================================

class ProcessStatusTest : public ::testing::Test {};

TEST_F(ProcessStatusTest, ToStringValues) {
  EXPECT_STREQ(to_string(process_status::ready), "ready");
  EXPECT_STREQ(to_string(process_status::running), "running");
  EXPECT_STREQ(to_string(process_status::paused), "paused");
  EXPECT_STREQ(to_string(process_status::waiting), "waiting");
  EXPECT_STREQ(to_string(process_status::terminated), "terminated");
  EXPECT_STREQ(to_string(process_status::killed), "killed");
}

TEST_F(ProcessStatusTest, ParseStatusValues) {
  EXPECT_EQ(parse_process_status("ready"), process_status::ready);
  EXPECT_EQ(parse_process_status("running"), process_status::running);
  EXPECT_EQ(parse_process_status("paused"), process_status::paused);
  EXPECT_EQ(parse_process_status("waiting"), process_status::waiting);
  EXPECT_EQ(parse_process_status("terminated"), process_status::terminated);
  EXPECT_EQ(parse_process_status("killed"), process_status::killed);
}

TEST_F(ProcessStatusTest, ParseUnknownDefaultsToReady) {
  EXPECT_EQ(parse_process_status("bogus"), process_status::ready);
  EXPECT_EQ(parse_process_status(""), process_status::ready);
}

TEST_F(ProcessStatusTest, ProcessElapsedTime) {
  process p;
  p.status = process_status::paused;
  p.accumulated_time = 2.5;
  EXPECT_DOUBLE_EQ(p.elapsed_time(), 2.5);
}

TEST_F(ProcessStatusTest, ProcessStepCount) {
  process p;
  p.state.stats.start();
  p.state.stats.increment_step();
  p.state.stats.increment_step();
  EXPECT_EQ(p.step_count(), 2u);
}

// ===========================================================================
// MemoryTrackerTest
// ===========================================================================

class MemoryTrackerTest : public ::testing::Test {
protected:
  memory_tracker tracker;
};

TEST_F(MemoryTrackerTest, EmptyTrackerReturnsZero) {
  EXPECT_EQ(tracker.current_bytes(1), 0u);
  EXPECT_EQ(tracker.peak_bytes(1), 0u);
}

TEST_F(MemoryTrackerTest, SingleWrite) {
  tracker.record_write(1, 100, 256);
  EXPECT_EQ(tracker.current_bytes(1), 256u);
  EXPECT_EQ(tracker.peak_bytes(1), 256u);
}

TEST_F(MemoryTrackerTest, MultipleWrites) {
  tracker.record_write(1, 100, 256);
  tracker.record_write(1, 200, 512);
  EXPECT_EQ(tracker.current_bytes(1), 768u);
}

TEST_F(MemoryTrackerTest, OverwriteSameOwner) {
  tracker.record_write(1, 100, 256);
  tracker.record_write(1, 100, 128); // Overwrite with smaller
  EXPECT_EQ(tracker.current_bytes(1), 128u);
  EXPECT_EQ(tracker.peak_bytes(1), 256u); // Peak stays at 256
}

TEST_F(MemoryTrackerTest, OverwriteDifferentOwner) {
  tracker.record_write(1, 100, 256);
  tracker.record_write(2, 100, 512); // Different owner takes over
  EXPECT_EQ(tracker.current_bytes(1), 0u);
  EXPECT_EQ(tracker.current_bytes(2), 512u);
}

TEST_F(MemoryTrackerTest, Delete) {
  tracker.record_write(1, 100, 256);
  tracker.record_write(1, 200, 512);
  tracker.record_delete(100);
  EXPECT_EQ(tracker.current_bytes(1), 512u);
}

TEST_F(MemoryTrackerTest, DeleteNonexistent) {
  tracker.record_delete(999); // Should not crash
  EXPECT_EQ(tracker.current_bytes(1), 0u);
}

TEST_F(MemoryTrackerTest, ReleaseOwnership) {
  tracker.record_write(1, 100, 256);
  tracker.record_write(1, 200, 512);
  tracker.release_ownership(1);
  EXPECT_EQ(tracker.current_bytes(1), 0u);
  // Peak should still be recorded
  EXPECT_EQ(tracker.peak_bytes(1), 768u);
}

TEST_F(MemoryTrackerTest, ForkOwnership) {
  tracker.record_write(1, 100, 256);
  tracker.record_write(1, 200, 512);
  tracker.fork_ownership(1, 2, {100, 200});
  EXPECT_EQ(tracker.current_bytes(1), 768u); // Parent unchanged
  EXPECT_EQ(tracker.current_bytes(2), 768u); // Child gets same
}

TEST_F(MemoryTrackerTest, Clear) {
  tracker.record_write(1, 100, 256);
  tracker.clear();
  EXPECT_EQ(tracker.current_bytes(1), 0u);
  EXPECT_EQ(tracker.peak_bytes(1), 0u);
}

// ===========================================================================
// SchedulerTest — Basic execution
// ===========================================================================

class SchedulerTest : public ::testing::Test {
protected:
  scheduler sched{scheduling_policy::round_robin};
};

TEST_F(SchedulerTest, SingleProcessSimple) {
  int pid = sched.execute(std::string("42"));
  auto results = sched.run();
  ASSERT_TRUE(results.count(pid));
  auto &val = results[pid];
  ASSERT_TRUE(std::holds_alternative<int64_t>(val.v));
  EXPECT_EQ(std::get<int64_t>(val.v), 42);
}

TEST_F(SchedulerTest, TimeBudgetStopsALoopingInitMethod) {
  // A defclass constructor's init is a closure run as frames of the calling process, so a
  // looping body is the process's own steps: the scheduler's max_time check kills it, as any
  // loop, instead of the body spinning inside one step on an evaluator of its own.
  execute_options opts;
  opts.max_time = 0.05; // 50 ms process budget
  const int pid =
      sched.execute(std::string("(begin (defclass B (init (self) (while 1 1))) (B))"), opts);
  sched.run(); // bounded (~50 ms), not a hang
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info);
  EXPECT_EQ(info->status, process_status::killed);
}

TEST_F(SchedulerTest, SingleProcessArithmetic) {
  int pid = sched.execute(std::string("(+ 10 20 30)"));
  auto results = sched.run();
  ASSERT_TRUE(results.count(pid));
  EXPECT_EQ(std::get<int64_t>(results[pid].v), 60);
}

TEST_F(SchedulerTest, MultipleProcesses) {
  int p1 = sched.execute(std::string("(+ 1 2)"));
  int p2 = sched.execute(std::string("(* 3 4)"));
  int p3 = sched.execute(std::string("(- 100 50)"));
  auto results = sched.run();
  EXPECT_EQ(std::get<int64_t>(results[p1].v), 3);
  EXPECT_EQ(std::get<int64_t>(results[p2].v), 12);
  EXPECT_EQ(std::get<int64_t>(results[p3].v), 50);
}

TEST_F(SchedulerTest, ProcessWithName) {
  execute_options opts;
  opts.name = "my-process";
  int pid = sched.execute(std::string("42"), opts);
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->name, "my-process");
}

TEST_F(SchedulerTest, DefaultProcessName) {
  int pid = sched.execute(std::string("42"));
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->name, "proc-" + std::to_string(pid));
}

TEST_F(SchedulerTest, ProcessWithUidGid) {
  execute_options opts;
  opts.uid = "user1";
  opts.gid = "group1";
  int pid = sched.execute(std::string("42"), opts);
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->uid, "user1");
  EXPECT_EQ(info->gid, "group1");
}

TEST_F(SchedulerTest, FibonacciProcess) {
  int pid = sched.execute(std::string(R"(
        (begin
          (defun fib (n)
            (if (<= n 1) n
              (+ (fib (- n 1)) (fib (- n 2)))))
          (fib 10))
    )"));
  auto results = sched.run();
  EXPECT_EQ(std::get<int64_t>(results[pid].v), 55);
}

TEST_F(SchedulerTest, StepByStep) {
  int pid = sched.execute(std::string("(+ 1 2)"));
  int stepped = 0;
  while (sched.has_runnable()) {
    sched.step();
    ++stepped;
  }
  EXPECT_GT(stepped, 0);
  auto result = sched.get_result(pid);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(std::get<int64_t>(result->v), 3);
}

TEST_F(SchedulerTest, ProcessStatus) {
  int pid = sched.execute(std::string("(+ 1 2)"));
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->status, process_status::ready);

  sched.run();
  info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::terminated);
}

TEST_F(SchedulerTest, OnCompleteCallback) {
  value_t captured;
  execute_options opts;
  opts.on_complete = [&captured](value_t val) { captured = val; };
  sched.execute(std::string("99"), opts);
  sched.run();
  ASSERT_TRUE(std::holds_alternative<int64_t>(captured.v));
  EXPECT_EQ(std::get<int64_t>(captured.v), 99);
}

TEST_F(SchedulerTest, GetResultBeforeCompletion) {
  int pid = sched.execute(std::string("(+ 1 2)"));
  auto result = sched.get_result(pid);
  EXPECT_FALSE(result.has_value()); // Not done yet
}

TEST_F(SchedulerTest, GetResultNonexistentPid) {
  auto result = sched.get_result(999);
  EXPECT_FALSE(result.has_value());
}

TEST_F(SchedulerTest, GetProcessInfoNonexistent) {
  auto info = sched.get_process_info(999);
  EXPECT_FALSE(info.has_value());
}

// ===========================================================================
// SchedulerTest — Scheduling policies
// ===========================================================================

TEST_F(SchedulerTest, RoundRobinInterleaving) {
  // Two processes should be interleaved
  int p1 = sched.execute(std::string("(begin 1 2 3)"));
  int p2 = sched.execute(std::string("(begin 4 5 6)"));
  auto results = sched.run();
  EXPECT_EQ(std::get<int64_t>(results[p1].v), 3);
  EXPECT_EQ(std::get<int64_t>(results[p2].v), 6);
}

TEST(SchedulerPolicyTest, PrioritySelectsHighest) {
  scheduler sched(scheduling_policy::priority);
  execute_options low_opts;
  low_opts.priority = 10;
  low_opts.name = "low";
  execute_options high_opts;
  high_opts.priority = -10;
  high_opts.name = "high";
  int p_low = sched.execute(std::string("(begin 1 2 3)"), low_opts);
  int p_high = sched.execute(std::string("(begin 4 5 6)"), high_opts);
  auto results = sched.run();
  EXPECT_EQ(std::get<int64_t>(results[p_low].v), 3);
  EXPECT_EQ(std::get<int64_t>(results[p_high].v), 6);
}

TEST(SchedulerPolicyTest, PriorityRRPolicy) {
  scheduler sched(scheduling_policy::priority_rr);
  execute_options opts;
  opts.priority = 0;
  int p1 = sched.execute(std::string("(+ 1 2)"), opts);
  int p2 = sched.execute(std::string("(+ 3 4)"), opts);
  auto results = sched.run();
  EXPECT_EQ(std::get<int64_t>(results[p1].v), 3);
  EXPECT_EQ(std::get<int64_t>(results[p2].v), 7);
}

// ===========================================================================
// SchedulerTest — Process control
// ===========================================================================

TEST_F(SchedulerTest, PauseAndResume) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));

  // Step a bit
  sched.step();
  sched.step();

  // Pause
  EXPECT_TRUE(sched.pause(pid));
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::paused);

  // Step should do nothing while paused
  EXPECT_EQ(sched.step(), 0);

  // Resume
  EXPECT_TRUE(sched.resume(pid));
  info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::ready);

  // Complete
  auto results = sched.run();
  EXPECT_TRUE(results.count(pid));
}

TEST_F(SchedulerTest, PauseNonexistent) { EXPECT_FALSE(sched.pause(999)); }

TEST_F(SchedulerTest, ResumeNonPaused) {
  int pid = sched.execute(std::string("42"));
  EXPECT_FALSE(sched.resume(pid));
}

TEST_F(SchedulerTest, SleepAndWake) {
  // Sleep for a very short duration so the test completes quickly.
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));

  // Step once to get the process running.
  sched.step();

  // Put the process to sleep for 10 ms.
  EXPECT_TRUE(sched.sleep(pid, 0.01));
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::waiting);

  // Stepping should not run the sleeping process.
  EXPECT_EQ(sched.step(), 0);

  // But has_runnable should still return true (sleeping counts).
  EXPECT_TRUE(sched.has_runnable());

  // Wait for the sleep to expire, then it should wake up.
  std::this_thread::sleep_for(std::chrono::milliseconds(20));
  auto results = sched.run();
  EXPECT_TRUE(results.count(pid));
}

TEST_F(SchedulerTest, SleepNonexistent) { EXPECT_FALSE(sched.sleep(999, 1.0)); }

TEST_F(SchedulerTest, ReceiveMessageSuspendsProcess) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));
  sched.step();
  EXPECT_TRUE(sched.receive_message(pid, "test.path"));
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->status, process_status::waiting);
}

TEST_F(SchedulerTest, ReceiveMessageNonexistent) {
  EXPECT_FALSE(sched.receive_message(999, "test.path"));
}

TEST_F(SchedulerTest, DeliverToReceiversWakesProcess) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));
  sched.step();
  sched.receive_message(pid, "test.inbox");
  auto msg = make_dict({{"payload", value_t(std::string("hello"))}});
  int woken = sched.deliver_to_receivers("test.inbox", msg);
  EXPECT_EQ(woken, 1);
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->status, process_status::ready);
}

TEST_F(SchedulerTest, DeliverToReceiversNoMatch) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));
  sched.step();
  sched.receive_message(pid, "test.inbox");
  auto msg = make_dict({{"payload", value_t(std::string("hello"))}});
  int woken = sched.deliver_to_receivers("other.path", msg);
  EXPECT_EQ(woken, 0);
  // Process should still be waiting
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::waiting);
}

TEST_F(SchedulerTest, HasRunnableCountsMessageWaiting) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));
  sched.step();
  sched.receive_message(pid, "test.inbox");
  // Only waiting process, but has recv_path → still considered runnable
  EXPECT_TRUE(sched.has_runnable());
}

// --- Message queue tests ---

TEST_F(SchedulerTest, DeliverQueuesWhenNoReceiver) {
  // No processes waiting → message goes to pending queue
  auto msg = make_dict({{"payload", value_t(std::string("queued"))}});
  int woken = sched.deliver_to_receivers("q.path", msg);
  EXPECT_EQ(woken, 0);
  EXPECT_EQ(sched.pending_message_count("q.path"), 1u);
  EXPECT_EQ(sched.total_pending_messages(), 1u);
}

TEST_F(SchedulerTest, PopPendingMessageDrainsQueue) {
  auto msg1 = make_dict({{"n", value_t(int64_t(1))}});
  auto msg2 = make_dict({{"n", value_t(int64_t(2))}});
  sched.deliver_to_receivers("q", msg1);
  sched.deliver_to_receivers("q", msg2);
  EXPECT_EQ(sched.pending_message_count("q"), 2u);

  auto m1 = sched.pop_pending_message("q");
  ASSERT_TRUE(m1.has_value());
  EXPECT_EQ(sched.pending_message_count("q"), 1u);

  auto m2 = sched.pop_pending_message("q");
  ASSERT_TRUE(m2.has_value());
  EXPECT_EQ(sched.pending_message_count("q"), 0u);

  auto m3 = sched.pop_pending_message("q");
  EXPECT_FALSE(m3.has_value());
}

TEST_F(SchedulerTest, PopPendingMessageFIFOOrder) {
  for (int i = 0; i < 5; ++i)
    sched.deliver_to_receivers("fifo", make_dict({{"i", value_t(int64_t(i))}}));
  EXPECT_EQ(sched.pending_message_count("fifo"), 5u);

  for (int i = 0; i < 5; ++i) {
    auto m = sched.pop_pending_message("fifo");
    ASSERT_TRUE(m.has_value());
    auto *dp = std::get_if<dict_ptr>(&m->v);
    ASSERT_NE(dp, nullptr);
    // dict is vector<pair<string,value_t>>; find "i" key
    int64_t val = -1;
    for (auto &[k, v] : **dp) {
      if (k == "i") {
        val = std::get<int64_t>(v.v);
        break;
      }
    }
    EXPECT_EQ(val, i);
  }
}

TEST_F(SchedulerTest, DeliverPrefersLiveReceiverOverQueue) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));
  sched.step();
  sched.receive_message(pid, "live");
  auto msg = make_dict({{"x", value_t(int64_t(42))}});
  int woken = sched.deliver_to_receivers("live", msg);
  EXPECT_EQ(woken, 1);
  // Message went to receiver, not to queue
  EXPECT_EQ(sched.pending_message_count("live"), 0u);
}

TEST_F(SchedulerTest, PendingQueueBounded) {
  sched.max_pending_messages = 3;
  for (int i = 0; i < 10; ++i)
    sched.deliver_to_receivers("bounded", make_dict({{"i", value_t(int64_t(i))}}));
  EXPECT_EQ(sched.pending_message_count("bounded"), 3u);
  // First 3 messages are preserved (FIFO)
  for (int i = 0; i < 3; ++i) {
    auto m = sched.pop_pending_message("bounded");
    ASSERT_TRUE(m.has_value());
    auto *dp = std::get_if<dict_ptr>(&m->v);
    ASSERT_NE(dp, nullptr);
    int64_t val = -1;
    for (auto &[k, v] : **dp) {
      if (k == "i") {
        val = std::get<int64_t>(v.v);
        break;
      }
    }
    EXPECT_EQ(val, i);
  }
}

TEST_F(SchedulerTest, PendingQueueMultiplePaths) {
  sched.deliver_to_receivers("a", make_dict({{"path", value_t(std::string("a"))}}));
  sched.deliver_to_receivers("b", make_dict({{"path", value_t(std::string("b"))}}));
  sched.deliver_to_receivers("a", make_dict({{"path", value_t(std::string("a2"))}}));
  EXPECT_EQ(sched.pending_message_count("a"), 2u);
  EXPECT_EQ(sched.pending_message_count("b"), 1u);
  EXPECT_EQ(sched.total_pending_messages(), 3u);
}

TEST_F(SchedulerTest, PopPendingEmptyPath) {
  auto m = sched.pop_pending_message("nonexistent");
  EXPECT_FALSE(m.has_value());
  EXPECT_EQ(sched.pending_message_count("nonexistent"), 0u);
}

TEST_F(SchedulerTest, KillProcess) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));
  sched.step();
  EXPECT_TRUE(sched.kill(pid));
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::killed);
  ASSERT_TRUE(info.has_value());
}

TEST_F(SchedulerTest, KillAlreadyTerminated) {
  int pid = sched.execute(std::string("42"));
  sched.run();
  EXPECT_FALSE(sched.kill(pid)); // Already terminated
}

TEST_F(SchedulerTest, KillNonexistent) { EXPECT_FALSE(sched.kill(999)); }

// ===========================================================================
// SchedulerTest — Resource limits
// ===========================================================================

TEST_F(SchedulerTest, MaxStepsLimit) {
  execute_options opts;
  opts.max_steps = 5;
  int pid = sched.execute(std::string("(begin 1 2 3 4 5 6 7 8 9 10)"), opts);
  sched.run();
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->status, process_status::killed);
}

TEST_F(SchedulerTest, MaxStepsLimitError) {
  execute_options opts;
  opts.max_steps = 3;
  int pid = sched.execute(std::string("(begin 1 2 3 4 5 6 7 8 9 10)"), opts);
  sched.run();
  auto it = sched.list_processes();
  auto proc_it =
      std::find_if(it.begin(), it.end(), [pid](const process_info &pi) { return pi.pid == pid; });
  ASSERT_NE(proc_it, it.end());
  EXPECT_EQ(proc_it->status, process_status::killed);
}

TEST_F(SchedulerTest, MaxStepsZeroIsUnlimited) {
  execute_options opts;
  opts.max_steps = 0; // Unlimited
  int pid = sched.execute(std::string("(+ 1 2)"), opts);
  auto results = sched.run();
  EXPECT_TRUE(results.count(pid));
  EXPECT_EQ(std::get<int64_t>(results[pid].v), 3);
}

TEST_F(SchedulerTest, SetMaxStepsRuntime) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5 6 7 8 9 10)"));
  sched.set_max_steps(pid, 3);
  sched.run();
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::killed);
}

TEST_F(SchedulerTest, SetMaxTimeRuntime) {
  int pid = sched.execute(std::string("(+ 1 2)"));
  EXPECT_TRUE(sched.set_max_time(pid, 10.0));
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info.has_value());
}

TEST_F(SchedulerTest, SetMaxMemoryRuntime) {
  int pid = sched.execute(std::string("(+ 1 2)"));
  EXPECT_TRUE(sched.set_max_memory(pid, 1024));
}

TEST_F(SchedulerTest, SetMaxMessagesRuntime) {
  int pid = sched.execute(std::string("(+ 1 2)"));
  EXPECT_TRUE(sched.set_max_messages(pid, 100));
}

TEST_F(SchedulerTest, SetPriorityRuntime) {
  int pid = sched.execute(std::string("(+ 1 2)"));
  EXPECT_TRUE(sched.set_priority(pid, -5));
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->priority, -5);
}

TEST_F(SchedulerTest, SetLimitsNonexistentPid) {
  EXPECT_FALSE(sched.set_max_steps(999, 10));
  EXPECT_FALSE(sched.set_max_time(999, 10.0));
  EXPECT_FALSE(sched.set_max_memory(999, 1024));
  EXPECT_FALSE(sched.set_max_messages(999, 100));
  EXPECT_FALSE(sched.set_priority(999, 0));
}

// ===========================================================================
// SchedulerTest — Global run limits
// ===========================================================================

TEST_F(SchedulerTest, RunWithGlobalMaxSteps) {
  sched.execute(std::string("(begin 1 2 3 4 5 6 7 8 9 10)"));
  auto results = sched.run(3); // Max 3 global steps
  // Process should still be running (not all steps used)
  EXPECT_TRUE(sched.has_runnable());
}

TEST_F(SchedulerTest, StopRunLoop) {
  sched.execute(std::string("(begin 1 2 3 4 5 6 7 8 9 10)"));
  // We can't really test stop() in single-threaded context easily,
  // but we can verify the flag behavior
  sched.stop();
  auto results = sched.run();
  // Should return quickly because stop was requested
}

// A run that a step's exception ends (an on_complete that throws, which propagates from run()) is
// over: is_running() reads false after it, on both schedulers (td B17: the flag is released on
// every exit). Before S0.6 it stayed true.
TEST(SchedulerRunFlags, ARunEndedByAnExceptionIsNoLongerRunning) {
  execute_options opts;
  opts.on_complete = [](value_t) { throw std::runtime_error("on_complete"); };
  scheduler sync;
  sync.execute(std::string("(+ 1 2)"), opts);
  EXPECT_FALSE(sync.is_running());
  EXPECT_THROW(sync.run(), std::runtime_error);
  EXPECT_FALSE(sync.is_running());
  async_scheduler async;
  async.execute(std::string("(+ 1 2)"), opts);
  EXPECT_THROW(async.sync_run(), std::runtime_error);
  EXPECT_FALSE(async.is_running());
}

// ===========================================================================
// SchedulerTest — Signal handling
// ===========================================================================

TEST_F(SchedulerTest, SignalDelivery) {
  // Register a signal handler that sets a variable
  execute_options opts;
  opts.signal_handlers["SIGUSR1"] = make_list({value_t{symbol{"begin"}}, value_t{int64_t(42)}});
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"), opts);

  // Step a couple times to get it going
  sched.step();

  // Send signal
  EXPECT_TRUE(sched.send_signal(pid, "SIGUSR1"));

  // Run to completion
  sched.run();
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::terminated);
}

TEST_F(SchedulerTest, SigkillImmediateTermination) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5 6 7 8 9 10)"));
  sched.step();
  EXPECT_TRUE(sched.send_signal(pid, "SIGKILL"));
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::killed);
}

TEST_F(SchedulerTest, SignalToNonexistentProcess) {
  EXPECT_FALSE(sched.send_signal(999, "SIGUSR1"));
}

TEST_F(SchedulerTest, SignalToTerminatedProcess) {
  int pid = sched.execute(std::string("42"));
  sched.run();
  EXPECT_FALSE(sched.send_signal(pid, "SIGUSR1"));
}

TEST_F(SchedulerTest, UnhandledSignalIsIgnored) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));
  sched.step();
  // Send signal with no registered handler
  EXPECT_TRUE(sched.send_signal(pid, "SIGUSR1"));
  auto results = sched.run();
  // Process should still complete normally
  EXPECT_TRUE(results.count(pid));
}

// ===========================================================================
// SchedulerTest — Forking
// ===========================================================================

TEST_F(SchedulerTest, ForkCreatesChild) {
  int parent_pid = sched.execute(std::string("(begin 1 2 3)"));
  sched.step();
  int child_pid = sched.fork(parent_pid);
  EXPECT_GT(child_pid, 0);
  EXPECT_NE(child_pid, parent_pid);

  auto child_info = sched.get_process_info(child_pid);
  ASSERT_TRUE(child_info.has_value());
  EXPECT_EQ(child_info->parent_pid, parent_pid);
  EXPECT_EQ(child_info->status, process_status::ready);
}

TEST_F(SchedulerTest, ForkInheritsProperties) {
  execute_options opts;
  opts.priority = -5;
  opts.uid = "user1";
  opts.gid = "group1";
  opts.max_steps = 100;
  opts.max_time = 60.0;
  int parent = sched.execute(std::string("(begin 1 2 3)"), opts);
  sched.step();
  int child = sched.fork(parent);

  auto info = sched.get_process_info(child);
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->priority, -5);
  EXPECT_EQ(info->uid, "user1");
  EXPECT_EQ(info->gid, "group1");
}

TEST_F(SchedulerTest, ForkNonexistentFails) { EXPECT_EQ(sched.fork(999), -1); }

TEST_F(SchedulerTest, ForkTerminatedFails) {
  int pid = sched.execute(std::string("42"));
  sched.run();
  EXPECT_EQ(sched.fork(pid), -1);
}

TEST_F(SchedulerTest, ForkBothComplete) {
  int parent = sched.execute(std::string("(+ 1 2)"));
  sched.step();
  int child = sched.fork(parent);
  EXPECT_GT(child, 0);

  // Both should eventually complete
  sched.run();
  // At least one should be terminated
  auto parent_info = sched.get_process_info(parent);
  auto child_info = sched.get_process_info(child);
  EXPECT_TRUE(parent_info->status == process_status::terminated ||
              parent_info->status == process_status::killed);
  EXPECT_TRUE(child_info->status == process_status::terminated ||
              child_info->status == process_status::killed);
}

// ===========================================================================
// SchedulerTest — Stats and listing
// ===========================================================================

TEST_F(SchedulerTest, ListProcesses) {
  sched.execute(std::string("1"));
  sched.execute(std::string("2"));
  sched.execute(std::string("3"));
  auto procs = sched.list_processes();
  EXPECT_EQ(procs.size(), 3u);
  // Should be sorted by PID
  EXPECT_LT(procs[0].pid, procs[1].pid);
  EXPECT_LT(procs[1].pid, procs[2].pid);
}

TEST_F(SchedulerTest, GetStats) {
  sched.execute(std::string("1"));
  sched.execute(std::string("2"));
  auto stats = sched.get_stats();
  EXPECT_EQ(stats.total_processes, 2);
  EXPECT_EQ(stats.ready, 2);
  EXPECT_EQ(stats.terminated, 0);

  sched.run();
  stats = sched.get_stats();
  EXPECT_EQ(stats.terminated, 2);
  EXPECT_GT(stats.total_steps, 0u);
}

TEST_F(SchedulerTest, GetResults) {
  int p1 = sched.execute(std::string("10"));
  int p2 = sched.execute(std::string("20"));
  sched.run();
  auto results = sched.get_results();
  EXPECT_EQ(results.size(), 2u);
  EXPECT_EQ(std::get<int64_t>(results[p1].v), 10);
  EXPECT_EQ(std::get<int64_t>(results[p2].v), 20);
}

TEST_F(SchedulerTest, HasRunnable) {
  EXPECT_FALSE(sched.has_runnable());
  sched.execute(std::string("42"));
  EXPECT_TRUE(sched.has_runnable());
  sched.run();
  EXPECT_FALSE(sched.has_runnable());
}

TEST_F(SchedulerTest, ProcessCount) {
  EXPECT_EQ(sched.process_count(), 0);
  sched.execute(std::string("1"));
  sched.execute(std::string("2"));
  EXPECT_EQ(sched.process_count(), 2);
}

TEST_F(SchedulerTest, PolicyAccessor) {
  EXPECT_EQ(sched.policy(), scheduling_policy::round_robin);
  scheduler sched2(scheduling_policy::priority);
  EXPECT_EQ(sched2.policy(), scheduling_policy::priority);
}

// ===========================================================================
// SchedulerTest — Complex programs
// ===========================================================================

TEST_F(SchedulerTest, TwoProcessesFibonacci) {
  int p1 = sched.execute(std::string(R"(
        (begin
          (defun fib (n)
            (if (<= n 1) n
              (+ (fib (- n 1)) (fib (- n 2)))))
          (fib 8))
    )"));
  int p2 = sched.execute(std::string(R"(
        (begin
          (defun fact (n)
            (if (<= n 1) 1
              (* n (fact (- n 1)))))
          (fact 6))
    )"));
  auto results = sched.run();
  EXPECT_EQ(std::get<int64_t>(results[p1].v), 21);
  EXPECT_EQ(std::get<int64_t>(results[p2].v), 720);
}

TEST_F(SchedulerTest, LoopProcess) {
  int pid = sched.execute(std::string(R"(
        (begin
          (let ((sum 0))
            (for i (list 1 2 3 4 5)
              (set sum (+ sum i)))
            sum))
    )"));
  auto results = sched.run();
  EXPECT_EQ(std::get<int64_t>(results[pid].v), 15);
}

TEST_F(SchedulerTest, WhileLoopProcess) {
  int pid = sched.execute(std::string(R"(
        (begin
          (let ((i 0) (sum 0))
            (while (< i 10)
              (begin
                (set sum (+ sum i))
                (set i (+ i 1))))
            sum))
    )"));
  auto results = sched.run();
  EXPECT_EQ(std::get<int64_t>(results[pid].v), 45);
}

TEST_F(SchedulerTest, LambdaProcess) {
  int pid = sched.execute(std::string(R"(
        (begin
          (let ((double (lambda (x) (* x 2))))
            (double 21)))
    )"));
  auto results = sched.run();
  EXPECT_EQ(std::get<int64_t>(results[pid].v), 42);
}

TEST_F(SchedulerTest, StringOpsProcess) {
  int pid = sched.execute(std::string(R"(
        (str-concat "hello" " " "world")
    )"));
  auto results = sched.run();
  EXPECT_EQ(std::get<std::string>(results[pid].v), "hello world");
}

// ===========================================================================
// SchedulerTest — Multiple concurrent processes with varying complexity
// ===========================================================================

TEST_F(SchedulerTest, ManyProcessesConcurrent) {
  std::vector<int> pids;
  for (int i = 0; i < 10; ++i) {
    pids.push_back(sched.execute("(+ " + std::to_string(i) + " 1)"));
  }
  auto results = sched.run();
  EXPECT_EQ(results.size(), 10u);
  for (int i = 0; i < 10; ++i) {
    EXPECT_EQ(std::get<int64_t>(results[pids[i]].v), i + 1);
  }
}

TEST_F(SchedulerTest, ExecuteExpression) {
  auto expr = make_list({value_t{symbol{"+"}}, value_t{int64_t(10)}, value_t{int64_t(20)}});
  int pid = sched.execute(expr);
  auto results = sched.run();
  EXPECT_EQ(std::get<int64_t>(results[pid].v), 30);
}

// ===========================================================================
// SchedulerTest — Elapsed time
// ===========================================================================

TEST_F(SchedulerTest, ProcessInfoHasElapsedTime) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));
  sched.run();
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info.has_value());
  EXPECT_GE(info->elapsed_time, 0.0);
}

TEST_F(SchedulerTest, ProcessInfoStepCount) {
  int pid = sched.execute(std::string("(+ 1 2)"));
  sched.run();
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info.has_value());
  EXPECT_GT(info->step_count, 0u);
}

// ===========================================================================
// AsyncSchedulerTest
// ===========================================================================

class AsyncSchedulerTest : public ::testing::Test {
protected:
  async_scheduler sched{scheduling_policy::round_robin};
};

TEST_F(AsyncSchedulerTest, SingleProcessSimple) {
  int pid = sched.execute(std::string("42"));
  auto results = sched.sync_run();
  ASSERT_TRUE(results.count(pid));
  EXPECT_EQ(std::get<int64_t>(results[pid].v), 42);
}

TEST_F(AsyncSchedulerTest, MultipleProcesses) {
  int p1 = sched.execute(std::string("(+ 1 2)"));
  int p2 = sched.execute(std::string("(* 3 4)"));
  auto results = sched.sync_run();
  EXPECT_EQ(std::get<int64_t>(results[p1].v), 3);
  EXPECT_EQ(std::get<int64_t>(results[p2].v), 12);
}

TEST_F(AsyncSchedulerTest, StepByStep) {
  int pid = sched.execute(std::string("(+ 1 2)"));
  while (sched.has_runnable()) {
    sched.sync_step();
  }
  auto result = sched.get_result(pid);
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(std::get<int64_t>(result->v), 3);
}

TEST_F(AsyncSchedulerTest, PauseResume) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));
  sched.sync_step();
  EXPECT_TRUE(sched.pause(pid));
  EXPECT_EQ(sched.sync_step(), 0);
  EXPECT_TRUE(sched.resume(pid));
  sched.sync_run();
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::terminated);
}

TEST_F(AsyncSchedulerTest, KillProcess) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));
  sched.sync_step();
  EXPECT_TRUE(sched.kill(pid));
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::killed);
}

TEST_F(AsyncSchedulerTest, MaxStepsLimit) {
  execute_options opts;
  opts.max_steps = 3;
  int pid = sched.execute(std::string("(begin 1 2 3 4 5 6 7 8 9 10)"), opts);
  sched.sync_run();
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::killed);
}

TEST_F(AsyncSchedulerTest, FibonacciProcess) {
  int pid = sched.execute(std::string(R"(
        (begin
          (defun fib (n)
            (if (<= n 1) n
              (+ (fib (- n 1)) (fib (- n 2)))))
          (fib 8))
    )"));
  auto results = sched.sync_run();
  EXPECT_EQ(std::get<int64_t>(results[pid].v), 21);
}

TEST_F(AsyncSchedulerTest, SignalDelivery) {
  execute_options opts;
  opts.signal_handlers["SIGUSR1"] = make_list({value_t{symbol{"begin"}}, value_t{int64_t(42)}});
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"), opts);
  sched.sync_step();
  EXPECT_TRUE(sched.send_signal(pid, "SIGUSR1"));
  sched.sync_run();
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::terminated);
}

TEST_F(AsyncSchedulerTest, SigkillImmediate) {
  int pid = sched.execute(std::string("(begin 1 2 3 4 5)"));
  sched.sync_step();
  EXPECT_TRUE(sched.send_signal(pid, "SIGKILL"));
  auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::killed);
}

TEST_F(AsyncSchedulerTest, ForkProcess) {
  int parent = sched.execute(std::string("(begin 1 2 3)"));
  sched.sync_step();
  int child = sched.fork(parent);
  EXPECT_GT(child, 0);

  auto child_info = sched.get_process_info(child);
  ASSERT_TRUE(child_info.has_value());
  EXPECT_EQ(child_info->parent_pid, parent);
}

TEST_F(AsyncSchedulerTest, GetStats) {
  sched.execute(std::string("1"));
  sched.execute(std::string("2"));
  auto stats = sched.get_stats();
  EXPECT_EQ(stats.total_processes, 2);
  sched.sync_run();
  stats = sched.get_stats();
  EXPECT_EQ(stats.terminated, 2);
}

TEST_F(AsyncSchedulerTest, ListProcesses) {
  sched.execute(std::string("1"));
  sched.execute(std::string("2"));
  auto procs = sched.list_processes();
  EXPECT_EQ(procs.size(), 2u);
}

TEST_F(AsyncSchedulerTest, RunWithMaxSteps) {
  sched.execute(std::string("(begin 1 2 3 4 5 6 7 8 9 10)"));
  sched.sync_run(3); // Max 3 global steps
  EXPECT_TRUE(sched.has_runnable());
}

TEST_F(AsyncSchedulerTest, CoroutineStep) {
  int pid = sched.execute(std::string("(+ 1 2)"));
  // Use coroutine step directly
  auto t = sched.step();
  int stepped = t.sync_wait();
  EXPECT_EQ(stepped, 1);
}

TEST_F(AsyncSchedulerTest, CoroutineRun) {
  int pid = sched.execute(std::string("42"));
  auto t = sched.run();
  auto results = t.sync_wait();
  ASSERT_TRUE(results.count(pid));
  EXPECT_EQ(std::get<int64_t>(results[pid].v), 42);
}

TEST_F(AsyncSchedulerTest, PriorityPolicy) {
  async_scheduler sched2(scheduling_policy::priority);
  execute_options low_opts;
  low_opts.priority = 10;
  execute_options high_opts;
  high_opts.priority = -10;
  int p_low = sched2.execute(std::string("(+ 1 2)"), low_opts);
  int p_high = sched2.execute(std::string("(+ 3 4)"), high_opts);
  auto results = sched2.sync_run();
  EXPECT_EQ(std::get<int64_t>(results[p_low].v), 3);
  EXPECT_EQ(std::get<int64_t>(results[p_high].v), 7);
}

TEST_F(AsyncSchedulerTest, PolicyAccessor) {
  EXPECT_EQ(sched.policy(), scheduling_policy::round_robin);
}

TEST_F(AsyncSchedulerTest, TenProcessesConcurrent) {
  std::vector<int> pids;
  for (int i = 0; i < 10; ++i) {
    pids.push_back(sched.execute("(+ " + std::to_string(i) + " 100)"));
  }
  auto results = sched.sync_run();
  for (int i = 0; i < 10; ++i) {
    EXPECT_EQ(std::get<int64_t>(results[pids[i]].v), i + 100);
  }
}

// ===========================================================================
// Stage 1: a group's base env, pids from a source, the pump owner, and the registry and stream a
// scheduler binds (docs/STATE_EXEC_THREADED.md 4.1, 4.2, 4.5, 4.7, 4.10; S1.md S1.1, S1.3, S1.4)
// ===========================================================================

// S1.3: a scheduler over a frozen base (the shared builtins) runs env-less processes with the
// base's natives in reach, and their sets, of a new name or of a name the base binds, stay in the
// scheduler's scopes: the base is never written, and another scheduler over it sees neither.
TEST(AsyncSchedulerBase, AnUnboundSetLandsInTheSchedulersScopeNotTheBase) {
  environment_ptr base = builtins::make_default_environment();
  builtins::register_fn(base, "from-base",
                        [](std::span<const value_t>) { return value_t(int64_t{7}); });
  base->frozen = true;
  async_scheduler a(scheduling_policy::round_robin, base);
  async_scheduler b(scheduling_policy::round_robin, base);
  const int set = a.execute(std::string("(begin (set zz (from-base)) zz)"));
  const int shadow = a.execute(std::string("(begin (set from-base 3) from-base)"));
  a.sync_run();
  ASSERT_TRUE(a.get_result(set).has_value()) << a.get_exit_error(set).value_or("");
  EXPECT_EQ(std::get<int64_t>(a.get_result(set)->v), 7);
  ASSERT_TRUE(a.get_result(shadow).has_value()) << a.get_exit_error(shadow).value_or("");
  EXPECT_EQ(std::get<int64_t>(a.get_result(shadow)->v), 3);
  EXPECT_EQ(base->lookup("zz"), nullptr);
  ASSERT_NE(base->lookup("from-base"), nullptr);
  EXPECT_TRUE(std::holds_alternative<native_fn>(base->lookup("from-base")->v));
  const int unbound = b.execute(std::string("zz"));
  const int native = b.execute(std::string("(from-base)"));
  b.sync_run();
  EXPECT_EQ(b.get_process_info(unbound)->status, process_status::failed);
  ASSERT_TRUE(b.get_result(native).has_value()) << b.get_exit_error(native).value_or("");
  EXPECT_EQ(std::get<int64_t>(b.get_result(native)->v), 7);
}

// S1.4: schedulers sharing a pid source never repeat a pid: each draws the source's next one, for
// an execute, a fork and a restore alike, so one scheduler's pids increase. A source at or below
// a pid already issued is refused (process_table's insert rule), and the own counter, taken back,
// goes on above what the source issued.
TEST(AsyncSchedulerPids, ASourceGivesIncreasingPidsAndAStaleOneIsRefused) {
  auto source = std::make_shared<std::atomic<int>>(100);
  async_scheduler a, b;
  a.set_pid_source(source);
  b.set_pid_source(source);
  std::vector<int> pa, pb;
  for (int i = 0; i < 3; ++i) {
    pa.push_back(a.execute(std::string("(begin 1 2 3)")));
    pb.push_back(b.execute(std::string("(begin 1 2 3)")));
  }
  pa.push_back(a.fork(pa[0]));
  pa.push_back(a.restore(make_process()));
  EXPECT_EQ(pa, (std::vector<int>{100, 102, 104, 106, 107}));
  EXPECT_EQ(pb, (std::vector<int>{101, 103, 105}));
  EXPECT_EQ(source->load(), 108);

  async_scheduler c;
  for (int i = 0; i < 5; ++i)
    c.execute(std::string("1")); // pids 1..5
  EXPECT_THROW(c.set_pid_source(std::make_shared<std::atomic<int>>(5)), std::invalid_argument);
  EXPECT_EQ(c.execute(std::string("1")), 6); // the refused source was not taken
  EXPECT_NO_THROW(c.set_pid_source(std::make_shared<std::atomic<int>>(7)));
  EXPECT_EQ(c.execute(std::string("1")), 7);
  // A source set before issued pid 7: a new one must be above it too.
  EXPECT_THROW(c.set_pid_source(std::make_shared<std::atomic<int>>(7)), std::invalid_argument);
  a.set_pid_source(nullptr);
  EXPECT_EQ(a.execute(std::string("1")), 108);
}

// S1-Q4: the pump owner's rule, "no owner, or me", on both schedulers. A scope nests on its
// thread, another thread's scope is refused while one is held, and the owner is released when the
// outermost scope ends, after which another thread may take it.
template <class S> void the_pump_owner_rule(S &s) {
  using scope = typename S::pump_owner_scope;
  const auto elsewhere_seen_from_another_thread = [&s] {
    bool seen = false;
    std::thread([&] { seen = s.pumped_elsewhere(); }).join();
    return seen;
  };
  const auto another_thread_takes_it = [&s] {
    std::string refused;
    std::thread([&] {
      try {
        scope taken(s);
      } catch (const std::runtime_error &e) {
        refused = e.what();
      }
    }).join();
    return refused;
  };
  EXPECT_FALSE(s.pumped_elsewhere());
  EXPECT_FALSE(elsewhere_seen_from_another_thread());
  {
    scope outer(s);
    EXPECT_FALSE(s.pumped_elsewhere()); // mine
    EXPECT_TRUE(elsewhere_seen_from_another_thread());
    EXPECT_EQ(another_thread_takes_it(), kPumpedElsewhereError);
    {
      scope inner(s); // nests
      EXPECT_FALSE(s.pumped_elsewhere());
    }
    EXPECT_TRUE(elsewhere_seen_from_another_thread()); // the inner scope kept the outer's owner
    EXPECT_EQ(another_thread_takes_it(), kPumpedElsewhereError);
  }
  EXPECT_FALSE(elsewhere_seen_from_another_thread()); // released
  EXPECT_EQ(another_thread_takes_it(), "");
  // Held by another thread: this one is refused, and sees it pumped elsewhere.
  std::atomic<bool> held{false}, done{false};
  std::thread holder([&] {
    scope taken(s);
    held = true;
    while (!done)
      std::this_thread::yield();
  });
  while (!held)
    std::this_thread::yield();
  EXPECT_TRUE(s.pumped_elsewhere());
  EXPECT_THROW(scope mine(s), std::runtime_error);
  done = true;
  holder.join();
  EXPECT_FALSE(s.pumped_elsewhere());
  EXPECT_NO_THROW(scope mine(s));
}

TEST(SchedulerPumpOwner, NestsRefusesAnotherThreadAndReleases) {
  {
    SCOPED_TRACE("async_scheduler");
    async_scheduler s;
    the_pump_owner_rule(s);
  }
  {
    SCOPED_TRACE("scheduler");
    scheduler s;
    the_pump_owner_rule(s);
  }
}

namespace {
std::uint64_t id_of(cycle_registry &r) { return cycle_registry_id(r); }

// An env whose (bound-id) returns the id of the registry its call's context has.
environment_ptr bound_id_env() {
  environment_ptr env = builtins::make_default_environment();
  builtins::register_fn(env, "bound-id", [](call_args a) {
    return value_t(static_cast<int64_t>(cycle_registry_id(a.context())));
  });
  return env;
}

template <class S> int64_t result_of(const S &s, int pid) {
  const std::optional<value_t> r = s.get_result(pid);
  return r ? std::get<int64_t>(r->v) : -1;
}
} // namespace

// S1.1: a scheduler given a registry runs every step in a context with it, whoever drives it
// (sync_run, sync_run_steps, sync_step, the coroutine step and run); a bare scheduler has a
// registry of its own (its evaluator's). A run that leaves nothing runnable collects the registry
// when a collection is due (the idle collection).
TEST(AsyncSchedulerRegistry, EveryEntryRunsInTheSchedulersRegistry) {
  cycle_registry_ptr mine = make_cycle_registry();
  const std::uint64_t want = id_of(*mine);
  ASSERT_NE(want, 0u);
  async_scheduler s;
  s.set_cycle_registry(mine.get());
  EXPECT_EQ(s.registry(), mine.get());
  EXPECT_EQ(s.evaluation_context().registry, mine.get());
  execute_options opts;
  opts.env = bound_id_env();

  int pid = s.execute(std::string("(bound-id)"), opts);
  s.sync_run();
  EXPECT_EQ(result_of(s, pid), static_cast<int64_t>(want)) << "sync_run";
  pid = s.execute(std::string("(bound-id)"), opts);
  s.sync_run_steps();
  EXPECT_EQ(result_of(s, pid), static_cast<int64_t>(want)) << "sync_run_steps";
  pid = s.execute(std::string("(bound-id)"), opts);
  while (s.has_runnable())
    s.sync_step();
  EXPECT_EQ(result_of(s, pid), static_cast<int64_t>(want)) << "sync_step";
  pid = s.execute(std::string("(bound-id)"), opts);
  while (s.has_runnable())
    s.step().sync_wait();
  EXPECT_EQ(result_of(s, pid), static_cast<int64_t>(want)) << "step";
  pid = s.execute(std::string("(bound-id)"), opts);
  s.run().sync_wait();
  EXPECT_EQ(result_of(s, pid), static_cast<int64_t>(want)) << "run";
  // A bare scheduler has a registry of its own.
  async_scheduler bare;
  pid = bare.execute(std::string("(bound-id)"), opts);
  bare.sync_run();
  const int64_t bare_id = result_of(bare, pid);
  EXPECT_NE(bare_id, 0);
  EXPECT_NE(bare_id, static_cast<int64_t>(want));
  EXPECT_EQ(bare_id, static_cast<int64_t>(cycle_registry_id(&bare.evaluation_context())));

  // The idle collection: enough tracked in `mine` for a collection to be due, and a run on a fresh
  // scheduler, too short for its every-64th-step check, which leaves nothing runnable, collects it.
  {
    exec_context ctx;
    ctx.registry = mine.get();
    std::vector<environment_ptr> scopes;
    for (int i = 0; i < 300; ++i) {
      scopes.push_back(environment::extend(nullptr));
      track_captured_env(&ctx, scopes.back());
    }
  }
  EXPECT_GE(tracked_objects(*mine), 300u);
  ASSERT_TRUE(cycle_collection_due(*mine));
  async_scheduler idle;
  idle.set_cycle_registry(mine.get());
  idle.execute(std::string("(+ 1 2)"));
  idle.sync_run();
  EXPECT_EQ(tracked_objects(*mine), 0u);
}

// S1.1 for the sync scheduler (the init lane's): run, run_steps and step run in its registry.
TEST(SchedulerRegistry, RunAndStepRunInTheSchedulersRegistry) {
  cycle_registry_ptr mine = make_cycle_registry();
  const std::uint64_t want = id_of(*mine);
  ASSERT_NE(want, 0u);
  scheduler s;
  s.set_cycle_registry(mine.get());
  execute_options opts;
  opts.env = bound_id_env();
  int pid = s.execute(std::string("(bound-id)"), opts);
  s.run();
  EXPECT_EQ(result_of(s, pid), static_cast<int64_t>(want)) << "run";
  pid = s.execute(std::string("(bound-id)"), opts);
  s.run_steps();
  EXPECT_EQ(result_of(s, pid), static_cast<int64_t>(want)) << "run_steps";
  pid = s.execute(std::string("(bound-id)"), opts);
  while (s.has_runnable())
    s.step();
  EXPECT_EQ(result_of(s, pid), static_cast<int64_t>(want)) << "step";
}

// S1.1, the stream half: each scheduler draws math.random from the stream it was given, so two
// schedulers given equally seeded streams draw the same numbers, however they interleave.
TEST(AsyncSchedulerRegistry, EachSchedulerDrawsFromItsOwnStream) {
  environment_ptr env = builtins::make_default_environment();
  stdlib_registry modules;
  modules.import_module("math", env);
  // A call in a context with `s` (null: none, so the registry's own stream).
  const auto draw = [&](random_stream *s) {
    exec_context ctx;
    ctx.random = s;
    const value_t *fn = env->lookup("math.random");
    return std::get<double>(
        std::get<native_fn>(fn->v)(call_args(std::span<const value_t>(), &ctx)).v);
  };
  random_stream p1, p2;
  p1.seed = p2.seed = 7;
  const double first = draw(&p1);
  EXPECT_EQ(draw(&p2), first);
  random_stream sa, sb;
  sa.seed = sb.seed = 7;
  async_scheduler a, b;
  a.set_random_stream(&sa);
  b.set_random_stream(&sb);
  execute_options opts;
  opts.env = env;
  std::vector<double> da, db;
  for (int i = 0; i < 4; ++i) {
    const int pa = a.execute(std::string("(math.random)"), opts);
    const int pb = b.execute(std::string("(math.random)"), opts);
    a.sync_run();
    draw(nullptr); // the registry's own stream moves on between them
    b.sync_run();
    da.push_back(std::get<double>(a.get_result(pa)->v));
    db.push_back(std::get<double>(b.get_result(pb)->v));
  }
  EXPECT_EQ(da, db);
  EXPECT_EQ(da[0], first);
}

// ===========================================================================
// Cross-scheduler consistency
// ===========================================================================

class CrossSchedulerTest : public ::testing::Test {};

TEST_F(CrossSchedulerTest, SyncVsAsyncSameResults) {
  const std::string script = R"(
        (begin
          (defun fib (n)
            (if (<= n 1) n
              (+ (fib (- n 1)) (fib (- n 2)))))
          (fib 8))
    )";

  scheduler sync_sched;
  int sync_pid = sync_sched.execute(std::string(script));
  auto sync_results = sync_sched.run();

  async_scheduler async_sched;
  int async_pid = async_sched.execute(std::string(script));
  auto async_results = async_sched.sync_run();

  EXPECT_EQ(std::get<int64_t>(sync_results[sync_pid].v),
            std::get<int64_t>(async_results[async_pid].v));
  EXPECT_EQ(std::get<int64_t>(sync_results[sync_pid].v), 21);
}

TEST_F(CrossSchedulerTest, MultipleProgramsSameResults) {
  std::vector<std::string> scripts = {"(+ 1 2 3)", "(* 4 5)", "(if #t 42 99)",
                                      R"((let ((x 10)) (* x x)))", "(length \"hello\")"};

  scheduler sync_sched;
  async_scheduler async_sched;

  std::vector<int> sync_pids, async_pids;
  for (const auto &script : scripts) {
    sync_pids.push_back(sync_sched.execute(std::string(script)));
    async_pids.push_back(async_sched.execute(std::string(script)));
  }

  auto sync_results = sync_sched.run();
  auto async_results = async_sched.sync_run();

  for (size_t i = 0; i < scripts.size(); ++i) {
    auto &sv = sync_results[sync_pids[i]];
    auto &av = async_results[async_pids[i]];
    EXPECT_TRUE(values_equal(sv, av)) << "Mismatch on script: " << scripts[i];
  }
}

// ===========================================================================
// A time budget cut inside one step: an unsliced job, a generator body or a stdlib call polls
// the step's deadline and throws evaluation_timeout, reported as the process's time limit.
// ===========================================================================

// A generator whose body never yields: (next g) loops inside one step until a deadline cuts it.
constexpr const char *kNeverYields = "(next (generator (lambda () (while t 1))))";

TEST(StepDeadlineTest, ACheckThrowsEvaluationTimeoutNamingTheCall) {
  exec_context ctx;
  EXPECT_NO_THROW(eval_deadline_check(&ctx, "collections.range"));    // no deadline armed
  EXPECT_NO_THROW(eval_deadline_check(nullptr, "collections.range")); // no context
  eval_deadline_guard spent(ctx, 0.0);
  EXPECT_TRUE(spent.expired());
  try {
    eval_deadline_check(&ctx, "collections.range");
    FAIL() << "no evaluation_timeout";
  } catch (const evaluation_timeout &e) {
    EXPECT_STREQ(e.what(), "collections.range: evaluation exceeded timeout");
  }
}

TEST(StepDeadlineTest, EveryEvaluatorCutsALoopInsideAStepAsATimeout) {
  // Each evaluator's timeout arms the deadline in its own context, which the generator's steps
  // run in, so the generator's own poll cuts the loop where the evaluator's between-steps check
  // cannot.
  const auto cut = [](auto &&evaluate) -> std::string {
    try {
      evaluate();
    } catch (const evaluation_timeout &e) {
      return e.what();
    }
    return "no evaluation_timeout";
  };
  auto env = builtins::make_default_environment();
  stackless_evaluator stackless(env);
  evaluator tree(env);
  async_evaluator async_tree(env);
  async_stackless_evaluator async_stackless(env);
  for (const std::string &what :
       {cut([&] { stackless.evaluate_script(kNeverYields, nullptr, 0.05); }),
        cut([&] { tree.evaluate_script(kNeverYields, nullptr, 0.05); }),
        cut([&] { async_tree.sync_evaluate_script(kNeverYields, nullptr, 0.05); }),
        cut([&] { async_stackless.sync_evaluate_script(kNeverYields, nullptr, 0.05); })})
    EXPECT_NE(what.find("evaluation exceeded timeout"), std::string::npos) << what;
}

TEST(StepDeadlineTest, TheSyncSchedulerKillsAProcessCutInsideAStep) {
  scheduler sched;
  execute_options opts;
  opts.max_time = 0.05;
  const int pid = sched.execute(std::string(kNeverYields), opts);
  EXPECT_NO_THROW(sched.run()); // was a runtime_error out of run()
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::killed);
}

TEST(StepDeadlineTest, TheSyncSchedulerLeavesADeadlineArmedOutsideItToItsCaller) {
  scheduler sched;
  const int pid = sched.execute(std::string(kNeverYields)); // no max_time of its own
  eval_deadline_guard outer(sched.evaluation_context(), 0.05);
  EXPECT_THROW(sched.run(), evaluation_timeout);
  EXPECT_NE(sched.get_process_info(pid)->status, process_status::killed);
}

TEST(StepDeadlineTest, TheAsyncSchedulerReportsATimeLimitWhereverItRanOut) {
  async_scheduler sched;
  execute_options in_step;
  in_step.max_time = 0.05;
  const int cut = sched.execute(std::string(kNeverYields), in_step);
  execute_options between_steps;
  between_steps.max_time = 0.05;
  const int looped = sched.execute(std::string("(while t 1)"), between_steps);
  execute_options per_step; // a resident: no total budget, a per-step cap
  per_step.max_step_time = 0.05;
  const int resident = sched.execute(std::string(kNeverYields), per_step);
  sched.sync_run();
  for (const int pid : {cut, looped, resident}) {
    EXPECT_EQ(sched.get_process_info(pid)->status, process_status::killed) << pid;
    EXPECT_EQ(sched.get_exit_error(pid).value_or(""), "time_limit_exceeded") << pid;
  }
  // Any other error is still reported by its message.
  const int failed = sched.execute(std::string("(/ 1 0)"));
  sched.sync_run();
  EXPECT_NE(sched.get_exit_error(failed).value_or(""), "time_limit_exceeded");
}

// ===========================================================================
// The run queue and the indexes (process_table): the pick order is the one the schedulers always
// had -- the runnable processes in pid order, indexed by rr_index (round_robin), the lowest pid
// of the best priority (priority), rr_index among the best priority's (priority_rr) -- and every
// index agrees with the processes' fields after every change.
// ===========================================================================

namespace {

// The pick the schedulers made before the run queue: scan, sort by pid, index.
struct reference_pick {
  scheduling_policy policy;
  int rr = 0;

  // `procs`: (pid, status, priority). Returns the pid picked, or -1.
  int pick(const std::vector<std::tuple<int, process_status, int>> &procs) {
    std::vector<std::pair<int, int>> runnable; // (pid, priority), pid order
    for (const auto &[pid, st, prio] : procs)
      if (st == process_status::ready || st == process_status::running)
        runnable.emplace_back(pid, prio);
    std::sort(runnable.begin(), runnable.end());
    if (runnable.empty())
      return -1;
    if (policy == scheduling_policy::round_robin) {
      rr = rr % static_cast<int>(runnable.size());
      const int pid = runnable[rr].first;
      rr = (rr + 1) % static_cast<int>(runnable.size());
      return pid;
    }
    int best = runnable[0].second;
    for (const auto &r : runnable)
      best = std::min(best, r.second);
    std::vector<int> same;
    for (const auto &r : runnable)
      if (r.second == best)
        same.push_back(r.first);
    if (policy == scheduling_policy::priority)
      return same.front();
    rr = rr % static_cast<int>(same.size());
    const int pid = same[rr];
    rr = (rr + 1) % static_cast<int>(same.size());
    return pid;
  }
};

const process_status kStatuses[] = {process_status::ready,  process_status::running,
                                    process_status::paused, process_status::waiting,
                                    process_status::killed, process_status::terminated,
                                    process_status::failed};

} // namespace

class ProcessTablePolicyTest : public ::testing::TestWithParam<scheduling_policy> {};

TEST_P(ProcessTablePolicyTest, PicksAsTheSortedScanDidAndKeepsItsIndexes) {
  const scheduling_policy policy = GetParam();
  detail::process_table table(policy != scheduling_policy::round_robin);
  reference_pick ref{policy};
  int rr = 0;
  std::mt19937 rng(1234);
  int next_pid = 1;
  const auto now = std::chrono::steady_clock::now();
  for (int op = 0; op < 20000; ++op) {
    const int kind = static_cast<int>(rng() % 100);
    std::vector<process *> live;
    for (const auto &[pid, pp] : table.all())
      live.push_back(pp.get());
    std::sort(live.begin(), live.end(),
              [](const process *a, const process *b) { return a->pid < b->pid; });
    if (kind < 15 || live.empty()) {
      auto p = make_process();
      p->pid = next_pid++;
      p->priority = static_cast<int>(rng() % 5) - 2;
      p->status = rng() % 4 == 0 ? process_status::paused : process_status::ready;
      table.insert(std::move(p));
    } else if (kind < 60) {
      process &p = *live[rng() % live.size()];
      if (is_finished(p.status)) {
        if (rng() % 2 == 0)
          ASSERT_TRUE(table.erase(p.pid));
        continue;
      }
      const process_status st = kStatuses[rng() % std::size(kStatuses)];
      if (p.status == process_status::waiting && !is_finished(st)) {
        p.wake_time.reset();
        p.recv_path.reset();
        p.recv_deadline.reset();
        p.awaiting_frame = false;
      }
      if (st == process_status::waiting) {
        // A sleep, a wait for a message (timed or not), or a frame wait.
        switch (rng() % 4) {
        case 0:
          p.wake_time = now + std::chrono::milliseconds(rng() % 1000);
          break;
        case 1:
          p.recv_path = "chan." + std::to_string(rng() % 4);
          break;
        case 2:
          p.recv_path = "chan." + std::to_string(rng() % 4);
          p.recv_deadline = now + std::chrono::milliseconds(rng() % 1000);
          break;
        default:
          p.awaiting_frame = true;
        }
      }
      if (rng() % 3 == 0) {
        p.watch_handlers[1] = {};
        table.update(p);
      }
      table.set_status(p, st);
    } else if (kind < 70) {
      process &p = *live[rng() % live.size()];
      p.priority = static_cast<int>(rng() % 5) - 2;
      table.update(p);
    } else if (kind < 75) {
      // Wake what is due by a time among the deadlines, or take a channel's waiters.
      if (rng() % 2 == 0) {
        table.wake_due(now + std::chrono::milliseconds(rng() % 1000));
      } else {
        std::vector<process *> out;
        table.take_receivers("chan." + std::to_string(rng() % 4), out);
        for (process *p : out) {
          p->recv_path.reset();
          p->recv_deadline.reset();
          table.set_status(*p, process_status::ready);
        }
      }
    } else {
      std::vector<std::tuple<int, process_status, int>> snap;
      for (const process *p : live)
        snap.emplace_back(p->pid, p->status, p->priority);
      const int want = ref.pick(snap);
      const process_ptr *got =
          policy == scheduling_policy::priority ? table.pick_first() : table.pick_round_robin(rr);
      ASSERT_EQ(got ? (*got)->pid : -1, want) << "op " << op;
      if (policy != scheduling_policy::priority)
        ASSERT_EQ(rr, ref.rr) << "op " << op;
    }
    ASSERT_TRUE(table.check()) << "op " << op;
  }
}

INSTANTIATE_TEST_SUITE_P(Policies, ProcessTablePolicyTest,
                         ::testing::Values(scheduling_policy::round_robin,
                                           scheduling_policy::priority,
                                           scheduling_policy::priority_rr));

TEST(ProcessTableTest, TimersWakeInDeadlineOrderAndStaleEntriesAreDropped) {
  detail::process_table table;
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 6; ++i) {
    auto p = make_process();
    p->pid = i + 1;
    p->status = process_status::waiting;
    p->wake_time = t0 + std::chrono::milliseconds(10 * (6 - i)); // the last pid wakes first
    table.insert(std::move(p));
  }
  EXPECT_EQ(table.sleeping_count(), 6u);
  EXPECT_EQ(table.timed_count(), 6u);
  // Re-sleep pid 6 later: its first entry goes stale.
  process &six = *table.find(6);
  six.wake_time = t0 + std::chrono::milliseconds(100);
  table.update(six);
  EXPECT_EQ(table.next_timer(), t0 + std::chrono::milliseconds(20)); // pid 5
  EXPECT_EQ(table.wake_due(t0 + std::chrono::milliseconds(35)), 2u); // pids 5 and 4
  EXPECT_EQ(table.find(5)->status, process_status::ready);
  EXPECT_EQ(table.find(4)->status, process_status::ready);
  EXPECT_EQ(table.find(6)->status, process_status::waiting); // its stale 10 ms entry dropped
  EXPECT_EQ(table.sleeping_count(), 4u);
  EXPECT_EQ(table.wake_due(t0 + std::chrono::milliseconds(100)), 4u);
  EXPECT_FALSE(table.next_timer().has_value());
  EXPECT_EQ(table.runnable_count(), 6u);
  EXPECT_TRUE(table.check());
}

TEST(ProcessTableTest, ATimedWaitThatRunsOutBecomesReady) {
  detail::process_table table;
  const auto t0 = std::chrono::steady_clock::now();
  auto p = make_process();
  p->pid = 1;
  p->status = process_status::waiting;
  p->recv_path = "c";
  p->recv_deadline = t0 + std::chrono::milliseconds(5);
  table.insert(std::move(p));
  EXPECT_EQ(table.receiving_count(), 1u);
  EXPECT_EQ(table.wake_due(t0), 0u);
  EXPECT_EQ(table.wake_due(t0 + std::chrono::milliseconds(5)), 1u);
  const process &q = *table.find(1);
  EXPECT_EQ(q.status, process_status::ready);
  EXPECT_FALSE(q.recv_path.has_value());
  EXPECT_EQ(table.receiving_count(), 0u);
  EXPECT_TRUE(table.check());
}

// Lock waits (docs/STATE_EXEC_LOCKS.md 8.7): a lock waiter is counted, its deadline is a timer,
// and an expired deadline is handed to the lock home rather than readying the process.
namespace {
process_ptr lock_waiter(int pid, std::optional<std::chrono::steady_clock::time_point> deadline) {
  auto p = make_process();
  p->pid = pid;
  p->status = process_status::waiting;
  p->lock_waiting = true;
  p->lock_deadline = deadline;
  return p;
}
} // namespace

TEST(ProcessTableTest, LockDeadlineIsClearedAndNotRepushed) {
  detail::process_table table;
  const auto t0 = std::chrono::steady_clock::now();
  table.insert(lock_waiter(1, t0 + std::chrono::milliseconds(5)));
  EXPECT_EQ(table.lock_waiting_count(), 1u);
  EXPECT_EQ(table.timed_count(), 1u);
  EXPECT_EQ(table.next_timer(), t0 + std::chrono::milliseconds(5));
  std::vector<process *> expired;
  EXPECT_EQ(table.wake_due(t0, &expired), 0u);
  EXPECT_TRUE(expired.empty());
  EXPECT_EQ(table.wake_due(t0 + std::chrono::milliseconds(5), &expired), 1u);
  ASSERT_EQ(expired.size(), 1u);
  const process &p = *table.find(1);
  EXPECT_EQ(expired[0], &p);
  // Still waiting for its home to time it out; the spent deadline left the heap for good.
  EXPECT_EQ(p.status, process_status::waiting);
  EXPECT_TRUE(p.lock_waiting);
  EXPECT_FALSE(p.lock_deadline.has_value());
  EXPECT_FALSE(p.lock_expired_pending);
  EXPECT_EQ(table.timed_count(), 0u);
  EXPECT_FALSE(table.next_timer().has_value());
  EXPECT_EQ(table.wake_due(t0 + std::chrono::seconds(10), &expired), 0u);
  EXPECT_EQ(expired.size(), 1u);
  EXPECT_EQ(table.lock_waiting_count(), 1u);
  EXPECT_EQ(table.runnable_count(), 0u);
  EXPECT_TRUE(table.check());
}

TEST(ProcessTableTest, LockExpiryWithoutVectorIsFlaggedAndCounted) {
  detail::process_table table;
  const auto t0 = std::chrono::steady_clock::now();
  table.insert(lock_waiter(1, t0));
  table.insert(lock_waiter(2, std::nullopt)); // no timeout: never expires
  EXPECT_EQ(table.lock_waiting_count(), 2u);
  EXPECT_EQ(table.timed_count(), 1u);
  EXPECT_EQ(table.wake_due(t0), 1u);
  EXPECT_TRUE(table.find(1)->lock_expired_pending);
  EXPECT_FALSE(table.find(2)->lock_expired_pending);
  EXPECT_EQ(table.lock_expired_count(), 1u);
  EXPECT_TRUE(table.check());
  // A flagged waiter that ends leaves the count.
  table.set_status(*table.find(1), process_status::killed);
  EXPECT_EQ(table.lock_expired_count(), 0u);
  EXPECT_EQ(table.lock_waiting_count(), 1u);
  EXPECT_TRUE(table.check());
}

TEST(ProcessTableTest, TakeLockExpiredCollectsFlagged) {
  detail::process_table table;
  const auto t0 = std::chrono::steady_clock::now();
  table.insert(lock_waiter(1, t0));
  table.insert(lock_waiter(2, t0 + std::chrono::milliseconds(1)));
  table.insert(lock_waiter(3, t0 + std::chrono::seconds(60)));
  EXPECT_EQ(table.wake_due(t0 + std::chrono::milliseconds(1)), 2u);
  EXPECT_EQ(table.lock_expired_count(), 2u);
  std::vector<process *> out;
  table.take_lock_expired(out);
  ASSERT_EQ(out.size(), 2u);
  std::vector<int> pids{out[0]->pid, out[1]->pid};
  std::sort(pids.begin(), pids.end());
  EXPECT_EQ(pids, (std::vector<int>{1, 2}));
  for (const process *p : out)
    EXPECT_FALSE(p->lock_expired_pending);
  EXPECT_EQ(table.lock_expired_count(), 0u);
  EXPECT_EQ(table.timed_count(), 1u); // pid 3's deadline is still ahead
  EXPECT_TRUE(table.check());
}

TEST(ProcessTableTest, WakeDueCountsUnchangedWithoutLockWaiters) {
  // With no lock waiter the vector is never touched and the counts are the timers' alone.
  detail::process_table table;
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 1; i <= 3; ++i) {
    auto p = make_process();
    p->pid = i;
    p->status = process_status::waiting;
    p->wake_time = t0 + std::chrono::milliseconds(i);
    table.insert(std::move(p));
  }
  std::vector<process *> expired;
  EXPECT_EQ(table.wake_due(t0 + std::chrono::milliseconds(2), &expired), 2u);
  EXPECT_TRUE(expired.empty());
  EXPECT_EQ(table.lock_waiting_count(), 0u);
  EXPECT_EQ(table.lock_expired_count(), 0u);
  EXPECT_TRUE(table.check());
}

TEST(ProcessTableTest, CheckSeesLockWaiters) {
  detail::process_table table;
  const auto t0 = std::chrono::steady_clock::now();
  table.insert(lock_waiter(1, t0 + std::chrono::seconds(1)));
  EXPECT_TRUE(table.check());
  // A lock field changed without update(): the table no longer agrees.
  process &p = *table.find(1);
  p.lock_waiting = false;
  EXPECT_FALSE(table.check());
  table.update(p);
  EXPECT_TRUE(table.check());
  EXPECT_EQ(table.lock_waiting_count(), 0u);
  EXPECT_EQ(table.timed_count(), 0u); // no lock wait, no lock deadline timer
  // A flag on a process that is not a lock waiter is refused by check().
  p.lock_expired_pending = true;
  table.update(p);
  EXPECT_FALSE(table.check());
  p.lock_expired_pending = false;
  table.update(p);
  EXPECT_TRUE(table.check());
  // A lock waiter is not runnable, and resumes the run queue when readied.
  p.lock_waiting = true;
  table.update(p);
  EXPECT_EQ(table.runnable_count(), 0u);
  p.lock_waiting = false;
  p.lock_deadline.reset();
  table.set_status(p, process_status::ready);
  EXPECT_EQ(table.runnable_count(), 1u);
  EXPECT_TRUE(table.check());
}

TEST(ProcessTableTest, EndedProcessesLeaveEveryIndexButStayReadable) {
  detail::process_table table;
  for (int pid = 1; pid <= 1000; ++pid) {
    auto p = make_process();
    p->pid = pid;
    table.insert(std::move(p));
  }
  for (int pid = 1; pid <= 1000; ++pid)
    if (pid % 10 != 0)
      table.set_status(*table.find(pid), process_status::terminated);
  EXPECT_EQ(table.runnable_count(), 100u);
  EXPECT_EQ(table.size(), 1000u); // still there for get_result / get_process_info
  // New processes after many ended ones: the slots are compacted, the order kept.
  for (int pid = 1001; pid <= 1100; ++pid) {
    auto p = make_process();
    p->pid = pid;
    table.insert(std::move(p));
  }
  EXPECT_TRUE(table.check());
  int rr = 0;
  std::vector<int> order;
  for (int i = 0; i < 200; ++i)
    order.push_back((*table.pick_round_robin(rr))->pid);
  for (int i = 0; i < 100; ++i)
    EXPECT_EQ(order[i], 10 * (i + 1));
  for (int i = 100; i < 200; ++i)
    EXPECT_EQ(order[i], 901 + i);
  EXPECT_FALSE(table.erase(1001)); // live
  EXPECT_TRUE(table.erase(1));
  EXPECT_EQ(table.find(1), nullptr);
}

// The schedulers end to end: the pick under every policy, with processes pausing, resuming,
// waiting for messages, getting them, changing priority, ending, being killed, forked and reaped
// between steps, is the sorted scan's. The process stepped is the one whose step count moved.
template <class Sched> class SchedulerPickOrderTest : public ::testing::Test {};
using PickOrderSchedulers = ::testing::Types<scheduler, async_scheduler>;
TYPED_TEST_SUITE(SchedulerPickOrderTest, PickOrderSchedulers);

TYPED_TEST(SchedulerPickOrderTest, MatchesTheSortedScanUnderEveryPolicy) {
  for (const scheduling_policy policy :
       {scheduling_policy::round_robin, scheduling_policy::priority,
        scheduling_policy::priority_rr}) {
    TypeParam sched(policy);
    reference_pick ref{policy};
    std::mt19937 rng(static_cast<unsigned>(policy) * 7919u + 17u);
    auto step_once = [&sched]() {
      if constexpr (std::is_same_v<TypeParam, scheduler>)
        return sched.step();
      else
        return sched.sync_step();
    };
    for (int op = 0; op < 3000; ++op) {
      const std::vector<process_info> before = sched.list_processes();
      std::vector<int> live;
      for (const process_info &pi : before)
        if (!is_finished(pi.status))
          live.push_back(pi.pid);
      const int kind = static_cast<int>(rng() % 100);
      if (kind < 8 || live.empty()) {
        execute_options opts;
        opts.priority = static_cast<int>(rng() % 3) - 1;
        // Some end on their own (a few steps), the rest loop.
        const std::string src = rng() % 3 == 0 ? "(begin 1 2 3 4 5 6 7 8)" : "(while t 1)";
        sched.execute(src, opts);
      } else if (kind < 20) {
        const int pid = live[rng() % live.size()];
        switch (rng() % 7) {
        case 0:
          sched.pause(pid);
          break;
        case 1:
          sched.resume(pid);
          break;
        case 2:
          sched.receive_message(pid, "chan." + std::to_string(rng() % 3));
          break;
        case 3:
          sched.deliver_to_receivers("chan." + std::to_string(rng() % 3), value_t(int64_t(1)));
          break;
        case 4:
          sched.set_priority(pid, static_cast<int>(rng() % 3) - 1);
          break;
        case 5:
          sched.kill(pid);
          break;
        default:
          sched.fork(pid);
        }
      } else if (kind < 23) {
        for (const process_info &pi : before)
          if (is_finished(pi.status))
            sched.reap(pi.pid);
      } else {
        std::vector<std::tuple<int, process_status, int>> snap;
        for (const process_info &pi : before)
          snap.emplace_back(pi.pid, pi.status, pi.priority);
        const int want = ref.pick(snap);
        const int stepped = step_once();
        int got = -1;
        for (const process_info &pi : before) {
          const auto after = sched.get_process_info(pi.pid);
          if (after && after->step_count != pi.step_count) {
            ASSERT_EQ(got, -1) << "two processes stepped";
            got = pi.pid;
          }
        }
        ASSERT_EQ(stepped, want < 0 ? 0 : 1) << "op " << op;
        ASSERT_EQ(got, want) << "policy " << static_cast<int>(policy) << " op " << op;
      }
    }
  }
}

// ===========================================================================
// The sync run() while only sleepers are left: it waits instead of spinning
// ===========================================================================

TEST(SchedulerIdleTest, RunSleepsUntilTheEarliestWakeInsteadOfSpinning) {
  scheduler sched;
  const int a = sched.execute(std::string("(begin 1 2 3)"));
  const int b = sched.execute(std::string("(begin 4 5 6)"));
  sched.step();
  sched.step();
  // Timed from before the sleeps, so b can't finish sooner than 0.3 s after t0. The CPU clock is
  // read once first: its first reading in a process calibrates it for 5-20 ms (a Sleep(5),
  // thread_cpu_seconds), which, between b's sleep and t0 (ctest runs each test in a process of
  // its own), made the run look up to a Windows timer tick short of b's 0.3 s.
  (void)thread_cpu_seconds();
  const auto t0 = std::chrono::steady_clock::now();
  ASSERT_TRUE(sched.sleep(a, 0.15));
  ASSERT_TRUE(sched.sleep(b, 0.3));
  const double cpu0 = thread_cpu_seconds();
  auto results = sched.run();
  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  const double cpu = thread_cpu_seconds() - cpu0;
  EXPECT_EQ(std::get<int64_t>(results.at(a).v), 3);
  EXPECT_EQ(std::get<int64_t>(results.at(b).v), 6);
  EXPECT_GE(wall, 0.3) << "b ran before its deadline";
  EXPECT_LT(cpu, 0.5 * wall) << "run() spun while the processes slept";
}

TEST(SchedulerIdleTest, RunReturnsAtItsMaxTimeWhileAProcessSleepsPastIt) {
  scheduler sched;
  const int pid = sched.execute(std::string("(begin 1 2 3)"));
  sched.step();
  ASSERT_TRUE(sched.sleep(pid, 30.0));
  const auto t0 = std::chrono::steady_clock::now();
  sched.run(std::nullopt, 0.1);
  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_GE(wall, 0.09);
  EXPECT_LT(wall, 5.0);
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::waiting);
  EXPECT_TRUE(sched.has_runnable()); // the sleeper still counts
}

TEST(SchedulerIdleTest, RunWithAStepBoundReturnsWhenOnlyMessageWaitersAreLeft) {
  scheduler sched;
  const int pid = sched.execute(std::string("(begin 1 2 3)"));
  sched.step();
  ASSERT_TRUE(sched.receive_message(pid, "nobody.sends"));
  const auto t0 = std::chrono::steady_clock::now();
  sched.run(1000);
  EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), 5.0);
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::waiting);
  // Delivered, it runs to its end.
  EXPECT_EQ(sched.deliver_to_receivers("nobody.sends", value_t(int64_t(7))), 1);
  const auto results = sched.run();
  EXPECT_TRUE(results.count(pid));
}

TEST(SchedulerIdleTest, ATimedWaitExpiresDuringTheIdleWait) {
  scheduler sched;
  const int pid = sched.execute(std::string("(begin 1 2 3)"));
  sched.step();
  ASSERT_TRUE(sched.receive_message_until(pid, "nobody.sends", 0.05));
  const auto results = sched.run(); // waits for the deadline, then the process goes on
  EXPECT_TRUE(results.count(pid));
}

TEST(SchedulerReapTest, ReapDropsOnlyFinishedProcesses) {
  scheduler sched;
  const int done = sched.execute(std::string("(+ 1 2)"));
  const int live = sched.execute(std::string("(while t 1)"));
  sched.run(100);
  ASSERT_EQ(std::get<int64_t>(sched.get_result(done)->v), 3);
  EXPECT_FALSE(sched.reap(live));
  EXPECT_FALSE(sched.reap(999));
  EXPECT_TRUE(sched.reap(done));
  EXPECT_FALSE(sched.get_result(done).has_value());
  EXPECT_FALSE(sched.get_process_info(done).has_value());
  EXPECT_EQ(sched.process_count(), 1);
  EXPECT_TRUE(sched.kill(live));
  EXPECT_TRUE(sched.reap(live));
  EXPECT_FALSE(sched.has_runnable());
}

// ===========================================================================
// async_scheduler::wait_for_work: an idle driver blocks until work arrives
// ===========================================================================

TEST(AsyncWaitForWorkTest, ReturnsAtOnceWhenAProcessIsReady) {
  async_scheduler sched;
  sched.execute(std::string("(+ 1 2)"));
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_TRUE(sched.wait_for_work(5.0));
  EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), 1.0);
}

TEST(AsyncWaitForWorkTest, TimesOutWithNothingToDo) {
  async_scheduler sched;
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_FALSE(sched.wait_for_work(0.05));
  EXPECT_GE(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), 0.045);
}

TEST(AsyncWaitForWorkTest, WakesOnAPostFromAnotherThread) {
  async_scheduler sched;
  const int pid = sched.execute(std::string("(begin 1 2 3)"));
  sched.sync_step();
  ASSERT_TRUE(sched.receive_message(pid, "in.box"));
  std::thread poster([&sched] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    sched.post_message("in.box", value_t(int64_t(9)));
  });
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_TRUE(sched.wait_for_work(30.0));
  const double waited =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  poster.join();
  EXPECT_LT(waited, 10.0); // woken by the post, not the 30 s deadline
  sched.drain_ingress();
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::ready);
  sched.sync_run();
  EXPECT_TRUE(sched.get_result(pid).has_value());
}

TEST(AsyncWaitForWorkTest, WakesAtASleepersDeadline) {
  async_scheduler sched;
  const int pid = sched.execute(std::string("(begin 1 2 3)"));
  sched.sync_step();
  ASSERT_TRUE(sched.sleep(pid, 0.05));
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_TRUE(sched.wait_for_work(30.0));
  const double waited =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_GE(waited, 0.045);
  EXPECT_LT(waited, 10.0);
  sched.drain_ingress();
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::ready);
}

TEST(AsyncWaitForWorkTest, FrameWaitersAreTheDriversToWake) {
  async_scheduler sched;
  const int pid = sched.execute(std::string("(begin 1 2 3)"));
  sched.sync_step();
  ASSERT_TRUE(sched.yield_frame(pid));
  EXPECT_EQ(sched.awaiting_frame_count(), 1u);
  EXPECT_FALSE(sched.wait_for_work(0.02));
  EXPECT_EQ(sched.wake_awaiting(), 1);
  EXPECT_EQ(sched.awaiting_frame_count(), 0u);
  EXPECT_TRUE(sched.wait_for_work(0.0));
}

// A host may reap a process from its on_complete, while its last step is still on the stack:
// it is erased once that step is over.
TYPED_TEST(SchedulerPickOrderTest, AProcessReapedFromItsOnCompleteIsErasedAfterItsStep) {
  TypeParam sched;
  int pid = -1;
  bool reaped = false;
  execute_options opts;
  opts.on_complete = [&](value_t) { reaped = sched.reap(pid); };
  pid = sched.execute(std::string("(+ 1 2)"), opts);
  const int other = sched.execute(std::string("(begin 1 2 3)"));
  if constexpr (std::is_same_v<TypeParam, scheduler>)
    sched.run();
  else
    sched.sync_run();
  EXPECT_TRUE(reaped);
  EXPECT_FALSE(sched.get_process_info(pid).has_value());
  EXPECT_TRUE(sched.get_result(other).has_value());
  EXPECT_EQ(sched.process_count(), 1);
}

// A process reaped from its on_complete is erased once its step is over, even when the step ends
// by throwing (an on_complete may throw, and the scheduler re-throws it to the caller).
TYPED_TEST(SchedulerPickOrderTest, AProcessReapedFromAThrowingOnCompleteIsStillErased) {
  TypeParam sched;
  int pid = -1;
  execute_options opts;
  opts.on_complete = [&](value_t) {
    sched.reap(pid);
    throw std::runtime_error("on_complete failed");
  };
  pid = sched.execute(std::string("(+ 1 2)"), opts);
  bool threw = false;
  try {
    if constexpr (std::is_same_v<TypeParam, scheduler>)
      sched.run();
    else
      sched.sync_run();
  } catch (const std::runtime_error &) {
    threw = true;
  }
  EXPECT_TRUE(threw);
  EXPECT_FALSE(sched.get_process_info(pid).has_value());
  EXPECT_EQ(sched.process_count(), 0);
  // A later process reaped the same way goes too: nothing was left pending.
  int second = -1;
  execute_options opts2;
  opts2.on_complete = [&](value_t) { sched.reap(second); };
  second = sched.execute(std::string("(+ 3 4)"), opts2);
  if constexpr (std::is_same_v<TypeParam, scheduler>)
    sched.run();
  else
    sched.sync_run();
  EXPECT_FALSE(sched.get_process_info(second).has_value());
  EXPECT_EQ(sched.process_count(), 0);
}

// Under `priority`, the pick among processes tied at the best priority is the lowest pid, however
// many there are. (Before the run queue it came from an unstable std::sort, so ties went to the
// lowest pid only while the runnable set was small enough for the sort's insertion pass: 32 on
// MSVC, 16 on libstdc++.)
TYPED_TEST(SchedulerPickOrderTest, PriorityPicksTheLowestPidAmongManyTies) {
  TypeParam sched(scheduling_policy::priority);
  std::vector<int> pids;
  for (int i = 0; i < 100; ++i) {
    execute_options opts;
    opts.priority = i % 3 == 0 ? 0 : 1; // 34 tied at the best priority, the rest after them
    pids.push_back(sched.execute(std::string("(begin 1 2 3)"), opts));
  }
  std::vector<int> first_steps; // the order in which processes take their first step
  std::vector<uint64_t> seen(pids.size(), 0);
  for (int s = 0; s < 20000 && first_steps.size() < pids.size(); ++s) {
    if constexpr (std::is_same_v<TypeParam, scheduler>)
      sched.step();
    else
      sched.sync_step();
    for (std::size_t i = 0; i < pids.size(); ++i) {
      const auto info = sched.get_process_info(pids[i]);
      if (info && info->step_count > 0 && seen[i] == 0) {
        seen[i] = 1;
        first_steps.push_back(pids[i]);
      }
    }
  }
  std::vector<int> want;
  for (int i = 0; i < 100; i += 3)
    want.push_back(pids[i]);
  for (int i = 0; i < 100; ++i)
    if (i % 3 != 0)
      want.push_back(pids[i]);
  EXPECT_EQ(first_steps, want);
}

// ===========================================================================
// Time arithmetic that must not overflow: an infinite or huge time is "never"
// ===========================================================================

TEST(TimeAfterTest, Saturates) {
  using clk = std::chrono::steady_clock;
  const clk::time_point t = clk::now();
  const double inf = std::numeric_limits<double>::infinity();
  EXPECT_EQ(detail::time_after(t, inf), clk::time_point::max());
  EXPECT_EQ(detail::time_after(t, 1e300), clk::time_point::max());
  EXPECT_EQ(detail::time_after(t, 1e12), clk::time_point::max()); // past the clock's range
  EXPECT_EQ(detail::time_after(t, std::nan("")), t);
  EXPECT_EQ(detail::time_after(t, -5.0), t);
  EXPECT_EQ(detail::time_after(t, 0.0), t);
  const auto d = detail::time_after(t, 1.5) - t;
  EXPECT_NEAR(std::chrono::duration<double>(d).count(), 1.5, 1e-6);
}

// The first clock tick at which the seconds have passed as async_call::past_timeout tests it
// (the ticks elapsed as double seconds). time_after's point is near it, but for a long time
// (~1e7 s and up) the doubles round over several ticks: the first point may be before
// time_after's, or hundreds of ticks after it, where stepping up in doubling steps overshot it.
TEST(FirstTimePassedTest, IsTheFirstTickAtWhichTheSecondsHavePassed) {
  using clk = std::chrono::steady_clock;
  const clk::time_point from = clk::now();
  const clk::duration tick(1);
  std::vector<double> times = {0.05, 0.3, 1.0 / 3.0, 1e-9, 1.5e-9, 2.5e-9};
  times.insert(times.end(), {1e7, 1e8, 1500000000.343});
  for (int k = 0; k < 2000; ++k) {
    times.push_back(1e7 + 0.37 * k);
    times.push_back(1e8 + 0.37 * k);
  }
  std::mt19937_64 rng(42);
  std::uniform_real_distribution<double> short_time(0.0, 10.0), long_time(1e6, 5e9);
  for (int k = 0; k < 4000; ++k) {
    times.push_back(short_time(rng));
    times.push_back(long_time(rng));
  }
  int before_time_after = 0, ticks_after_time_after = 0;
  for (const double s : times) {
    const std::optional<clk::time_point> t = detail::first_time_passed(from, s);
    ASSERT_TRUE(t.has_value()) << s;
    EXPECT_TRUE(detail::seconds_passed(from, *t, s)) << s;
    EXPECT_FALSE(detail::seconds_passed(from, *t - tick, s)) << s << ": not the first";
    const clk::time_point approx = detail::time_after(from, s);
    before_time_after += *t < approx;
    ticks_after_time_after += *t - approx > tick;
  }
  // The sweep has both kinds of time (it would be no test of the search without them).
  EXPECT_GT(before_time_after, 0);
  EXPECT_GT(ticks_after_time_after, 0);
}

TEST(FirstTimePassedTest, NeverForNanInfiniteOrOutOfRangeTimes) {
  using clk = std::chrono::steady_clock;
  const clk::time_point from = clk::now();
  const double inf = std::numeric_limits<double>::infinity();
  EXPECT_FALSE(detail::first_time_passed(from, std::nan("")).has_value());
  EXPECT_FALSE(detail::first_time_passed(from, inf).has_value());
  EXPECT_FALSE(detail::first_time_passed(from, 1e300).has_value());
  EXPECT_FALSE(detail::first_time_passed(from, 1e12).has_value()); // past the clock's range
  EXPECT_EQ(detail::first_time_passed(from, 0.0), from);
  EXPECT_EQ(detail::first_time_passed(from, -5.0), from);
  EXPECT_EQ(detail::first_time_passed(from, -inf), from);
  // At the clock's last tick: there, exactly, or never.
  const clk::time_point late = clk::time_point::max() - std::chrono::nanoseconds(1000);
  EXPECT_EQ(detail::first_time_passed(late, 1e-6), clk::time_point::max());
  EXPECT_FALSE(detail::first_time_passed(late, 1.0001e-6).has_value());
}

TEST(TimeBudgetTest, AWaitIsChargedAsRunTimeInBothHalves) {
  time_budget b(1.0); // halves of 0.5 s
  b.start();
  b.stop();
  b.charge_wait(0.3);
  EXPECT_NEAR(b.remaining(), 0.7, 0.05); // still on the steady clock: 0.2 + the 0.5 CPU half
  b.charge_wait(0.4);                    // 0.2 ends the first half, 0.2 is CPU time
  EXPECT_NEAR(b.remaining(), 0.3, 0.05);
  b.start();
  EXPECT_FALSE(b.spent());
  b.stop();
  b.charge_wait(0.3);
  EXPECT_TRUE(b.spent());
  EXPECT_EQ(b.remaining(), 0.0);
}

TEST(TimeBudgetTest, AnInfiniteBudgetNeverRunsOut) {
  time_budget b(std::numeric_limits<double>::infinity());
  b.start();
  EXPECT_FALSE(b.spent());
  b.stop();
  b.charge_wait(1e9);
  EXPECT_FALSE(b.spent());
}

// ===========================================================================
// The sync run(): budgets and idle waits
// ===========================================================================

TEST(SchedulerIdleTest, RunWithAnInfiniteOrHugeMaxTimeWaitsForTheSleeper) {
  for (const double max_time : {std::numeric_limits<double>::infinity(), 1e12}) {
    scheduler sched;
    const int pid = sched.execute(std::string("(begin 1 2 3)"));
    sched.step();
    ASSERT_TRUE(sched.sleep(pid, 0.1));
    const auto t0 = std::chrono::steady_clock::now();
    const auto results = sched.run(std::nullopt, max_time);
    EXPECT_GE(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), 0.09)
        << max_time;
    ASSERT_TRUE(results.count(pid)) << max_time;
    EXPECT_EQ(std::get<int64_t>(results.at(pid).v), 3);
  }
}

TEST(SchedulerIdleTest, AnInfiniteSleepNeverWakesAndDoesntWrap) {
  scheduler sched;
  const int pid = sched.execute(std::string("(begin 1 2 3)"));
  sched.step();
  ASSERT_TRUE(sched.sleep(pid, std::numeric_limits<double>::infinity()));
  const auto t0 = std::chrono::steady_clock::now();
  sched.run(1000);
  sched.run(std::nullopt, 0.05);
  EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), 5.0);
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::waiting);
}

// A host pumping run(N) once a frame (N small) gets control back at once while the processes
// sleep, as when run() spun through its N steps; one that runs to completion with steps to
// spare (Ariadne's init: 10M steps, 5 s) waits for the sleeper, as the spin did.
TEST(SchedulerIdleTest, AStepBoundedRunReturnsAtOnceWhenItsStepsWouldRunOutFirst) {
  scheduler sched;
  const int pid = sched.execute(std::string("(begin 1 2 7)"));
  sched.step();
  ASSERT_TRUE(sched.sleep(pid, 1.0));
  const auto t0 = std::chrono::steady_clock::now();
  auto results = sched.run(20);
  results = sched.run(1000);
  results = sched.run(20, 0.3);
  EXPECT_LT(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), 0.2);
  EXPECT_FALSE(results.count(pid));
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::waiting);
}

TEST(SchedulerIdleTest, AStepBoundedRunWithStepsToSpareWaitsForTheSleeper) {
  scheduler sched;
  const int pid = sched.execute(std::string("(begin 1 2 7)"));
  sched.step();
  (void)thread_cpu_seconds(); // calibrated (see RunSleepsUntilTheEarliestWakeInsteadOfSpinning)
  const auto t0 = std::chrono::steady_clock::now();
  ASSERT_TRUE(sched.sleep(pid, 0.1));
  const double cpu0 = thread_cpu_seconds();
  const auto results = sched.run(10'000'000, 5.0);
  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  ASSERT_TRUE(results.count(pid));
  EXPECT_EQ(std::get<int64_t>(results.at(pid).v), 7);
  EXPECT_GE(wall, 0.1) << "the process ran before its deadline";
  EXPECT_LT(thread_cpu_seconds() - cpu0, 0.5 * wall) << "run() spun while the process slept";
}

// A step bound the run never reaches, given only so that it ends once nothing can wake what is
// left (cvc exec's): the run waits for a sleeper, as an unbounded one does, then returns with a
// message waiter still waiting, where an unbounded run would wait for a post or a stop().
TEST(SchedulerIdleTest, AnUnreachableStepBoundWaitsForSleepersThenLeavesTheMessageWaiters) {
  scheduler sched;
  const int sleeper = sched.execute(std::string("(begin 1 2 7)"));
  const int waiter = sched.execute(std::string("(begin 1 2 3)"));
  sched.step();
  sched.step();
  const auto t0 = std::chrono::steady_clock::now();
  ASSERT_TRUE(sched.sleep(sleeper, 0.1));
  ASSERT_TRUE(sched.receive_message(waiter, "nobody.sends"));
  sched.run_steps(std::numeric_limits<uint64_t>::max());
  const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  ASSERT_TRUE(sched.get_result(sleeper).has_value());
  EXPECT_EQ(std::get<int64_t>(sched.get_result(sleeper)->v), 7);
  EXPECT_GE(wall, 0.1) << "the sleeper ran before its deadline";
  EXPECT_LT(wall, 5.0) << "the run waited on for the message waiter";
  EXPECT_EQ(sched.get_process_info(waiter)->status, process_status::waiting);
  EXPECT_EQ(sched.get_process_info(waiter)->waiting_on, "msg nobody.sends");
}

TEST(SchedulerIdleTest, RunStepsTakesTheStepsRunDoesWithoutTheResults) {
  scheduler a, b;
  for (scheduler *s : {&a, &b})
    for (int i = 0; i < 5; ++i)
      s->execute(std::string("(begin 1 2 3 (+ 4 5))"));
  const uint64_t taken = a.run_steps();
  const auto results = b.run();
  EXPECT_EQ(taken, b.get_stats().total_steps);
  EXPECT_EQ(a.get_stats().total_steps, b.get_stats().total_steps);
  EXPECT_EQ(results.size(), 5u);
  for (const auto &[pid, v] : results)
    EXPECT_EQ(std::get<int64_t>(a.get_result(pid)->v), std::get<int64_t>(v.v));
}

// ===========================================================================
// The tree's settings, read again only when something under state_exec changed
// ===========================================================================

template <class Sched> class SchedulerRateTest : public ::testing::Test {};
TYPED_TEST_SUITE(SchedulerRateTest, PickOrderSchedulers);

TYPED_TEST(SchedulerRateTest, TheRateFollowsTheTreeAndTheId) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  TypeParam sched;
  sched.set_watch_root(&root);
  const process_ptr proc = make_process();
  EXPECT_EQ(sched.async_steps_per_cpu_ms(*proc), kDefaultAsyncStepsPerCpuMs);
  root("state_exec.schedulers.A.limits.async_steps_per_cpu_ms").value("1000");
  root("state_exec.schedulers.B.limits.async_steps_per_cpu_ms").value("0");
  sched.set_id("A");
  EXPECT_EQ(sched.async_steps_per_cpu_ms(*proc), 1000.0);
  EXPECT_EQ(sched.async_steps_per_cpu_ms(*proc), 1000.0);
  root("elsewhere.v").value("1"); // not a setting
  EXPECT_EQ(sched.async_steps_per_cpu_ms(*proc), 1000.0);
  // A new id applies at once, though the tree didn't change, and is published under it.
  sched.set_id("B");
  EXPECT_EQ(sched.async_steps_per_cpu_ms(*proc), 0.0);
  EXPECT_EQ(root("state_exec.schedulers.B.effective.async_steps_per_cpu_ms").value(), "0");
  root("state_exec.schedulers.B.limits.async_steps_per_cpu_ms").value("7");
  EXPECT_EQ(sched.async_steps_per_cpu_ms(*proc), 7.0);
  root("state_exec.defaults.limits.async_steps_per_cpu_ms").value("5");
  sched.set_id("C");
  EXPECT_EQ(sched.async_steps_per_cpu_ms(*proc), 5.0);
}

TEST(AsyncSubmitSettingsTest, ASettingChangeAppliesToTheNextSubmission) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  async_scheduler sched;
  sched.set_watch_root(&root);
  const std::string deep = "(+ 1 (+ 2 (+ 3 (+ 4 (+ 5 6)))))";
  EXPECT_NO_THROW(sched.execute(deep)); // no state_exec node yet: the defaults
  root("state_exec.defaults.parser.max_depth").value("3");
  EXPECT_THROW(sched.execute(deep), std::exception);
  EXPECT_THROW(sched.execute(deep), std::exception);
  root("unrelated.node").value("x");
  EXPECT_THROW(sched.execute(deep), std::exception);
  root("state_exec.defaults.parser.max_depth").value("100");
  EXPECT_NO_THROW(sched.execute(deep));
  root("state_exec.defaults.parser.max_depth").value("3");
  sched.set_watch_root(nullptr); // no tree: its own defaults
  EXPECT_NO_THROW(sched.execute(deep));
  sched.set_watch_root(&root);
  EXPECT_THROW(sched.execute(deep), std::exception);
  parse_options defaults;
  defaults.max_depth = 2;
  root("state_exec.defaults.parser.max_depth").value("");
  sched.set_parser_defaults(defaults); // the scheduler's own defaults apply at once too
  EXPECT_THROW(sched.execute(std::string("(+ 1 (+ 2 (+ 3 4)))")), std::exception);
}

// ===========================================================================
// wait_for_work and the async calls in flight: their timeouts and charges end the wait
// ===========================================================================

namespace {

// An async scheduler with an async host on an app's pool, and (blind-nap ms) (sleeps without
// checking cancelled(); returns 2) and (busy ms) (ms of CPU time, checking cancelled()).
struct call_world {
  cvc::app app;
  cvc::state *tree = nullptr;
  async_scheduler sched;
  std::unique_ptr<async_host> host;
  environment_ptr env = builtins::make_default_environment();
  intrinsics_context ictx;
  process_ptr ctx_proc = make_process();
  std::atomic<bool> nap_ended{false};
  std::atomic<int> naps_started{0};

  explicit call_world(async_options opts = {}) {
    tree = &cvc::state::instance(app);
    app.computePool();
    sched.set_watch_root(tree);
    host = std::make_unique<async_host>(sched, &app);
    ictx.sched = &sched;
    ictx.root = tree;
    ctx_proc->pid = 0;
    ictx.proc = ctx_proc;
    register_intrinsics(env, &ictx);
    register_async_fn(
        env, *host, "blind-nap",
        [this](std::span<const value_t> a) -> async_kernel {
          const int64_t ms = a.empty() ? 50 : std::get<int64_t>(a[0].v);
          return [this, ms](async_call &) -> value_t {
            ++naps_started;
            std::this_thread::sleep_for(std::chrono::milliseconds(ms));
            nap_ended = true;
            return value_t(int64_t(2));
          };
        },
        opts);
    register_async_fn(
        env, *host, "busy",
        [](std::span<const value_t> a) -> async_kernel {
          const int64_t ms = a.empty() ? 50 : std::get<int64_t>(a[0].v);
          return [ms](async_call &call) -> value_t {
            const double cpu0 = thread_cpu_seconds();
            volatile uint64_t sink = 0;
            while (thread_cpu_seconds() - cpu0 < 1e-3 * double(ms)) {
              for (int i = 0; i < 20000; ++i)
                sink = sink + uint64_t(i);
              if (call.cancelled())
                throw std::runtime_error("busy: cancelled");
            }
            return value_t(ms);
          };
        },
        opts);
  }
  ~call_world() { host->shutdown(); }

  int submit(const std::string &script, execute_options opts = {}) {
    opts.env = env;
    return sched.execute(script, opts);
  }

  // The developer guide's driver loop, idling in wait_for_work(idle): until `pid` ends or `secs`
  // pass. `between` runs once an iteration.
  template <class Between> double drive(int pid, double secs, Between between, double idle = 3.0) {
    const auto t0 = std::chrono::steady_clock::now();
    const auto end = t0 + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                              std::chrono::duration<double>(secs));
    while (std::chrono::steady_clock::now() < end) {
      sched.drain_ingress();
      sched.wake_awaiting();
      if (sched.has_runnable())
        sched.sync_run(200000, 0.05);
      between();
      if (is_finished(sched.get_process_info(pid)->status))
        break;
      if (!sched.has_runnable())
        sched.wait_for_work(idle);
    }
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  }
  double drive(int pid, double secs) {
    return drive(pid, secs, [] {});
  }

  // Until `n` blind-nap kernels have started (their calls are charged from then on).
  bool await_naps_started(int n) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (naps_started.load() < n && std::chrono::steady_clock::now() < end)
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    return naps_started.load() >= n;
  }
};

} // namespace

TEST(AsyncWaitForWorkTest, ACallsRegistrationTimeoutEndsTheWait) {
  async_options opts;
  opts.timeout = 0.05;
  call_world w(opts);
  const int pid =
      w.submit("(try (blind-nap 1000) (catch (TimeoutError e) (get-attr e \"function\")))");
  const double took = w.drive(pid, 10.0);
  ASSERT_TRUE(w.sched.get_result(pid).has_value());
  EXPECT_EQ(std::get<std::string>(w.sched.get_result(pid)->v), "blind-nap");
  EXPECT_LT(took, 0.5) << "the driver slept through the call's timeout";
}

TEST(AsyncWaitForWorkTest, AChargeKillsAProcessPastItsMaxTimeWhileItsCallRuns) {
  call_world w;
  execute_options opts;
  opts.max_time = 0.1;
  const int pid = w.submit("(blind-nap 1000)", opts);
  const double took = w.drive(pid, 10.0);
  const process_info info = *w.sched.get_process_info(pid);
  EXPECT_EQ(info.status, process_status::killed);
  EXPECT_EQ(info.exit_error.value_or(""), "time_limit_exceeded");
  EXPECT_LT(took, 0.6) << "the driver slept through the charges";
}

TEST(AsyncWaitForWorkTest, AnInfiniteWaitStillWakesAtASleepersDeadline) {
  async_scheduler sched;
  const int pid = sched.execute(std::string("(begin 1 2 3)"));
  sched.sync_step();
  ASSERT_TRUE(sched.sleep(pid, 0.05));
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_TRUE(sched.wait_for_work(std::numeric_limits<double>::infinity()));
  const double waited =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_GE(waited, 0.045);
  EXPECT_LT(waited, 10.0);
}

// AS-27 with the scheduler's id switched while a call runs: the charges after the switch use the
// new id's rate (3.8: a change applies to the next charge), though the tree didn't change.
TEST(AsyncWaitForWorkTest, SwitchingTheIdMidCallAppliesToTheNextCharge) {
  call_world w;
  (*w.tree)("state_exec.schedulers.A.limits.async_steps_per_cpu_ms").value("1000");
  (*w.tree)("state_exec.schedulers.B.limits.async_steps_per_cpu_ms").value("0");
  w.sched.set_id("A");
  const int pid = w.submit("(busy 300)");
  const auto t0 = std::chrono::steady_clock::now();
  bool switched = false;
  // A driver that drains every millisecond (as pycvc's Exec did), so the call is charged as it
  // runs: no limit of the process's asks wait_for_work to wake for the charges.
  w.drive(
      pid, 20.0,
      [&] {
        if (!switched && std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(50)) {
          w.sched.set_id("B");
          switched = true;
        }
      },
      0.001);
  ASSERT_TRUE(switched);
  const process_info info = *w.sched.get_process_info(pid);
  EXPECT_EQ(info.status, process_status::terminated);
  // At A's rate throughout it would be ~300000; at B's from 50 ms on, about A's 50 ms of it.
  EXPECT_LT(info.async_steps, 200000u);
}

// A process that ends without awaiting a call (an abandoned future, STATE_EXEC_EXCEPTIONS.md 3.3)
// leaves the call running. Past its timeout it is no drain's to time out (its process is over),
// so it must not end the wait either: the driver would spin until the kernel ended.
TEST(AsyncWaitForWorkTest, AnEndedProcesssCallPastItsTimeoutDoesntEndTheWait) {
  async_options opts;
  opts.timeout = 0.05;
  call_world w(opts);
  const int pid = w.submit("(begin (blind-nap-async 800) 1)");
  w.drive(pid, 5.0);
  ASSERT_EQ(w.sched.get_process_info(pid)->status, process_status::terminated);
  std::this_thread::sleep_for(std::chrono::milliseconds(100)); // past the call's timeout
  w.sched.drain_ingress();
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_FALSE(w.sched.wait_for_work(0.2));
  EXPECT_GE(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), 0.19)
      << "the wait ended at once, for a call no drain times out";
  EXPECT_FALSE(w.nap_ended); // the kernel still runs: the wait had nothing else to end for
}

// A NaN timeout never passes (past_timeout never holds): it must not end the wait (time_after of
// the call's creation and NaN is its creation, long past), nor time the call out.
TEST(AsyncWaitForWorkTest, ANanTimeoutNeitherEndsTheWaitNorTimesTheCallOut) {
  async_options opts;
  opts.timeout = std::numeric_limits<double>::quiet_NaN();
  call_world w(opts);
  const int pid = w.submit("(blind-nap 500)");
  w.sched.drain_ingress();
  w.sched.sync_run(); // until it parks at the call
  ASSERT_EQ(w.sched.get_process_info(pid)->status, process_status::waiting);
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_FALSE(w.sched.wait_for_work(0.15));
  EXPECT_GE(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), 0.14)
      << "the wait ended at once, for a timeout that never passes";
  w.drive(pid, 10.0);
  ASSERT_TRUE(w.sched.get_result(pid).has_value());
  EXPECT_EQ(std::get<int64_t>(w.sched.get_result(pid)->v), 2);
}

// A call's timeout_point() is the first tick at which past_timeout() holds, for the long
// timeouts whose first tick time_after misses: 1e7 s (the tick before time_after's point holds
// already) and 1500000000.343 s (128 ticks after it, where a doubling step-up gave 255).
TEST(AsyncWaitForWorkTest, ACallsTimeoutPointIsTheFirstTickPastItsTimeout) {
  call_world w;
  for (const auto &[name, timeout] : {std::pair<std::string, double>{"probe-a", 1e7},
                                      std::pair<std::string, double>{"probe-b", 1500000000.343}}) {
    async_options opts;
    opts.timeout = timeout;
    register_async_fn(
        w.env, *w.host, name,
        [](std::span<const value_t>) -> async_kernel {
          return [](async_call &call) -> value_t {
            const std::optional<async_call::clock::time_point> t = call.timeout_point();
            const bool first = t && call.past_timeout(*t) &&
                               !call.past_timeout(*t - async_call::clock::duration(1));
            return value_t(int64_t(first ? 1 : 0));
          };
        },
        opts);
  }
  const int pid = w.submit("(+ (probe-a) (* 10 (probe-b)))");
  w.drive(pid, 10.0);
  ASSERT_TRUE(w.sched.get_result(pid).has_value());
  EXPECT_EQ(std::get<int64_t>(w.sched.get_result(pid)->v), 11); // 1 for each that is first
}

// A charge that reads the tree's rate may publish it, a write to the tree whose slots may kill or
// reap. The rate is read before the calls are walked, so a slot that kills every process with a
// call in flight leaves the walk nothing to trip on. It used to go on from the index it had
// reached, past the end of the emptied list.
TEST(AsyncWaitForWorkTest, ASlotOfTheRatesPublicationMayKillEveryCaller) {
  call_world w;
  const std::string limit = "state_exec.schedulers.A.limits.async_steps_per_cpu_ms";
  (*w.tree)(limit).value("1000");
  w.sched.set_id("A");
  execute_options own; // its call, first in the list, doesn't read the tree
  own.async_steps_per_cpu_ms = 1000.0;
  const int p1 = w.submit("(blind-nap 400)", own);
  w.sched.drain_ingress();
  w.sched.sync_run(); // parks at its call
  const int p2 = w.submit("(let ((a (blind-nap-async 400)) (b (blind-nap-async 400)))"
                          "  (+ (await a) (await b)))");
  w.sched.sync_run(); // parks with two calls in flight
  ASSERT_TRUE(w.await_naps_started(3));
  w.sched.drain_ingress(); // charges them: reads the rate and publishes it
  cvc::state &effective = (*w.tree)("state_exec.schedulers.A.effective.async_steps_per_cpu_ms");
  ASSERT_EQ(effective.value(), "1000");
  bool armed = true;
  int fired = 0;
  const boost::signals2::scoped_connection slot = effective.valueChanged.connect([&] {
    if (!armed)
      return;
    armed = false;
    ++fired;
    w.sched.kill(p1);
    w.sched.kill(p2);
  });
  (*w.tree)(limit).value("500"); // the next charge publishes 500
  EXPECT_NO_THROW(w.sched.drain_ingress());
  EXPECT_EQ(fired, 1);
  EXPECT_EQ(w.sched.get_process_info(p1)->status, process_status::killed);
  EXPECT_EQ(w.sched.get_process_info(p2)->status, process_status::killed);
  EXPECT_EQ(effective.value(), "500");
}

// Cancelling a killed process's calls reads the rate, which may publish it. A slot of that
// publication that kills the process again finds no calls left to cancel, so it doesn't read the
// rate again. It used to, and a slot that also changed the rate each time recursed at each level.
TEST(AsyncWaitForWorkTest, AKillFromTheRatesPublicationDoesntRecurse) {
  call_world w;
  const std::string limit = "state_exec.schedulers.A.limits.async_steps_per_cpu_ms";
  (*w.tree)(limit).value("1000");
  w.sched.set_id("A");
  const int pid = w.submit("(blind-nap 400)");
  w.sched.drain_ingress();
  w.sched.sync_run(); // parks at its call
  ASSERT_TRUE(w.await_naps_started(1));
  w.sched.drain_ingress(); // publishes 1000
  cvc::state &effective = (*w.tree)("state_exec.schedulers.A.effective.async_steps_per_cpu_ms");
  ASSERT_EQ(effective.value(), "1000");
  int fired = 0;
  const boost::signals2::scoped_connection slot = effective.valueChanged.connect([&] {
    if (++fired > 20)
      return; // the bound of the recursion this guards against
    (*w.tree)(limit).value(std::to_string(1000 + fired)); // the next read publishes again
    w.sched.kill(pid);
  });
  (*w.tree)(limit).value("500");
  EXPECT_TRUE(w.sched.kill(pid)); // cancelling its call publishes 500
  EXPECT_EQ(fired, 1);
  const process_info info = *w.sched.get_process_info(pid);
  EXPECT_EQ(info.status, process_status::killed);
  EXPECT_GE(info.async_steps, 1u); // the call's final charge
}

// ===========================================================================
// A sleeper never runs before its deadline on the steady clock
// ===========================================================================

TEST(WakeupTest, AWaitNeverEndsBeforeItsTimeUnlessNotified) {
  // However the OS wait under it ends (a timer may fire early), a wait that returns false has
  // reached its time on the steady clock. Notifications at random moments end some waits early,
  // and those return true.
  detail::wakeup w;
  std::atomic<bool> done{false};
  std::thread notifier([&] {
    detail::wakeup tick;
    while (!done.load()) {
      tick.wait_until(std::chrono::steady_clock::now() + std::chrono::microseconds(1700));
      w.notify();
    }
  });
  int timed = 0;
  for (int i = 0; i < 120; ++i) {
    const bool precise = i % 2 == 1;
    const auto t = std::chrono::steady_clock::now() + std::chrono::microseconds(50 + 29 * (i % 40));
    if (!w.wait_until(t, precise)) {
      ++timed;
      EXPECT_GE(std::chrono::steady_clock::now(), t) << "wait " << i << " ended early";
    }
  }
  done = true;
  notifier.join();
  EXPECT_GT(timed, 0);
}

namespace {

// Processes that each sleep `secs` `n` times, (stamp)ing the steady clock right before and right
// after each (sleep secs): the sleep's deadline is at least the first stamp plus secs, and the
// second stamp is taken once the process runs again, so it must be at least that.
template <class Sched> struct stamped_sleepers {
  Sched sched;
  environment_ptr env = builtins::make_default_environment();
  intrinsics_context ictx;
  process_ptr ctx_proc = make_process();
  std::map<int, std::vector<std::chrono::steady_clock::time_point>> stamps;
  std::map<int, double> secs_of;

  stamped_sleepers() {
    ictx.sched = &sched;
    ctx_proc->pid = 0;
    ictx.proc = ctx_proc;
    register_intrinsics(env, &ictx);
    builtins::register_fn(env, "stamp", [this](std::span<const value_t>) -> value_t {
      stamps[sched.current_pid()].push_back(std::chrono::steady_clock::now());
      return nil_value();
    });
  }

  void add(int n, double secs) {
    execute_options opts;
    opts.env = env;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.17g", secs);
    const std::string script = "(let ((i 0)) (while (< i " + std::to_string(n) +
                               ") (begin (stamp) (sleep " + buf + ") (stamp) (set i (+ i 1)))))";
    const int pid = sched.execute(script, opts);
    secs_of[pid] = secs;
  }

  bool all_ended() const {
    for (const auto &[pid, secs] : secs_of)
      if (!is_finished(sched.get_process_info(pid)->status))
        return false;
    return true;
  }

  void expect_none_early() {
    for (const auto &[pid, secs] : secs_of) {
      EXPECT_EQ(sched.get_process_info(pid)->status, process_status::terminated) << pid;
      const std::vector<std::chrono::steady_clock::time_point> &s = stamps[pid];
      ASSERT_EQ(s.size() % 2, 0u) << pid;
      ASSERT_GT(s.size(), 0u) << pid;
      // What a sleep of `secs` adds to its start (detail::time_after).
      const auto d = std::chrono::duration_cast<std::chrono::steady_clock::duration>(
          std::chrono::duration<double>(secs));
      for (std::size_t k = 0; k + 1 < s.size(); k += 2)
        EXPECT_GE(s[k + 1] - s[k], d) << "pid " << pid << ": sleep " << k / 2 << " woke early";
    }
  }
};

} // namespace

TEST(SleeperDeadlineTest, TheSyncRunNeverWakesASleeperEarly) {
  stamped_sleepers<scheduler> w;
  w.add(12, 0.0007);
  w.add(8, 0.0013);
  w.add(5, 0.0031);
  w.sched.run();
  w.expect_none_early();
}

TEST(SleeperDeadlineTest, AnAsyncDriverWokenEarlyNeverWakesASleeperEarly) {
  // The developer guide's driver loop, its waits ended early again and again by posts from
  // another thread (to a channel nobody reads).
  stamped_sleepers<async_scheduler> w;
  w.add(12, 0.0007);
  w.add(8, 0.0013);
  w.add(5, 0.0031);
  std::atomic<bool> done{false};
  std::thread poster([&] {
    detail::wakeup tick;
    while (!done.load()) {
      w.sched.post_message("noise", value_t(int64_t(1)));
      tick.wait_until(std::chrono::steady_clock::now() + std::chrono::microseconds(300));
    }
  });
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(20);
  while (!w.all_ended() && std::chrono::steady_clock::now() < end) {
    w.sched.drain_ingress();
    if (w.sched.has_runnable())
      w.sched.sync_run(10000, 0.05);
    else
      w.sched.wait_for_work(std::chrono::steady_clock::now() + std::chrono::seconds(1));
  }
  done = true;
  poster.join();
  w.expect_none_early();
}

#if defined(_WIN32)
namespace {

// The priorities this thread had while it waited precisely for `secs`, as another thread saw
// them; `meddle(thread, seen)` runs at each look, and may change it.
template <class Meddle>
std::vector<int> priorities_during_a_precise_wait(double secs, Meddle meddle) {
  HANDLE self = nullptr;
  if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &self,
                       THREAD_QUERY_INFORMATION | THREAD_SET_INFORMATION, FALSE, 0))
    return {};
  std::atomic<bool> done{false};
  std::vector<int> seen;
  std::thread watcher([&] {
    while (!done.load()) {
      const int p = GetThreadPriority(self);
      if (seen.empty() || seen.back() != p)
        seen.push_back(p);
      meddle(self, p);
      std::this_thread::yield();
    }
  });
  detail::wakeup w;
  w.wait_until(std::chrono::steady_clock::now() +
                   std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                       std::chrono::duration<double>(secs)),
               true);
  done = true;
  watcher.join();
  CloseHandle(self);
  return seen;
}

struct normal_priority_after {
  ~normal_priority_after() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL); }
};

} // namespace

TEST(WakeupPriorityTest, APreciseWaitRaisesANormalThreadAndRestoresIt) {
  const normal_priority_after restore;
  ASSERT_TRUE(SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL));
  const std::vector<int> seen = priorities_during_a_precise_wait(0.1, [](HANDLE, int) {});
  EXPECT_NE(std::find(seen.begin(), seen.end(), THREAD_PRIORITY_ABOVE_NORMAL), seen.end());
  EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_NORMAL);
}

TEST(WakeupPriorityTest, APreciseWaitLeavesALoweredThreadAlone) {
  // A host that lowered its driver thread (below its render or UI thread) keeps it lowered.
  const normal_priority_after restore;
  ASSERT_TRUE(SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST));
  const std::vector<int> seen = priorities_during_a_precise_wait(0.1, [](HANDLE, int) {});
  ASSERT_FALSE(seen.empty());
  for (const int p : seen)
    EXPECT_EQ(p, THREAD_PRIORITY_LOWEST);
  EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_LOWEST);
}

TEST(WakeupPriorityTest, APriorityChangedDuringAPreciseWaitStands) {
  const normal_priority_after restore;
  ASSERT_TRUE(SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL));
  bool changed = false;
  priorities_during_a_precise_wait(0.1, [&](HANDLE thread, int seen) {
    if (!changed && seen == THREAD_PRIORITY_ABOVE_NORMAL)
      changed = SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL) != 0;
  });
  ASSERT_TRUE(changed);
  EXPECT_EQ(GetThreadPriority(GetCurrentThread()), THREAD_PRIORITY_BELOW_NORMAL);
}
#endif

// ===========================================================================
// Lock waiters and the schedulers' own run loops (docs/STATE_EXEC_LOCKS.md 6.1, 8.7; locks plan
// L1 risks: has_runnable on the sync scheduler)
// ===========================================================================

namespace {

// Programs with one intrinsics context each, on one scheduler.
struct lock_run_world {
  cvc::app app;
  cvc::state &tree;
  std::deque<intrinsics_context> contexts;
  explicit lock_run_world() : tree(cvc::state::instance(app)) {}
  int submit(scheduler_base &sched, const std::string &script) {
    intrinsics_context &ctx = contexts.emplace_back();
    ctx.sched = &sched;
    ctx.root = &tree;
    ctx.proc = make_process();
    environment_ptr env = builtins::make_default_environment();
    register_intrinsics(env, &ctx);
    execute_options opts;
    opts.env = env;
    return sched.execute(script, opts);
  }
};

std::string waiting_on(scheduler_base &sched, int pid) {
  const auto i = sched.get_process_info(pid);
  return i && i->waiting_on ? *i->waiting_on : std::string();
}

} // namespace

// The sync scheduler counts lock waiters among what may still run (a host loop that steps while
// has_runnable() keeps servicing their deadlines); async_scheduler, whose drain services them,
// counts them as it counts message waiters: not.
TEST(SchedulerLocks, HasRunnableCountsLockWaitersOnTheSyncScheduler) {
  {
    lock_run_world w;
    scheduler sched;
    const int h = w.submit(sched, R"((with-lock "k" (msg-recv "go")))");
    const int q = w.submit(sched, R"((with-lock "k" 1))");
    for (int i = 0;
         i < 1000 && (waiting_on(sched, q) != "lock /k" || waiting_on(sched, h) != "msg go"); ++i)
      sched.step();
    ASSERT_EQ(waiting_on(sched, q), "lock /k");
    ASSERT_EQ(waiting_on(sched, h), "msg go");
    EXPECT_TRUE(sched.has_runnable());
    EXPECT_TRUE(sched.check_tables());
  }
  {
    lock_run_world w;
    async_scheduler sched;
    const int h = w.submit(sched, R"((with-lock "k" (msg-recv "go")))");
    const int q = w.submit(sched, R"((with-lock "k" 1))");
    for (int i = 0;
         i < 1000 && (waiting_on(sched, q) != "lock /k" || waiting_on(sched, h) != "msg go"); ++i)
      sched.sync_step();
    ASSERT_EQ(waiting_on(sched, q), "lock /k");
    ASSERT_EQ(waiting_on(sched, h), "msg go");
    EXPECT_FALSE(sched.has_runnable());
    EXPECT_TRUE(sched.check_tables());
  }
}

// A run bounded by steps, left with only a lock waiter whose holder waits for a message and no
// timer set, returns at once (design 6.1), the waiter still waiting.
TEST(SchedulerLocks, BoundedRunReturnsWithOnlyLockWaiters) {
  lock_run_world w;
  scheduler sched;
  const int h = w.submit(sched, R"((with-lock "k" (msg-recv "go")))");
  const int q = w.submit(sched, R"((with-lock "k" 1))");
  const auto t0 = std::chrono::steady_clock::now();
  sched.run(100000);
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::printf("a bounded run left with a lock waiter returned after %.3f s\n", took);
  EXPECT_LT(took, 10.0);
  EXPECT_EQ(waiting_on(sched, q), "lock /k");
  sched.deliver_to_receivers("go", value_t(std::string("go")));
  sched.run(100000);
  EXPECT_TRUE(is_finished(sched.get_process_info(h)->status));
  ASSERT_TRUE(is_finished(sched.get_process_info(q)->status));
  EXPECT_EQ(std::get<int64_t>(sched.get_result(q)->v), 1);
  EXPECT_TRUE(sched.check_tables());
}

// run() with a holder that sleeps: it waits for the sleeper's timer, then the release grants the
// waiter, and run() returns with both done.
TEST(SchedulerLocks, RunWaitsForTheHolderThenGrants) {
  lock_run_world w;
  scheduler sched;
  const int h = w.submit(sched, R"((with-lock "k" (sleep 0.2)))");
  const int q = w.submit(sched, R"((with-lock "k" 7))");
  sched.run(std::nullopt, 20.0);
  ASSERT_TRUE(is_finished(sched.get_process_info(h)->status));
  ASSERT_TRUE(is_finished(sched.get_process_info(q)->status));
  EXPECT_EQ(std::get<int64_t>(sched.get_result(q)->v), 7);
  EXPECT_TRUE(sched.check_tables());
}

// A run whose steps would last longer than the waiter's deadline waits for the deadline (a timer
// of the process table) and times the wait out; the run then returns, its holder still waiting
// for a message.
TEST(SchedulerLocks, RunServicesALockDeadline) {
  lock_run_world w;
  scheduler sched;
  const int h = w.submit(sched, R"((with-lock "k" (msg-recv "go")))");
  const int q =
      w.submit(sched, R"((try (with-lock "k" :timeout 0.2 1) (catch (TimeoutError e) "timeout")))");
  const auto t0 = std::chrono::steady_clock::now();
  sched.run(uint64_t(1) << 40, 20.0);
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::printf("the run timed the lock wait out and returned after %.3f s\n", took);
  ASSERT_TRUE(is_finished(sched.get_process_info(q)->status));
  EXPECT_EQ(std::get<std::string>(sched.get_result(q)->v), "timeout");
  EXPECT_GE(took, 0.2);
  EXPECT_LT(took, 20.0);
  EXPECT_FALSE(is_finished(sched.get_process_info(h)->status));
  EXPECT_TRUE(sched.check_tables());
  sched.kill(h);
}

// ===========================================================================
// The lock port: posts between homes, drained between steps, ending the schedulers' waits
// (protocol 2.3, 5.9; design 8.7; locks plan L3.2)
// ===========================================================================

namespace {

int step_of(scheduler &s) { return s.step(); }
int step_of(async_scheduler &s) { return s.sync_step(); }

detail::lock_post unknown_relevel() {
  detail::lock_post post;
  post.what = detail::lock_post::kind::relevel;
  post.pid = 999999; // no such process: ignored when applied (protocol 5.9)
  return post;
}

// Two schedulers on one manager, stepped by this thread: A's holder releases, the grant for B's
// waiter is a wake posted to B's port, and B's next step drains it and runs the waiter.
template <class A, class B> void a_release_wakes_a_waiter_on_another_home() {
  lock_run_world w;
  const auto mgr = std::make_shared<lock_manager>();
  A a;
  B b;
  a.set_lock_manager(mgr);
  b.set_lock_manager(mgr);
  const int h = w.submit(a, R"((with-lock "k" (msg-recv "go")))");
  const int q = w.submit(b, R"((with-lock "k" 1))");
  for (int i = 0; i < 1000 && (waiting_on(a, h) != "msg go" || waiting_on(b, q) != "lock /k");
       ++i) {
    step_of(a);
    step_of(b);
  }
  ASSERT_EQ(waiting_on(a, h), "msg go");
  ASSERT_EQ(waiting_on(b, q), "lock /k");
  const std::shared_ptr<detail::lock_port> port = b.locks()->port();
  EXPECT_FALSE(port->pending());

  ASSERT_EQ(a.deliver_to_receivers("go", value_t(std::string("go"))), 1);
  for (int i = 0; i < 1000 && !is_finished(a.get_process_info(h)->status); ++i)
    step_of(a);
  ASSERT_TRUE(is_finished(a.get_process_info(h)->status));
  EXPECT_TRUE(port->pending()) << "A's release posted no wake to B's port";
  EXPECT_EQ(waiting_on(b, q), "lock /k") << "the waiter moved before B drained its port";

  // B's next step drains the port first, readies the waiter and steps it.
  EXPECT_EQ(step_of(b), 1);
  EXPECT_FALSE(port->pending());
  EXPECT_NE(waiting_on(b, q), "lock /k");
  for (int i = 0; i < 1000 && !is_finished(b.get_process_info(q)->status); ++i)
    step_of(b);
  ASSERT_TRUE(is_finished(b.get_process_info(q)->status));
  EXPECT_EQ(std::get<int64_t>(b.get_result(q)->v), 1);
  EXPECT_FALSE(port->pending());
  EXPECT_TRUE(a.check_tables());
  EXPECT_TRUE(b.check_tables());
}

} // namespace

TEST(SchedulerLockPort, AReleaseOnOneHomeWakesAWaiterOnAnotherThroughItsPort) {
  {
    SCOPED_TRACE("sync and sync");
    a_release_wakes_a_waiter_on_another_home<scheduler, scheduler>();
  }
  {
    SCOPED_TRACE("async and async");
    a_release_wakes_a_waiter_on_another_home<async_scheduler, async_scheduler>();
  }
  {
    SCOPED_TRACE("sync holder, async waiter");
    a_release_wakes_a_waiter_on_another_home<scheduler, async_scheduler>();
  }
  {
    SCOPED_TRACE("async holder, sync waiter");
    a_release_wakes_a_waiter_on_another_home<async_scheduler, scheduler>();
  }
}

// An async_scheduler blocked in wait_for_work with a long deadline returns when another thread
// posts to its home's port: the port shares the wakeup it blocks on. The drain clears the
// pending flag, so the next wait blocks again rather than returning at once.
TEST(SchedulerLockPort, APostEndsAnAsyncWaitForWork) {
  async_scheduler sched;
  sched.set_lock_manager(std::make_shared<lock_manager>());
  const std::shared_ptr<detail::lock_port> port = sched.locks()->port();
  std::atomic<bool> posted{false};
  std::thread poster([port, &posted] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    posted = port->post(unknown_relevel());
  });
  const auto t0 = std::chrono::steady_clock::now();
  const bool work = sched.wait_for_work(30.0);
  const double waited =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  poster.join();
  std::printf("wait_for_work(30 s), posted to after 50 ms, returned after %.3f s\n", waited);
  EXPECT_TRUE(posted.load());
  EXPECT_TRUE(work);
  EXPECT_LT(waited, 10.0);
  EXPECT_TRUE(port->pending()); // the wait reports the post; the drain applies it
  sched.drain_ingress();
  EXPECT_FALSE(port->pending());
  EXPECT_FALSE(sched.wait_for_work(0.05)) << "a drained port still ended the wait";
}

// A sync run() idle beside a 5 s sleeper returns to its loop when another thread posts to its
// home's port: the loop's next step drains the port. The poster then queues a stop with
// post_control, which ends the run's next wait (a post ends an idle wait too, S0.7). The stop is
// queued only once the port post has returned, so whichever post the run sees first, a step
// drains the port before the stop ends the run. The sleeper is still asleep when run() returns,
// so the posts, not the sleeper's deadline, ended the wait.
TEST(SchedulerLockPort, APostEndsTheSyncIdleWait) {
  scheduler sched;
  const int pid = sched.execute(std::string("(begin 1 2 3)"));
  sched.step();
  ASSERT_TRUE(sched.sleep(pid, 5.0));
  sched.locks(); // a private home first; the replacing one shares the same wakeup
  sched.set_lock_manager(std::make_shared<lock_manager>());
  const std::shared_ptr<detail::lock_port> port = sched.locks()->port();
  std::atomic<bool> posted{false};
  std::thread poster([&sched, port, &posted, pid] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    posted = port->post(unknown_relevel());
    control_cmd stop;
    stop.what = control_cmd::kind::query;
    stop.query = [&sched](scheduler_base &) { sched.stop(); }; // on the scheduler's thread
    sched.post_control(pid, std::move(stop));
  });
  const auto t0 = std::chrono::steady_clock::now();
  sched.run();
  const double took = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  poster.join();
  std::printf("run() beside a 5 s sleeper, posted to after 50 ms, returned after %.3f s\n", took);
  EXPECT_TRUE(posted.load());
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::waiting) << "the sleeper woke";
  EXPECT_FALSE(port->pending()); // the run's step drained it
  EXPECT_TRUE(sched.check_tables());
  sched.kill(pid);
}

namespace {

// set_lock_manager makes the new home before the old one goes, so a refused attach (a
// cross-thread home on a single-mode manager, design 8.3) throws with the old home still in place:
// locks() is the same home on the same manager, and makes no private manager, after the throw.
template <class S> void a_refused_attach_keeps_the_home() {
  lock_run_world w;
  const auto mgr = std::make_shared<lock_manager>(); // single mode
  const auto other = std::make_shared<lock_manager>();
  S sched;
  sched.set_lock_manager(mgr);
  detail::lock_home *const home = sched.locks();
  ASSERT_EQ(home->manager_ptr().get(), mgr.get());
  for (const std::shared_ptr<lock_manager> &target : {mgr, other}) {
    EXPECT_THROW(sched.set_lock_manager(target, lock_attach{true}), std::logic_error);
    EXPECT_EQ(sched.locks(), home);
    EXPECT_EQ(sched.locks()->manager_ptr().get(), mgr.get());
  }
  const std::uint64_t grants = mgr->stats().grants;
  const int pid = w.submit(sched, R"((with-lock "k" 7))");
  for (int i = 0; i < 1000 && !is_finished(sched.get_process_info(pid)->status); ++i)
    step_of(sched);
  ASSERT_TRUE(is_finished(sched.get_process_info(pid)->status));
  EXPECT_EQ(std::get<int64_t>(sched.get_result(pid)->v), 7);
  EXPECT_GT(mgr->stats().grants, grants) << "the with-lock was not granted by the kept manager";
  EXPECT_EQ(other->stats().grants, 0u);
  EXPECT_TRUE(sched.check_tables());
}

} // namespace

// A fresh scheduler has no lock home (design 8.4); locks() or set_lock_manager makes one.
TEST(SchedulerLockPort, HasLockHomeOnceLocksOrSetLockManagerMadeIt) {
  scheduler s1, s2;
  async_scheduler a1, a2;
  EXPECT_FALSE(s1.has_lock_home() || s2.has_lock_home() || a1.has_lock_home() ||
               a2.has_lock_home());
  s1.locks();
  a1.locks();
  s2.set_lock_manager(std::make_shared<lock_manager>());
  a2.set_lock_manager(std::make_shared<lock_manager>());
  EXPECT_TRUE(s1.has_lock_home() && s2.has_lock_home() && a1.has_lock_home() && a2.has_lock_home());
}

namespace {

// lock_waiting_count() and lock_waiting_pids() before, during and after two waits behind one
// holder.
template <class S> void lists_its_lock_waiters() {
  lock_run_world w;
  S sched;
  std::vector<int> pids{-1};
  EXPECT_EQ(sched.lock_waiting_count(), 0u);
  sched.lock_waiting_pids(pids);
  EXPECT_TRUE(pids.empty()); // cleared, though nothing waits
  const int h = w.submit(sched, R"((with-lock "k" (msg-recv "go")))");
  const int q1 = w.submit(sched, R"((with-lock "k" 1))");
  const int q2 = w.submit(sched, R"((with-lock "k" 2))");
  for (int i = 0; i < 1000 && (sched.lock_waiting_count() < 2 || waiting_on(sched, h) != "msg go");
       ++i)
    step_of(sched);
  ASSERT_EQ(waiting_on(sched, h), "msg go");
  EXPECT_EQ(sched.lock_waiting_count(), 2u);
  sched.lock_waiting_pids(pids);
  EXPECT_EQ(pids, (std::vector<int>{q1, q2}));

  ASSERT_EQ(sched.deliver_to_receivers("go", value_t(std::string("go"))), 1);
  for (int i = 0; i < 1000 && !is_finished(sched.get_process_info(q2)->status); ++i)
    step_of(sched);
  ASSERT_TRUE(is_finished(sched.get_process_info(q1)->status));
  ASSERT_TRUE(is_finished(sched.get_process_info(q2)->status));
  EXPECT_EQ(sched.lock_waiting_count(), 0u);
  sched.lock_waiting_pids(pids);
  EXPECT_TRUE(pids.empty());
  EXPECT_TRUE(sched.check_tables());
}

} // namespace

TEST(SchedulerLockPort, ListsItsLockWaiters) {
  {
    SCOPED_TRACE("sync");
    lists_its_lock_waiters<scheduler>();
  }
  {
    SCOPED_TRACE("async");
    lists_its_lock_waiters<async_scheduler>();
  }
}

namespace {

void throw_on_cross_home_note(const detail::lock_note &) {
  throw std::runtime_error("injected: cross_home_note");
}

double seconds_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
}

// What follows the throw on B.
enum class after_throw {
  b2_times_out,       // b1 kept; then b2 waits and times out
  b1_reaped,          // b1 killed and reaped; then b2 waits and times out
  only_a_sleeper_due, // b1 kept, and the only other timer is a sleeper's, set before the throw
};

// Two homes on one manager, stepped by this thread. A's a1 holds "k" shared, parked on a message;
// B's b1 asks for it exclusive with a 0.1 s timeout and queues; A's a2 asks for it shared and
// queues behind b1 (FIFO, protocol 3.1). b1's expiry cancels its ticket, which grants a2: a note
// for A, whose delivery the hook makes throw, so B's wait_expired throws in the middle of its
// pass, b1 not yet timed out. The pass gives b1 a deadline due at once, back on the timer heap:
// - b2_times_out: B's next pass times b1 out, and b2 times out on its own deadline;
// - b1_reaped: b1 is killed and reaped first, so an expiry list still holding it would be read
//   after the free (ASan reports it); b2 times out;
// - only_a_sleeper_due: no other lock waiter ever expires on B, only a 0.5 s sleeper's timer
//   follows; b1 is still timed out by the next pass, not left parked.
template <class S> void a_throwing_wait_expired_keeps_no_stale_expiry(after_throw then) {
  const bool reap = then == after_throw::b1_reaped;
  lock_run_world w;
  const auto mgr = std::make_shared<lock_manager>();
  S a;
  S b;
  a.set_lock_manager(mgr);
  b.set_lock_manager(mgr);
  const std::string timed =
      R"((try (with-lock "k" :timeout 0.1 "granted") (catch (TimeoutError e) "timeout")))";
  const int a1 = w.submit(a, R"((with-lock "k" :shared (msg-recv "go")))");
  for (int i = 0; i < 1000 && waiting_on(a, a1) != "msg go"; ++i)
    step_of(a);
  ASSERT_EQ(waiting_on(a, a1), "msg go");
  const int b1 = w.submit(b, timed);
  for (int i = 0; i < 1000 && waiting_on(b, b1) != "lock /k"; ++i)
    step_of(b);
  ASSERT_EQ(waiting_on(b, b1), "lock /k");
  const int a2 = w.submit(a, R"((with-lock "k" :shared 2))");
  for (int i = 0; i < 1000 && waiting_on(a, a2) != "lock /k"; ++i)
    step_of(a);
  ASSERT_EQ(waiting_on(a, a2), "lock /k");
  int s = -1;
  if (then == after_throw::only_a_sleeper_due) {
    s = w.submit(b, R"((begin (sleep 0.5) "slept"))");
    for (int i = 0; i < 1000 && b.get_process_info(s)->status != process_status::waiting; ++i)
      step_of(b);
    ASSERT_EQ(b.get_process_info(s)->status, process_status::waiting);
  }

  {
    // The hooks are the manager's: B's home, and A's, attached to it, see them.
    const detail::lock_test_hooks hooks{.cross_home_note = throw_on_cross_home_note};
    mgr->set_test_hooks(&hooks);
    struct hooks_guard {
      lock_manager &m;
      ~hooks_guard() { m.set_test_hooks(nullptr); }
    } guard{*mgr};
    bool threw = false;
    for (const auto t0 = std::chrono::steady_clock::now(); !threw && seconds_since(t0) < 10.0;) {
      try {
        step_of(b);
      } catch (const std::runtime_error &) {
        threw = true;
      }
    }
    ASSERT_TRUE(threw) << "b1's expiry never reached the throwing delivery";
  }
  EXPECT_EQ(waiting_on(b, b1), "lock /k"); // the throw cut its timeout short
  EXPECT_TRUE(b.check_tables());
  if (reap) {
    ASSERT_TRUE(b.kill(b1));
    ASSERT_TRUE(b.reap(b1));
  }
  // The process that closes the run: b2, a second timed wait, or the sleeper.
  const int last = then == after_throw::only_a_sleeper_due ? s : w.submit(b, timed);
  const auto done = [&] {
    return is_finished(b.get_process_info(last)->status) &&
           (reap || is_finished(b.get_process_info(b1)->status));
  };
  for (const auto t0 = std::chrono::steady_clock::now(); !done() && seconds_since(t0) < 10.0;)
    step_of(b);
  ASSERT_TRUE(is_finished(b.get_process_info(last)->status));
  EXPECT_EQ(std::get<std::string>(b.get_result(last)->v),
            then == after_throw::only_a_sleeper_due ? "slept" : "timeout");
  if (!reap) {
    ASSERT_TRUE(is_finished(b.get_process_info(b1)->status)) << "b1's expiry was lost";
    EXPECT_EQ(std::get<std::string>(b.get_result(b1)->v), "timeout");
  }
  EXPECT_TRUE(b.check_tables());
  // a2's grant was made, but its wake was the note the hook threw on: a kill ends both.
  EXPECT_TRUE(a.kill(a2));
  EXPECT_TRUE(a.kill(a1));
  EXPECT_TRUE(a.check_tables());
  EXPECT_NO_THROW(mgr->check());
}

} // namespace

TEST(SchedulerLockPort, AThrowingWaitExpiredKeepsNoStaleExpiry) {
  for (const after_throw then :
       {after_throw::b2_times_out, after_throw::b1_reaped, after_throw::only_a_sleeper_due}) {
    SCOPED_TRACE(then == after_throw::b2_times_out ? "b1 kept, b2 times out"
                 : then == after_throw::b1_reaped  ? "b1 reaped, b2 times out"
                                                   : "b1 kept, only a sleeper's timer follows");
    {
      SCOPED_TRACE("sync");
      a_throwing_wait_expired_keeps_no_stale_expiry<scheduler>(then);
    }
    {
      SCOPED_TRACE("async");
      a_throwing_wait_expired_keeps_no_stale_expiry<async_scheduler>(then);
    }
  }
}

TEST(SchedulerLockPort, ARefusedAttachKeepsTheHomeAndManager) {
  {
    SCOPED_TRACE("sync");
    a_refused_attach_keeps_the_home<scheduler>();
  }
  {
    SCOPED_TRACE("async");
    a_refused_attach_keeps_the_home<async_scheduler>();
  }
}

// ===========================================================================
// A root per watch (td 4.8; S0.5): register_watch_handler's root
// ===========================================================================

namespace {

// A counter in the `box` dict the watch handlers bump.
int64_t box_count(const environment_ptr &env, const std::string &key) {
  const value_t *box = env->lookup("box");
  if (!box)
    return -1;
  for (const auto &[k, v] : *std::get<dict_ptr>(box->v))
    if (k == key)
      return std::get<int64_t>(v.v);
  return -1;
}

// A watch registered with a root of its own resolves its path there, and is read only after a
// write under that root: its own change counter, beside the watch root's. The counter goes with
// the last watch under it.
template <class S> void a_watch_resolves_under_its_own_root() {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  tree("wroot.doc.x").value("0");
  tree("x").value("0");
  const boost::shared_ptr<cvc::state> doc = tree.sharedChild("wroot.doc");
  S sched;
  EXPECT_EQ(static_cast<scheduler_base &>(sched).watch_root(), nullptr);
  sched.set_watch_root(&tree);
  // What state-watch asks before it sets a watch root (S0.md section 0, item 20).
  EXPECT_EQ(static_cast<scheduler_base &>(sched).watch_root(), &tree);
  environment_ptr env = builtins::make_default_environment();
  env->set("box", make_dict({{"doc", value_t{int64_t{0}}}, {"top", value_t{int64_t{0}}}}));
  execute_options opts;
  opts.env = env;
  const int pid =
      sched.execute(std::string("(begin (set i 0) (while (< i 1000000) (set i (+ i 1))))"), opts);
  const auto bump = [&env](const std::string &key) {
    auto cls = std::make_shared<closure>();
    cls->body = {parse("(set-attr box \"" + key + "\" (+ (get-attr box \"" + key + "\") 1))")};
    cls->env_snapshot = env;
    return value_t{cls};
  };
  sched.register_watch_handler(pid, 1, bump("doc"), "x", doc); // wroot.doc.x
  sched.register_watch_handler(pid, 2, bump("top"), "x");      // the watch root's x
  const auto steps = [&sched] {
    for (int i = 0; i < 64; ++i)
      step_of(sched);
  };
  steps();
  ASSERT_EQ(box_count(env, "doc"), 0);
  ASSERT_EQ(box_count(env, "top"), 0);

  // A write under the watch root, outside doc: only the watch root's watch is read.
  uint64_t polls = sched.watch_polls();
  tree("x").value("1");
  steps();
  EXPECT_EQ(box_count(env, "top"), 1);
  EXPECT_EQ(box_count(env, "doc"), 0);
  EXPECT_EQ(sched.watch_polls() - polls, 1u) << "a write outside doc read its watch";

  // A write under doc (and so under the watch root too): both are read; the one under doc fires.
  polls = sched.watch_polls();
  tree("wroot.doc.x").value("1");
  steps();
  EXPECT_EQ(box_count(env, "doc"), 1);
  EXPECT_EQ(box_count(env, "top"), 1);
  EXPECT_EQ(sched.watch_polls() - polls, 2u);

  // The watch under doc removed: its counter goes too, and a write under doc reads only the
  // watch root's watch.
  sched.unregister_watch_handler(pid, 1);
  steps();
  polls = sched.watch_polls();
  tree("wroot.doc.x").value("2");
  steps();
  EXPECT_EQ(sched.watch_polls() - polls, 1u);
  EXPECT_EQ(box_count(env, "doc"), 1);
  EXPECT_TRUE(sched.check_tables());
}

// With no watch root at all, a watch with a root of its own is still read (the scheduler used to
// skip every watch then).
template <class S> void a_watch_with_its_own_root_needs_no_watch_root() {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  tree("wroot2.doc.x").value("0");
  const boost::shared_ptr<cvc::state> doc = tree.sharedChild("wroot2.doc");
  S sched;
  environment_ptr env = builtins::make_default_environment();
  env->set("box", make_dict({{"doc", value_t{int64_t{0}}}}));
  execute_options opts;
  opts.env = env;
  const int pid =
      sched.execute(std::string("(begin (set i 0) (while (< i 1000000) (set i (+ i 1))))"), opts);
  auto cls = std::make_shared<closure>();
  cls->body = {parse("(set-attr box \"doc\" (+ (get-attr box \"doc\") 1))")};
  cls->env_snapshot = env;
  sched.register_watch_handler(pid, 1, value_t{cls}, "x", doc);
  for (int i = 0; i < 16; ++i)
    step_of(sched);
  tree("wroot2.doc.x").value("1");
  for (int i = 0; i < 64; ++i)
    step_of(sched);
  EXPECT_EQ(box_count(env, "doc"), 1);
  EXPECT_TRUE(sched.check_tables());
}

} // namespace

TEST(SchedulerWatchRoots, AWatchResolvesUnderItsOwnRoot) {
  {
    SCOPED_TRACE("sync");
    a_watch_resolves_under_its_own_root<scheduler>();
  }
  {
    SCOPED_TRACE("async");
    a_watch_resolves_under_its_own_root<async_scheduler>();
  }
}

TEST(SchedulerWatchRoots, AWatchWithItsOwnRootNeedsNoWatchRoot) {
  {
    SCOPED_TRACE("sync");
    a_watch_with_its_own_root_needs_no_watch_root<scheduler>();
  }
  {
    SCOPED_TRACE("async");
    a_watch_with_its_own_root_needs_no_watch_root<async_scheduler>();
  }
}

namespace {

// R0-mid's scenario: an unchrooted context whose root a host assigns directly (no apply_chroot,
// root_path empty) to a subtree `sub` of the scheduler's root R. Its state-watch sets a watch root
// only on a scheduler without one (S0.md section 0, item 20), which the scheduler tells through
// watch_root(): without that override the watch moved the scheduler to `sub`, whose own
// state_exec subtree then gave its settings and received the scheduler's.
template <class S> void an_unchrooted_watch_keeps_the_schedulers_own_root() {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  tree("state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("1000"));
  tree("sub.state_exec.defaults.parser.max_depth").value(std::string("100"));
  tree("sub.state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("0"));
  S sched;
  sched.set_watch_root(&tree);
  sched.set_id("unchrooted");
  const auto step = [&sched] {
    if constexpr (std::is_same_v<S, async_scheduler>)
      sched.drain_ingress();
    step_of(sched);
  };
  const auto value = [&tree](const std::string &path) { // never makes the node
    cvc::state *node = tree.findDescendant(path);
    return node ? node->value() : std::string();
  };

  process_ptr proc = make_process();
  intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.proc = proc;
  ictx.root = &tree("sub"); // assigned directly: root_path stays empty
  environment_ptr env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  execute_options opts;
  opts.env = env;
  opts.max_time = 60.0;
  const int pid = sched.execute(std::string(R"((begin
      (state-watch "x" (lambda (path val) (state-incr "fired")))
      (state-set "ready" "1")
      (while (not (state-exists "stop")) nil)
      "stopped"))"),
                                opts);
  ictx.pid = pid;
  proc->pid = pid;
  for (int i = 0; i < 100000 && value("sub.ready") != "1"; ++i)
    step();
  ASSERT_EQ(value("sub.ready"), "1");
  tree("state_exec.defaults.parser.max_depth").value(std::string("3")); // after the watcher's read

  EXPECT_EQ(static_cast<scheduler_base &>(sched).watch_root(), &tree) << "the watch moved it";
  const process_ptr probe = make_process();
  EXPECT_EQ(sched.async_steps_per_cpu_ms(*probe), 1000.0);
  if constexpr (std::is_same_v<S, async_scheduler>) {
    EXPECT_THROW(sched.execute(std::string("(+ 1 (+ 2 (+ 3 (+ 4 (+ 5 6)))))")), std::exception);
  } else {
    sched.load_settings();
    EXPECT_EQ(value("state_exec.schedulers.unchrooted.parser.max_depth"), "3");
  }
  EXPECT_EQ(value("state_exec.schedulers.unchrooted.effective.async_steps_per_cpu_ms"), "1000");
  EXPECT_EQ(tree.findDescendant("sub.state_exec.schedulers"), nullptr) << "published under sub";

  // The watch itself resolves under the context's root.
  tree("sub.x").value(std::string("v"));
  for (int i = 0; i < 100000 && value("sub.fired") != "1"; ++i)
    step();
  EXPECT_EQ(value("sub.fired"), "1");
  tree("sub.stop").value(std::string("1"));
  for (int i = 0; i < 100000 && !sched.get_result(pid); ++i)
    step();
  EXPECT_TRUE(sched.get_result(pid).has_value());
  EXPECT_TRUE(sched.check_tables());
}

} // namespace

// R0-mid: an unchrooted context's state-watch keeps the scheduler's own root when the scheduler
// has one (a regression test for watch_root()'s override).
TEST(SchedulerWatchRoots, AnUnchrootedWatchKeepsTheSchedulersOwnRoot) {
  {
    SCOPED_TRACE("sync");
    an_unchrooted_watch_keeps_the_schedulers_own_root<scheduler>();
  }
  {
    SCOPED_TRACE("async");
    an_unchrooted_watch_keeps_the_schedulers_own_root<async_scheduler>();
  }
}

namespace {

// Sets its flag when the node holding it as data is destroyed.
struct gone_flag {
  std::shared_ptr<bool> gone;
  ~gone_flag() { *gone = true; }
};

std::shared_ptr<bool> flag_when_gone(cvc::state &node) {
  auto flag = std::make_shared<bool>(false);
  auto holder = std::make_shared<gone_flag>();
  holder->gone = flag;
  node.data(boost::any(holder));
  return flag;
}

// R0m-memory-1 (R0-mid's probe M1c): a scheduler with no watch root takes an unchrooted context's
// root from its state-watch (S0.md section 0, item 20). No host keeps that root alive, so the
// scheduler does, with its ancestors, for as long as it is the watch root. Here the watch is
// gone, the context with it, and the root's parent deleted: the scheduler still reads its
// settings there, from nodes it holds, and lets go of them (leaf first) when a host gives another
// root. Before, the root was freed by the delete and the next settings read walked freed memory.
template <class S> void a_watch_root_a_step_gave_is_kept() {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  tree("a.sub.state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("7"));
  const std::shared_ptr<bool> a_gone = flag_when_gone(tree("a"));
  const std::shared_ptr<bool> sub_gone = flag_when_gone(tree("a.sub"));
  bool a_gone_when_sub_died = false;
  tree("a.sub").destroyed.connect([&] { a_gone_when_sub_died = *a_gone; });
  S sched; // no watch root
  sched.set_id("kept");
  {
    process_ptr proc = make_process();
    intrinsics_context ictx;
    ictx.sched = &sched;
    ictx.proc = proc;
    ictx.root = &tree("a.sub"); // assigned directly: unchrooted
    environment_ptr env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
    execute_options opts;
    opts.env = env;
    const int pid = sched.execute(
        std::string(R"((begin (state-unwatch (state-watch "x" (lambda (p v) nil))) "ok"))"), opts);
    ictx.pid = pid;
    proc->pid = pid;
    for (int i = 0; i < 10000 && !is_finished(sched.get_process_info(pid)->status); ++i) {
      if constexpr (std::is_same_v<S, async_scheduler>)
        sched.drain_ingress();
      step_of(sched);
    }
    ASSERT_TRUE(sched.get_result(pid).has_value());
    sched.reap(pid);
  } // the context, its root's pins and the process go
  ASSERT_EQ(sched.watch_root(), tree.findDescendant("a.sub"));
  ASSERT_TRUE(tree.removeChild("a")); // nothing else holds a, or a.sub
  ASSERT_FALSE(*sub_gone) << "the scheduler's watch root was freed under it";
  EXPECT_FALSE(*a_gone) << "its parent, which a write there emits through, was freed";
  const process_ptr probe = make_process();
  EXPECT_EQ(sched.async_steps_per_cpu_ms(*probe), 7.0); // read where it was taken from
  sched.set_watch_root(nullptr);                        // a host's call: the hold goes
  EXPECT_TRUE(*sub_gone);
  EXPECT_TRUE(*a_gone);
  EXPECT_FALSE(a_gone_when_sub_died) << "a.sub died after its parent: its _parent dangled";
}

} // namespace

TEST(SchedulerWatchRoots, AWatchRootAStepGaveIsKept) {
  {
    SCOPED_TRACE("sync");
    a_watch_root_a_step_gave_is_kept<scheduler>();
  }
  {
    SCOPED_TRACE("async");
    a_watch_root_a_step_gave_is_kept<async_scheduler>();
  }
}

// --- Stage 0 hazards (td 8.1) ---

namespace {

double seconds_between(std::chrono::steady_clock::time_point a,
                       std::chrono::steady_clock::time_point b) {
  return std::chrono::duration<double>(b - a).count();
}

// A thread that calls sched.stop() once run() has been running for `after`, and records when.
template <class Sched> struct stopper {
  Sched &sched;
  std::chrono::steady_clock::time_point stopped_at{};
  bool saw_running = false;
  std::thread thread;

  stopper(Sched &s, std::chrono::milliseconds after) : sched(s) {
    thread = std::thread([this, after] {
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (!sched.is_running() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
      saw_running = sched.is_running();
      std::this_thread::sleep_for(after);
      stopped_at = std::chrono::steady_clock::now();
      sched.stop();
    });
  }
  ~stopper() {
    if (thread.joinable())
      thread.join();
  }
  void join() { thread.join(); }
};

} // namespace

// HZ-14 (td 8.1, S0.6; TSan): stop() from another thread ends a run(). A busy loop: run() sees the
// flag at its next step. A lone (sleep 5): run() waits in idle_wait, and stop() ends the wait
// (it notifies it; the 10 ms poll is the fallback, so the 0.2 s ceiling below proves the stop is
// seen, not that the notify did it). Either way run() returns, the process is left as it was and
// runs on in the next run(), and the tables hold.
TEST(SchedulerStop, HZ14_StopFromAnotherThreadEndsRun) {
  {
    SCOPED_TRACE("busy loop");
    scheduler sched;
    execute_options opts;
    opts.max_time = 60.0; // a stop that is lost ends the run here instead, and fails the case
    const int pid = sched.execute(std::string("(while #t nil)"), opts);
    stopper<scheduler> s(sched, std::chrono::milliseconds(20));
    const auto t0 = std::chrono::steady_clock::now();
    sched.run();
    const auto t1 = std::chrono::steady_clock::now();
    s.join();
    std::printf("HZ-14 sync busy loop: run() returned %.4f s after stop(), %.3f s in all\n",
                seconds_between(s.stopped_at, t1), seconds_between(t0, t1));
    EXPECT_TRUE(s.saw_running);
    EXPECT_FALSE(sched.is_running());
    const auto info = sched.get_process_info(pid);
    ASSERT_TRUE(info);
    EXPECT_EQ(info->status, process_status::ready);
    EXPECT_GT(info->step_count, 0u);
    EXPECT_TRUE(sched.check_tables());
    EXPECT_LT(seconds_between(t0, t1), 30.0);
    sched.run(100); // it runs on
    EXPECT_GT(sched.get_process_info(pid)->step_count, info->step_count);
    EXPECT_TRUE(sched.kill(pid));
  }
  {
    SCOPED_TRACE("lone sleeper");
    cvc::app app;
    scheduler sched;
    intrinsics_context ictx; // sleep is an intrinsic
    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app);
    ictx.proc = make_process();
    execute_options opts;
    opts.env = builtins::make_default_environment();
    register_intrinsics(opts.env, &ictx);
    const int pid = sched.execute(std::string("(begin (sleep 5) 1)"), opts);
    stopper<scheduler> s(sched, std::chrono::milliseconds(50)); // run() is in idle_wait by then
    const auto t0 = std::chrono::steady_clock::now();
    sched.run();
    const auto t1 = std::chrono::steady_clock::now();
    s.join();
    const double after_stop = seconds_between(s.stopped_at, t1);
    std::printf("HZ-14 sync lone sleeper: run() returned %.4f s after stop(), %.3f s in all\n",
                after_stop, seconds_between(t0, t1));
    EXPECT_TRUE(s.saw_running);
    EXPECT_FALSE(sched.is_running());
    EXPECT_LT(after_stop, 0.2); // not the sleeper's 5 s
    const auto info = sched.get_process_info(pid);
    ASSERT_TRUE(info);
    EXPECT_EQ(info->status, process_status::waiting); // still asleep
    EXPECT_FALSE(sched.get_result(pid).has_value());
    EXPECT_TRUE(sched.check_tables());
    EXPECT_TRUE(sched.kill(pid));
  }
}

namespace {

// A node's value, or "" when it is absent: unlike state::operator(), it never makes the node, so
// probing writes nothing (a write under a watch root counts as a change to poll for).
std::string value_at(cvc::state &root, const std::string &path) {
  cvc::state *node = root.findDescendant(path);
  return node ? node->value() : std::string();
}

template <class Sched> int step_once(Sched &sched) {
  if constexpr (std::is_same_v<Sched, async_scheduler>) {
    sched.drain_ingress();
    return sched.sync_step();
  } else {
    return sched.step();
  }
}

template <class Sched, class Done>
bool step_until(Sched &sched, Done done, int max_steps = 200000) {
  for (int i = 0; i < max_steps && !done(); ++i)
    step_once(sched);
  return done();
}

// How many polls read the watched nodes: what per-root gating saves (S0.5). The counter is
// proposed as watch_polls() on both schedulers; nullopt on a scheduler without it.
template <class Sched> std::optional<uint64_t> watch_polls(const Sched &sched) {
  if constexpr (requires(const Sched &s) { s.watch_polls(); })
    return static_cast<uint64_t>(sched.watch_polls());
  else
    return std::nullopt;
}

// A document's program, as Ariadne runs one: an intrinsics context chrooted at `chroot` on the app
// tree (unchrooted when empty), stepped by the shared `sched`. state-watch registers on the
// context's pid, so each program has its own context.
template <class Sched> struct doc_program {
  Sched &sched;
  process_ptr proc = make_process();
  intrinsics_context ictx;
  environment_ptr env = builtins::make_default_environment();
  int pid = -1;

  doc_program(Sched &s, cvc::state &tree, const std::string &chroot) : sched(s) {
    ictx.sched = &sched;
    ictx.proc = proc;
    apply_chroot(ictx, tree, chroot);
    register_intrinsics(env, &ictx);
  }
  doc_program(const doc_program &) = delete;
  doc_program &operator=(const doc_program &) = delete;

  // Watch "x", counting each event in "fired", say "ready", and loop until the host writes
  // "stop": every path under the chroot.
  void submit_watcher() {
    execute_options opts;
    opts.env = env;
    opts.max_time = 60.0;
    pid = sched.execute(std::string(R"((begin
        (state-watch "x" (lambda (path val) (state-incr "fired")))
        (state-set "ready" "1")
        (while (not (state-exists "stop")) nil)
        "stopped"))"),
                        opts);
    ictx.pid = pid;
    proc->pid = pid;
  }
};

const std::string kDeep = "(+ 1 (+ 2 (+ 3 (+ 4 (+ 5 6)))))"; // deeper than 3

} // namespace

// The watch root (td 4.8, B13; S0.5): a watch keeps its own root, and the scheduler's stays the
// host's, for settings and charging.
template <class Sched> class HazardsWatchRoot : public ::testing::Test {};
TYPED_TEST_SUITE(HazardsWatchRoot, PickOrderSchedulers);

// HZ-7: the host's root says max_depth 3 and a rate of 1000; the document's own state_exec
// subtree says 100 and 0. After the document's chrooted state-watch the host's still apply: an
// async submission deeper than 3 is refused, the rate is 1000, and nothing is published under the
// document. The watch fires on a write to doc.x.
TYPED_TEST(HazardsWatchRoot, HZ07_AChrootedWatchKeepsTheHostsSettings) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("1000"));
  root("doc.state_exec.defaults.parser.max_depth").value(std::string("100"));
  root("doc.state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("0"));
  TypeParam sched;
  sched.set_watch_root(&root);
  sched.set_id("hz07");
  doc_program<TypeParam> doc(sched, root, "doc");
  doc.submit_watcher();
  ASSERT_TRUE(step_until(sched, [&] { return value_at(root, "doc.ready") == "1"; }));
  root("state_exec.defaults.parser.max_depth").value(std::string("3")); // after the watcher's read

  if constexpr (std::is_same_v<TypeParam, async_scheduler>)
    EXPECT_THROW(sched.execute(kDeep), std::exception);
  const process_ptr probe = make_process();
  EXPECT_EQ(sched.async_steps_per_cpu_ms(*probe), 1000.0);
  if constexpr (std::is_same_v<TypeParam, scheduler>) {
    sched.load_settings();
    EXPECT_EQ(value_at(root, "state_exec.schedulers.hz07.parser.max_depth"), "3");
  }
  EXPECT_EQ(value_at(root, "state_exec.schedulers.hz07.effective.async_steps_per_cpu_ms"), "1000");
  EXPECT_EQ(root.findDescendant("doc.state_exec.schedulers"), nullptr);

  root("doc.x").value(std::string("v"));
  EXPECT_TRUE(step_until(sched, [&] { return value_at(root, "doc.fired") == "1"; }));
  root("doc.stop").value(std::string("1"));
  EXPECT_TRUE(step_until(sched, [&] { return sched.get_result(doc.pid).has_value(); }));
}

// HZ-7b: documents A and B each watch "x". A write to B.x fires only B's handler, and one to A.x
// only A's. Today the second state-watch moves the scheduler's root to its document, and both
// watches resolve there.
TYPED_TEST(HazardsWatchRoot, HZ07b_EachDocumentsWatchFiresForItsOwnTree) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  TypeParam sched;
  sched.set_watch_root(&root);
  doc_program<TypeParam> a(sched, root, "A"), b(sched, root, "B");
  a.submit_watcher();
  b.submit_watcher();
  ASSERT_TRUE(step_until(
      sched, [&] { return value_at(root, "A.ready") == "1" && value_at(root, "B.ready") == "1"; }));
  const auto settle = [&] { // each watcher takes many turns: an event queued for it is handled
    for (int i = 0; i < 400; ++i)
      step_once(sched);
  };

  root("B.x").value(std::string("1"));
  EXPECT_TRUE(step_until(sched, [&] { return value_at(root, "B.fired") == "1"; }));
  settle();
  EXPECT_EQ(value_at(root, "A.fired"), "");
  root("A.x").value(std::string("1"));
  EXPECT_TRUE(step_until(sched, [&] { return value_at(root, "A.fired") == "1"; }));
  settle();
  EXPECT_EQ(value_at(root, "B.fired"), "1");

  root("A.stop").value(std::string("1"));
  root("B.stop").value(std::string("1"));
  EXPECT_TRUE(step_until(sched, [&] {
    return sched.get_result(a.pid).has_value() && sched.get_result(b.pid).has_value();
  }));
}

// HZ-7c: the one case that still sets the scheduler's root (S0.md section 0, item 20): an
// unchrooted state-watch on a scheduler with no watch root makes the scheduler read and publish
// its settings there, as today. And per-root gating: a write elsewhere in the app tree does not
// poll a chrooted watch, as the scheduler's poll counter shows; a write under the chroot does.
TYPED_TEST(HazardsWatchRoot, HZ07c_AnUnchrootedWatchSetsTheRootAndPollsAreGatedPerRoot) {
  {
    SCOPED_TRACE("unchrooted, no watch root");
    cvc::app app;
    cvc::state &root = cvc::state::instance(app);
    root("state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("1000"));
    TypeParam sched; // no watch root
    sched.set_id("hz07c");
    const process_ptr probe = make_process();
    EXPECT_EQ(sched.async_steps_per_cpu_ms(*probe), kDefaultAsyncStepsPerCpuMs);
    doc_program<TypeParam> plain(sched, root, "");
    plain.submit_watcher();
    ASSERT_TRUE(step_until(sched, [&] { return value_at(root, "ready") == "1"; }));
    root("state_exec.defaults.parser.max_depth").value(std::string("3"));

    EXPECT_EQ(sched.async_steps_per_cpu_ms(*probe), 1000.0);
    EXPECT_EQ(value_at(root, "state_exec.schedulers.hz07c.effective.async_steps_per_cpu_ms"),
              "1000");
    if constexpr (std::is_same_v<TypeParam, async_scheduler>) {
      EXPECT_THROW(sched.execute(kDeep), std::exception);
    } else {
      sched.load_settings();
      EXPECT_EQ(value_at(root, "state_exec.schedulers.hz07c.parser.max_depth"), "3");
    }
    root("x").value(std::string("v"));
    EXPECT_TRUE(step_until(sched, [&] { return value_at(root, "fired") == "1"; }));
    root("stop").value(std::string("1"));
    EXPECT_TRUE(step_until(sched, [&] { return sched.get_result(plain.pid).has_value(); }));
  }
  {
    SCOPED_TRACE("per-root gating");
    cvc::app app;
    cvc::state &root = cvc::state::instance(app);
    TypeParam sched;
    sched.set_watch_root(&root);
    doc_program<TypeParam> doc(sched, root, "doc");
    doc.submit_watcher();
    ASSERT_TRUE(step_until(sched, [&] { return value_at(root, "doc.ready") == "1"; }));
    for (int i = 0; i < 20; ++i) // the polls the watcher's own writes asked for
      step_once(sched);
    const std::optional<uint64_t> polls = watch_polls(sched);
    ASSERT_TRUE(polls.has_value()) << "the scheduler has no watch_polls() counter (S0.5 adds it)";
    for (int i = 0; i < 10; ++i) {
      root("elsewhere.y").value(std::to_string(i));
      for (int k = 0; k < 5; ++k)
        step_once(sched);
    }
    EXPECT_EQ(watch_polls(sched), polls) << "a write outside the chroot polled its watch";
    root("doc.x").value(std::string("v"));
    EXPECT_TRUE(step_until(sched, [&] { return value_at(root, "doc.fired") == "1"; }));
    EXPECT_GT(watch_polls(sched).value_or(0), *polls);
    root("doc.stop").value(std::string("1"));
    EXPECT_TRUE(step_until(sched, [&] { return sched.get_result(doc.pid).has_value(); }));
  }
}

// --- S3a (T) ---

// Stage 3 (S3-Q6; S3.md S3a.2): process_table::detach takes a live process out of every index,
// and insert_ordered puts one in at its pid's place, whatever pid it brings (a spawn entry's drawn
// pid, an adopted process). check() holds after any sequence of them, the pick order stays pid
// order, and the round-robin index moves past an insert before the next pick.

namespace {

process_ptr s3a_proc(int pid, process_status st = process_status::ready, int priority = 0) {
  auto p = make_process();
  p->pid = pid;
  p->status = st;
  p->priority = priority;
  return p;
}

// The runnable pids of the table's best level, in pid order (a round-robin cycle's visits).
std::vector<int> s3a_best_runnable(const detail::process_table &table, bool by_priority) {
  std::vector<std::pair<int, int>> run; // (priority, pid)
  for (const auto &[pid, p] : table.all())
    if (p->status == process_status::ready || p->status == process_status::running)
      run.emplace_back(by_priority ? p->effective_priority() : 0, pid);
  std::sort(run.begin(), run.end());
  std::vector<int> out;
  for (const auto &[prio, pid] : run)
    if (prio == run.front().first)
      out.push_back(pid);
  return out;
}

} // namespace

TEST(ProcessTableS3a, DetachTakesALiveProcessOutOfEveryIndex) {
  detail::process_table table;
  const auto t0 = std::chrono::steady_clock::now();
  table.insert(s3a_proc(1));
  auto sleeper = s3a_proc(2, process_status::waiting);
  sleeper->wake_time = t0 + std::chrono::seconds(5);
  table.insert(std::move(sleeper));
  auto receiver = s3a_proc(3, process_status::waiting);
  receiver->recv_path = "chan";
  receiver->recv_deadline = t0 + std::chrono::seconds(5);
  table.insert(std::move(receiver));
  auto framer = s3a_proc(4, process_status::waiting);
  framer->awaiting_frame = true;
  table.insert(std::move(framer));
  auto watcher = s3a_proc(5);
  watcher->watch_handlers[1] = {};
  table.insert(std::move(watcher));
  table.insert(lock_waiter(6, t0 + std::chrono::seconds(5)));
  table.insert(s3a_proc(7, process_status::paused));
  table.insert(s3a_proc(8, process_status::killed));
  ASSERT_TRUE(table.check());
  EXPECT_EQ(table.runnable_count(), 2u);
  EXPECT_EQ(table.sleeping_count(), 1u);
  EXPECT_EQ(table.receiving_count(), 1u);
  EXPECT_EQ(table.awaiting_count(), 1u);
  EXPECT_EQ(table.watchers().size(), 1u);
  EXPECT_EQ(table.lock_waiting_count(), 1u);
  EXPECT_EQ(table.timed_count(), 3u);

  EXPECT_EQ(table.detach(99), nullptr); // unknown
  EXPECT_EQ(table.detach(8), nullptr);  // ended: erase's, not detach's
  std::vector<process_ptr> out;
  for (int pid = 1; pid <= 7; ++pid) {
    const std::uint64_t gen = table.generation();
    process_ptr p = table.detach(pid);
    ASSERT_TRUE(p) << pid;
    EXPECT_EQ(p->pid, pid);
    EXPECT_GT(table.generation(), gen) << pid;
    EXPECT_EQ(p->table.slot, process::table_entry::none) << pid;
    EXPECT_FALSE(p->table.queued || p->table.timer || p->table.sleeping) << pid;
    EXPECT_EQ(table.find(pid), nullptr) << pid;
    ASSERT_TRUE(table.check()) << pid;
    out.push_back(std::move(p));
  }
  EXPECT_EQ(table.size(), 1u); // the ended one
  EXPECT_EQ(table.runnable_count(), 0u);
  EXPECT_EQ(table.sleeping_count(), 0u);
  EXPECT_EQ(table.receiving_count(), 0u);
  EXPECT_EQ(table.awaiting_count(), 0u);
  EXPECT_TRUE(table.watchers().empty());
  EXPECT_EQ(table.lock_waiting_count(), 0u);
  EXPECT_EQ(table.timed_count(), 0u);
  EXPECT_FALSE(table.next_timer().has_value()); // the detached ones' timer entries are stale

  // Back in, highest first (each below the ones in already): every index as before.
  for (auto it = out.rbegin(); it != out.rend(); ++it) {
    table.insert_ordered(std::move(*it));
    ASSERT_TRUE(table.check());
  }
  EXPECT_EQ(table.runnable_count(), 2u);
  EXPECT_EQ(table.sleeping_count(), 1u);
  EXPECT_EQ(table.receiving_count(), 1u);
  EXPECT_EQ(table.awaiting_count(), 1u);
  EXPECT_EQ(table.watchers().size(), 1u);
  EXPECT_EQ(table.lock_waiting_count(), 1u);
  EXPECT_EQ(table.timed_count(), 3u);
  EXPECT_EQ(table.next_timer(), t0 + std::chrono::seconds(5));
  int rr = 0;
  EXPECT_EQ((*table.pick_round_robin(rr))->pid, 1);
  EXPECT_EQ((*table.pick_round_robin(rr))->pid, 5);
  EXPECT_EQ((*table.pick_round_robin(rr))->pid, 1);
}

TEST(ProcessTableS3a, TheRoundRobinIndexMovesPastAnInsertBeforeTheNextPick) {
  detail::process_table table;
  for (const int pid : {10, 20, 30, 40})
    table.insert(s3a_proc(pid));
  int rr = 0;
  EXPECT_EQ((*table.pick_round_robin(rr))->pid, 10);
  EXPECT_EQ((*table.pick_round_robin(rr))->pid, 20);
  table.insert_ordered(s3a_proc(15), &rr); // before the next pick (30)
  table.insert_ordered(s3a_proc(35), &rr); // after it
  ASSERT_TRUE(table.check());
  std::vector<int> picks;
  for (int i = 0; i < 7; ++i)
    picks.push_back((*table.pick_round_robin(rr))->pid);
  EXPECT_EQ(picks, (std::vector<int>{30, 35, 40, 10, 15, 20, 30}));
  // At the next pick's place: still the one it would have been, the newcomer after it.
  table.insert_ordered(s3a_proc(33), &rr); // next is 35
  EXPECT_EQ((*table.pick_round_robin(rr))->pid, 35);
  // An index past the count (processes ended since the last pick) is read as the pick reads it.
  for (const int pid : {10, 15, 20})
    table.set_status(*table.find(pid), process_status::terminated);
  rr = 5; // 5 mod 4 runnable (30 33 35 40): the next pick is 33
  table.insert_ordered(s3a_proc(12), &rr);
  EXPECT_EQ((*table.pick_round_robin(rr))->pid, 33);
  // A paused newcomer moves nothing; above every pid it is insert's append, an index in range
  // untouched.
  const int before = rr;
  table.insert_ordered(s3a_proc(31, process_status::paused), &rr);
  EXPECT_EQ(rr, before);
  table.insert_ordered(s3a_proc(99), &rr);
  EXPECT_EQ(rr, before);
  // Appended with the index past the count: read mod the count first, so the next pick stays.
  rr = 9; // 9 mod 6 runnable (12 30 33 35 40 99): the next pick is 35
  table.insert_ordered(s3a_proc(120), &rr);
  EXPECT_EQ((*table.pick_round_robin(rr))->pid, 35);
  EXPECT_TRUE(table.check());
}

TEST(ProcessTableS3a, AnInsertAtAnotherPriorityLevelLeavesTheIndex) {
  detail::process_table table(true);
  for (const int pid : {10, 20, 30})
    table.insert(s3a_proc(pid, process_status::ready, 0));
  int rr = 0;
  EXPECT_EQ((*table.pick_round_robin(rr))->pid, 10);
  table.insert_ordered(s3a_proc(5, process_status::ready, 3), &rr); // a worse level
  EXPECT_EQ(rr, 1);
  EXPECT_EQ((*table.pick_round_robin(rr))->pid, 20);
  table.insert_ordered(s3a_proc(15, process_status::ready, 0), &rr); // the best level, before 30
  EXPECT_EQ((*table.pick_round_robin(rr))->pid, 30);
  table.insert_ordered(s3a_proc(7, process_status::ready, -2), &rr); // a better level: next
  EXPECT_EQ((*table.pick_first())->pid, 7);
  EXPECT_EQ((*table.pick_round_robin(rr))->pid, 7);
  EXPECT_TRUE(table.check());
}

// PT-1's shape (K writes PT-1 itself in state_exec_moves_test): 10^4 random inserts at drawn pids
// among the live ones, mixed with detaches, status and priority changes and erases, under every
// policy. check() holds after each; the pick under priority is the lowest pid of the best
// priority; a round-robin cycle visits each of the best level's runnable processes once, in pid
// order.
TEST(ProcessTableS3a, RandomOrderedInsertsKeepPidOrder) {
  for (const bool by_priority : {false, true}) {
    SCOPED_TRACE(by_priority ? "by priority" : "round robin");
    detail::process_table table(by_priority);
    std::mt19937 rng(by_priority ? 31u : 7u);
    std::set<int> used;
    std::vector<process_ptr> detached;
    int rr = 0;
    const auto now = std::chrono::steady_clock::now();
    int inserts = 0;
    for (int op = 0; inserts < 10000; ++op) {
      const int kind = static_cast<int>(rng() % 100);
      std::vector<process *> all;
      for (const auto &[pid, pp] : table.all())
        all.push_back(pp.get());
      std::sort(all.begin(), all.end(),
                [](const process *a, const process *b) { return a->pid < b->pid; });
      const bool grow = table.size() < 300; // keeps check()'s O(n) walks short
      if (all.empty() || (kind < 40 && grow)) {
        // A drawn pid (among the live ones, mostly), or a detached process coming back.
        process_ptr p;
        if (!detached.empty() && rng() % 4 == 0) {
          p = std::move(detached.back());
          detached.pop_back();
        } else {
          int pid = 0;
          do
            pid = 1 + static_cast<int>(rng() % 50000);
          while (used.count(pid));
          used.insert(pid);
          p = s3a_proc(pid, rng() % 5 == 0 ? process_status::paused : process_status::ready,
                       static_cast<int>(rng() % 3) - 1);
          if (rng() % 6 == 0) {
            p->status = process_status::waiting;
            p->wake_time = now + std::chrono::milliseconds(rng() % 1000);
          }
        }
        // Without the index now and then: the index's shift is the dedicated test's.
        table.insert_ordered(std::move(p), rng() % 2 ? &rr : nullptr);
        ++inserts;
      } else if (kind < 55) {
        process &p = *all[rng() % all.size()];
        if (is_finished(p.status)) {
          ASSERT_EQ(table.detach(p.pid), nullptr);
          ASSERT_TRUE(table.erase(p.pid));
        } else {
          process_ptr out = table.detach(p.pid);
          ASSERT_TRUE(out);
          detached.push_back(std::move(out));
        }
      } else if (kind < 80) {
        process &p = *all[rng() % all.size()];
        if (is_finished(p.status))
          continue;
        const process_status st = kStatuses[rng() % std::size(kStatuses)];
        p.wake_time.reset();
        p.recv_path.reset();
        p.recv_deadline.reset();
        p.awaiting_frame = false;
        if (st == process_status::waiting) {
          if (rng() % 2)
            p.recv_path = "chan." + std::to_string(rng() % 3);
          else
            p.awaiting_frame = true;
        }
        table.set_status(p, st);
      } else if (kind < 88) {
        process &p = *all[rng() % all.size()];
        p.priority = static_cast<int>(rng() % 3) - 1;
        table.update(p);
      } else {
        const std::vector<int> best = s3a_best_runnable(table, by_priority);
        if (best.empty()) {
          ASSERT_EQ(table.pick_first(), nullptr);
          continue;
        }
        ASSERT_EQ((*table.pick_first())->pid, best.front()) << "op " << op;
        // One cycle from wherever the index is: each once, in pid order, rotated.
        std::vector<int> cycle;
        for (std::size_t i = 0; i < best.size(); ++i)
          cycle.push_back((*table.pick_round_robin(rr))->pid);
        const auto first = std::find(best.begin(), best.end(), cycle.front());
        ASSERT_NE(first, best.end()) << "op " << op;
        std::vector<int> rotated(first, best.end());
        rotated.insert(rotated.end(), best.begin(), first);
        ASSERT_EQ(cycle, rotated) << "op " << op;
      }
      ASSERT_TRUE(table.check()) << "op " << op;
    }
  }
}

// --- No memory: process_table's changes commit whole ---

// An insert (execute's, a fork's, a restore's, which may bring a parked process), an ordered
// insert (a move's adopt, a spawn entry, a restore at a kept pid), an update, a wake and a
// hand-over of waiters that run out of memory at any of their allocations (bad_alloc, from the
// test-only fault hook) leave the indexes as they were: check() holds, every count is unchanged,
// and a newcomer is in no index. (skeptic1 N-2 argued it for insert_ordered's append path; these
// sweep it.) Before, an insert could leave its newcomer in the map with no slot, a slot or wait
// position one past the end of its vector, or a process out of the run queue its fields put it in.

namespace {

using oom_clock = std::chrono::steady_clock;

// What the indexes show, as text for readable failures.
std::string oom_view(const detail::process_table &t) {
  const std::optional<int> best = t.best_runnable();
  return "size " + std::to_string(t.size()) + ", runnable " + std::to_string(t.runnable_count()) +
         ", sleeping " + std::to_string(t.sleeping_count()) + ", receiving " +
         std::to_string(t.receiving_count()) + ", timed " + std::to_string(t.timed_count()) +
         ", awaiting " + std::to_string(t.awaiting_count()) + ", watchers " +
         std::to_string(t.watchers().size()) + ", lock waiting " +
         std::to_string(t.lock_waiting_count()) + ", lock expired " +
         std::to_string(t.lock_expired_count()) + ", best " +
         (best ? std::to_string(*best) : std::string("none"));
}

// The shapes a process is put in or changed to: each enters other indexes.
enum class oom_kind {
  ready,
  ready_new_level, // a priority no level has yet (by priority)
  paused,
  receiver_new_channel, // a channel nobody waits on, named past a short-string buffer
  receiver_old_channel, // with a deadline
  sleeper,
  frame_waiter,
  watcher,
  ended,
};
const oom_kind kOomKinds[] = {oom_kind::ready,
                              oom_kind::ready_new_level,
                              oom_kind::paused,
                              oom_kind::receiver_new_channel,
                              oom_kind::receiver_old_channel,
                              oom_kind::sleeper,
                              oom_kind::frame_waiter,
                              oom_kind::watcher,
                              oom_kind::ended};
const char *const kOomKindNames[] = {"ready",
                                     "ready at a new level",
                                     "paused",
                                     "receiver on a new channel",
                                     "receiver on an old channel",
                                     "sleeper",
                                     "frame waiter",
                                     "watcher",
                                     "ended"};

// The fields oom_shape sets: what an update's caller changes, and puts back after a failure.
struct oom_fields {
  process_status status = process_status::ready;
  int priority = 0;
  std::optional<std::string> recv_path;
  std::optional<oom_clock::time_point> recv_deadline, wake_time;
  bool awaiting_frame = false;
  std::unordered_map<int, process::watch_handler_entry> watch_handlers;

  static oom_fields of(const process &p) {
    return {p.status,    p.priority,       p.recv_path,     p.recv_deadline,
            p.wake_time, p.awaiting_frame, p.watch_handlers};
  }
  void put(process &p) const {
    p.status = status;
    p.priority = priority;
    p.recv_path = recv_path;
    p.recv_deadline = recv_deadline;
    p.wake_time = wake_time;
    p.awaiting_frame = awaiting_frame;
    p.watch_handlers = watch_handlers;
  }
};

oom_fields oom_shape(oom_kind k, oom_clock::time_point t0) {
  oom_fields f;
  const auto later = t0 + std::chrono::hours(1);
  switch (k) {
  case oom_kind::ready:
    break;
  case oom_kind::ready_new_level:
    f.priority = 7;
    break;
  case oom_kind::paused:
    f.status = process_status::paused;
    break;
  case oom_kind::receiver_new_channel:
    f.status = process_status::waiting;
    f.recv_path = "oom.a-channel-nobody-waits-on-yet";
    break;
  case oom_kind::receiver_old_channel:
    f.status = process_status::waiting;
    f.recv_path = "oom.old";
    f.recv_deadline = later;
    break;
  case oom_kind::sleeper:
    f.status = process_status::waiting;
    f.wake_time = later;
    break;
  case oom_kind::frame_waiter:
    f.status = process_status::waiting;
    f.awaiting_frame = true;
    break;
  case oom_kind::watcher:
    f.watch_handlers[1] = {};
    break;
  case oom_kind::ended:
    f.status = process_status::killed;
    break;
  }
  return f;
}

process_ptr oom_proc(int pid, oom_kind k, oom_clock::time_point t0) {
  auto p = make_process();
  p->pid = pid;
  oom_shape(k, t0).put(*p);
  return p;
}

// n processes at pids 10, 20, ...: the old kinds in turn, every third ended after its insert (dead
// slots in the run queue).
void oom_fill(detail::process_table &t, int n, oom_clock::time_point t0) {
  static const oom_kind kinds[] = {
      oom_kind::ready,   oom_kind::paused,       oom_kind::receiver_old_channel,
      oom_kind::sleeper, oom_kind::frame_waiter, oom_kind::watcher,
      oom_kind::ended,   oom_kind::ready};
  for (int i = 0; i < n; ++i) {
    process &p = *t.insert(oom_proc(10 * (i + 1), kinds[i % 8], t0));
    if (i % 3 == 2 && !is_finished(p.status))
      t.set_status(p, process_status::killed);
  }
}

} // namespace

TEST(ProcessTableOom, AnInsertThatRunsOutLeavesTheTableAsItWas) {
  const auto t0 = oom_clock::now();
  std::size_t failures = 0;
  for (const bool by_priority : {false, true})
    for (int n = 0; n < 24; ++n)
      for (std::size_t ki = 0; ki < std::size(kOomKinds); ++ki) {
        SCOPED_TRACE(std::string(by_priority ? "by priority" : "round robin") + ", " +
                     std::to_string(n) + " before, a " + kOomKindNames[ki]);
        detail::process_table t(by_priority);
        oom_fill(t, n, t0);
        const int pid = 10 * (n + 1);
        const process_ptr p = oom_proc(pid, kOomKinds[ki], t0);
        const std::string before = oom_view(t);
        failures += cvc_test::sweep_alloc_faults([&] { t.insert(p); },
                                                 [&](std::size_t) {
                                                   EXPECT_EQ(oom_view(t), before);
                                                   EXPECT_EQ(t.find(pid), nullptr);
                                                   EXPECT_TRUE(t.check());
                                                 });
        EXPECT_EQ(t.find(pid), p.get());
        EXPECT_TRUE(t.check());
        if (HasFailure())
          return;
      }
  if (failures == 0)
    GTEST_SKIP() << "no allocation failed: the fault hook does not reach this build";
}

TEST(ProcessTableOom, AnOrderedInsertThatRunsOutLeavesTheTableAsItWas) {
  // At a pid among the live ones (the insert at its place) and above them (the append).
  const auto t0 = oom_clock::now();
  std::size_t failures = 0;
  for (const bool by_priority : {false, true})
    for (const bool among : {true, false})
      for (int n = 0; n < 24; ++n)
        for (std::size_t ki = 0; ki < std::size(kOomKinds); ++ki) {
          SCOPED_TRACE(std::string(by_priority ? "by priority" : "round robin") + ", " +
                       (among ? "among " : "above ") + std::to_string(n) + ", a " +
                       kOomKindNames[ki]);
          detail::process_table t(by_priority);
          oom_fill(t, n, t0);
          const int pid = among ? 5 + 10 * (n / 2) : 10 * (n + 1) + 5;
          const process_ptr p = oom_proc(pid, kOomKinds[ki], t0);
          const std::string before = oom_view(t);
          int rr = 3;
          failures += cvc_test::sweep_alloc_faults([&] { t.insert_ordered(p, &rr); },
                                                   [&](std::size_t) {
                                                     EXPECT_EQ(oom_view(t), before);
                                                     EXPECT_EQ(t.find(pid), nullptr);
                                                     EXPECT_TRUE(t.check());
                                                   });
          EXPECT_EQ(t.find(pid), p.get());
          EXPECT_TRUE(t.check());
          if (HasFailure())
            return;
        }
  if (failures == 0)
    GTEST_SKIP() << "no allocation failed: the fault hook does not reach this build";
}

TEST(ProcessTableOom, AnUpdateThatRunsOutLeavesTheIndexesAsTheyWere) {
  // A process changed from one shape to another; after a failure its caller puts its fields back,
  // and the indexes agree with them as they were.
  const auto t0 = oom_clock::now();
  std::size_t failures = 0;
  for (const bool by_priority : {false, true})
    for (int n = 0; n < 12; ++n)
      for (std::size_t fi = 0; fi < std::size(kOomKinds); ++fi)
        for (std::size_t ki = 0; ki < std::size(kOomKinds); ++ki) {
          if (fi == ki || kOomKinds[fi] == oom_kind::ended)
            continue;
          SCOPED_TRACE(std::string(by_priority ? "by priority" : "round robin") + ", " +
                       std::to_string(n) + " others, a " + kOomKindNames[fi] + " becomes a " +
                       kOomKindNames[ki]);
          detail::process_table t(by_priority);
          oom_fill(t, n, t0);
          const int pid = 10 * (n + 1);
          process &s = *t.insert(oom_proc(pid, kOomKinds[fi], t0));
          const oom_fields was = oom_fields::of(s);
          const oom_fields to = oom_shape(kOomKinds[ki], t0);
          const std::string before = oom_view(t);
          to.put(s);
          failures += cvc_test::sweep_alloc_faults([&] { t.update(s); },
                                                   [&](std::size_t) {
                                                     was.put(s); // the caller's part
                                                     EXPECT_EQ(oom_view(t), before);
                                                     EXPECT_TRUE(t.check());
                                                     to.put(s);
                                                   });
          EXPECT_TRUE(t.check());
          if (HasFailure())
            return;
        }
  if (failures == 0)
    GTEST_SKIP() << "no allocation failed: the fault hook does not reach this build";
}

TEST(ProcessTableOom, AWakeThatRunsOutLeavesTheWaitItHadNotEnded) {
  // A sleeper at a priority no level has, a timed wait on a channel of its own, and a lock wait,
  // all due. Each is woken whole or left as it was, still due: the wakes that run out are taken up
  // by the next, and every one ends once.
  const auto t0 = oom_clock::now();
  std::size_t failures = 0;
  for (const bool by_priority : {false, true})
    for (int n = 0; n < 12; ++n) {
      SCOPED_TRACE(std::string(by_priority ? "by priority" : "round robin") + ", " +
                   std::to_string(n) + " others");
      detail::process_table t(by_priority);
      oom_fill(t, n, t0);
      const int base = 10 * (n + 1);
      auto sleeper = oom_proc(base, oom_kind::sleeper, t0);
      sleeper->priority = 5;
      sleeper->wake_time = t0;
      t.insert(std::move(sleeper));
      auto timed = oom_proc(base + 1, oom_kind::receiver_new_channel, t0);
      timed->recv_deadline = t0;
      t.insert(std::move(timed));
      auto locker = oom_proc(base + 2, oom_kind::ready, t0);
      locker->status = process_status::waiting;
      locker->lock_waiting = true;
      locker->lock_deadline = t0;
      t.insert(std::move(locker));
      std::vector<process *> expired;
      std::size_t woken = 0;
      failures += cvc_test::sweep_alloc_faults([&] { woken += t.wake_due(t0, &expired); },
                                               [&](std::size_t) { EXPECT_TRUE(t.check()); });
      EXPECT_EQ(t.find(base)->status, process_status::ready);
      EXPECT_EQ(t.find(base + 1)->status, process_status::ready);
      EXPECT_FALSE(t.find(base + 1)->recv_path.has_value());
      ASSERT_EQ(expired.size(), 1u);
      EXPECT_EQ(expired[0], t.find(base + 2));
      EXPECT_FALSE(t.find(base + 2)->lock_deadline.has_value());
      EXPECT_TRUE(t.check());
      if (HasFailure())
        return;
    }
  if (failures == 0)
    GTEST_SKIP() << "no allocation failed: the fault hook does not reach this build";
}

TEST(ProcessTableOom, AHandOverOfWaitersThatRunsOutLeavesThemWaiting) {
  // take_receivers, take_awaiting and take_lock_expired: a failure hands over none of them.
  const auto t0 = oom_clock::now();
  std::size_t failures = 0;
  for (int m = 1; m < 20; ++m) {
    SCOPED_TRACE(std::to_string(m) + " of each");
    detail::process_table t;
    for (int i = 0; i < m; ++i) {
      t.insert(oom_proc(10 * i + 1, oom_kind::receiver_old_channel, t0));
      t.insert(oom_proc(10 * i + 2, oom_kind::frame_waiter, t0));
      auto locker = oom_proc(10 * i + 3, oom_kind::ready, t0);
      locker->status = process_status::waiting;
      locker->lock_waiting = true;
      locker->lock_deadline = t0;
      t.insert(std::move(locker));
    }
    ASSERT_EQ(t.wake_due(t0), static_cast<std::size_t>(m)); // flagged, with no vector
    ASSERT_EQ(t.lock_expired_count(), static_cast<std::size_t>(m));
    const std::string before = oom_view(t);
    std::vector<process *> out;
    const auto none_handed = [&](std::size_t) {
      EXPECT_TRUE(out.empty());
      EXPECT_EQ(oom_view(t), before);
      EXPECT_TRUE(t.check());
    };
    failures +=
        cvc_test::sweep_alloc_faults([&] { t.take_receivers("oom.old", out); }, none_handed);
    EXPECT_EQ(out.size(), static_cast<std::size_t>(m));
    for (process *p : out) { // the caller's part
      p->recv_path.reset();
      p->recv_deadline.reset();
      t.set_status(*p, process_status::ready);
    }
    out.clear();
    EXPECT_TRUE(t.check());
    const std::string before_frames = oom_view(t);
    failures += cvc_test::sweep_alloc_faults([&] { t.take_awaiting(out); },
                                             [&](std::size_t) {
                                               EXPECT_TRUE(out.empty());
                                               EXPECT_EQ(oom_view(t), before_frames);
                                               EXPECT_TRUE(t.check());
                                             });
    EXPECT_EQ(out.size(), static_cast<std::size_t>(m));
    for (process *p : out) {
      p->awaiting_frame = false;
      t.set_status(*p, process_status::ready);
    }
    out.clear();
    EXPECT_TRUE(t.check());
    const std::string before_locks = oom_view(t);
    failures += cvc_test::sweep_alloc_faults([&] { t.take_lock_expired(out); },
                                             [&](std::size_t) {
                                               EXPECT_TRUE(out.empty());
                                               EXPECT_EQ(oom_view(t), before_locks);
                                               EXPECT_TRUE(t.check());
                                             });
    EXPECT_EQ(out.size(), static_cast<std::size_t>(m));
    EXPECT_EQ(t.lock_expired_count(), 0u);
    EXPECT_TRUE(t.check());
    if (HasFailure())
      return;
  }
  if (failures == 0)
    GTEST_SKIP() << "no allocation failed: the fault hook does not reach this build";
}

// --- S2c (F2) ---

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/exec_router.h>

// R2a N-3: the publish at a run loop's end with the router turned off drops the pending counts
// published while it was on (MS-11). Its swap's empty map allocates on MSVC; out of memory there,
// the drop must not throw out of the run loop (publish_info's contract): the counts go, cleared
// under the lock. Before, the bad_alloc left sync_run_steps. A build whose drop allocates nothing
// (libstdc++'s empty map) or whose fault hook reaches nothing skips.
TEST(PublishPendingF2, TheRouterOffDropNeverThrows) {
  cvc::app app;
  async_scheduler &g0 = app.exec_scheduler();
  ASSERT_TRUE(g0.post_message("q.k", value_t(std::string("a"))));
  ASSERT_TRUE(g0.post_message("q.k", value_t(std::string("b"))));
  exec_group::options o;
  o.name = "p";
  o.app = &app;
  o.channel_prefixes = {"p"};
  auto p = std::make_unique<exec_group>(std::move(o)); // the router on
  ASSERT_TRUE(app.exec_router().active());
  g0.drain_ingress();
  g0.sync_run_steps(0); // a run loop's end: published
  ASSERT_EQ(g0.published_pending("q.k"), 2u);
  p.reset(); // off
  ASSERT_FALSE(app.exec_router().active());
  g0.drain_ingress();

  bool threw = false;
  cvc_test::alloc_fault::arm(0); // every allocation fails
  try {
    g0.sync_run_steps(0);
  } catch (const std::bad_alloc &) {
    threw = true;
  }
  const std::size_t failed = cvc_test::alloc_fault::disarm();
  EXPECT_FALSE(threw) << "the drop's bad_alloc left the run loop";
  if (failed == 0 && !threw)
    GTEST_SKIP() << "no allocation failed: the drop allocates nothing here, or the fault hook "
                    "does not reach this build";
  EXPECT_EQ(g0.published_pending("q.k"), 0u) << "kept with the router off";
  EXPECT_EQ(g0.pending_message_count("q.k"), 2u);
  g0.sync_run_steps(0); // and the next run loop is as any
  EXPECT_EQ(g0.published_pending("q.k"), 0u);
}

// R2b N-4: ingress_stats' fields are appended (S2.md section 8), so a positional aggregate or a
// structured binding of the older ones stays as it was: S2c's priority_refused, the newest, is
// the last, and ingress_counters() fills it. Before, it sat between control_refused and
// throw_dropped (a build of this test fails).
static_assert(offsetof(async_scheduler::ingress_stats, priority_refused) + sizeof(std::uint64_t) ==
                  sizeof(async_scheduler::ingress_stats),
              "ingress_stats::priority_refused is not its last field");
static_assert(offsetof(async_scheduler::ingress_stats, destroy_dropped) <
                  offsetof(async_scheduler::ingress_stats, priority_refused),
              "ingress_stats::priority_refused is not after destroy_dropped");
TEST(IngressStatsF2, PriorityRefusedIsTheLastField) {
  async_scheduler s;
  const async_scheduler::ingress_stats c = s.ingress_counters();
  EXPECT_EQ(c.priority_refused, 0u);
  EXPECT_EQ(c.destroy_dropped, 0u);
}

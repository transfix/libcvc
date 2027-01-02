// IO-1, the scheduler part (docs/roadmap/ARIADNE_STDIO.md 5.3, 6.1; channel_flow.h): a channel's
// end (msg-close), its capacity and full policy (drop, refuse, wait), the parked sender, and
// (msg-stats). Each case runs on both schedulers: the sync one (cvc exec, the coordinator) and the
// async stackless one (Ariadne).

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <cvc/state/state_message.h>
#include <cvc/state/state_message_bus.h>
#include <functional>
#include <gtest/gtest.h>
#include <mutex>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

namespace {

using namespace cvc::state_exec;

template <class S> class ChannelFlow : public ::testing::Test {
protected:
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  S sched;
  memory_tracker tracker;
  intrinsics_context ictx;
  environment_ptr env;

  void SetUp() override {
    sched.set_watch_root(&tree);
    ictx.sched = &sched;
    ictx.tracker = &tracker;
    ictx.proc = make_process();
    apply_chroot(ictx, tree, "doc");
    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }

  static constexpr bool kSync = std::is_same_v<S, scheduler>;

  std::string key(const std::string &name) const { return resolve_channel_key("doc", name); }

  // Runs `script` with (why r): a msg-send reply's reason, or "ok" when it has none (its status
  // is the state bus's, which IO-1 leaves alone).
  int start(const std::string &script, execute_options opts = {}) {
    opts.env = env;
    return sched.execute(
        "(begin (defun why (r) (try (get-attr r \"reason\") (catch (KeyError e) \"ok\"))) " +
            script + ")",
        opts);
  }

  // Run until nothing can run (parked processes stay parked).
  void run() {
    if constexpr (kSync)
      sched.run(1000000, 5.0);
    else
      sched.sync_run(1000000, 5.0);
  }

  // Run, waiting for timers, until `pid` has ended or `seconds` passed.
  void run_until_done(int pid, double seconds) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < until) {
      const std::optional<process_info> info = sched.get_process_info(pid);
      if (!info || is_finished(info->status))
        return;
      if constexpr (kSync) {
        sched.run(std::nullopt, 0.05);
      } else {
        sched.wait_for_work(0.05);
        sched.drain_ingress();
        sched.sync_run(1000000, 1.0);
      }
    }
  }

  std::string text(int pid) const {
    const std::optional<value_t> r = sched.get_result(pid);
    if (!r)
      return "<no result: " + sched.get_exit_error(pid).value_or("none") + ">";
    if (const auto *s = std::get_if<std::string>(&r->v))
      return *s;
    return "<not a string: " + r->type_name() + ">";
  }

  std::string error(int pid) const { return sched.get_exit_error(pid).value_or(""); }

  process_status status(int pid) const {
    const std::optional<process_info> info = sched.get_process_info(pid);
    return info ? info->status : process_status::terminated;
  }

  std::string waiting_on(int pid) const {
    const std::optional<process_info> info = sched.get_process_info(pid);
    return info && info->waiting_on ? *info->waiting_on : std::string();
  }
};

using Schedulers = ::testing::Types<scheduler, async_scheduler>;
TYPED_TEST_SUITE(ChannelFlow, Schedulers);

// --- R8: a channel with no policy and no end keeps today's path, and the scheduler no state ---

// 5.3 item 4: the sender's scope is on a declared channel's envelopes, open and parked, and an
// undeclared one keeps today's (R8).
TYPED_TEST(ChannelFlow, ADeclaredChannelsMessagesCarryTheirSendersScope) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  this->start(R"S((begin (msg-send "p" "a") (msg-send "p" "b")))S"); // the second parks
  const int r = this->start(R"S((begin
    (defun scope-of (m) (try (get-attr m "scope") (catch (KeyError e) "none")))
    (msg-send "q" "c")
    (set a (msg-recv "p")) (set b (msg-recv "p")) (set c (msg-recv "q"))
    (json-encode (list (scope-of a) (scope-of b) (scope-of c)))))S");
  this->run();
  EXPECT_EQ(this->text(r), R"(["doc","doc","none"])");
}

TYPED_TEST(ChannelFlow, AnUndeclaredChannelKeepsTodaysCapAndNoState) {
  const int pid = this->start(R"S((begin
    (set i 0)
    (while (< i 1030) (begin (msg-send "q" "x") (set i (+ i 1))))
    (msg-recv "q")
    "done"))S");
  this->run();
  EXPECT_EQ(this->text(pid), "done");
  EXPECT_EQ(this->sched.pending_message_count(this->key("q")), 1023u); // 1024 kept, one taken
  const channel_stats s = this->sched.get_channel_stats(this->key("q"));
  EXPECT_FALSE(s.state) << "an undeclared, open channel makes no state";
  EXPECT_FALSE(s.declared);
  EXPECT_EQ(s.queued, 1023u);
}

TYPED_TEST(ChannelFlow, MsgStatsOfAnUndeclaredChannelReadsItsQueue) {
  const int pid = this->start(R"S((begin
    (msg-send "q" "abc")
    (msg-send "q" "de")
    (let ((s (msg-stats "q")))
      (json-encode (list (get-attr s "queued") (get-attr s "bytes") (get-attr s "declared")
                         (get-attr s "closed") (get-attr s "full") (get-attr s "capacity")
                         (get-attr s "unit"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"([2,5,false,false,"drop",1024,"messages"])");
}

// --- An end: msg-close ---

TYPED_TEST(ChannelFlow, ADoneCloseIsDrainedThenGivesNil) {
  const int pid = this->start(R"S((begin
    (msg-send "c" "a")
    (msg-send "c" "b")
    (let ((first (msg-close "c")) (again (msg-close "c")))
      (json-encode (list first again
                         (get-attr (msg-recv "c") "payload")
                         (get-attr (msg-recv "c") "payload")
                         (msg-recv "c")
                         (msg-recv "c"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"([true,false,"a","b",null,null])");
}

TYPED_TEST(ChannelFlow, AnotherCodeIsDrainedThenRaisesWithItsCodeAndReason) {
  const int pid = this->start(R"S((begin
    (msg-send "c" "a")
    (msg-close "c" "gone" "the reader left")
    (let ((first (get-attr (msg-recv "c") "payload")))
      (try (msg-recv "c")
        (catch (RuntimeError e)
          (json-encode (list first (get-attr e "code") (get-attr e "reason")
                             (get-attr e "message"))))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["a","gone","the reader left","msg-recv: gone: the reader left"])");
}

TYPED_TEST(ChannelFlow, ACloseCodeMustBeOneOfRoomStreamClosesCodes) {
  const int pid =
      this->start(R"S((try (msg-close "c" "later") (catch (ValueError e) "refused")))S");
  this->run();
  EXPECT_EQ(this->text(pid), "refused");
  EXPECT_FALSE(this->sched.get_channel_stats(this->key("c")).closed);
}

TYPED_TEST(ChannelFlow, ASendToAClosedChannelReturnsClosed) {
  const int pid = this->start(R"S((begin
    (msg-close "c")
    (let ((r (msg-send "c" "x")))
      (json-encode (list (get-attr r "status") (get-attr r "reason") (msg-pending "c"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["error","closed",0])");
  const channel_stats s = this->sched.get_channel_stats(this->key("c"));
  EXPECT_TRUE(s.state);
  EXPECT_TRUE(s.closed);
  EXPECT_EQ(s.end.code, "done");
}

TYPED_TEST(ChannelFlow, ACloseWakesEveryReceiverParkedOnTheKey) {
  const int a = this->start(R"S((begin (set m (msg-recv "c")) (json-encode (list m))))S");
  const int b = this->start(R"S((begin (set m (msg-recv "c")) (json-encode (list m))))S");
  this->run();
  ASSERT_EQ(this->waiting_on(a), "msg " + this->key("c"));
  ASSERT_EQ(this->waiting_on(b), "msg " + this->key("c"));
  const int closer = this->start(R"S((msg-close "c"))S");
  this->run();
  EXPECT_EQ(this->text(a), "[null]");
  EXPECT_EQ(this->text(b), "[null]");
  (void)closer;
}

TYPED_TEST(ChannelFlow, ACloseWithACodeMakesEachParkedReceiverRaise) {
  const char *recv = R"S((try (begin (msg-recv "c") "no raise")
    (catch (RuntimeError e) (str-concat (get-attr e "code") ":" (get-attr e "reason")))))S";
  const int a = this->start(recv);
  const int b = this->start(recv);
  this->run();
  ASSERT_EQ(this->waiting_on(a), "msg " + this->key("c"));
  this->start(R"S((msg-close "c" "error" "the producer failed"))S");
  this->run();
  EXPECT_EQ(this->text(a), "error:the producer failed");
  EXPECT_EQ(this->text(b), "error:the producer failed");
}

TYPED_TEST(ChannelFlow, AnUncaughtCloseErrorFailsTheReceiver) {
  const int a = this->start(R"S((begin (msg-recv "c") "no raise"))S");
  this->run();
  this->start(R"S((msg-close "c" "limit" "too much"))S");
  this->run();
  EXPECT_NE(this->error(a).find("msg-recv: limit: too much"), std::string::npos) << this->error(a);
}

// --- Capacity and full policies ---

TYPED_TEST(ChannelFlow, RefuseReturnsFullAndCountsIt) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("jobs"), {2, false, channel_full::refuse}));
  const int pid = this->start(R"S((begin
    (let ((a (msg-send "jobs" "1")) (b (msg-send "jobs" "2")) (c (msg-send "jobs" "3")))
      (json-encode (list (why a) (why b) (why c) (get-attr c "status") (msg-pending "jobs"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["ok","ok","full","error",2])");
  const channel_stats s = this->sched.get_channel_stats(this->key("jobs"));
  EXPECT_TRUE(s.declared);
  EXPECT_EQ(s.queued, 2u);
  EXPECT_EQ(s.sent, 2u);
  EXPECT_EQ(s.refused, 1u);
  EXPECT_EQ(s.dropped, 0u);
}

TYPED_TEST(ChannelFlow, DropKeepsTheCapAndCountsWhatItDrops) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("log"), {2, false, channel_full::drop}));
  const int pid = this->start(R"S((begin
    (set i 0)
    (set statuses (list))
    (while (< i 5)
      (begin (set statuses (append statuses (why (msg-send "log" "x"))))
             (set i (+ i 1))))
    (json-encode statuses)))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["ok","ok","ok","ok","ok"])"); // drop never refuses
  const channel_stats s = this->sched.get_channel_stats(this->key("log"));
  EXPECT_EQ(s.queued, 2u);
  EXPECT_EQ(s.sent, 2u);
  EXPECT_EQ(s.dropped, 3u);
}

TYPED_TEST(ChannelFlow, AWaitingReceiverTakesASendWhateverTheCapacity) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::refuse}));
  const int r = this->start(R"S((begin (set m (msg-recv "p")) (get-attr m "payload")))S");
  this->run();
  const int s = this->start(R"S((begin
    (set taken (why (msg-send "p" "taken")))
    (set queued (why (msg-send "p" "queued")))
    (set refused (why (msg-send "p" "refused")))
    (json-encode (list taken queued refused))))S");
  // The receiver parked first, so the first send goes to it; the second fills the queue.
  this->run();
  EXPECT_EQ(this->text(r), "taken");
  EXPECT_EQ(this->text(s), R"(["ok","ok","full"])");
  EXPECT_EQ(this->sched.pending_message_count(this->key("p")), 1u);
}

TYPED_TEST(ChannelFlow, WaitParksTheSenderUntilAReceiveMakesRoom) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  const int sender = this->start(R"S((begin
    (msg-send "p" "1")
    (set r (msg-send "p" "2"))
    (msg-send "p" "3")
    (why r)))S");
  this->run();
  EXPECT_EQ(this->status(sender), process_status::waiting);
  EXPECT_EQ(this->waiting_on(sender), "send " + this->key("p"));
  channel_stats s = this->sched.get_channel_stats(this->key("p"));
  EXPECT_EQ(s.queued, 1u);
  EXPECT_EQ(s.senders, 1u);
  EXPECT_EQ(s.waited, 1u);
  const int receiver = this->start(R"S((begin
    (set a (get-attr (msg-recv "p") "payload"))
    (set b (get-attr (msg-recv "p") "payload"))
    (set c (get-attr (msg-recv "p") "payload"))
    (str-concat a b c)))S");
  this->run();
  EXPECT_EQ(this->text(receiver), "123");
  EXPECT_EQ(this->text(sender), "ok");
  s = this->sched.get_channel_stats(this->key("p"));
  EXPECT_EQ(s.queued, 0u);
  EXPECT_EQ(s.senders, 0u);
  EXPECT_EQ(s.sent, 3u);
  // "3" parks too when the receiver's second receive comes after it, and goes straight to the
  // receiver when it comes before (one receiver's three receives in one slice): either is right.
  EXPECT_GE(s.waited, 1u);
  EXPECT_LE(s.waited, 2u);
}

TYPED_TEST(ChannelFlow, ParkedSendersAreAdmittedInTheOrderTheyParked) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  this->start(R"S((msg-send "p" "0"))S");
  this->run();
  const int s1 = this->start(R"S((begin (msg-send "p" "a") "a sent"))S");
  this->run();
  const int s2 = this->start(R"S((begin (msg-send "p" "b") "b sent"))S");
  this->run();
  const int s3 = this->start(R"S((begin (msg-send "p" "c") "c sent"))S");
  this->run();
  EXPECT_EQ(this->sched.get_channel_stats(this->key("p")).senders, 3u);
  const int receiver = this->start(R"S((begin
    (set out "")
    (set i 0)
    (while (< i 4)
      (begin (set out (str-concat out (get-attr (msg-recv "p") "payload"))) (set i (+ i 1))))
    out))S");
  this->run();
  EXPECT_EQ(this->text(receiver), "0abc");
  EXPECT_EQ(this->text(s1), "a sent");
  EXPECT_EQ(this->text(s2), "b sent");
  EXPECT_EQ(this->text(s3), "c sent");
}

TYPED_TEST(ChannelFlow, ACloseWakesAParkedSenderWithClosedAndDropsItsMessage) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  const int sender = this->start(R"S((begin
    (msg-send "p" "kept")
    (let ((r (msg-send "p" "lost")))
      (json-encode (list (get-attr r "status") (get-attr r "reason"))))))S");
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + this->key("p"));
  this->start(R"S((msg-close "p"))S");
  this->run();
  EXPECT_EQ(this->text(sender), R"(["error","closed"])");
  const int receiver = this->start(R"S((begin
    (set a (get-attr (msg-recv "p") "payload"))
    (json-encode (list a (msg-recv "p")))))S");
  this->run();
  EXPECT_EQ(this->text(receiver), R"(["kept",null])");
}

TYPED_TEST(ChannelFlow, AByteCapacityCountsPayloadBytesAndTakesOneLargeMessageAlone) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("b"), {4, true, channel_full::refuse}));
  const int pid = this->start(R"S((begin
    (set big (why (msg-send "b" "abcdefgh")))
    (set after (why (msg-send "b" "x")))
    (msg-recv "b")
    (set two (why (msg-send "b" "ab")))
    (set four (why (msg-send "b" "cd")))
    (set five (why (msg-send "b" "e")))
    (let ((s (msg-stats "b")))
      (json-encode (list big after two four five (get-attr s "queued") (get-attr s "bytes")
                         (get-attr s "unit") (get-attr s "capacity"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["ok","full","ok","ok","full",2,4,"bytes",4])");
}

// A value that is not a string or bytes counts the bytes of its CBOR, which is what msg-send puts
// on the state bus for it: 1000 is 3 bytes, (list 1) 2 and nil 1. (Counted as 0, a byte capacity
// never filled with them.)
TYPED_TEST(ChannelFlow, AByteCapacityCountsATypedPayloadsCborBytes) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("b"), {4, true, channel_full::refuse}));
  const int pid = this->start(R"S((begin
    (set three (why (msg-send "b" 1000)))
    (set two (why (msg-send "b" (list 1))))
    (set one (why (msg-send "b" nil)))
    (let ((s (msg-stats "b")))
      (json-encode (list three two one (get-attr s "queued") (get-attr s "bytes"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["ok","full","ok",2,4])");
  const int r = this->start(R"S((begin
    (set a (get-attr (msg-recv "b") "payload")) (set c (get-attr (msg-recv "b") "payload"))
    (json-encode (list a c))))S");
  this->run();
  EXPECT_EQ(this->text(r), R"([1000,null])");
  EXPECT_EQ(this->sched.get_channel_stats(this->key("b")).bytes, 0u);
}

// A typed send that parks on a full `wait` channel is admitted as an open one is sent: the
// receiver gets its own copy of the list, and the state bus gets its CBOR, once it is admitted.
TYPED_TEST(ChannelFlow, AParkedTypedSendIsAdmittedAsACopyAndGoesOnTheBusAsCbor) {
  cvc::state_cluster_shard shard(this->app, "alpha", "node_1");
  shard.attach();
  std::vector<cvc::state_message> seen;
  shard.message_bus().subscribe("doc", [&seen](const cvc::state_message &m) { seen.push_back(m); });
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  this->start(R"S((msg-send "p" "1"))S");
  this->run();
  const int sender = this->start(R"S((begin
    (<- l (list 1 (list "two" 3.5)))
    (set r (msg-send "p" l))
    (<- (nth l 0) 99)
    (json-encode (list (get-attr r "status") l))))S");
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + this->key("p"));
  ASSERT_EQ(seen.size(), 1u) << "published when it parked";
  const int receiver = this->start(R"S((begin
    (set a (get-attr (msg-recv "p") "payload"))
    (set m (msg-recv "p"))
    (json-encode (list a (get-attr m "payload") (get-attr m "content_type")))))S");
  this->run();
  EXPECT_EQ(this->text(sender), R"(["delivered",[99,["two",3.5]]])");
  EXPECT_EQ(this->text(receiver), R"(["1",[1,["two",3.5]],"application/cbor"])")
      << "the receiver's list is not the sender's";
  ASSERT_EQ(seen.size(), 2u);
  EXPECT_EQ(seen[1].content_type, "application/cbor");
  const std::string wire(seen[1].bytes.begin(), seen[1].bytes.end());
  EXPECT_TRUE(values_equal(
      decode_cbor(wire, cbor_options{nullptr, true}),
      make_list({value_t(int64_t{1}), make_list({value_t(std::string("two")), value_t(3.5)})})));
}

// D3 (a default Joe can override): the wait that outlives time_left ends the process as the time
// cap does, time_limit_exceeded, and a try around the send can't catch it and retry past the cap.
TYPED_TEST(ChannelFlow, AParkedSendersWaitIsBoundedByItsTimeLimit) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  execute_options opts;
  opts.max_time = 0.3;
  const int sender = this->start(R"S((begin
    (msg-send "p" "1")
    (try (msg-send "p" "2") (catch (TimeoutError e) "caught"))))S",
                                 opts);
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + this->key("p"));
  const auto t0 = std::chrono::steady_clock::now();
  this->run_until_done(sender, 5.0);
  const double waited =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_EQ(this->status(sender), process_status::killed);
  EXPECT_EQ(this->error(sender), "time_limit_exceeded");
  EXPECT_LT(waited, 3.0);
  // Its message was never taken, and it is no longer counted as parked.
  EXPECT_EQ(this->sched.pending_message_count(this->key("p")), 1u);
  EXPECT_EQ(this->sched.get_channel_stats(this->key("p")).senders, 0u);
  const int receiver = this->start(R"S((begin
    (set a (get-attr (msg-recv "p") "payload")) (json-encode (list a (msg-pending "p")))))S");
  this->run();
  EXPECT_EQ(this->text(receiver), R"(["1",0])");
}

// D6b (a default Joe can override): a send that finds a full `wait` channel where its process
// can't park (a generator's body) raises RuntimeError naming the channel, and sends nothing.
TYPED_TEST(ChannelFlow, AWaitSendThatCantParkRaises) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  const int pid = this->start(R"S((begin
    (msg-send "p" "1")
    (set g (generator (lambda () (yield (msg-send "p" "2")))))
    (try (next g) (catch (RuntimeError e) (get-attr e "message")))))S");
  this->run();
  EXPECT_NE(this->text(pid).find("msg-send: the channel 'p' is full"), std::string::npos)
      << this->text(pid);
  const channel_stats s = this->sched.get_channel_stats(this->key("p"));
  EXPECT_EQ(s.queued, 1u);
  EXPECT_EQ(s.senders, 0u);
}

// D5 (a default Joe can override): a parked send goes on the state bus when its message is
// admitted, not when it parks, so a bus subscriber never sees a message a close drops.
TYPED_TEST(ChannelFlow, AParkedSendIsOnTheStateBusOnlyOnceItIsAdmitted) {
  cvc::state_cluster_shard shard(this->app, "alpha", "node_1");
  shard.attach();
  std::vector<std::string> seen;
  shard.message_bus().subscribe(
      "doc", [&seen](const cvc::state_message &m) { seen.push_back(m.string_value); });
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  this->start(R"S((msg-send "p" "1"))S");
  this->run();
  ASSERT_EQ(seen, std::vector<std::string>({"1"}));
  const int sender = this->start(R"S((let ((r (msg-send "p" "2")))
    (json-encode (list (get-attr r "status") (get-attr r "path")))))S");
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + this->key("p"));
  EXPECT_EQ(seen, std::vector<std::string>({"1"})) << "published when it parked";
  const int r1 = this->start(R"S((get-attr (msg-recv "p") "payload"))S");
  this->run();
  EXPECT_EQ(this->text(r1), "1");
  EXPECT_EQ(seen, std::vector<std::string>({"1", "2"})) << "not published when admitted";
  EXPECT_EQ(this->text(sender), R"(["delivered","doc.p"])") << "the state bus's answer";
  const int r2 = this->start(R"S((let ((m (msg-recv "p")))
    (json-encode (list (get-attr m "payload") (get-attr m "status") (get-attr m "path")))))S");
  this->run();
  EXPECT_EQ(this->text(r2), R"(["2","delivered","doc.p"])");
  // A sender the close wakes: its message is dropped, and never was on the bus.
  this->start(R"S((msg-send "p" "3"))S");
  this->run();
  const int dropped = this->start(R"S((why (msg-send "p" "4")))S");
  this->run();
  ASSERT_EQ(this->waiting_on(dropped), "send " + this->key("p"));
  ASSERT_EQ(this->sched.close_channel(this->key("p"), "done", ""), 1);
  this->run();
  EXPECT_EQ(this->text(dropped), "closed");
  EXPECT_EQ(seen, std::vector<std::string>({"1", "2", "3"}));
}

TYPED_TEST(ChannelFlow, MsgStatsGivesThePolicyTheCountsAndTheEnd) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("jobs"), {2, false, channel_full::refuse}));
  const int pid = this->start(R"S((begin
    (msg-send "jobs" "aa")
    (msg-send "jobs" "b")
    (msg-send "jobs" "c")
    (msg-close "jobs" "refused" "no more")
    (let ((s (msg-stats "jobs")))
      (json-encode (list (get-attr s "declared") (get-attr s "capacity") (get-attr s "unit")
                         (get-attr s "full") (get-attr s "queued") (get-attr s "bytes")
                         (get-attr s "sent") (get-attr s "dropped") (get-attr s "refused")
                         (get-attr s "waited") (get-attr s "senders") (get-attr s "closed")
                         (get-attr s "code") (get-attr s "reason"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid),
            R"([true,2,"messages","refuse",2,3,2,0,1,0,0,true,"refused","no more"])");
}

TYPED_TEST(ChannelFlow, ADocumentsDeclarationReachesTheSchedulerAtItsFirstSend) {
  channel_policy cp;
  cp.flow = {{this->key("jobs"), {1, false, channel_full::refuse}}};
  this->ictx.channels = &cp;
  const int pid = this->start(R"S((begin
    (msg-send "jobs" "1")
    (get-attr (msg-send "jobs" "2") "reason")))S");
  this->run();
  EXPECT_EQ(this->text(pid), "full");
  EXPECT_TRUE(this->sched.get_channel_stats(this->key("jobs")).declared);
  // An undeclared key of the same document is left alone.
  const int other = this->start(R"S((begin (msg-send "free" "1") (msg-send "free" "2")
    (msg-pending "free")))S");
  this->run();
  EXPECT_FALSE(this->sched.get_channel_stats(this->key("free")).state);
  this->ictx.channels = nullptr;
  (void)other;
}

TYPED_TEST(ChannelFlow, TheFirstPolicyDeclaredForAKeyHolds) {
  EXPECT_TRUE(this->sched.declare_channel(this->key("k"), {8, false, channel_full::wait}));
  EXPECT_TRUE(this->sched.declare_channel(this->key("k"), {8, false, channel_full::wait}));
  EXPECT_FALSE(this->sched.declare_channel(this->key("k"), {2, true, channel_full::drop}));
  const channel_stats s = this->sched.get_channel_stats(this->key("k"));
  EXPECT_EQ(s.policy.capacity, 8u);
  EXPECT_EQ(s.policy.full, channel_full::wait);
}

TYPED_TEST(ChannelFlow, AHostsPostToAFullWaitChannelIsDroppedAndCounted) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("in"), {1, false, channel_full::wait}));
  EXPECT_EQ(this->sched.deliver_to_receivers(this->key("in"), value_t(std::string("a"))), 0);
  EXPECT_EQ(this->sched.deliver_to_receivers(this->key("in"), value_t(std::string("b"))), 0);
  const channel_stats s = this->sched.get_channel_stats(this->key("in"));
  EXPECT_EQ(s.queued, 1u);
  EXPECT_EQ(s.dropped, 1u);
  EXPECT_EQ(s.senders, 0u);
}

// --- Review follow-ups: ends with no reason, byte FIFO, killed senders, runtime keys, release ---

TYPED_TEST(ChannelFlow, ACodeWithNoReasonReadsAsARoomStreamsEnd) {
  const int pid = this->start(R"S((begin
    (msg-close "c" "gone")
    (try (msg-recv "c")
      (catch (RuntimeError e)
        (json-encode (list (get-attr e "code") (get-attr e "reason") (get-attr e "message")))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["gone","the stream ended","msg-recv: gone: the stream ended"])");
  const channel_stats s = this->sched.get_channel_stats(this->key("c"));
  EXPECT_EQ(s.end.reason, "") << "msg-stats keeps the close's own reason";
}

TYPED_TEST(ChannelFlow, AByteCapacityKeepsParkedSendersInOrderBehindANewcomerThatFits) {
  const std::string b = this->key("b");
  ASSERT_TRUE(this->sched.declare_channel(b, {4, true, channel_full::wait}));
  this->start(R"S((msg-send "b" "abcd"))S");
  this->run();
  const int s1 = this->start(R"S((why (msg-send "b" "xyz")))S");
  this->run();
  const int s2 = this->start(R"S((why (msg-send "b" "ab")))S");
  this->run();
  ASSERT_EQ(this->waiting_on(s1), "send " + b);
  ASSERT_EQ(this->waiting_on(s2), "send " + b);
  // One receive frees 4 bytes: "xyz" fits and is admitted; "ab" (3 + 2 > 4) waits.
  const int r1 = this->start(R"S((get-attr (msg-recv "b") "payload"))S");
  this->run();
  EXPECT_EQ(this->text(r1), "abcd");
  EXPECT_EQ(this->text(s1), "ok");
  EXPECT_EQ(this->waiting_on(s2), "send " + b);
  // A newcomer whose 1 byte would fit (3 + 1 = 4) waits behind the sender parked before it.
  const int s3 = this->start(R"S((why (msg-send "b" "a")))S");
  this->run();
  EXPECT_EQ(this->waiting_on(s3), "send " + b);
  EXPECT_EQ(this->sched.get_channel_stats(b).senders, 2u);
  // The next receive admits both, in the order they parked.
  const int r2 = this->start(R"S((get-attr (msg-recv "b") "payload"))S");
  this->run();
  EXPECT_EQ(this->text(r2), "xyz");
  EXPECT_EQ(this->text(s2), "ok");
  EXPECT_EQ(this->text(s3), "ok");
  const int r3 = this->start(R"S((begin
    (set a (get-attr (msg-recv "b") "payload")) (set c (get-attr (msg-recv "b") "payload"))
    (str-concat a c)))S");
  this->run();
  EXPECT_EQ(this->text(r3), "aba");
  const channel_stats s = this->sched.get_channel_stats(b);
  EXPECT_EQ(s.queued, 0u);
  EXPECT_EQ(s.bytes, 0u);
  EXPECT_EQ(s.senders, 0u);
}

TYPED_TEST(ChannelFlow, OneReceiveAdmitsEverySmallParkedSenderThatFits) {
  const std::string b = this->key("b");
  ASSERT_TRUE(this->sched.declare_channel(b, {4, true, channel_full::wait}));
  this->start(R"S((msg-send "b" "abcd"))S");
  this->run();
  const int s1 = this->start(R"S((why (msg-send "b" "x")))S");
  this->run();
  const int s2 = this->start(R"S((why (msg-send "b" "yz")))S");
  this->run();
  ASSERT_EQ(this->sched.get_channel_stats(b).senders, 2u);
  const int r = this->start(R"S((get-attr (msg-recv "b") "payload"))S");
  this->run();
  EXPECT_EQ(this->text(r), "abcd");
  EXPECT_EQ(this->text(s1), "ok");
  EXPECT_EQ(this->text(s2), "ok");
  const channel_stats s = this->sched.get_channel_stats(b);
  EXPECT_EQ(s.queued, 2u);
  EXPECT_EQ(s.bytes, 3u);
  EXPECT_EQ(s.senders, 0u);
}

TYPED_TEST(ChannelFlow, AKilledParkedSendersMessageIsNeverAdmitted) {
  const std::string p = this->key("p");
  ASSERT_TRUE(this->sched.declare_channel(p, {1, false, channel_full::wait}));
  this->start(R"S((msg-send "p" "1"))S");
  this->run();
  const int sender = this->start(R"S((msg-send "p" "2"))S");
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + p);
  ASSERT_TRUE(this->sched.kill(sender));
  this->run();
  EXPECT_EQ(this->sched.get_channel_stats(p).senders, 0u);
  const int r1 = this->start(R"S((get-attr (msg-recv "p") "payload"))S");
  this->run();
  EXPECT_EQ(this->text(r1), "1");
  EXPECT_EQ(this->sched.pending_message_count(p), 0u) << "the killed sender's message came in";
  const int r2 = this->start(R"S((msg-recv "p"))S");
  this->run();
  EXPECT_EQ(this->status(r2), process_status::waiting);
  EXPECT_EQ(this->sched.get_channel_stats(p).senders, 0u);
}

TYPED_TEST(ChannelFlow, MsgCloseRefusesARuntimeChannel) {
  const int pid =
      this->start(R"S((try (msg-close "doc#tick@x") (catch (ValueError e) "refused")))S");
  this->run();
  EXPECT_EQ(this->text(pid), "refused");
  const channel_stats s = this->sched.get_channel_stats("doc#tick@x");
  EXPECT_FALSE(s.closed);
  EXPECT_FALSE(s.declared);
}

TYPED_TEST(ChannelFlow, AProgramCantUseASendersWaitKey) {
  const std::string p = this->key("p");
  ASSERT_TRUE(this->sched.declare_channel(p, {1, false, channel_full::wait}));
  this->start(R"S((msg-send "p" "1"))S");
  this->run();
  const int sender = this->start(R"S((why (msg-send "p" "2")))S");
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + p);
  const std::string wait_key = p + "#send";
  const int spoof = this->start("(json-encode (list (try (msg-send \"" + wait_key +
                                "\" \"x\") (catch (ValueError e) \"no\"))"
                                " (try (msg-pending \"" +
                                wait_key +
                                "\") (catch (ValueError e) \"no\"))"
                                " (try (msg-stats \"" +
                                wait_key +
                                "\") (catch (ValueError e) \"no\"))"
                                " (try (msg-close \"" +
                                wait_key + "\") (catch (ValueError e) \"no\"))))");
  this->run();
  EXPECT_EQ(this->text(spoof), R"(["no","no","no","no"])");
  const int thief =
      this->start("(try (msg-recv \"" + wait_key + "\") (catch (ValueError e) \"no\"))");
  this->run();
  EXPECT_EQ(this->text(thief), "no");
  EXPECT_EQ(this->waiting_on(sender), "send " + p) << "the parked sender was woken";
}

TYPED_TEST(ChannelFlow, ReleasingADocumentsChannelsReopensThemAndWakesItsSenders) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("jobs"), {1, false, channel_full::refuse}));
  ASSERT_EQ(this->sched.close_channel(this->key("done"), "done", ""), 1);
  ASSERT_TRUE(this->sched.declare_channel(this->key("pipe"), {1, false, channel_full::wait}));
  ASSERT_EQ(this->sched.close_channel("other.channels.x", "gone", ""), 1);
  this->start(R"S((msg-send "pipe" "1"))S");
  this->run();
  const int sender = this->start(R"S((let ((r (msg-send "pipe" "2"))) (why r)))S");
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + this->key("pipe"));
  EXPECT_EQ(this->sched.release_channels(resolve_channel_key("doc", "")), 3u);
  this->run();
  EXPECT_EQ(this->text(sender), "closed") << "a parked sender wakes with the closed reply";
  for (const char *name : {"jobs", "done", "pipe"}) {
    const channel_stats s = this->sched.get_channel_stats(this->key(name));
    EXPECT_FALSE(s.declared) << name;
    EXPECT_FALSE(s.closed) << name;
  }
  EXPECT_EQ(this->sched.pending_message_count(this->key("pipe")), 1u) << "what is queued stays";
  EXPECT_TRUE(this->sched.get_channel_stats("other.channels.x").closed) << "another prefix's";
  // Open again, by today's rule, and declarable anew.
  const int again = this->start(R"S((json-encode (list (why (msg-send "done" "x"))
                                                       (why (msg-send "jobs" "a"))
                                                       (why (msg-send "jobs" "b")))))S");
  this->run();
  EXPECT_EQ(this->text(again), R"(["ok","ok","ok"])");
  EXPECT_TRUE(this->sched.declare_channel(this->key("jobs"), {8, false, channel_full::wait}));
}

TYPED_TEST(ChannelFlow, EachReceiverACloseRaisesInGetsItsOwnError) {
  // A raise writes its traceback and cause into the error it throws: one error shared by the
  // receivers would show each the first one's. Each waits inside a handler of its own exception.
  const auto recv = [](const char *mine) {
    return std::string("(try (raise (ValueError \"") + mine + R"S("))
      (catch (x) (try (begin (msg-recv "c") "no raise")
        (catch (RuntimeError e) (get-attr (get-attr e "cause") "message"))))))S";
  };
  const int a = this->start(recv("a"));
  const int b = this->start(recv("b"));
  this->run();
  ASSERT_EQ(this->waiting_on(a), "msg " + this->key("c"));
  ASSERT_EQ(this->waiting_on(b), "msg " + this->key("c"));
  this->start(R"S((msg-close "c" "error" "boom"))S");
  this->run();
  EXPECT_EQ(this->text(a), "a");
  EXPECT_EQ(this->text(b), "b");
}

// --- A snapshot and a restore (the codec part of IO-1 follows: until then, refused) ---

TYPED_TEST(ChannelFlow, ASnapshotRefusesAParkedSenderAndAReceiverOnAKeyWithState) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  const int sender = this->start(R"S((begin (msg-send "p" "1") (msg-send "p" "2") 1))S");
  const int receiver = this->start(R"S((begin (msg-recv "in") 1))S");
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + this->key("p"));
  ASSERT_EQ(this->waiting_on(receiver), "msg " + this->key("in"));
  EXPECT_FALSE(this->sched.snapshot(sender, this->tree("snap.sender")))
      << "a parked sender was snapshotted: its restored copy would wait for ever";
  ASSERT_TRUE(this->sched.declare_channel(this->key("in"), {4, false, channel_full::drop}));
  EXPECT_FALSE(this->sched.snapshot(receiver, this->tree("snap.receiver")));
  // Both still wait where they were, and go on.
  const int reader =
      this->start(R"S((begin (msg-send "in" "x") (msg-recv "p") (msg-recv "p") 1))S");
  this->run();
  EXPECT_EQ(this->error(reader), "");
  EXPECT_TRUE(is_finished(this->status(reader))) << this->waiting_on(reader);
  EXPECT_TRUE(is_finished(this->status(sender))) << this->waiting_on(sender);
  EXPECT_TRUE(is_finished(this->status(receiver))) << this->waiting_on(receiver);
}

TYPED_TEST(ChannelFlow, AReceiverRestoredOntoAClosedDrainedKeyIsAnsweredAsTheClose) {
  // Snapshotted while its key had no state, then the key is closed: the restored receiver gets
  // what a receiver waiting at the close got, nil after done, else the raise.
  const int done = this->start(R"S((json-encode (list (msg-recv "in"))))S");
  const int gone = this->start(
      R"S((try (begin (msg-recv "in2") "no raise") (catch (RuntimeError e) (get-attr e "code"))))S");
  this->run();
  ASSERT_EQ(this->waiting_on(done), "msg " + this->key("in"));
  ASSERT_EQ(this->waiting_on(gone), "msg " + this->key("in2"));
  ASSERT_TRUE(this->sched.snapshot(done, this->tree("snap.done")));
  ASSERT_TRUE(this->sched.snapshot(gone, this->tree("snap.gone")));
  ASSERT_TRUE(this->sched.kill(done));
  ASSERT_TRUE(this->sched.kill(gone));
  ASSERT_EQ(this->sched.close_channel(this->key("in"), "done", ""), 1);
  ASSERT_EQ(this->sched.close_channel(this->key("in2"), "gone", "left"), 1);
  const int done2 = this->sched.restore(this->tree("snap.done"), this->env);
  const int gone2 = this->sched.restore(this->tree("snap.gone"), this->env);
  this->run();
  EXPECT_EQ(this->text(done2), "[null]");
  EXPECT_EQ(this->text(gone2), "gone");
}

// --- Tee (IO-1b, ARIADNE_STDIO.md 5.5.1): copies of what a channel takes ---

// A policy of `capacity` messages, `full`, copying into `copies` (resolved keys).
channel_flow_policy tee_flow(std::size_t capacity, channel_full full,
                             std::vector<std::string> copies = {}) {
  channel_flow_policy p;
  p.capacity = capacity;
  p.full = full;
  p.copies = std::move(copies);
  return p;
}

TYPED_TEST(ChannelFlow, ATeeCopiesEachMessageTheChannelTakes) {
  const std::string p = this->key("p"), c1 = this->key("c1"), c2 = this->key("c2");
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c1, c2})));
  const int sender = this->start(R"S((why (msg-send "p" "hello")))S");
  this->run();
  EXPECT_EQ(this->text(sender), "ok");
  for (const std::string &k : {p, c1, c2})
    EXPECT_EQ(this->sched.pending_message_count(k), 1u) << k;
  // The whole envelope, path included, and each copy its own: changing one changes no other.
  const int reader = this->start(R"S((begin
    (defun env (m) (json-encode (list (get-attr m "status") (get-attr m "path")
                                      (get-attr m "content_type") (get-attr m "payload"))))
    (set b (msg-recv "c1"))
    (set c (msg-recv "c2"))
    (set-attr b "payload" "changed")
    (set a (msg-recv "p"))
    (json-encode (list (get-attr a "payload") (= (env a) (env c))
                       (get-attr c "payload")))))S");
  this->run();
  EXPECT_EQ(this->text(reader), R"(["hello",true,"hello"])");
  const channel_stats s = this->sched.get_channel_stats(p);
  EXPECT_EQ(s.sent, 1u);
  EXPECT_EQ(s.policy.copies.size(), 2u);
  EXPECT_EQ(this->sched.get_channel_stats(c1).sent, 1u) << "a copy counts as its target's send";
}

TYPED_TEST(ChannelFlow, ACopyIsOneHop) {
  const std::string p = this->key("p"), c = this->key("c"), d = this->key("d");
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(8, channel_full::drop, {d})));
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  this->start(R"S((msg-send "p" "x"))S");
  this->run();
  EXPECT_EQ(this->sched.pending_message_count(c), 1u);
  EXPECT_EQ(this->sched.pending_message_count(d), 0u) << "a copy was copied on";
  this->start(R"S((msg-send "c" "y"))S");
  this->run();
  EXPECT_EQ(this->sched.pending_message_count(d), 1u) << "c's own sends are still copied";
}

TYPED_TEST(ChannelFlow, AReceiverWaitingOnACopyTakesIt) {
  const std::string p = this->key("p"), c = this->key("c");
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  const int receiver = this->start(R"S((get-attr (msg-recv "c") "payload"))S");
  this->run();
  ASSERT_EQ(this->status(receiver), process_status::waiting);
  this->start(R"S((msg-send "p" "taken"))S");
  this->run();
  EXPECT_EQ(this->text(receiver), "taken");
  EXPECT_EQ(this->sched.pending_message_count(p), 1u) << "the primary keeps its own";
  EXPECT_EQ(this->sched.pending_message_count(c), 0u);
}

TYPED_TEST(ChannelFlow, AFullDropOrRefuseCopyIsDroppedAndCountedAndNeverStopsTheSender) {
  for (const channel_full f : {channel_full::drop, channel_full::refuse}) {
    const std::string p = this->key(std::string("p_") + to_string(f));
    const std::string c = this->key(std::string("c_") + to_string(f));
    ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, f)));
    ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
    const int sender = this->start("(json-encode (list (why (msg-send \"" + std::string("p_") +
                                   to_string(f) + "\" \"1\")) (why (msg-send \"" +
                                   std::string("p_") + to_string(f) + "\" \"2\"))))");
    this->run();
    EXPECT_EQ(this->text(sender), R"(["ok","ok"])") << to_string(f);
    const channel_stats cs = this->sched.get_channel_stats(c);
    EXPECT_EQ(cs.queued, 1u) << to_string(f);
    EXPECT_EQ(cs.dropped, 1u) << to_string(f);
    EXPECT_EQ(cs.refused, 0u) << to_string(f) << ": a copy is never refused, only dropped";
    EXPECT_EQ(this->sched.pending_message_count(p), 2u) << to_string(f);
  }
}

TYPED_TEST(ChannelFlow, AnUndeclaredCopyTargetKeepsTheDefaultCapAndCountsItsDrops) {
  const std::string p = this->key("p"), c = this->key("c");
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(2000, channel_full::drop, {c})));
  const int pid = this->start(R"S((begin
    (set i 0)
    (while (< i 1030) (begin (msg-send "p" "x") (set i (+ i 1))))
    (let ((s (msg-stats "c")))
      (json-encode (list (get-attr s "queued") (get-attr s "declared") (get-attr s "dropped")
                         (get-attr s "sent") (get-attr s "capacity") (get-attr s "full"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"([1024,false,6,1024,1024,"drop"])");
  EXPECT_EQ(this->sched.pending_message_count(p), 1030u);
}

TYPED_TEST(ChannelFlow, AWaitCopyParksTheSenderAndNeitherChannelGetsItsMessage) {
  const std::string p = this->key("p"), c = this->key("c");
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  const int sender = this->start(R"S((begin
    (msg-send "p" "1")
    (why (msg-send "p" "2"))))S");
  this->run();
  EXPECT_EQ(this->status(sender), process_status::waiting);
  EXPECT_EQ(this->waiting_on(sender), "send " + p) << "it waits as a sender on the primary";
  EXPECT_EQ(this->sched.pending_message_count(p), 1u);
  EXPECT_EQ(this->sched.pending_message_count(c), 1u);
  EXPECT_EQ(this->sched.get_channel_stats(p).waited, 1u) << "the primary counts the wait";
  EXPECT_EQ(this->sched.get_channel_stats(p).senders, 1u);
  const int reader = this->start(R"S((get-attr (msg-recv "c") "payload"))S");
  this->run();
  EXPECT_EQ(this->text(reader), "1");
  EXPECT_EQ(this->text(sender), "ok");
  EXPECT_EQ(this->sched.pending_message_count(p), 2u);
  EXPECT_EQ(this->sched.pending_message_count(c), 1u) << "the admitted send's copy";
}

TYPED_TEST(ChannelFlow, AWaitPrimaryAndAWaitCopyAreAdmittedTogether) {
  const std::string p = this->key("p"), c = this->key("c");
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(1, channel_full::wait, {c})));
  const int sender = this->start(R"S((begin (msg-send "p" "1") (why (msg-send "p" "2"))))S");
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + p);
  this->start(R"S((msg-recv "p"))S");
  this->run();
  EXPECT_EQ(this->status(sender), process_status::waiting) << "admitted while c was full";
  EXPECT_EQ(this->sched.pending_message_count(p), 0u);
  EXPECT_EQ(this->sched.pending_message_count(c), 1u);
  this->start(R"S((msg-recv "c"))S");
  this->run();
  EXPECT_EQ(this->text(sender), "ok");
  EXPECT_EQ(this->sched.pending_message_count(p), 1u);
  EXPECT_EQ(this->sched.pending_message_count(c), 1u);
}

TYPED_TEST(ChannelFlow, ParkedTeeSendersAreAdmittedInTheOrderTheyParked) {
  const std::string p = this->key("p"), c = this->key("c");
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  this->start(R"S((msg-send "p" "0"))S");
  this->run();
  for (const char *m : {"a", "b", "c"}) {
    this->start(std::string("(msg-send \"p\" \"") + m + "\")");
    this->run();
  }
  EXPECT_EQ(this->sched.get_channel_stats(p).senders, 3u);
  const int reader = this->start(R"S((begin
    (set out "")
    (set i 0)
    (while (< i 4)
      (begin (set out (str-concat out (get-attr (msg-recv "c") "payload"))) (set i (+ i 1))))
    (set i 0)
    (while (< i 4)
      (begin (set out (str-concat out (get-attr (msg-recv "p") "payload"))) (set i (+ i 1))))
    out))S");
  this->run();
  EXPECT_EQ(this->text(reader), "0abc0abc");
}

// The room a pop makes on a copy target goes to the sender that parked first, whether it parked
// on the target itself or on a primary that copies into it.
TYPED_TEST(ChannelFlow, ATeeSenderThatParkedFirstIsAdmittedBeforeTheTargetsOwnSender) {
  const std::string p = this->key("p"), c = this->key("c");
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  this->start(R"S((msg-send "c" "0"))S");
  this->run();
  const int tee_sender = this->start(R"S((begin (msg-send "p" "a") "a sent"))S");
  this->run();
  const int own_sender = this->start(R"S((begin (msg-send "c" "b") "b sent"))S");
  this->run();
  ASSERT_EQ(this->waiting_on(tee_sender), "send " + p);
  ASSERT_EQ(this->waiting_on(own_sender), "send " + c);
  const int reader = this->start(R"S((begin
    (set a (get-attr (msg-recv "c") "payload"))
    (set b (get-attr (msg-recv "c") "payload"))
    (set d (get-attr (msg-recv "c") "payload"))
    (str-concat a b d)))S");
  this->run();
  EXPECT_EQ(this->text(reader), "0ab");
  EXPECT_EQ(this->text(tee_sender), "a sent");
  EXPECT_EQ(this->text(own_sender), "b sent");
}

// A parked sender holds no room: with a tees b and b tees a, both `wait`, one sender on each and
// a reader that alternates, every message arrives and both senders end.
TYPED_TEST(ChannelFlow, MutualWaitTeesDoNotDeadlock) {
  const std::string a = this->key("a"), b = this->key("b");
  ASSERT_TRUE(this->sched.declare_channel(a, tee_flow(1, channel_full::wait, {b})));
  ASSERT_TRUE(this->sched.declare_channel(b, tee_flow(1, channel_full::wait, {a})));
  const int sa = this->start(R"S((begin
    (msg-send "a" "a1") (msg-send "a" "a2") (msg-send "a" "a3") "a done"))S");
  const int sb = this->start(R"S((begin
    (msg-send "b" "b1") (msg-send "b" "b2") (msg-send "b" "b3") "b done"))S");
  const int reader = this->start(R"S((begin
    (set n 0)
    (set i 0)
    (while (< i 6)
      (begin (msg-recv "a") (msg-recv "b") (set n (+ n 2)) (set i (+ i 1))))
    n))S");
  this->run();
  EXPECT_EQ(this->text(sa), "a done");
  EXPECT_EQ(this->text(sb), "b done");
  const std::optional<value_t> r = this->sched.get_result(reader);
  ASSERT_TRUE(r.has_value()) << "the reader did not end: " << this->waiting_on(reader);
  EXPECT_EQ(std::get<int64_t>(r->v), 12);
  EXPECT_EQ(this->sched.pending_message_count(a), 0u);
  EXPECT_EQ(this->sched.pending_message_count(b), 0u);
}

TYPED_TEST(ChannelFlow, ClosingThePrimaryWakesATeeSenderWithClosedAndMakesNoCopy) {
  const std::string p = this->key("p"), c = this->key("c");
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  const int sender = this->start(R"S((begin (msg-send "p" "1") (why (msg-send "p" "2"))))S");
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + p);
  this->start(R"S((msg-close "p"))S");
  this->run();
  EXPECT_EQ(this->text(sender), "closed");
  EXPECT_EQ(this->sched.pending_message_count(p), 1u);
  EXPECT_EQ(this->sched.pending_message_count(c), 1u);
  EXPECT_EQ(this->sched.get_channel_stats(c).dropped, 0u);
}

TYPED_TEST(ChannelFlow, ClosingAWaitCopyStopsItPacing) {
  const std::string p = this->key("p"), c = this->key("c");
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  const int sender = this->start(R"S((begin (msg-send "p" "1") (why (msg-send "p" "2"))))S");
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + p);
  this->start(R"S((msg-close "c"))S");
  this->run();
  EXPECT_EQ(this->text(sender), "ok");
  EXPECT_EQ(this->sched.pending_message_count(p), 2u);
  const channel_stats cs = this->sched.get_channel_stats(c);
  EXPECT_EQ(cs.queued, 1u) << "a close keeps what is queued";
  EXPECT_EQ(cs.dropped, 1u) << "the copy into the closed channel";
}

TYPED_TEST(ChannelFlow, ClosingThePrimaryLeavesItsCopiesOpen) {
  const std::string p = this->key("p"), c = this->key("c");
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  const int pid = this->start(R"S((begin
    (msg-close "p")
    (json-encode (list (why (msg-send "p" "x")) (why (msg-send "c" "y"))
                       (get-attr (msg-stats "c") "closed")))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["closed","ok",false])");
  EXPECT_EQ(this->sched.pending_message_count(c), 1u);
}

TYPED_TEST(ChannelFlow, ARefusedDroppedOrClosedSendMakesNoCopy) {
  const std::string r = this->key("r"), d = this->key("d"), x = this->key("x");
  const std::string rc = this->key("rc"), dc = this->key("dc"), xc = this->key("xc");
  ASSERT_TRUE(this->sched.declare_channel(r, tee_flow(1, channel_full::refuse, {rc})));
  ASSERT_TRUE(this->sched.declare_channel(d, tee_flow(1, channel_full::drop, {dc})));
  ASSERT_TRUE(this->sched.declare_channel(x, tee_flow(8, channel_full::drop, {xc})));
  const int pid = this->start(R"S((begin
    (msg-close "x")
    (json-encode (list (why (msg-send "r" "1")) (why (msg-send "r" "2"))
                       (why (msg-send "d" "1")) (why (msg-send "d" "2"))
                       (why (msg-send "x" "1"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["ok","full","ok","ok","closed"])");
  EXPECT_EQ(this->sched.pending_message_count(rc), 1u);
  EXPECT_EQ(this->sched.pending_message_count(dc), 1u);
  EXPECT_EQ(this->sched.pending_message_count(xc), 0u);
  EXPECT_EQ(this->sched.get_channel_stats(d).dropped, 1u);
}

// The sender gets the primary's answer: a full `drop` or `refuse` primary drops or refuses at
// once, whatever room its `wait` copy has, and never parks.
TYPED_TEST(ChannelFlow, AFullDropOrRefusePrimaryAnswersAtOnceAndNeverParks) {
  const std::string c = this->key("c"), d = this->key("d"), r = this->key("r");
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
  ASSERT_TRUE(this->sched.declare_channel(d, tee_flow(1, channel_full::drop, {c})));
  ASSERT_TRUE(this->sched.declare_channel(r, tee_flow(1, channel_full::refuse, {c})));
  const int pid = this->start(R"S((begin
    (set a (why (msg-send "d" "1")))
    (msg-recv "c")
    (set b (why (msg-send "r" "1")))
    (json-encode (list a b (why (msg-send "d" "2")) (why (msg-send "r" "2"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["ok","ok","ok","full"])");
  EXPECT_EQ(this->sched.get_channel_stats(d).dropped, 1u);
  EXPECT_EQ(this->sched.get_channel_stats(r).refused, 1u);
  EXPECT_EQ(this->sched.get_channel_stats(d).waited, 0u);
  EXPECT_EQ(this->sched.get_channel_stats(r).waited, 0u);
  EXPECT_EQ(this->sched.pending_message_count(c), 1u);
}

// A sender parked on a `drop` or `refuse` primary for its `wait` copy, whose primary filled
// meanwhile (a host's post): once the copy has room, the primary's policy settles it, as a send
// then would be: dropped and counted (its msg-send gives ok), or refused (full).
TYPED_TEST(ChannelFlow, ATeeSenderWhosePrimaryFilledMeanwhileIsSettledByThePrimarysPolicy) {
  for (const channel_full f : {channel_full::drop, channel_full::refuse}) {
    const std::string name = std::string("p_") + to_string(f);
    const std::string cname = std::string("c_") + to_string(f);
    const std::string p = this->key(name), c = this->key(cname);
    ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
    ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(1, f, {c})));
    this->start("(begin (msg-send \"" + name + "\" \"1\") (msg-recv \"" + name + "\"))");
    this->run();
    ASSERT_EQ(this->sched.pending_message_count(p), 0u);
    ASSERT_EQ(this->sched.pending_message_count(c), 1u);
    const int sender = this->start("(why (msg-send \"" + name + "\" \"2\"))");
    this->run();
    ASSERT_EQ(this->waiting_on(sender), "send " + p) << to_string(f);
    EXPECT_EQ(this->sched.deliver_to_receivers(p, value_t(std::string("posted"))), 0);
    EXPECT_EQ(this->sched.get_channel_stats(c).dropped, 1u) << "the post's copy: c is full";
    this->start("(msg-recv \"" + cname + "\")");
    this->run();
    EXPECT_EQ(this->text(sender), f == channel_full::drop ? "ok" : "full") << to_string(f);
    const channel_stats ps = this->sched.get_channel_stats(p);
    EXPECT_EQ(ps.queued, 1u) << to_string(f) << ": the post";
    EXPECT_EQ(ps.dropped, f == channel_full::drop ? 1u : 0u) << to_string(f);
    EXPECT_EQ(ps.refused, f == channel_full::refuse ? 1u : 0u) << to_string(f);
    EXPECT_EQ(this->sched.pending_message_count(c), 0u) << to_string(f) << ": no copy of it";
  }
}

// A sender parked for its `wait` copy's room waits at most its time limit, as one parked on its
// own channel does (IO-1's D3): its process then ends time_limit_exceeded, which no try catches.
TYPED_TEST(ChannelFlow, ATeeSendersWaitIsBoundedByItsTimeLimit) {
  const std::string p = this->key("p"), c = this->key("c");
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  execute_options opts;
  opts.max_time = 0.3;
  const int sender = this->start(R"S((begin (msg-send "p" "1")
    (try (msg-send "p" "2") (catch (TimeoutError e) "caught"))))S",
                                 opts);
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + p);
  const auto t0 = std::chrono::steady_clock::now();
  this->run_until_done(sender, 5.0);
  const double waited =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_EQ(this->status(sender), process_status::killed);
  EXPECT_EQ(this->error(sender), "time_limit_exceeded");
  EXPECT_LT(waited, 3.0);
  EXPECT_EQ(this->sched.pending_message_count(p), 1u);
  EXPECT_EQ(this->sched.pending_message_count(c), 1u);
  EXPECT_EQ(this->sched.get_channel_stats(p).senders, 0u);
}

TYPED_TEST(ChannelFlow, AHostPostIsCopiedAndAFullWaitCopyDropsIt) {
  const std::string p = this->key("p"), c = this->key("c");
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  EXPECT_EQ(this->sched.deliver_to_receivers(p, value_t(std::string("a"))), 0);
  EXPECT_EQ(this->sched.pending_message_count(p), 1u);
  EXPECT_EQ(this->sched.pending_message_count(c), 1u);
  EXPECT_EQ(this->sched.deliver_to_receivers(p, value_t(std::string("b"))), 0);
  EXPECT_EQ(this->sched.pending_message_count(p), 2u) << "a host's post never waits";
  EXPECT_EQ(this->sched.pending_message_count(c), 1u);
  EXPECT_EQ(this->sched.get_channel_stats(c).dropped, 1u);
}

TYPED_TEST(ChannelFlow, ADeclarationWithMoreThanEightSelfOrRuntimeCopiesIsRefused) {
  const std::string p = this->key("p");
  std::vector<std::string> nine;
  for (int i = 0; i < 9; ++i)
    nine.push_back(this->key("c" + std::to_string(i)));
  EXPECT_FALSE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, nine)));
  EXPECT_FALSE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {p})));
  EXPECT_FALSE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {"doc#tick"})));
  EXPECT_FALSE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {""})));
  EXPECT_FALSE(this->sched.declare_channel(
      p, tee_flow(8, channel_full::drop, {this->key("c"), this->key("c")})));
  EXPECT_FALSE(this->sched.get_channel_stats(p).state) << "a refused declaration makes no state";
  nine.pop_back();
  EXPECT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, nine)));
}

TYPED_TEST(ChannelFlow, TheFirstPolicyHoldsItsCopiesIncluded) {
  const std::string p = this->key("p"), c = this->key("c"), d = this->key("d");
  EXPECT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  EXPECT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  EXPECT_FALSE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {d})));
  EXPECT_FALSE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop)));
  const channel_stats s = this->sched.get_channel_stats(p);
  ASSERT_EQ(s.policy.copies.size(), 1u);
  EXPECT_EQ(s.policy.copies[0], c);
}

TYPED_TEST(ChannelFlow, MsgStatsCountsAPrimarysCopies) {
  ASSERT_TRUE(this->sched.declare_channel(
      this->key("p"), tee_flow(8, channel_full::drop, {this->key("c1"), this->key("c2")})));
  const int pid = this->start(R"S((json-encode (list (get-attr (msg-stats "p") "copies")
                                                     (get-attr (msg-stats "c1") "copies")
                                                     (get-attr (msg-stats "q") "copies"))))S");
  this->run();
  EXPECT_EQ(this->text(pid), "[2,0,0]");
}

// declare_flow declares a copy's own policy before the primary's, so a `wait` copy no program
// has named yet paces the first send.
TYPED_TEST(ChannelFlow, ADocumentsTeeDeclaresItsWaitCopyBeforeTheFirstSend) {
  const std::string p = this->key("p"), c = this->key("c");
  channel_policy cp;
  cp.flow = {{p, tee_flow(8, channel_full::drop, {c})}, {c, tee_flow(1, channel_full::wait)}};
  this->ictx.channels = &cp;
  const int sender = this->start(R"S((begin (msg-send "p" "1") (why (msg-send "p" "2"))))S");
  this->run();
  EXPECT_EQ(this->waiting_on(sender), "send " + p);
  EXPECT_TRUE(this->sched.get_channel_stats(c).declared);
  this->start(R"S((msg-recv "c"))S");
  this->run();
  EXPECT_EQ(this->text(sender), "ok");
  this->ictx.channels = nullptr;
}

// A document's copies are checked once, in the document's own scope, when it loads
// (Runtime::set_channel_flow; review io1b-tee-sandbox-2). A program that sends on the channel gets
// them, a sandboxed one through a grant included: its send, close and stats are never refused for
// a copy outside its own root.
TYPED_TEST(ChannelFlow, ASandboxedProgramsSendIsCopiedAsItsDocumentDeclared) {
  const std::string p = this->key("p");
  channel_policy cp;
  cp.sandbox = "file:/apps/doc";
  cp.flow = {{p, tee_flow(8, channel_full::drop, {"shell.log"})}};
  this->ictx.channels = &cp;
  const int pid = this->start(R"S((try (json-encode (list (why (msg-send "p" "x"))
                                                     (get-attr (msg-stats "p") "copies")))
    (catch (PermissionError e) (get-attr e "message"))))S");
  this->run();
  this->ictx.channels = nullptr;
  EXPECT_EQ(this->text(pid), "[\"ok\",1]");
  EXPECT_EQ(this->sched.pending_message_count(p), 1u);
  EXPECT_EQ(this->sched.pending_message_count("shell.log"), 1u);
}

// A copy's state released (its document loaded again) and declared again still paces the primary
// that copies into it: the table keeps which primaries copy into a key (review io1b-tee-perf-3).
TYPED_TEST(ChannelFlow, AWaitCopyReleasedAndDeclaredAgainStillPacesItsPrimary) {
  const std::string p = this->key("p"), c = "g.c";
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  const int first = this->start(R"S((why (msg-send "p" "1")))S");
  this->run();
  EXPECT_EQ(this->text(first), "ok");
  EXPECT_EQ(this->sched.release_channels("g."), 1u);
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
  const int sender = this->start(R"S((why (msg-send "p" "2")))S");
  this->run();
  ASSERT_EQ(this->waiting_on(sender), "send " + p) << "the copy still holds the first";
  this->start(R"S((msg-recv "/g.c"))S");
  this->run();
  EXPECT_EQ(this->text(sender), "ok") << "a pop on the copy admits the primary's sender";
  EXPECT_EQ(this->sched.pending_message_count(c), 1u);
}

// Default 12 (review io1b-tee-nit-4): a send that can't park because a `wait` copy is full names
// that copy, whatever declared the policy.
TYPED_TEST(ChannelFlow, ATeeSendThatCantParkNamesTheFullCopy) {
  const std::string p = this->key("p"), c = this->key("c");
  ASSERT_TRUE(this->sched.declare_channel(c, tee_flow(1, channel_full::wait)));
  ASSERT_TRUE(this->sched.declare_channel(p, tee_flow(8, channel_full::drop, {c})));
  const int pid = this->start(R"S((begin
    (msg-send "p" "1")
    (set g (generator (lambda () (yield (msg-send "p" "2")))))
    (try (next g) (catch (RuntimeError e) (get-attr e "message")))))S");
  this->run();
  EXPECT_NE(this->text(pid).find("'" + c + "'"), std::string::npos) << this->text(pid);
  EXPECT_EQ(this->text(pid).find("the channel 'p' is full"), std::string::npos) << this->text(pid);
  EXPECT_EQ(this->sched.pending_message_count(p), 1u);
  EXPECT_EQ(this->sched.pending_message_count(c), 1u);
}

// --- A host's ends (IO-9b, 5.10): a sender that waits its turn, and a receiver ---

// What a host noted of its sends and receives: a callback may do no more than that.
struct HostEnd {
  std::vector<std::string> told; // "taken:<name>", "lost:<name>", "msg:<text>", "end:<code>"
  host_sent_fn sent(const std::string &name) {
    return [this, name](bool taken) { told.push_back((taken ? "taken:" : "lost:") + name); };
  }
  host_take_fn take() {
    return [this](const value_t *msg, const channel_end *end) {
      if (msg && !end)
        told.push_back("msg:" + text_of(*msg));
      else if (end && !msg)
        told.push_back("end:" + end->code + ":" + end->reason);
      else
        told.push_back("neither, or both");
    };
  }
  // A host's own message is its text; a msg-send's is an envelope with a payload.
  static std::string text_of(const value_t &v) {
    if (const auto *s = std::get_if<std::string>(&v.v))
      return *s;
    const value_t *p = field(v, "payload");
    const auto *s = p ? std::get_if<std::string>(&p->v) : nullptr;
    return s ? *s : "<" + v.type_name() + ">";
  }
};
using sent_kind = host_send_result::kind;
using recv_kind = host_receive_result::kind;
value_t host_text(const std::string &s) { return value_t(s); }

// Five receives of a channel a host writes text to, joined.
constexpr const char *kFiveReceives = R"S((begin
    (defun one () (let ((m (msg-recv "p"))) (if (is-string m) m (get-attr m "payload"))))
    (set a (one)) (set b (one)) (set c (one)) (set d (one)) (set e (one))
    (str-concat a b c d e)))S";

// The first of IO-9b's two open points: a parked host send is no process (its pid would be -1),
// and what drops the sends of processes that are gone must leave it.
TYPED_TEST(ChannelFlow, AParkedHostSendIsNotDroppedAsADeadProcesss) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  HostEnd host;
  EXPECT_EQ(this->sched.host_send(this->key("p"), host_text("a"), host.sent("a")).what,
            sent_kind::taken);
  const host_send_result b = this->sched.host_send(this->key("p"), host_text("b"), host.sent("b"));
  EXPECT_EQ(b.what, sent_kind::parked);
  EXPECT_NE(b.ticket, 0u);
  // A second host's (another program's output to the same channel), then a program's own send,
  // whose check looks for senders that are gone, then a killed one's.
  const host_send_result c = this->sched.host_send(this->key("p"), host_text("c"), host.sent("c"));
  EXPECT_EQ(c.what, sent_kind::parked);
  EXPECT_NE(c.ticket, b.ticket);
  const int dead = this->start(R"S((msg-send "p" "never"))S");
  this->run();
  const int d = this->start(R"S((begin (msg-send "p" "d") "d sent"))S");
  this->run();
  ASSERT_TRUE(this->sched.kill(dead));
  EXPECT_EQ(this->sched.check_send(this->key("p"), 1), send_gate::park);
  channel_stats s = this->sched.get_channel_stats(this->key("p"));
  EXPECT_EQ(s.senders, 3u) << "b, c and d";
  EXPECT_EQ(s.queued, 1u);
  EXPECT_EQ(s.waited, 4u);
  EXPECT_TRUE(host.told.empty()) << "a send that is over at once is the result's alone";

  this->start(R"S((msg-send "p" "e"))S");
  const int r = this->start(kFiveReceives);
  this->run();
  EXPECT_EQ(this->text(r), "abcde") << "in the order they came";
  EXPECT_EQ(this->text(d), "d sent");
  EXPECT_EQ(host.told, (std::vector<std::string>{"taken:b", "taken:c"})) << "each told once";
  s = this->sched.get_channel_stats(this->key("p"));
  EXPECT_EQ(s.senders, 0u);
  EXPECT_EQ(s.sent, 5u);
  EXPECT_EQ(s.dropped, 0u);
}

// Two hosts' sends parked on two channels: with a pid between them, the second park would take
// the first's place.
TYPED_TEST(ChannelFlow, HostSendsParkOnTwoChannelsAtOnce) {
  HostEnd host;
  for (const char *name : {"out", "err"}) {
    ASSERT_TRUE(this->sched.declare_channel(this->key(name), {1, false, channel_full::wait}));
    ASSERT_EQ(this->sched.host_send(this->key(name), host_text(name), nullptr).what,
              sent_kind::taken);
    ASSERT_EQ(
        this->sched.host_send(this->key(name), host_text(std::string(name) + "2"), host.sent(name))
            .what,
        sent_kind::parked);
  }
  EXPECT_EQ(this->sched.get_channel_stats(this->key("out")).senders, 1u);
  EXPECT_EQ(this->sched.get_channel_stats(this->key("err")).senders, 1u);
  const int r = this->start(R"S((begin
    (set a (msg-recv "err")) (set b (msg-recv "err"))
    (set c (msg-recv "out")) (set d (msg-recv "out")) (str-concat a b c d)))S");
  this->run();
  EXPECT_EQ(this->text(r), "errerr2outout2");
  EXPECT_EQ(host.told, (std::vector<std::string>{"taken:err", "taken:out"}));
}

TYPED_TEST(ChannelFlow, AHostSendWaitsBehindTheProgramsParkedBeforeIt) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  HostEnd host;
  this->start(R"S((begin (msg-send "p" "a") (msg-send "p" "b")))S"); // b parks
  this->run();
  ASSERT_EQ(this->sched.host_send(this->key("p"), host_text("c"), host.sent("c")).what,
            sent_kind::parked);
  this->start(R"S((msg-send "p" "d"))S");
  this->run();
  ASSERT_EQ(this->sched.host_send(this->key("p"), host_text("e"), host.sent("e")).what,
            sent_kind::parked);
  const int r = this->start(kFiveReceives);
  this->run();
  EXPECT_EQ(this->text(r), "abcde");
  EXPECT_EQ(host.told, (std::vector<std::string>{"taken:c", "taken:e"}));
}

// A byte capacity bounds what a host has queued, and a message larger than it still passes alone.
TYPED_TEST(ChannelFlow, AHostSendIsHeldByAByteCapacity) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {10, true, channel_full::wait}));
  HostEnd host;
  const auto send = [&](std::size_t n, const char *name) {
    return this->sched.host_send(this->key("p"), host_text(std::string(n, 'x')), host.sent(name))
        .what;
  };
  EXPECT_EQ(send(25, "large"), sent_kind::taken) << "alone in an empty queue";
  EXPECT_EQ(send(1, "one"), sent_kind::parked);
  EXPECT_EQ(this->sched.get_channel_stats(this->key("p")).bytes, 25u);
  EXPECT_TRUE(this->sched.pop_pending_message(this->key("p")).has_value());
  EXPECT_EQ(host.told, (std::vector<std::string>{"taken:one"}));
  EXPECT_EQ(send(9, "nine"), sent_kind::taken);
  EXPECT_EQ(send(1, "over"), sent_kind::parked);
  EXPECT_EQ(this->sched.get_channel_stats(this->key("p")).bytes, 10u);
}

TYPED_TEST(ChannelFlow, ACloseTellsAParkedHostSendAndALaterOneHearsClosed) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  HostEnd host;
  this->sched.host_send(this->key("p"), host_text("a"), nullptr);
  this->sched.host_send(this->key("p"), host_text("b"), host.sent("b"));
  EXPECT_EQ(this->sched.close_channel(this->key("p"), "done", ""), 1);
  EXPECT_EQ(host.told, (std::vector<std::string>{"lost:b"}));
  EXPECT_EQ(this->sched.host_send(this->key("p"), host_text("c"), host.sent("c")).what,
            sent_kind::closed);
  const int r =
      this->start(R"S((begin (set a (msg-recv "p")) (json-encode (list a (msg-recv "p")))))S");
  this->run();
  EXPECT_EQ(this->text(r), R"(["a",null])") << "what was taken is drained, then the end";
  EXPECT_EQ(host.told.size(), 1u);
}

TYPED_TEST(ChannelFlow, AReleaseTellsAParkedHostSendAndAKeyIsNotForgottenUnderOne) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {1, false, channel_full::wait}));
  HostEnd host;
  this->sched.host_send(this->key("p"), host_text("a"), nullptr);
  this->sched.host_send(this->key("p"), host_text("b"), host.sent("b"));
  EXPECT_FALSE(this->sched.release_channel(this->key("p"))) << "a host is parked on it";
  EXPECT_TRUE(host.told.empty());
  EXPECT_EQ(this->sched.release_channels("doc.channels."), 1u); // the document goes
  EXPECT_EQ(host.told, (std::vector<std::string>{"lost:b"}));
  EXPECT_TRUE(this->sched.release_channel(this->key("p")));
  EXPECT_EQ(this->sched.pending_message_count(this->key("p")), 0u);
}

// A cancelled send is gone: its host is not told, and the sender behind it, which may be smaller,
// is not held by it any more.
TYPED_TEST(ChannelFlow, ACancelledHostSendIsForgottenAndTheNextGoesOn) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {10, true, channel_full::wait}));
  HostEnd host;
  this->sched.host_send(this->key("p"), host_text("12345"), nullptr);
  const host_send_result big =
      this->sched.host_send(this->key("p"), host_text("1234567"), host.sent("big"));
  const host_send_result little =
      this->sched.host_send(this->key("p"), host_text("ab"), host.sent("little"));
  ASSERT_EQ(big.what, sent_kind::parked);
  ASSERT_EQ(little.what, sent_kind::parked) << "behind the big one, though it would fit";
  EXPECT_FALSE(this->sched.cancel_host_send(this->key("other"), big.ticket));
  EXPECT_FALSE(this->sched.cancel_host_send(this->key("p"), 0));
  EXPECT_TRUE(this->sched.cancel_host_send(this->key("p"), big.ticket));
  EXPECT_FALSE(this->sched.cancel_host_send(this->key("p"), big.ticket)) << "once";
  EXPECT_EQ(host.told, (std::vector<std::string>{"taken:little"}));
  EXPECT_FALSE(this->sched.cancel_host_send(this->key("p"), little.ticket)) << "it was taken";
  EXPECT_EQ(this->sched.get_channel_stats(this->key("p")).bytes, 7u);
}

// A host lets its own parked send go whatever the room, as when the program it speaks for has ended
// and its reader may never come. It is queued past the capacity, in its turn among what is queued,
// counted and copied as any other; what is parked behind it waits on.
TYPED_TEST(ChannelFlow, AHostsParkedSendMayGoPastTheCapacity) {
  channel_flow_policy copied{5, true, channel_full::wait};
  copied.copies = {this->key("log")};
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), copied));
  HostEnd host;
  this->sched.host_send(this->key("p"), host_text("12345"), nullptr);
  const host_send_result last =
      this->sched.host_send(this->key("p"), host_text("the rest"), host.sent("last"));
  const host_send_result behind =
      this->sched.host_send(this->key("p"), host_text("ab"), host.sent("behind"));
  ASSERT_EQ(last.what, sent_kind::parked);
  ASSERT_EQ(behind.what, sent_kind::parked);
  EXPECT_FALSE(this->sched.admit_host_send(this->key("other"), last.ticket));
  EXPECT_FALSE(this->sched.admit_host_send(this->key("p"), 0));
  EXPECT_TRUE(this->sched.admit_host_send(this->key("p"), last.ticket));
  EXPECT_FALSE(this->sched.admit_host_send(this->key("p"), last.ticket)) << "once";
  EXPECT_EQ(host.told, (std::vector<std::string>{"taken:last"}));
  const channel_stats s = this->sched.get_channel_stats(this->key("p"));
  EXPECT_EQ(s.bytes, 13u);
  EXPECT_EQ(s.sent, 2u);
  EXPECT_EQ(s.senders, 1u);
  EXPECT_EQ(this->sched.pending_message_count(this->key("log")), 2u);
  const int r =
      this->start(R"S((json-encode (list (msg-recv "p") (msg-recv "p") (msg-recv "p"))))S");
  this->run();
  EXPECT_EQ(this->text(r), R"(["12345","the rest","ab"])");
  EXPECT_EQ(host.told, (std::vector<std::string>{"taken:last", "taken:behind"}));
}

// A host's tee makes its copies itself: each is one hop, whatever the channel it goes to copies.
TYPED_TEST(ChannelFlow, AHostsCopyIsNotCopiedOn) {
  HostEnd host;
  channel_flow_policy p{1, false, channel_full::wait};
  p.copies = {this->key("log")};
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), p));
  EXPECT_EQ(this->sched.host_send_copy(this->key("p"), host_text("a"), host.sent("a")).what,
            sent_kind::taken);
  EXPECT_EQ(this->sched.pending_message_count(this->key("log")), 0u) << "one hop";
  ASSERT_EQ(this->sched.host_send_copy(this->key("p"), host_text("b"), host.sent("b")).what,
            sent_kind::parked);
  EXPECT_TRUE(this->sched.pop_pending_message(this->key("p")).has_value());
  EXPECT_EQ(host.told, std::vector<std::string>{"taken:b"}) << "it waited its turn, as a send does";
  EXPECT_EQ(this->sched.pending_message_count(this->key("log")), 0u) << "nor when it is admitted";
  EXPECT_TRUE(this->sched.pop_pending_message(this->key("p")).has_value());
  EXPECT_EQ(this->sched.host_send(this->key("p"), host_text("c"), nullptr).what, sent_kind::taken);
  EXPECT_EQ(this->sched.pending_message_count(this->key("log")), 1u) << "a plain send is copied";
}

// Nor when the host lets one go past the room there.
TYPED_TEST(ChannelFlow, AHostsParkedCopyPastTheCapacityIsNotCopiedOn) {
  HostEnd host;
  channel_flow_policy p{1, false, channel_full::wait};
  p.copies = {this->key("log")};
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), p));
  this->sched.host_send_copy(this->key("p"), host_text("a"), nullptr);
  const host_send_result b =
      this->sched.host_send_copy(this->key("p"), host_text("b"), host.sent("b"));
  ASSERT_EQ(b.what, sent_kind::parked);
  EXPECT_TRUE(this->sched.admit_host_send(this->key("p"), b.ticket));
  EXPECT_EQ(host.told, std::vector<std::string>{"taken:b"});
  EXPECT_EQ(this->sched.pending_message_count(this->key("p")), 2u);
  EXPECT_EQ(this->sched.pending_message_count(this->key("log")), 0u);
}

// A host's send on a key with no policy keeps today's cap and makes no state (R8); on a `drop` one
// it is dropped and counted, on a `refuse` one refused and counted. None of them waits.
TYPED_TEST(ChannelFlow, AHostSendKeepsTheOtherRules) {
  HostEnd host;
  for (int i = 0; i < 1030; ++i)
    ASSERT_EQ(this->sched.host_send(this->key("q"), host_text("x"), host.sent("q")).what,
              sent_kind::taken);
  EXPECT_EQ(this->sched.pending_message_count(this->key("q")), 1024u);
  EXPECT_FALSE(this->sched.get_channel_stats(this->key("q")).state);

  ASSERT_TRUE(this->sched.declare_channel(this->key("log"), {1, false, channel_full::drop}));
  ASSERT_TRUE(this->sched.declare_channel(this->key("job"), {1, false, channel_full::refuse}));
  for (int i = 0; i < 2; ++i) {
    EXPECT_EQ(this->sched.host_send(this->key("log"), host_text("x"), host.sent("log")).what,
              sent_kind::taken);
    EXPECT_EQ(this->sched.host_send(this->key("job"), host_text("x"), host.sent("job")).what,
              i == 0 ? sent_kind::taken : sent_kind::full);
  }
  EXPECT_EQ(this->sched.get_channel_stats(this->key("log")).dropped, 1u);
  EXPECT_EQ(this->sched.get_channel_stats(this->key("job")).refused, 1u);
  EXPECT_TRUE(host.told.empty());
}

TYPED_TEST(ChannelFlow, AHostReceivesTheNextMessageOnce) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("in"), {1, false, channel_full::wait}));
  HostEnd host;
  const host_receive_result w = this->sched.host_receive(this->key("in"), host.take());
  ASSERT_EQ(w.what, recv_kind::waiting);
  EXPECT_NE(w.ticket, 0u);
  EXPECT_EQ(this->sched.get_channel_stats(this->key("in")).receivers, 1u);
  // The first goes to the host, whatever the room; the second is queued, the third parks.
  const int s = this->start(R"S((begin
    (msg-send "in" "a") (msg-send "in" "b") (msg-send "in" "c") "sent"))S");
  this->run();
  EXPECT_EQ(host.told, (std::vector<std::string>{"msg:a"}));
  EXPECT_EQ(this->waiting_on(s), "send " + this->key("in"));
  EXPECT_FALSE(this->sched.cancel_host_receive(this->key("in"), w.ticket)) << "it was given one";
  // Each receive makes room, as a program's does.
  host_receive_result r = this->sched.host_receive(this->key("in"), host.take());
  ASSERT_EQ(r.what, recv_kind::message);
  EXPECT_EQ(HostEnd::text_of(r.msg), "b");
  EXPECT_EQ(r.ticket, 0u);
  this->run();
  EXPECT_EQ(this->text(s), "sent");
  r = this->sched.host_receive(this->key("in"), host.take());
  ASSERT_EQ(r.what, recv_kind::message);
  EXPECT_EQ(HostEnd::text_of(r.msg), "c");
  EXPECT_EQ(host.told.size(), 1u);
}

TYPED_TEST(ChannelFlow, AHostReceiveHearsTheEnd) {
  HostEnd host;
  ASSERT_EQ(this->sched.host_receive(this->key("in"), host.take()).what, recv_kind::waiting);
  this->start(R"S((msg-close "in" "gone" "the writer left"))S");
  this->run();
  EXPECT_EQ(host.told, (std::vector<std::string>{"end:gone:the writer left"}));
  const host_receive_result r = this->sched.host_receive(this->key("in"), host.take());
  EXPECT_EQ(r.what, recv_kind::closed);
  EXPECT_EQ(r.end.code, "gone");
  EXPECT_EQ(r.end.reason, "the writer left");
  // What was queued before a close is drained first.
  this->start(R"S((begin (msg-send "in2" "last") (msg-close "in2")))S");
  this->run();
  EXPECT_EQ(this->sched.host_receive(this->key("in2"), host.take()).what, recv_kind::message);
  EXPECT_EQ(this->sched.host_receive(this->key("in2"), host.take()).what, recv_kind::closed);
  EXPECT_EQ(host.told.size(), 1u);
}

// A host that waits on an undeclared key makes state for it only while it waits (R8).
TYPED_TEST(ChannelFlow, AHostReceiveLeavesAnUndeclaredKeyAsItWas) {
  HostEnd host;
  const std::string key = this->key("q");
  host_receive_result w = this->sched.host_receive(key, host.take());
  ASSERT_EQ(w.what, recv_kind::waiting);
  EXPECT_FALSE(this->sched.release_channel(key)) << "a host waits on it";
  EXPECT_FALSE(this->sched.get_channel_stats(key).declared);
  EXPECT_TRUE(this->sched.cancel_host_receive(key, w.ticket));
  EXPECT_FALSE(this->sched.cancel_host_receive(key, w.ticket));
  EXPECT_FALSE(this->sched.get_channel_stats(key).state);
  w = this->sched.host_receive(key, host.take());
  ASSERT_EQ(w.what, recv_kind::waiting);
  this->start(R"S((begin (msg-send "q" "a") (msg-send "q" "b")))S");
  this->run();
  EXPECT_EQ(host.told, (std::vector<std::string>{"msg:a"}));
  EXPECT_FALSE(this->sched.get_channel_stats(key).state);
  EXPECT_EQ(this->sched.pending_message_count(key), 1u);
  EXPECT_TRUE(this->sched.release_channel(key));
  // A document that goes tells the host that waits on one of its keys.
  ASSERT_EQ(this->sched.host_receive(key, host.take()).what, recv_kind::waiting);
  EXPECT_EQ(this->sched.release_channels("doc.channels."), 1u);
  EXPECT_EQ(host.told.back(), "end:gone:the channel was released");
}

// A message goes to every receiver waiting, whichever it is, as it does to two processes.
TYPED_TEST(ChannelFlow, AHostAndAProgramWaitingBothReceive) {
  HostEnd host;
  const int r = this->start(R"S((get-attr (msg-recv "q") "payload"))S");
  this->run();
  ASSERT_EQ(this->sched.host_receive(this->key("q"), host.take()).what, recv_kind::waiting);
  ASSERT_EQ(this->sched.host_receive(this->key("q"), host.take()).what, recv_kind::waiting);
  EXPECT_EQ(this->sched.get_channel_stats(this->key("q")).receivers, 3u);
  this->start(R"S((msg-send "q" "both"))S");
  this->run();
  EXPECT_EQ(this->text(r), "both");
  EXPECT_EQ(host.told, (std::vector<std::string>{"msg:both", "msg:both"}));
  EXPECT_EQ(this->sched.pending_message_count(this->key("q")), 0u);
}

// IO-1b: a tee's `wait` copy paces a host's send as it does a program's, and a host that waits on
// the copy gives it room.
TYPED_TEST(ChannelFlow, ATeesCopyPacesAHostSend) {
  ASSERT_TRUE(this->sched.declare_channel(this->key("copy"), {1, false, channel_full::wait}));
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"),
                                          tee_flow(8, channel_full::wait, {this->key("copy")})));
  HostEnd host;
  ASSERT_EQ(this->sched.host_send(this->key("p"), host_text("a"), nullptr).what, sent_kind::taken);
  ASSERT_EQ(this->sched.host_send(this->key("p"), host_text("b"), host.sent("b")).what,
            sent_kind::parked)
      << "the copy is full";
  EXPECT_TRUE(this->sched.pop_pending_message(this->key("copy")).has_value());
  EXPECT_EQ(host.told, (std::vector<std::string>{"taken:b"}));
  ASSERT_EQ(this->sched.host_send(this->key("p"), host_text("c"), host.sent("c")).what,
            sent_kind::parked);
  EXPECT_EQ(this->sched.release_channels(this->key("p")), 1u);
  EXPECT_EQ(host.told.back(), "lost:c");
}

// post_call is how a host's own thread reaches the scheduler: it runs there, in order, and wakes a
// run with nothing to do.
TYPED_TEST(ChannelFlow, APostedCallRunsOnTheSchedulersThread) {
  const int r = this->start(R"S((begin (set a (msg-recv "q")) (str-concat a (msg-recv "q"))))S");
  this->run();
  std::thread::id ran;
  scheduler_base *given = nullptr;
  std::thread poster([&] {
    EXPECT_TRUE(this->sched.post_call([&](scheduler_base &s) {
      ran = std::this_thread::get_id();
      given = &s;
      s.host_send(this->key("q"), host_text("1"), nullptr);
    }));
    EXPECT_TRUE(this->sched.post_call(
        [&](scheduler_base &s) { s.host_send(this->key("q"), host_text("2"), nullptr); }));
  });
  this->run_until_done(r, 10.0);
  poster.join();
  EXPECT_EQ(this->text(r), "12");
  EXPECT_EQ(ran, std::this_thread::get_id());
  EXPECT_EQ(given, &this->sched);
}

// A producer on its own thread that has at most one send under way, as a program's output does:
// everything arrives, in order, and no more than the capacity is ever queued.
TYPED_TEST(ChannelFlow, AHostThatSendsOneAtATimeIsHeldByASlowReader) {
  constexpr int kMessages = 400;
  constexpr std::size_t kSize = 100, kCapacity = 1000;
  ASSERT_TRUE(this->sched.declare_channel(this->key("p"), {kCapacity, true, channel_full::wait}));
  std::mutex mutex;
  std::condition_variable cv;
  bool over = true;
  std::size_t most = 0, waits = 0;
  std::thread producer([&] {
    for (int i = 0; i < kMessages; ++i) {
      std::unique_lock<std::mutex> lock(mutex);
      if (!cv.wait_for(lock, std::chrono::seconds(20), [&] { return over; }))
        return;
      over = false;
      lock.unlock();
      const auto next = [&] {
        std::lock_guard<std::mutex> l(mutex);
        over = true;
        cv.notify_all();
      };
      this->sched.post_call([&, i, next](scheduler_base &s) {
        value_t msg = make_dict({{"n", value_t(static_cast<std::int64_t>(i))},
                                 {"payload", value_t(std::string(kSize, '.'))}});
        const auto sent = s.host_send(this->key("p"), std::move(msg), [next](bool) { next(); });
        most = std::max(most, s.get_channel_stats(this->key("p")).bytes);
        if (sent.what == sent_kind::parked)
          ++waits;
        else
          next();
      });
    }
  });
  const int r = this->start(R"S((begin
    (set i 0) (set wrong 0)
    (while (< i 400) (begin
      (if (== (% i 50) 0) (sleep 0.01) nil)
      (set m (msg-recv "p"))
      (if (== (get-attr m "n") i) nil (set wrong (+ wrong 1)))
      (set i (+ i 1))))
    (json-encode (list i wrong))))S");
  this->run_until_done(r, 30.0);
  producer.join();
  EXPECT_EQ(this->text(r), "[400,0]") << this->error(r);
  EXPECT_LE(most, kCapacity);
  EXPECT_GT(waits, 0u) << "the producer never waited: this proved nothing";
  EXPECT_EQ(this->sched.get_channel_stats(this->key("p")).dropped, 0u);
}

// The table keeps which primaries copy into a key, so making a copy's entry reads them, not every
// entry; a primary's release forgets its copies (review io1b-tee-perf-3).
TEST(ChannelTable, ItKeepsWhichPrimariesCopyIntoAKeyUntilTheyAreReleased) {
  detail::channel_table t;
  t.note_copier("g.c", "doc.channels.p");
  t.note_copier("g.c", "doc.channels.p");
  t.note_copier("g.c", "other.channels.q");
  t.get("doc.channels.p").policy = tee_flow(8, channel_full::drop, {"g.c"});
  t.get("other.channels.q").policy = tee_flow(8, channel_full::drop, {"g.c"});
  ASSERT_NE(t.copiers_of("g.c"), nullptr);
  EXPECT_EQ(*t.copiers_of("g.c"), (std::vector<std::string>{"doc.channels.p", "other.channels.q"}));
  EXPECT_EQ(t.copiers_of("doc.channels.p"), nullptr);
  t.take_under("doc.channels.");
  ASSERT_NE(t.copiers_of("g.c"), nullptr);
  EXPECT_EQ(*t.copiers_of("g.c"), (std::vector<std::string>{"other.channels.q"}));
  t.take_under("other.");
  EXPECT_EQ(t.copiers_of("g.c"), nullptr);
}

// --- What a move can't carry yet: refused (the codec part of IO-1 follows MC.9-MC.11) ---

TEST(ChannelFlowMoves, ASnapshotRefusesAFamilyWhoseKeysHaveChannelState) {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  async_scheduler sched;
  sched.set_watch_root(&tree);
  memory_tracker tracker;
  intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.tracker = &tracker;
  ictx.proc = make_process();
  apply_chroot(ictx, tree, "doc");
  environment_ptr env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  execute_options opts;
  opts.env = env;
  const int pid = sched.execute(std::string(R"S((begin (msg-recv "in") 1))S"), opts);
  sched.sync_run(1000000, 5.0);
  family_options fo;
  fo.key_roots = {"doc"};
  const int pids[] = {pid};
  ASSERT_TRUE(sched.can_snapshot(pids, fo).ok()) << sched.can_snapshot(pids, fo).message;
  ASSERT_TRUE(
      sched.declare_channel(resolve_channel_key("doc", "out"), {4, false, channel_full::wait}));
  const family_check declared = sched.can_snapshot(pids, fo);
  EXPECT_EQ(declared.what, move_refusal::channel_flow) << declared.message;
  EXPECT_NE(declared.message.find(resolve_channel_key("doc", "out")), std::string::npos)
      << declared.message;
}

TEST(ChannelFlowMoves, ASnapshotRefusesAParkedSender) {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  async_scheduler sched;
  sched.set_watch_root(&tree);
  memory_tracker tracker;
  intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.tracker = &tracker;
  ictx.proc = make_process();
  apply_chroot(ictx, tree, "doc");
  environment_ptr env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  // The channel is not under the family's key roots: the member parked on it is what refuses.
  const std::string pipe = resolve_channel_key("doc", "pipe");
  ASSERT_TRUE(sched.declare_channel(pipe, {1, false, channel_full::wait}));
  execute_options opts;
  opts.env = env;
  const int pid = sched.execute(
      std::string(R"S((begin (msg-send "pipe" "1") (msg-send "pipe" "2") 1))S"), opts);
  sched.sync_run(1000000, 5.0);
  ASSERT_EQ(sched.get_process_info(pid)->waiting_on.value_or(""), "send " + pipe);
  family_options fo;
  fo.key_roots = {"elsewhere"};
  const int pids[] = {pid};
  const family_check c = sched.can_snapshot(pids, fo);
  EXPECT_EQ(c.what, move_refusal::channel_flow) << c.message;
  EXPECT_EQ(c.pid, pid);
}

TEST(ChannelFlowMoves, TheSyncSchedulerRefusesToMoveAProcessWithChannelState) {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  scheduler sched;
  sched.set_watch_root(&tree);
  memory_tracker tracker;
  intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.tracker = &tracker;
  ictx.proc = make_process();
  apply_chroot(ictx, tree, "doc");
  environment_ptr env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  execute_options opts;
  opts.env = env;
  opts.root_path = "doc";
  const int pid = sched.execute(std::string(R"S((begin (msg-recv "in") 1))S"), opts);
  sched.run(1000000, 5.0);
  EXPECT_EQ(sched.channel_move_refusal(pid), "");
  EXPECT_TRUE(sched.snapshot(pid, tree("moves.before")));
  sched.close_channel(resolve_channel_key("doc", "in2"), "done", "");
  EXPECT_NE(sched.channel_move_refusal(pid).find("doc.channels.in2"), std::string::npos)
      << sched.channel_move_refusal(pid);
  EXPECT_FALSE(sched.snapshot(pid, tree("moves.after"))) << "snapshot(pid) took channel state";
}

TEST(ChannelFlowMoves, ASnapshotRefusesAReceiverOnAKeyWithStateOutsideItsKeyRoots) {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  async_scheduler sched;
  sched.set_watch_root(&tree);
  memory_tracker tracker;
  intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.tracker = &tracker;
  ictx.proc = make_process();
  apply_chroot(ictx, tree, "doc");
  environment_ptr env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  execute_options opts;
  opts.env = env;
  const int pid = sched.execute(std::string(R"S((begin (msg-recv "in") 1))S"), opts);
  sched.sync_run(1000000, 5.0);
  family_options fo;
  fo.key_roots = {"elsewhere"};
  const int pids[] = {pid};
  ASSERT_TRUE(sched.can_snapshot(pids, fo).ok()) << sched.can_snapshot(pids, fo).message;
  ASSERT_TRUE(
      sched.declare_channel(resolve_channel_key("doc", "in"), {4, false, channel_full::wait}));
  const family_check c = sched.can_snapshot(pids, fo);
  EXPECT_EQ(c.what, move_refusal::channel_flow) << c.message;
  EXPECT_EQ(c.pid, pid);
}

// IO-1b: a tee makes its copy targets keys with state, so a family whose keys hold only a copy
// target is refused until the codec carries channel flow.
TEST(ChannelFlowMoves, ASnapshotRefusesAFamilyWhoseKeysHoldOnlyACopyTarget) {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  async_scheduler sched;
  sched.set_watch_root(&tree);
  memory_tracker tracker;
  intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.tracker = &tracker;
  ictx.proc = make_process();
  apply_chroot(ictx, tree, "side");
  environment_ptr env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  execute_options opts;
  opts.env = env;
  const int pid = sched.execute(std::string(R"S((begin (msg-recv "in") 1))S"), opts);
  sched.sync_run(1000000, 5.0);
  family_options fo;
  fo.key_roots = {"side"};
  const int pids[] = {pid};
  ASSERT_TRUE(sched.can_snapshot(pids, fo).ok()) << sched.can_snapshot(pids, fo).message;
  const std::string target = resolve_channel_key("side", "log");
  ASSERT_TRUE(sched.declare_channel(resolve_channel_key("doc", "out"),
                                    tee_flow(4, channel_full::drop, {target})));
  const family_check c = sched.can_snapshot(pids, fo);
  EXPECT_EQ(c.what, move_refusal::channel_flow) << c.message;
  EXPECT_NE(c.message.find(target), std::string::npos) << c.message;
}

} // namespace

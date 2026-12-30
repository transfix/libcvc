// IO-1, the scheduler part (docs/roadmap/ARIADNE_STDIO.md 5.3, 6.1; channel_flow.h): a channel's
// end (msg-close), its capacity and full policy (drop, refuse, wait), the parked sender, and
// (msg-stats). Each case runs on both schedulers: the sync one (cvc exec, the coordinator) and the
// async stackless one (Ariadne).

#include <chrono>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <cvc/state/state_message.h>
#include <cvc/state/state_message_bus.h>
#include <functional>
#include <gtest/gtest.h>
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

} // namespace

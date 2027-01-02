// IO-2a (docs/roadmap/ARIADNE_STDIO.md 5.1, 5.2, 6.4; stdio_binding.h, stdio_pump.h): a process's
// stdin, stdout and stderr. The binding and its inheritance, spawn-opts, (stdio), print, eprint
// and read-line through it, the direction rules, and the scheduler-thread core an edge drives.
// Each case runs on both schedulers: the sync one (cvc exec, pycvc) and the async stackless one
// (Ariadne).

#include <algorithm>
#include <chrono>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stdio_pump.h>
#include <cvc/state/state_exec/stdio_spec.h>
#include <deque>
#include <gtest/gtest.h>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <vector>

namespace {

using namespace cvc::state_exec;

// An edge's keys, as a host with no root names them.
const std::string kIn = "edge.stdin";
const std::string kOut = "edge.stdout";
const std::string kErr = "edge.stderr";

stdio_ptr edge_binding() {
  return std::make_shared<stdio_binding>(stdio_slot::channel(kIn, true),
                                         stdio_slot::channel(kOut, true),
                                         stdio_slot::channel(kErr, true));
}

// A stdin line as an edge posts it (the envelope a msg-send makes).
value_t line_msg(const std::string &key, const std::string &text) {
  return make_dict({{"status", value_t(std::string("delivered"))},
                    {"path", value_t(key)},
                    {"content_type", value_t(std::string("text/plain"))},
                    {"payload", value_t(text)}});
}

// A message's payload: an envelope's "payload", else the value's own text.
std::string payload_of(const value_t &msg) {
  if (const auto *d = std::get_if<dict_ptr>(&msg.v); d && *d)
    for (const auto &[k, v] : **d)
      if (k == "payload") {
        if (const auto *s = std::get_if<std::string>(&v.v))
          return *s;
        return "<payload " + v.type_name() + ">";
      }
  if (const auto *s = std::get_if<std::string>(&msg.v))
    return *s;
  return "<" + msg.type_name() + ">";
}

std::string field_text(const value_t &msg, const std::string &name) {
  if (const auto *d = std::get_if<dict_ptr>(&msg.v); d && *d)
    for (const auto &[k, v] : **d)
      if (k == name)
        return to_string(v);
  return "<none>";
}

std::string strip_cr(std::string s) {
  s.erase(std::remove(s.begin(), s.end(), '\r'), s.end());
  return s;
}

template <class S> class StdioBinding : public ::testing::Test {
protected:
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  S sched;
  memory_tracker tracker;
  intrinsics_context ictx;
  environment_ptr env;
  channel_policy policy; // installed by the cases that need one (ictx.channels)

  void SetUp() override {
    sched.set_watch_root(&tree);
    ictx.sched = &sched;
    ictx.tracker = &tracker;
    ictx.proc = make_process();
    apply_chroot(ictx, tree, "doc");
    // Children get the intrinsics too (a host's spawn context), so their print is the bound one.
    ictx.spawn_context = make_spawn_context();
    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }

  static constexpr bool kSync = std::is_same_v<S, scheduler>;

  std::string key(const std::string &name) const { return resolve_channel_key("doc", name); }

  int start(const std::string &script, stdio_ptr stdio = nullptr) {
    execute_options opts;
    opts.env = env;
    opts.root_path = "doc";
    opts.stdio = std::move(stdio);
    return sched.execute(script, opts);
  }

  // A program with no chroot, as cvc exec runs a script: every key with state is under its root.
  int start_unchrooted(const std::string &script, stdio_ptr stdio = nullptr) {
    execute_options opts;
    opts.env = env;
    opts.stdio = std::move(stdio);
    return sched.execute(script, opts);
  }

  void run() {
    if constexpr (kSync)
      sched.run(1000000, 5.0);
    else
      sched.sync_run(1000000, 5.0);
  }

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

  // The process's result as text: a string as it is, anything else as it prints.
  std::string text(int pid) const {
    const std::optional<value_t> r = sched.get_result(pid);
    if (!r)
      return "<no result: " + sched.get_exit_error(pid).value_or("none") + ">";
    if (const auto *s = std::get_if<std::string>(&r->v))
      return *s;
    return to_string(*r);
  }

  process_status status(int pid) const {
    const std::optional<process_info> info = sched.get_process_info(pid);
    return info ? info->status : process_status::terminated;
  }

  std::string waiting_on(int pid) const {
    const std::optional<process_info> info = sched.get_process_info(pid);
    return info && info->waiting_on ? *info->waiting_on : std::string();
  }

  // Every message waiting on `k`, popped, as payloads.
  std::vector<std::string> take(const std::string &k) {
    std::vector<std::string> out;
    while (const std::optional<value_t> m = sched.pop_pending_message(k))
      out.push_back(payload_of(*m));
    return out;
  }

  // The first `n` messages waiting on `k`, popped one at a time, as payloads. (Each pop may admit
  // a parked sender, which take() would then pop too.)
  std::vector<std::string> pop_n(const std::string &k, int n) {
    std::vector<std::string> out;
    for (int i = 0; i < n; ++i)
      if (const std::optional<value_t> m = sched.pop_pending_message(k))
        out.push_back(payload_of(*m));
    return out;
  }

  // What `script` prints to stdout with no binding (today's bytes).
  std::string printed_unbound(const std::string &script) {
    testing::internal::CaptureStdout();
    const int pid = start(script);
    run();
    std::cout.flush();
    std::string out = strip_cr(testing::internal::GetCapturedStdout());
    EXPECT_TRUE(is_finished(status(pid)));
    return out;
  }
};

using Schedulers = ::testing::Types<scheduler, async_scheduler>;
TYPED_TEST_SUITE(StdioBinding, Schedulers);

// --- R7: no binding is today's path ---

TYPED_TEST(StdioBinding, AProcessWithNoBindingPrintsToStdoutAsToday) {
  EXPECT_EQ(this->printed_unbound(R"S((print "a" 1))S"), "\"a\" 1\n");
  EXPECT_TRUE(this->take(this->key("stdout")).empty());
}

TYPED_TEST(StdioBinding, ReadLineWithNoBindingGivesNil) {
  const int pid = this->start(R"S((begin (json-encode (list (read-line)))))S");
  this->run();
  EXPECT_EQ(this->text(pid), "[null]");
}

TYPED_TEST(StdioBinding, EprintWithNoBindingWritesToStderr) {
  testing::internal::CaptureStderr();
  const int pid = this->start(R"S((eprint "e" 2))S");
  this->run();
  std::cerr.flush();
  EXPECT_EQ(strip_cr(testing::internal::GetCapturedStderr()), "\"e\" 2\n");
  EXPECT_TRUE(is_finished(this->status(pid)));
}

TYPED_TEST(StdioBinding, AnUnusedBindingDeclaresNoChannel) {
  const stdio_ptr b = edge_binding();
  const int pid = this->start("(+ 1 2)", b);
  this->run();
  EXPECT_EQ(this->text(pid), "3");
  for (const std::string &k : {kIn, kOut, kErr})
    EXPECT_FALSE(this->sched.get_channel_stats(k).state) << k << ": R8, no state for a key unused";
  EXPECT_FALSE(b->used(stdio_name::in));
  EXPECT_FALSE(b->used(stdio_name::out));
}

// --- print and eprint through the binding ---

TYPED_TEST(StdioBinding, PrintSendsItsLineAsOneTextMessageWithItsNewline) {
  testing::internal::CaptureStdout();
  const int pid = this->start(R"S((begin (print "hi" 1) (print 2.5) "done"))S", edge_binding());
  this->run();
  std::cout.flush();
  EXPECT_EQ(testing::internal::GetCapturedStdout(), "") << "nothing reaches fd 1";
  EXPECT_EQ(this->text(pid), "done");
  const std::optional<value_t> first = this->sched.pop_pending_message(kOut);
  ASSERT_TRUE(first);
  EXPECT_EQ(payload_of(*first), "\"hi\" 1\n") << "a string prints quoted, as print prints it";
  EXPECT_EQ(field_text(*first, "content_type"), "\"text/plain\"");
  EXPECT_EQ(this->take(kOut), std::vector<std::string>{"2.5\n"});
}

TYPED_TEST(StdioBinding, ACompoundPrintIsOneMessageWithTodaysText) {
  const std::string script = R"S((print (list 1 (dict "a" (list 2 3))) "x"))S";
  const std::string want = this->printed_unbound(script);
  ASSERT_FALSE(want.empty());
  const int pid = this->start(script, edge_binding());
  this->run();
  EXPECT_TRUE(is_finished(this->status(pid)));
  EXPECT_EQ(this->take(kOut), std::vector<std::string>{want});
}

TYPED_TEST(StdioBinding, EprintGoesToTheBoundStderr) {
  const int pid = this->start(R"S((begin (eprint "oops" 3) (print 4) "done"))S", edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), "done");
  EXPECT_EQ(this->take(kErr), std::vector<std::string>{"\"oops\" 3\n"});
  EXPECT_EQ(this->take(kOut), std::vector<std::string>{"4\n"});
}

TYPED_TEST(StdioBinding, AHostOwnedSlotDeclaresTheDefaultPolicyAtItsFirstUse) {
  const stdio_ptr b = edge_binding();
  const int pid = this->start(R"S((begin (print 1) (eprint 2) (msg-stats "stdin") "done"))S", b);
  this->run();
  EXPECT_EQ(this->text(pid), "done");
  const channel_stats in = this->sched.get_channel_stats(kIn);
  const channel_stats out = this->sched.get_channel_stats(kOut);
  const channel_stats err = this->sched.get_channel_stats(kErr);
  EXPECT_TRUE(in.declared && out.declared && err.declared);
  EXPECT_EQ(in.policy, (channel_flow_policy{64 * 1024, true, channel_full::wait}));
  EXPECT_EQ(out.policy, (channel_flow_policy{64 * 1024, true, channel_full::wait}));
  EXPECT_EQ(err.policy, (channel_flow_policy{64 * 1024, true, channel_full::drop}));
  EXPECT_TRUE(b->used(stdio_name::in));
  EXPECT_TRUE(b->used(stdio_name::out));
  EXPECT_TRUE(b->used(stdio_name::err));
}

TYPED_TEST(StdioBinding, PrintParksOnAFullWaitStdoutUntilAReceiveMakesRoom) {
  ASSERT_TRUE(this->sched.declare_channel(kOut, {2, false, channel_full::wait}));
  const int pid =
      this->start(R"S((begin (print 1) (print 2) (print 3) (print 4) "done"))S", edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting);
  EXPECT_EQ(this->waiting_on(pid), "send " + kOut);
  EXPECT_EQ(this->pop_n(kOut, 1), std::vector<std::string>{"1\n"}); // room: 3 is admitted
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting) << "4 parks behind it";
  EXPECT_EQ(this->pop_n(kOut, 2), (std::vector<std::string>{"2\n", "3\n"}));
  this->run();
  EXPECT_EQ(this->text(pid), "done");
  EXPECT_EQ(this->take(kOut), std::vector<std::string>{"4\n"});
}

TYPED_TEST(StdioBinding, ACompoundPrintParksOnAFullStdout) {
  ASSERT_TRUE(this->sched.declare_channel(kOut, {1, false, channel_full::wait}));
  const int pid =
      this->start(R"S((begin (print 0) (print (list 1 (dict "k" 2))) "done"))S", edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting) << this->text(pid);
  EXPECT_EQ(this->waiting_on(pid), "send " + kOut);
  EXPECT_EQ(this->pop_n(kOut, 1), std::vector<std::string>{"0\n"});
  this->run();
  EXPECT_EQ(this->text(pid), "done");
  EXPECT_EQ(this->take(kOut).size(), 1u);
}

TYPED_TEST(StdioBinding, PrintToAFullRefusingStdoutRaises) {
  // A stdout redirected to a channel whose policy refuses a full send: print raises, as msg-send
  // would, rather than parking or going past the capacity.
  ASSERT_TRUE(this->sched.declare_channel(kOut, {1, false, channel_full::refuse}));
  const int pid = this->start(R"S((try (begin (print 1) (print 2) "printed")
    (catch (RuntimeError e) "raised")))S",
                              edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), "raised");
  EXPECT_EQ(this->take(kOut), std::vector<std::string>{"1\n"});
}

TYPED_TEST(StdioBinding, PrintThatCannotParkIsQueuedPastTheCapacity) {
  // A generator's body can't park (IO-Q3 (a)): its print goes past the capacity, and the next
  // print that can park waits.
  ASSERT_TRUE(this->sched.declare_channel(kOut, {1, false, channel_full::wait}));
  const int pid = this->start(R"S((begin
    (print 0)
    (next (generator (lambda () (begin (print 1) (print 2) (yield 7)))))
    (print 3)
    "done"))S",
                              edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting) << this->text(pid);
  EXPECT_EQ(this->waiting_on(pid), "send " + kOut) << "print 3 parks";
  EXPECT_EQ(this->pop_n(kOut, 3), (std::vector<std::string>{"0\n", "1\n", "2\n"}));
  this->run();
  EXPECT_EQ(this->text(pid), "done");
  EXPECT_EQ(this->take(kOut), std::vector<std::string>{"3\n"});
}

// --- print on a stdout that copies (IO-1b's tee: x IO-2) ---

const std::string kLog = "edge.log";

TYPED_TEST(StdioBinding, APrintParkedBehindAFullTeeCopyGivesNilWhenAdmitted) {
  // stdout copies into a full `wait` log: print waits for the log's room, and once admitted gives
  // nil, as a print admitted by stdout's own room does. The line reaches both.
  ASSERT_TRUE(this->sched.declare_channel(kLog, {1, false, channel_full::wait}));
  ASSERT_TRUE(this->sched.declare_channel(kOut, {8, false, channel_full::wait, {kLog}}));
  const int pid = this->start(R"S((begin (print 1) (if (is-null (print 2)) "nil" "not nil")))S",
                              edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting) << this->text(pid);
  EXPECT_EQ(this->pop_n(kLog, 1), std::vector<std::string>{"1\n"}); // room: print 2 goes on
  this->run();
  EXPECT_EQ(this->text(pid), "nil");
  EXPECT_EQ(this->take(kOut), (std::vector<std::string>{"1\n", "2\n"}));
  EXPECT_EQ(this->take(kLog), std::vector<std::string>{"2\n"});
}

TYPED_TEST(StdioBinding, APrintParkedBehindATeeCopyRaisesIfARefusingStdoutFilled) {
  // print 2 waits for the log's room; meanwhile a host's post fills stdout, which refuses a full
  // send. When the log has room, print 2 raises as a print to that full stdout would.
  ASSERT_TRUE(this->sched.declare_channel(kLog, {1, false, channel_full::wait}));
  ASSERT_TRUE(this->sched.declare_channel(kOut, {2, false, channel_full::refuse, {kLog}}));
  const int pid = this->start(R"S((try (begin (print 1) (print 2) "printed")
    (catch (RuntimeError e) (get-attr e "message"))))S",
                              edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting) << this->text(pid);
  this->sched.deliver_to_receivers(kOut, line_msg(kOut, "host\n"));
  EXPECT_EQ(this->pop_n(kLog, 1), std::vector<std::string>{"1\n"});
  this->run();
  EXPECT_EQ(this->text(pid), "print: its stdout ('" + kOut +
                                 "') is full and refuses more (full: "
                                 "refuse)");
  EXPECT_EQ(this->take(kOut), (std::vector<std::string>{"1\n", "host\n"}));
}

TYPED_TEST(StdioBinding, APrintParkedBehindATeeCopyGivesNilIfADroppingStdoutFilled) {
  // As above with a stdout that drops a full send: print 2's line is dropped, and print gives
  // nil, as a print to that full stdout would.
  ASSERT_TRUE(this->sched.declare_channel(kLog, {1, false, channel_full::wait}));
  ASSERT_TRUE(this->sched.declare_channel(kOut, {2, false, channel_full::drop, {kLog}}));
  const int pid = this->start(R"S((begin (print 1) (if (is-null (print 2)) "nil" "not nil")))S",
                              edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting) << this->text(pid);
  this->sched.deliver_to_receivers(kOut, line_msg(kOut, "host\n"));
  EXPECT_EQ(this->pop_n(kLog, 1), std::vector<std::string>{"1\n"});
  this->run();
  EXPECT_EQ(this->text(pid), "nil");
  EXPECT_EQ(this->take(kOut), (std::vector<std::string>{"1\n", "host\n"}));
}

TYPED_TEST(StdioBinding, APrintPastTheCapacityIsCopied) {
  // A generator's print can't park, so it goes past a full stdout's capacity (IO-Q3 (a)): stdout
  // took it, so its copy is made too.
  ASSERT_TRUE(this->sched.declare_channel(kLog, {8, false, channel_full::drop}));
  ASSERT_TRUE(this->sched.declare_channel(kOut, {1, false, channel_full::wait, {kLog}}));
  const int pid = this->start(R"S((begin
    (print 0)
    (next (generator (lambda () (begin (print 1) (yield 7)))))
    "done"))S",
                              edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), "done");
  EXPECT_EQ(this->take(kOut), (std::vector<std::string>{"0\n", "1\n"}));
  EXPECT_EQ(this->take(kLog), (std::vector<std::string>{"0\n", "1\n"}));
}

TYPED_TEST(StdioBinding, ABoundSendThatCannotWaitNamesTheFullTeeCopy) {
  // IO-1b's default 12: a send that can't wait names what it would wait for, here the full copy.
  ASSERT_TRUE(this->sched.declare_channel(kLog, {1, false, channel_full::wait}));
  ASSERT_TRUE(this->sched.declare_channel(kOut, {8, false, channel_full::wait, {kLog}}));
  const int pid = this->start(R"S((begin
    (print 0)
    (try (next (generator (lambda () (begin (msg-send "stdout" "x") (yield 7)))))
      (catch (RuntimeError e) (get-attr e "message")))))S",
                              edge_binding());
  this->run();
  EXPECT_NE(this->text(pid).find("copies (tee:) into '" + kLog + "'"), std::string::npos)
      << this->text(pid);
}

TYPED_TEST(StdioBinding, ReleasingATeeCopyAdmitsThePrintItHeld) {
  // A released copy paces no more (IO-1b), whether release_channels or release_channel (a pump's
  // release of its keys) took its state.
  ASSERT_TRUE(this->sched.declare_channel(kLog, {1, false, channel_full::wait}));
  ASSERT_TRUE(this->sched.declare_channel(kOut, {8, false, channel_full::wait, {kLog}}));
  const int pid = this->start(R"S((begin (print 1) (if (is-null (print 2)) "nil" "not nil")))S",
                              edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting) << this->text(pid);
  EXPECT_TRUE(this->sched.release_channel(kLog));
  this->run();
  EXPECT_EQ(this->text(pid), "nil");
  EXPECT_EQ(this->take(kOut), (std::vector<std::string>{"1\n", "2\n"}));
}

TYPED_TEST(StdioBinding, AHostsCallToPrintIsQueuedPastTheCapacity) {
  // No process is being stepped: the host's own call can't park either.
  ASSERT_TRUE(this->sched.declare_channel(kOut, {1, false, channel_full::wait}));
  this->ictx.proc->stdio = edge_binding();
  const value_t *print = this->env->lookup("print");
  ASSERT_NE(print, nullptr);
  const native_fn fn = std::get<native_fn>(print->v);
  const value_t one[] = {value_t(int64_t{1})};
  const value_t two[] = {value_t(int64_t{2})};
  fn(call_args(std::span<const value_t>(one)));
  fn(call_args(std::span<const value_t>(two)));
  EXPECT_EQ(this->take(kOut), (std::vector<std::string>{"1\n", "2\n"}));
}

TYPED_TEST(StdioBinding, PrintToAStdoutClosedGoneRaises) {
  ASSERT_EQ(this->sched.close_channel(kOut, "gone", "the reader left"), 1);
  const int pid = this->start(R"S((try (begin (print 1) "printed")
    (catch (RuntimeError e) (json-encode (list (get-attr e "code") (get-attr e "reason"))))))S",
                              edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), R"(["gone","the reader left"])");
}

TYPED_TEST(StdioBinding, APrintParkedWhenStdoutClosesGoneRaises) {
  ASSERT_TRUE(this->sched.declare_channel(kOut, {1, false, channel_full::wait}));
  const int pid = this->start(R"S((try (begin (print 1) (print 2) "printed")
    (catch (RuntimeError e) (get-attr e "code"))))S",
                              edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting);
  ASSERT_EQ(this->sched.close_channel(kOut, "gone", "EPIPE"), 1);
  this->run();
  EXPECT_EQ(this->text(pid), "gone");
}

TYPED_TEST(StdioBinding, ARawMsgSendToAClosedStdoutKeepsMsgSendsReply) {
  ASSERT_EQ(this->sched.close_channel(kOut, "gone", ""), 1);
  const int pid = this->start(R"S((get-attr (msg-send "stdout" "x") "reason"))S", edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), "closed");
}

TYPED_TEST(StdioBinding, EprintNeverParksOnAFullStderrAndCountsTheDrop) {
  ASSERT_TRUE(this->sched.declare_channel(kErr, {1, false, channel_full::drop}));
  const int pid =
      this->start(R"S((begin (eprint 1) (eprint 2) (eprint 3) "done"))S", edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), "done");
  EXPECT_EQ(this->sched.get_channel_stats(kErr).dropped, 2u);
  EXPECT_EQ(this->take(kErr), std::vector<std::string>{"1\n"});
}

TYPED_TEST(StdioBinding, EprintParksOnAFullWaitStderr) {
  // Only stderr's default drop policy keeps eprint from parking: a stderr whose channel waits
  // parks it as print parks.
  ASSERT_TRUE(this->sched.declare_channel(kErr, {1, false, channel_full::wait}));
  const int pid = this->start(R"S((begin (eprint 1) (eprint 2) "done"))S", edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting) << this->text(pid);
  EXPECT_EQ(this->waiting_on(pid), "send " + kErr);
  EXPECT_EQ(this->pop_n(kErr, 1), std::vector<std::string>{"1\n"});
  this->run();
  EXPECT_EQ(this->text(pid), "done");
  EXPECT_EQ(this->take(kErr), std::vector<std::string>{"2\n"});
}

// --- the names through the binding ---

TYPED_TEST(StdioBinding, MsgSendOnStdoutAndMsgRecvOnStdinResolveThroughTheBinding) {
  this->sched.deliver_to_receivers(kIn, line_msg(kIn, "line\n"));
  const int pid =
      this->start(R"S((begin (msg-send "stdout" "raw") (get-attr (msg-recv "stdin") "payload")))S",
                  edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), "line\n");
  EXPECT_EQ(this->take(kOut), std::vector<std::string>{"raw"}) << "msg-send keeps its bytes";
  EXPECT_TRUE(this->take(this->key("stdout")).empty()) << "not the document's own channel";
}

TYPED_TEST(StdioBinding, MsgSendOnABoundStdioNameMakesNoStateNode) {
  // IO-Q7 (a): the scheduler bus only.
  const int pid =
      this->start(R"S((begin (msg-send "stdout" "x") (print 1) "done"))S", edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), "done");
  EXPECT_EQ(this->tree.findDescendantShared("doc.stdout"), nullptr);
  EXPECT_EQ(this->tree.findDescendantShared("stdout"), nullptr);
}

// A bound stdout takes any value that is data, as a channel does: the receiver gets it with its
// type, and a list or dict as a copy of its own.
TYPED_TEST(StdioBinding, MsgSendOnABoundStdoutCarriesAnyData) {
  const std::string child = R"((begin
    (<- l (list 1 (list \"two\" 3.5)))
    (msg-send \"stdout\" l)
    (<- (nth l 0) 99)
    (msg-send \"stdout\" 42)
    (msg-send \"stdout\" nil)
    (msg-send \"stdout\" \"text\")))";
  const std::string script = R"((begin
    (spawn-opts (dict "stdio" (dict "stdout" "out")) ")" +
                             child + R"(")
    (set got (list))
    (while (< (length got) 4) (set got (append got (msg-recv "out"))))
    (json-encode (list (get-attr (nth got 0) "payload") (get-attr (nth got 0) "content_type")
                       (get-attr (nth got 1) "payload") (get-attr (nth got 1) "content_type")
                       (get-attr (nth got 2) "payload") (get-attr (nth got 3) "payload")
                       (get-attr (nth got 3) "content_type")))))";
  const int pid = this->start(script);
  this->run_until_done(pid, 5.0);
  EXPECT_EQ(
      this->text(pid),
      R"([[1,["two",3.5]],"application/cbor",42,"application/cbor",null,"text","text/plain"])");
}

// One that parks on a full stdout is counted by its CBOR and admitted with its value: the sender's
// later change to the list doesn't reach the message.
TYPED_TEST(StdioBinding, ATypedSendParksOnAFullStdoutAndIsAdmittedAsACopy) {
  ASSERT_TRUE(this->sched.declare_channel(kOut, {3, true, channel_full::wait}));
  const int pid = this->start(R"S((begin
    (msg-send "stdout" 1000)
    (set before (get-attr (msg-stats "stdout") "bytes"))
    (<- l (list 1 2))
    (set r (msg-send "stdout" l))
    (<- (nth l 0) 99)
    (json-encode (list before (get-attr r "status") l))))S",
                              edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting) << this->text(pid);
  EXPECT_EQ(this->waiting_on(pid), "send " + kOut);
  const std::optional<value_t> first = this->sched.pop_pending_message(kOut);
  ASSERT_TRUE(first);
  EXPECT_EQ(stdio_payload(*first), "1000");
  this->run();
  EXPECT_EQ(this->text(pid), R"([3,"delivered",[99,2]])") << "1000 is 3 bytes of CBOR";
  const std::optional<value_t> second = this->sched.pop_pending_message(kOut);
  ASSERT_TRUE(second);
  EXPECT_EQ(field_text(*second, "content_type"), "\"application/cbor\"");
  EXPECT_EQ(stdio_payload(*second), "(1 2)");
}

// What is not data, a content type that doesn't say CBOR for a value sent as CBOR, and a value a
// receiver couldn't be given (a symbol inside 64 lists, which encodes but doesn't decode) are
// refused before anything is sent or counted, through a "null" stdout too.
TYPED_TEST(StdioBinding, MsgSendOnABoundStdoutRefusesWhatIsNotData) {
  const std::string tries = R"S((begin
    (set f (try (begin (msg-send "stdout" (lambda () 1)) "sent") (catch (TypeError e) "TypeError")))
    (set c (try (begin (msg-send "stdout" 42 "text/plain") "sent")
                (catch (ValueError e) "ValueError")))
    (set v (quote x))
    (for i (range 0 64) (set v (list v)))
    (set d (try (begin (msg-send "stdout" v) "sent") (catch (ValueError e) "ValueError")))
    (json-encode (list f c d (get-attr (msg-send "stdout" 42) "status")))))S";
  const int bound = this->start(tries, edge_binding());
  const int null =
      this->start(tries, std::make_shared<stdio_binding>(stdio_slot::null(), stdio_slot::null(),
                                                         stdio_slot::null()));
  this->run();
  EXPECT_EQ(this->text(bound), R"(["TypeError","ValueError","ValueError","delivered"])");
  EXPECT_EQ(this->text(null), R"(["TypeError","ValueError","ValueError","delivered"])");
  EXPECT_EQ(this->sched.pending_message_count(kOut), 1u) << "only the last send";
  EXPECT_EQ(this->sched.get_process_info(bound)->message_count, 1u)
      << "a refused one isn't counted";
}

TYPED_TEST(StdioBinding, ABoundStdoutAndStderrAreSendOnlyAndStdinReceiveOnly) {
  const int pid = this->start(R"S((begin
    (defun refused (f) (try (begin (f) "allowed") (catch (PermissionError e) "refused")))
    (json-encode (list
      (refused (lambda () (msg-recv "stdout")))
      (refused (lambda () (msg-recv "stderr")))
      (refused (lambda () (msg-pending "stdout")))
      (refused (lambda () (msg-send "stdin" "x")))
      (msg-close "stdout")
      (get-attr (msg-stats "stderr") "declared")))))S",
                              edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), R"(["refused","refused","refused","refused",true,true])");
}

TYPED_TEST(StdioBinding, ReservedNamesPassAStrictChannelPolicy) {
  this->policy.enforce = true;
  this->policy.declared = {"other"};
  this->ictx.channels = &this->policy;
  const int bound = this->start(
      R"S((begin (print 1) (msg-send "stderr" "e") (msg-pending "stdin") "ok"))S", edge_binding());
  const int unbound = this->start(R"S((begin (msg-send "stdout" "x") "ok"))S");
  const int undeclared = this->start(
      R"S((try (begin (msg-send "nope" "x") "sent") (catch (RuntimeError e) "refused")))S");
  this->run();
  EXPECT_EQ(this->text(bound), "ok");
  EXPECT_EQ(this->text(unbound), "ok") << "the three names are reserved, bound or not";
  EXPECT_EQ(this->text(undeclared), "refused");
}

// --- read-line ---

TYPED_TEST(StdioBinding, ReadLineGivesThePayload) {
  this->sched.deliver_to_receivers(kIn, line_msg(kIn, "a\n"));
  const int pid = this->start("(read-line)", edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), "a");
}

// read-line gives a line without its line end: one trailing "\n", and a "\r" before it (Joe,
// 2026-12-30; ARIADNE_STDIO.md 5.2). A lone "\r", a second "\n" and bytes (stdin read in chunks)
// stay as they are, and msg-recv on stdin gives the exact payload. It once kept the "\n".
TYPED_TEST(StdioBinding, ReadLineDropsTheLineEndAndMsgRecvKeepsIt) {
  for (const char *line : {"a\r\n", "b", "c\n\n", "\n", "d\r", "e\n"})
    this->sched.deliver_to_receivers(kIn, line_msg(kIn, line));
  value_t chunk = line_msg(kIn, "");
  for (auto &[k, v] : **std::get_if<dict_ptr>(&chunk.v))
    if (k == "payload")
      v = value_t(bytes_value{"f\n"});
  this->sched.deliver_to_receivers(kIn, chunk);
  const int pid = this->start(R"S((json-encode (list (read-line) (read-line) (read-line)
    (read-line) (read-line) (get-attr (msg-recv "stdin") "payload")
    (let ((b (read-line))) (list (type-of b) (bytes.length b))))))S",
                              edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), R"(["a","b","c\n","","d\r","e\n",["bytes",2]])");
}

TYPED_TEST(StdioBinding, ATopLevelReadLineParksUntilALineComes) {
  const stdio_ptr b = edge_binding();
  const int pid = this->start("(read-line)", b);
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting) << this->text(pid);
  EXPECT_EQ(this->waiting_on(pid), "msg " + kIn) << "as msg-recv's receive shows";
  EXPECT_EQ(this->sched.get_channel_stats(kIn).receivers, 1u);
  EXPECT_TRUE(b->used(stdio_name::in)) << "an edge starts its reader now";
  this->sched.deliver_to_receivers(kIn, line_msg(kIn, "b\r\n"));
  this->run();
  EXPECT_EQ(this->text(pid), "b") << "a parked read-line drops the line end too";
}

TYPED_TEST(StdioBinding, ANestedReadLineParksAndGivesThePayload) {
  const int pid = this->start(R"S((str-concat "got " (read-line)))S", edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting);
  this->sched.deliver_to_receivers(kIn, line_msg(kIn, "c\n"));
  this->run();
  EXPECT_EQ(this->text(pid), "got c");
}

TYPED_TEST(StdioBinding, ReadLineGivesNilAfterADoneClose) {
  this->sched.deliver_to_receivers(kIn, line_msg(kIn, "x\n"));
  ASSERT_EQ(this->sched.close_channel(kIn, "done", ""), 1);
  const int drained =
      this->start(R"S((json-encode (list (read-line) (read-line))))S", edge_binding());
  const int parked = this->start(R"S((json-encode (list (read-line))))S", edge_binding());
  this->run();
  EXPECT_EQ(this->text(drained), R"(["x",null])");
  EXPECT_EQ(this->text(parked), "[null]");
}

TYPED_TEST(StdioBinding, AParkedReadLineGivesNilAtADoneClose) {
  const int pid = this->start(R"S((json-encode (list (read-line))))S", edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting);
  ASSERT_EQ(this->sched.close_channel(kIn, "done", ""), 1);
  this->run();
  EXPECT_EQ(this->text(pid), "[null]");
}

TYPED_TEST(StdioBinding, ReadLineRaisesWithCodeAndReasonAfterAnotherClose) {
  const int pid = this->start(R"S((try (read-line)
    (catch (RuntimeError e) (json-encode (list (get-attr e "code") (get-attr e "reason"))))))S",
                              edge_binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting);
  ASSERT_EQ(this->sched.close_channel(kIn, "error", "boom"), 1);
  this->run();
  EXPECT_EQ(this->text(pid), R"(["error","boom"])");
}

TYPED_TEST(StdioBinding, ReadLineInAGeneratorRaises) {
  const int pid = this->start(R"S((try (next (generator (lambda () (yield (read-line)))))
    (catch (RuntimeError e) "raised")))S",
                              edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), "raised");
}

// --- (stdio) and inheritance ---

TYPED_TEST(StdioBinding, StdioGivesTheBindingAsADict) {
  const stdio_ptr b = std::make_shared<stdio_binding>(stdio_slot::channel(kIn, true),
                                                      stdio_slot::null(), stdio_slot::host());
  const int bound = this->start(R"S((let ((s (stdio)))
    (json-encode (list (get-attr s "stdin") (get-attr s "stdout") (get-attr s "stderr")))))S",
                                b);
  const int unbound = this->start(R"S((let ((s (stdio)))
    (json-encode (list (get-attr s "stdin") (get-attr s "stdout") (get-attr s "stderr")))))S");
  this->run();
  EXPECT_EQ(this->text(bound), R"(["edge.stdin","null",null])");
  EXPECT_EQ(this->text(unbound), "[null,null,null]");
}

TYPED_TEST(StdioBinding, SpawnInheritsTheBinding) {
  const int pid = this->start(R"S((spawn "(print 7)"))S", edge_binding());
  this->run();
  const std::optional<value_t> child = this->sched.get_result(pid);
  ASSERT_TRUE(child);
  this->run_until_done(static_cast<int>(std::get<int64_t>(child->v)), 5.0);
  EXPECT_EQ(this->take(kOut), std::vector<std::string>{"7\n"});
}

TYPED_TEST(StdioBinding, SpawnIsolatedInheritsTheBinding) {
  const int pid = this->start(R"S((spawn-isolated "(print 8)"))S", edge_binding());
  this->run();
  const std::optional<value_t> child = this->sched.get_result(pid);
  ASSERT_TRUE(child);
  this->run_until_done(static_cast<int>(std::get<int64_t>(child->v)), 5.0);
  EXPECT_EQ(this->take(kOut), std::vector<std::string>{"8\n"});
}

TYPED_TEST(StdioBinding, ForkInheritsTheBinding) {
  const int pid = this->start(R"S((begin (fork) (print "f") "done"))S", edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), "done");
  EXPECT_EQ(this->take(kOut), (std::vector<std::string>{"\"f\"\n", "\"f\"\n"}));
}

// A snapshot carries no binding (its process may have none), so a restored child takes its
// restorer's, as a spawned one does: what the restorer's output was bound to, its child's is.
TYPED_TEST(StdioBinding, RestoreInheritsTheRestorersBinding) {
  // The snapshot is of an unbound process, mid-wait: a bound one can't be taken.
  const int pid = this->start(R"S((begin
    (set c (spawn-opts (dict "name" "kid") "(begin (msg-recv \"go\") (print 9) (eprint 10))"))
    (sleep 0) (sleep 0)
    (snapshot c #t)))S");
  this->run_until_done(pid, 5.0);
  const std::optional<value_t> snap = this->sched.get_result(pid);
  ASSERT_TRUE(snap) << this->text(pid);
  ASSERT_TRUE(std::holds_alternative<bytes_value>(snap->v)) << this->text(pid);
  for (const bool context : {true, false}) { // and where the host gives no spawn context
    if (!context)
      this->ictx.spawn_context = {};
    this->env->set("snap", *snap);
    const int restorer =
        this->start(R"S((begin (set r (restore snap)) (msg-send "go" "1") r))S", edge_binding());
    this->run();
    const std::optional<value_t> child = this->sched.get_result(restorer);
    ASSERT_TRUE(child) << this->text(restorer);
    this->run_until_done(static_cast<int>(std::get<int64_t>(child->v)), 5.0);
    EXPECT_EQ(this->take(kOut), std::vector<std::string>{"9\n"}) << "context " << context;
    EXPECT_EQ(this->take(kErr), std::vector<std::string>{"10\n"}) << "context " << context;
  }
}

// The snapshot verb takes a process bound to its host's own edge keys and nothing else: a
// snapshot carries no binding, and restore gives the restored process its restorer's
// (RestoreInheritsTheRestorersBinding), the same edge here. The program prints first, and the
// child prints before the move and after it: each line comes out once, in order. Unchrooted too,
// as cvc exec runs a script, where the edge's keys (which have state by then) are under the
// program's root: they are the host's, not the child's.
TYPED_TEST(StdioBinding, TheSnapshotVerbMovesAProcessBoundToItsHostsEdge) {
  for (const bool chrooted : {true, false}) {
    const std::string script = R"S((begin
    (print 1)
    (set c (spawn "(begin (print 2) (msg-send \"ready\" \"1\") (msg-recv \"go\") (print 3)
                          (msg-send \"done\" \"1\"))"))
    (msg-recv "ready")
    (sleep 0) (sleep 0)
    (set r (restore (snapshot c #t)))
    (msg-send "go" "1")
    (msg-recv "done")
    (get-attr (inspect c) "exit_error")))S";
    const int pid = chrooted ? this->start(script, edge_binding())
                             : this->start_unchrooted(script, edge_binding());
    // Its sleeps and the snapshot settle in the async scheduler's drain, which one run() may end
    // before.
    this->run_until_done(pid, 5.0);
    EXPECT_EQ(this->text(pid), "moved") << (chrooted ? "chrooted" : "unchrooted");
    EXPECT_EQ(this->take(kOut), (std::vector<std::string>{"1\n", "2\n", "3\n"}))
        << (chrooted ? "chrooted" : "unchrooted");
  }
}

// What the verb still refuses in a process bound to its host's edge: a slot rebound to another
// channel or to null (the restorer's binding would lose it), and a wait on the edge itself, read
// or print (a snapshot carries no channel flow yet).
TYPED_TEST(StdioBinding, TheSnapshotVerbStillRefusesARebindingOrAWaitOnTheEdge) {
  const struct {
    const char *name;
    const char *child;
  } cases[] = {
      {"rebound",
       R"S((spawn-opts (dict "stdio" (dict "stdout" "mine")) "(set m (msg-recv \"go\"))"))S"},
      {"null",
       R"S((spawn-opts (dict "stdio" (dict "stderr" "null")) "(set m (msg-recv \"go\"))"))S"},
      // One of the host's keys, for the other output: the restorer's binding would undo it.
      {"stdout to stderr",
       R"S((spawn-opts (dict "stdio" (dict "stdout" "stderr")) "(set m (msg-recv \"go\"))"))S"},
      {"stderr to stdout",
       R"S((spawn-opts (dict "stdio" (dict "stderr" "stdout")) "(set m (msg-recv \"go\"))"))S"},
      {"stdout to stderr's key",
       R"S((spawn-opts (dict "stdio" (dict "stdout" (get-attr (stdio) "stderr")))
                       "(set m (msg-recv \"go\"))"))S"},
      {"a swapped one's child",
       R"S((begin (spawn-opts (dict "stdio" (dict "stdout" "stderr"))
                    "(begin (set k (spawn \"(set m (msg-recv \\\"go\\\"))\"))
                            (msg-send \"kid\" (str k)))")
                  (int (get-attr (msg-recv "kid") "payload"))))S"},
      {"stdin reader", R"S((spawn "(set l (read-line))"))S"},
      {"parked printer",
       R"S((spawn "(begin (print 1) (print 2) (print 3) (set m (msg-recv \"go\")))"))S"},
  };
  // Two lines fill stdout (a host's edge declares it, at 64 KiB): the third print parks.
  ASSERT_TRUE(this->sched.declare_channel(kOut, {2, false, channel_full::wait}));
  for (const auto &c : cases) {
    const int pid = this->start_unchrooted(
        std::string("(begin (set c ") + c.child +
            ") (sleep 0.2) (try (begin (snapshot c #t) \"taken\") (catch (RuntimeError e) "
            "(get-attr e \"reason\"))))",
        edge_binding());
    this->run_until_done(pid, 10.0);
    EXPECT_EQ(this->text(pid), "channel flow") << c.name;
    for (const process_info &p : this->sched.list_processes())
      if (!is_finished(p.status))
        this->sched.kill(p.pid);
    this->run();
    this->take(kOut);
  }
}

// Its own names, whichever way a program wrote them, are no rebinding: the verb takes it. So is a
// swap that was swapped back.
TYPED_TEST(StdioBinding, TheSnapshotVerbTakesAProcessGivenItsHostsOwnNames) {
  const std::pair<const char *, const char *> cases[] = {
      {"by name",
       R"S((spawn-opts (dict "stdio" (dict "stdout" "stdout")) "(set m (msg-recv \"go\"))"))S"},
      {"by key", R"S((spawn-opts (dict "stdio" (dict "stderr" (get-attr (stdio) "stderr")))
                                 "(set m (msg-recv \"go\"))"))S"},
      {"swapped back", R"S((begin
        (spawn-opts (dict "stdio" (dict "stdout" "stderr" "stderr" "stdout"))
          "(begin (set k (spawn-opts (dict \"stdio\" (dict \"stdout\" \"stderr\"
                                                           \"stderr\" \"stdout\"))
                                     \"(set m (msg-recv \\\"go\\\"))\"))
                  (msg-send \"kid\" (str k)))")
        (int (get-attr (msg-recv "kid") "payload"))))S"},
  };
  for (const auto &[name, child] : cases) {
    SCOPED_TRACE(name);
    const int pid = this->start_unchrooted(
        std::string("(begin (set c ") + child +
            ") (sleep 0.2) (try (begin (snapshot c #t) \"taken\") (catch (RuntimeError e) "
            "(get-attr e \"reason\"))))",
        edge_binding());
    this->run_until_done(pid, 10.0);
    EXPECT_EQ(this->text(pid), "taken");
    for (const process_info &p : this->sched.list_processes())
      if (!is_finished(p.status))
        this->sched.kill(p.pid);
    this->run();
    this->take(kOut);
  }
}

// The reserved names need no declaration under a strict policy, so a process that waits on one,
// unbound, may be restored by a program that could wait there itself. (At the app's root the key
// is the name; under a chroot it is the program's own.)
TYPED_TEST(StdioBinding, RestoreTakesAWaitOnAReservedNameUnderAStrictPolicy) {
  apply_chroot(this->ictx, this->tree, "");
  this->policy.enforce = true;
  this->ictx.channels = &this->policy;
  execute_options opts;
  opts.env = this->env;
  const std::string script = R"S((begin
    (set c (spawn "(begin (msg-recv \"stdin\") 5)"))
    (sleep 0) (sleep 0)
    (restore (snapshot c #t))))S";
  const int pid = this->sched.execute(script, opts);
  this->run_until_done(pid, 5.0);
  const std::optional<value_t> child = this->sched.get_result(pid);
  ASSERT_TRUE(child) << this->text(pid);
  ASSERT_TRUE(std::holds_alternative<int64_t>(child->v)) << this->text(pid);
  const int moved = static_cast<int>(std::get<int64_t>(child->v));
  EXPECT_NE(this->waiting_on(moved).find("stdin"), std::string::npos) << this->waiting_on(moved);
  this->sched.kill(moved);
}

// --- spawn-opts ---

TYPED_TEST(StdioBinding, SpawnOptsRebindsStdoutToAChannelTheParentReads) {
  const int pid = this->start(R"S((begin
    (spawn-opts (dict "stdio" (dict "stdout" "out") "name" "kid") "(print 1)")
    (get-attr (msg-recv "out") "payload")))S");
  this->run_until_done(pid, 5.0);
  EXPECT_EQ(this->text(pid), "1\n");
}

TYPED_TEST(StdioBinding, SpawnIsolatedOptsRebindsStdoutAndTakesArgs) {
  const int pid = this->start(R"S((begin
    (spawn-isolated-opts (dict "stdio" (dict "stdout" "out") "args" (list 4 5))
                         "(print (car args))")
    (get-attr (msg-recv "out") "payload")))S");
  this->run_until_done(pid, 5.0);
  EXPECT_EQ(this->text(pid), "4\n");
}

TYPED_TEST(StdioBinding, SpawnOptsNullDiscardsStdoutAndEndsStdin) {
  testing::internal::CaptureStdout();
  const int pid = this->start(R"S((spawn-opts (dict "stdio" (dict "stdout" "null" "stdin" "null"))
    "(json-encode (list (read-line) (msg-recv \"stdin\") (msg-pending \"stdin\")
                        (get-attr (msg-send \"stdout\" \"x\") \"status\") (msg-close \"stdout\")
                        (begin (print 1) 1)))"))S",
                              edge_binding());
  this->run();
  const std::optional<value_t> child = this->sched.get_result(pid);
  if (!child) {
    testing::internal::GetCapturedStdout(); // the next test's capture needs this one ended
    FAIL() << this->text(pid);
  }
  const int kid = static_cast<int>(std::get<int64_t>(child->v));
  this->run_until_done(kid, 5.0);
  std::cout.flush();
  EXPECT_EQ(testing::internal::GetCapturedStdout(), "");
  EXPECT_EQ(this->text(kid), R"([null,null,0,"delivered",false,1])");
  EXPECT_TRUE(this->take(kOut).empty());
}

TYPED_TEST(StdioBinding, SpawnOptsTakesBackTheCallersOwnKeys) {
  const int pid = this->start(R"S((begin
    (spawn-opts (dict "stdio" (stdio)) "(print 2)")
    (spawn-opts (dict "stdio" (dict "stdout" "edge.stdout" "stderr" "stdout")) "(eprint 3)")
    "done"))S",
                              edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), "done");
  this->run();
  EXPECT_EQ(this->take(kOut), (std::vector<std::string>{"2\n", "3\n"}));
}

TYPED_TEST(StdioBinding, SpawnOptsRefusesTheCallersStdinAsStdout) {
  const int pid = this->start(R"S((begin
    (defun refused (o) (try (begin (spawn-opts (dict "stdio" o) "1") "spawned")
                            (catch (PermissionError e) "refused") (catch (ValueError e) "bad")))
    (json-encode (list (refused (dict "stdout" "edge.stdin"))
                       (refused (dict "stdout" "stdin"))
                       (refused (dict "stdin" "stdout"))
                       (refused (dict "stdin" "edge.stderr"))))))S",
                              edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), R"(["refused","refused","refused","refused"])");
}

TYPED_TEST(StdioBinding, SpawnOptsRefusesARuntimeChannelAndBadOptions) {
  const int pid = this->start(R"S((begin
    (defun bad (o) (try (begin (spawn-opts o "1") "spawned")
                        (catch (PermissionError e) "refused") (catch (ValueError e) "bad")
                        (catch (TypeError e) "type")))
    (json-encode (list (bad (dict "stdio" (dict "stdout" "x#tick")))
                       (bad (dict "stdio" (dict "stdout" "#send")))
                       (bad (dict "stdio" (dict "stdout" 3)))
                       (bad (dict "stdio" (dict "fd3" "x")))
                       (bad (dict "colour" "red"))
                       (bad (dict "args" (list 1)))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["bad","bad","type","bad","bad","bad"])");
}

TYPED_TEST(StdioBinding, SpawnOptsRefusesAReadOnlyGrantForStdout) {
  cvc::state &grant = this->tree("doc.channels.g");
  grant.linkTo("shared.g", cvc::state::link_mode::transparent);
  grant.setLinkWritable(false);
  const int pid = this->start(R"S((begin
    (defun refused (o) (try (begin (spawn-opts (dict "stdio" o) "1") "spawned")
                            (catch (PermissionError e) "refused")))
    (json-encode (list (refused (dict "stdout" "g"))
                       (refused (dict "stderr" "g"))
                       (refused (dict "stdin" "g"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["refused","refused","spawned"])")
      << "a read-only grant may be a child's stdin, never its stdout or stderr";
}

TYPED_TEST(StdioBinding, SpawnOptsReadOnlyGrantAsStdinCannotBeClosed) {
  // The grantee may not close a read-only grant (IO-1), so neither may a child it gives it to as
  // stdin, nor that child's child that takes it on as its own stdin.
  cvc::state &grant = this->tree("doc.channels.g");
  grant.linkTo("shared.g", cvc::state::link_mode::transparent);
  grant.setLinkWritable(false);
  const int pid = this->start(R"S((spawn-opts (dict "stdio" (dict "stdin" "g")) "(begin
    (defun close-it () (try (begin (msg-close \"stdin\" \"gone\" \"x\") \"closed\")
                           (catch (PermissionError e) \"refused\")))
    (set kid (spawn-opts (dict \"stdio\" (dict \"stdin\" \"stdin\"))
      \"(try (begin (msg-close \\\"stdin\\\") \\\"closed\\\") (catch (PermissionError e) \\\"refused\\\"))\"))
    (str-concat (close-it) \" \" kid \" \" (get-attr (stdio) \"stdin\")))"))S");
  this->run();
  const std::optional<value_t> child = this->sched.get_result(pid);
  ASSERT_TRUE(child) << this->text(pid);
  const int kid = static_cast<int>(std::get<int64_t>(child->v));
  this->run_until_done(kid, 5.0);
  const std::string got = this->text(kid);
  ASSERT_EQ(got.rfind("refused ", 0), 0u) << got;
  const std::size_t sp = got.find(' ', 8);
  ASSERT_NE(sp, std::string::npos) << got;
  const int grandkid = std::stoi(got.substr(8, sp - 8));
  const std::string key = got.substr(sp + 1);
  this->run_until_done(grandkid, 5.0);
  EXPECT_EQ(this->text(grandkid), "refused") << "a read-only stdin taken on stays read-only";
  EXPECT_EQ(this->sched.channel_closed(key), nullptr) << key << " is still open";
}

// IO-4: a channel granted send-only (an opaque link marked writable, wire_holes) may be a child's
// stdout or stderr, never its stdin; and the child, which has no more than its parent, can't
// close it.
TYPED_TEST(StdioBinding, SpawnOptsTakesASendOnlyGrantForOutputOnly) {
  cvc::state &grant = this->tree("doc.channels.g");
  grant.linkTo("shared.g", cvc::state::link_mode::opaque);
  grant.setLinkWritable(true);
  const int pid = this->start(R"S((begin
    (defun refused (o) (try (begin (spawn-opts (dict "stdio" o)
        "(begin (print 1) (try (begin (msg-close \"stdout\") (print 2)) (catch (PermissionError e) 1)))")
                                   "spawned")
                            (catch (PermissionError e) "refused")))
    (json-encode (list (refused (dict "stdin" "g")) (refused (dict "stdout" "g"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["refused","spawned"])");
  this->run();
  EXPECT_EQ(this->take("shared.g"), (std::vector<std::string>{"1\n"}));
  EXPECT_EQ(this->sched.channel_closed("shared.g"), nullptr);
}

TYPED_TEST(StdioBinding, AHostOwnedStdinCanBeClosed) {
  // A host's own stdin key is no grant: a program may close it (the edge then reads no more).
  const int pid = this->start(R"S((msg-close "stdin"))S", edge_binding());
  this->run();
  EXPECT_EQ(this->text(pid), "#t");
  EXPECT_NE(this->sched.channel_closed(kIn), nullptr);
}

TYPED_TEST(StdioBinding, SpawnOptsBindsStdioWhereTheHostGivesNoSpawnContext) {
  // A host that gives its children no spawn context (cvc exec today): a child whose stdio
  // spawn-opts binds still gets the intrinsics' print, so its line reaches the channel.
  this->ictx.spawn_context = {};
  const int pid = this->start(R"S((begin
    (spawn-opts (dict "stdio" (dict "stdout" "out")) "(print 1 2)")
    (get-attr (msg-recv "out") "payload")))S");
  this->run();
  EXPECT_EQ(this->text(pid), "1 2\n");
}

TYPED_TEST(StdioBinding, SpawnOptsInASandboxRefusesAGlobalOrRuntimeChannel) {
  this->policy.sandbox = "file:untrusted.ari";
  this->ictx.channels = &this->policy;
  const int pid = this->start(R"S((begin
    (defun refused (o) (try (begin (spawn-opts (dict "stdio" o) "(read-line)") "spawned")
                            (catch (PermissionError e) "refused") (catch (ValueError e) "bad")))
    (json-encode (list (refused (dict "stdin" "/x"))
                       (refused (dict "stdout" "/x"))
                       (refused (dict "stdin" "tick#1"))
                       (refused (dict "stdin" "mine"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["refused","refused","bad","spawned"])");
}

TYPED_TEST(StdioBinding, SpawnOptsUnderAStrictPolicyRefusesAnUndeclaredChannel) {
  this->policy.enforce = true;
  this->policy.declared = {"out"};
  this->ictx.channels = &this->policy;
  const int pid = this->start(R"S((begin
    (defun tried (o) (try (begin (spawn-opts (dict "stdio" o) "1") "spawned")
                          (catch (RuntimeError e) "refused") (catch (PermissionError e) "refused")))
    (json-encode (list (tried (dict "stdout" "out")) (tried (dict "stdout" "nope"))))))S");
  this->run();
  EXPECT_EQ(this->text(pid), R"(["spawned","refused"])");
}

TYPED_TEST(StdioBinding, SpawnOptsKeepsTheParentsDeclaredPolicy) {
  // The document declared `out` (refuse, 3 messages). A child bound to it that prints first must
  // not declare stdout's default there.
  this->policy.flow = {{this->key("out"), {3, false, channel_full::refuse}}};
  this->ictx.channels = &this->policy;
  const int pid = this->start(R"S((begin
    (spawn-opts (dict "stdio" (dict "stdout" "out")) "(print 1)")
    (msg-recv "out")
    (let ((s (msg-stats "out"))) (json-encode (list (get-attr s "full") (get-attr s "capacity"))))))S");
  this->run_until_done(pid, 5.0);
  EXPECT_EQ(this->text(pid), R"(["refuse",3])");
}

// --- moves (IO-2's own Q6 (b): hosts' snapshots and migrate refuse any binding) ---

TYPED_TEST(StdioBinding, AMoveRefusesABoundProcess) {
  const int bound = this->start(R"S((begin (msg-recv "park") 1))S", edge_binding());
  const int unbound = this->start(R"S((begin (msg-recv "park") 1))S");
  this->run();
  if constexpr (TestFixture::kSync) {
    EXPECT_NE(this->sched.channel_move_refusal(bound).find("stdio"), std::string::npos)
        << this->sched.channel_move_refusal(bound);
    EXPECT_EQ(this->sched.channel_move_refusal(unbound), "");
  } else {
    family_options fo;
    const int b[] = {bound};
    const int u[] = {unbound};
    const family_check c = this->sched.can_snapshot(b, fo);
    EXPECT_EQ(c.what, move_refusal::channel_flow) << c.message;
    EXPECT_NE(c.message.find("stdio"), std::string::npos) << c.message;
    // The unbound one may be refused for its shared env, never for stdio.
    const family_check cu = this->sched.can_snapshot(u, fo);
    EXPECT_NE(cu.what, move_refusal::channel_flow) << cu.message;
    EXPECT_EQ(cu.message.find("stdio"), std::string::npos) << cu.message;
  }
  // A one-process snapshot is refused too, on both schedulers (pycvc's sched.snapshot(pid,
  // node)): the codec writes no binding, so the restored copy would print to fd 1 and read nil.
  EXPECT_FALSE(this->sched.snapshot(bound, this->tree("snap.bound")))
      << "a bound process was snapshotted without its binding";
  EXPECT_TRUE(this->sched.snapshot(unbound, this->tree("snap.unbound")));
  this->sched.kill(bound);
  this->sched.kill(unbound);
}

// IO-3: a host that moves a family to another host of its kind asks for host_stdio: a member bound
// to the host's own keys is taken without them, as that host has its own. A binding a program
// chose still refuses: dropping it would send the program's output elsewhere.
TEST(StdioFamily, AHostsOwnBindingIsLeftBehindWhenItAsks) {
  async_scheduler sched;
  const auto start = [&](stdio_ptr b) {
    execute_options opts;
    opts.stdio = std::move(b);
    const int pid = sched.execute(std::string("(while #t 1)"), opts);
    sched.sync_run(20, 1.0);
    return pid;
  };
  using slot = stdio_slot;
  const int hosts = start(edge_binding());
  const int no_input = start(std::make_shared<stdio_binding>(
      slot::null(), slot::channel(kOut, true), slot::channel(kErr, true)));
  const int programs = start(std::make_shared<stdio_binding>(
      slot::channel(kIn, true), slot::channel("mine"), slot::channel(kErr, true)));
  const int thrown_away =
      start(std::make_shared<stdio_binding>(slot::channel(kIn, true), slot::null(), slot::host()));
  slot crossed = slot::channel(kErr, true);
  crossed.taken_from = stdio_name::err;
  const int swapped = start(std::make_shared<stdio_binding>(slot::channel(kIn, true), crossed,
                                                            slot::channel(kErr, true)));
  family_options asks;
  asks.host_stdio = true;
  const auto why = [&](int pid, const family_options &fo) {
    const family_check c = sched.can_snapshot(std::span<const int>(&pid, 1), fo);
    return c.what == move_refusal::channel_flow ? c.message : std::string();
  };
  EXPECT_EQ(why(hosts, asks), "");
  EXPECT_EQ(why(no_input, asks), "");
  EXPECT_NE(why(programs, asks).find("stdio"), std::string::npos);
  EXPECT_NE(why(thrown_away, asks).find("stdio"), std::string::npos);
  EXPECT_NE(why(swapped, asks).find("stdio"), std::string::npos)
      << "its stdout is the host's stderr, which a new home would not know";
  for (const int pid : {hosts, no_input, programs, thrown_away, swapped}) {
    EXPECT_NE(why(pid, {}).find("stdio"), std::string::npos) << "a snapshot that didn't ask";
    sched.kill(pid);
  }
}

// ... but not a program that waits for a line of its host's stdin: nothing would feed, or end, that
// read in the new home.
using StdioFamilyReads = StdioBinding<async_scheduler>;
TEST_F(StdioFamilyReads, AWaitOnTheHostsStdinIsNotLeftBehind) {
  const int pid = start("(read-line)", edge_binding());
  run();
  ASSERT_EQ(status(pid), process_status::waiting);
  family_options asks;
  asks.host_stdio = true;
  const family_check c = sched.can_snapshot(std::span<const int>(&pid, 1), asks);
  EXPECT_EQ(c.what, move_refusal::channel_flow);
  EXPECT_NE(c.message.find(std::string("waits on its host's ") + kIn), std::string::npos)
      << c.message;
}

// --- the scheduler-thread core an edge drives (stdio_pump) ---

template <class S> class StdioPump : public StdioBinding<S> {};
TYPED_TEST_SUITE(StdioPump, Schedulers);

TYPED_TEST(StdioPump, ItsBindingIsHostOwnedOnItsKeys) {
  stdio_pump pump(this->sched, {kIn, kOut, kErr});
  ASSERT_TRUE(pump.binding());
  EXPECT_EQ(pump.binding()->in, stdio_slot::channel(kIn, true));
  EXPECT_EQ(pump.binding()->out, stdio_slot::channel(kOut, true));
  EXPECT_EQ(pump.binding()->err, stdio_slot::channel(kErr, true));
}

TYPED_TEST(StdioPump, StdinIsUsedOnlyOnceAProgramTouchesIt) {
  stdio_pump pump(this->sched, {kIn, kOut, kErr});
  const int quiet = this->start(R"S((print 1))S", pump.binding());
  this->run();
  EXPECT_TRUE(is_finished(this->status(quiet)));
  EXPECT_FALSE(pump.stdin_used()) << "a script that never reads reads no input";
  const int reader = this->start("(read-line)", pump.binding());
  this->run();
  EXPECT_TRUE(pump.stdin_used());
  pump.end_stdin();
  this->run();
  EXPECT_TRUE(is_finished(this->status(reader)));
}

TYPED_TEST(StdioPump, AReboundChildsFirstUseThatDoesNotWaitCounts) {
  // A child whose binding spawn-opts rebuilt marks its own copy; its msg-pending on stdin (no wait,
  // so no receiver to count) still tells the pump stdin is used, or an edge never reads for it.
  stdio_pump pump(this->sched, {kIn, kOut, kErr});
  const int pid = this->start(R"S((spawn-opts (dict "stdio" (stdio)) "(msg-pending \"stdin\")"))S",
                              pump.binding());
  this->run();
  const std::optional<value_t> child = this->sched.get_result(pid);
  ASSERT_TRUE(child) << this->text(pid);
  const int kid = static_cast<int>(std::get<int64_t>(child->v));
  this->run_until_done(kid, 5.0);
  EXPECT_EQ(this->text(kid), "0");
  EXPECT_TRUE(pump.stdin_used());
}

TYPED_TEST(StdioPump, FeedStopsAtCapacityAndKeepsTheRest) {
  stdio_pump pump(this->sched, {kIn, kOut, kErr});
  const int pid = this->start(R"S((begin (msg-stats "stdin") "ready"))S", pump.binding());
  this->run();
  ASSERT_EQ(this->text(pid), "ready");
  std::deque<value_t> held;
  for (int i = 0; i < 100; ++i)
    held.push_back(value_t(std::string(999, 'a') + "\n")); // 1000 bytes a line
  EXPECT_EQ(pump.feed(held), 65u) << "64 KiB holds 65 lines of 1000 bytes";
  EXPECT_EQ(held.size(), 35u) << "never posted into a full stdin, so nothing is lost";
  EXPECT_EQ(this->sched.get_channel_stats(kIn).dropped, 0u);
  ASSERT_TRUE(this->sched.pop_pending_message(kIn));
  EXPECT_EQ(pump.feed(held), 1u);
}

TYPED_TEST(StdioPump, ALineReachesAWaitingReadLineAndEndStdinEndsIt) {
  stdio_pump pump(this->sched, {kIn, kOut, kErr});
  const int pid = this->start(R"S((let ((a (read-line)) (b (read-line)) (c (read-line)))
    (json-encode (list a b c))))S",
                              pump.binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting);
  std::deque<value_t> held{value_t(std::string("one\n")), value_t(std::string("two"))};
  EXPECT_EQ(pump.feed(held), 2u);
  EXPECT_TRUE(pump.end_stdin());
  EXPECT_FALSE(pump.end_stdin()) << "once";
  this->run();
  EXPECT_EQ(this->text(pid), R"(["one","two",null])");
}

TYPED_TEST(StdioPump, DrainTakesUpToItsBoundAndAdmitsAParkedPrint) {
  stdio_pump pump(this->sched, {kIn, kOut, kErr});
  // Ten prints of 10 KiB each: stdout (64 KiB) parks the seventh.
  const int pid = this->start(R"S((begin
    (set line "")
    (set i 0)
    (while (< i 1024) (begin (set line (str-concat line "0123456789")) (set i (+ i 1))))
    (set i 0)
    (while (< i 10) (begin (print line) (set i (+ i 1))))
    "done"))S",
                              pump.binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting);
  EXPECT_TRUE(pump.pending(stdio_name::out));
  const std::vector<value_t> first = pump.drain(stdio_name::out, 20000);
  EXPECT_EQ(first.size(), 2u) << "about 20000 bytes: two lines of 10243";
  EXPECT_EQ(stdio_payload(first[0]).size(), 10243u) << "10240 bytes quoted, and the newline";
  std::size_t total = first.size();
  for (int round = 0; round < 20 && is_finished(this->status(pid)) == false; ++round) {
    this->run();
    total += pump.drain(stdio_name::out, 1 << 20).size();
  }
  total += pump.drain(stdio_name::out, 1 << 20).size();
  EXPECT_EQ(this->text(pid), "done");
  EXPECT_EQ(total, 10u);
}

TYPED_TEST(StdioPump, CloseOutGoneRaisesTheNextPrint) {
  stdio_pump pump(this->sched, {kIn, kOut, kErr});
  EXPECT_TRUE(pump.close_out(stdio_name::out, "gone", "EPIPE"));
  const int pid = this->start(R"S((try (print 1) (catch (RuntimeError e) (get-attr e "code"))))S",
                              pump.binding());
  this->run();
  EXPECT_EQ(this->text(pid), "gone");
}

TYPED_TEST(StdioPump, ReleaseForgetsTheKeysAndTheirQueues) {
  stdio_pump pump(this->sched, {kIn, kOut, kErr});
  const int pid = this->start(R"S((begin (print 1) (eprint 2) "done"))S", pump.binding());
  this->run();
  ASSERT_EQ(this->text(pid), "done");
  ASSERT_TRUE(pump.pending(stdio_name::out));
  EXPECT_TRUE(pump.release());
  EXPECT_FALSE(pump.pending(stdio_name::out));
  EXPECT_EQ(this->sched.pending_message_count(kOut), 0u);
  EXPECT_FALSE(this->sched.get_channel_stats(kOut).state);
  EXPECT_FALSE(this->sched.get_channel_stats(kErr).state);
}

TYPED_TEST(StdioPump, ReleaseKeepsAKeyAProcessWaitsOn) {
  stdio_pump pump(this->sched, {kIn, kOut, kErr});
  const int pid = this->start("(read-line)", pump.binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting);
  EXPECT_FALSE(pump.release());
  pump.end_stdin();
  this->run();
  EXPECT_TRUE(is_finished(this->status(pid)));
}

// 5.3 item 4: who sent a message, which the runtime writes and no program can.
TYPED_TEST(StdioPump, EachMessageCarriesItsSendersScope) {
  stdio_pump pump(this->sched, {kIn, kOut, kErr});
  this->start(R"S((begin (print 1) (eprint 2) (msg-send "stdout" "three")
                         (msg-send "stdout" (dict "scope" "other" "payload" "four"))))S",
              pump.binding());
  this->run();
  std::vector<value_t> out = pump.drain(stdio_name::out, kStdioCapacityBytes);
  const std::vector<value_t> err = pump.drain(stdio_name::err, kStdioCapacityBytes);
  ASSERT_EQ(out.size(), 3u);
  ASSERT_EQ(err.size(), 1u);
  out.push_back(err[0]);
  for (const value_t &m : out)
    EXPECT_EQ(stdio_scope(m), std::optional<std::string>("doc")) << to_string(m);
  EXPECT_FALSE(stdio_scope(stdin_envelope(kIn, value_t(std::string("x")))));
  EXPECT_FALSE(stdio_scope(value_t(std::string("x"))));
}

TYPED_TEST(StdioPump, AParkedPrintCarriesItsScopeToo) {
  stdio_pump pump(this->sched, {kIn, kOut, kErr});
  const int pid = this->start("(begin (msg-send \"stdout\" \"" + std::string(65536, 'x') +
                                  "\") (print 1) (msg-send \"stdout\" \"2\"))",
                              pump.binding());
  this->run();
  ASSERT_EQ(this->status(pid), process_status::waiting);
  std::size_t taken = 0;
  for (int i = 0; i < 10 && taken < 3; ++i) {
    for (const value_t &m : pump.drain(stdio_name::out, 1)) {
      EXPECT_EQ(stdio_scope(m), std::optional<std::string>("doc"));
      ++taken;
    }
    this->run();
  }
  EXPECT_EQ(taken, 3u);
}

TYPED_TEST(StdioPump, AHostWithNoStdinGivesANullOne) {
  stdio_pump pump(this->sched, {"", kOut, kErr});
  EXPECT_EQ(pump.binding()->in.k, stdio_slot::kind::null);
  const int pid = this->start("(list (read-line) (msg-recv \"stdin\"))", pump.binding());
  this->run();
  ASSERT_TRUE(is_finished(this->status(pid))) << "read-line waits for a host that gives nothing";
  const std::optional<value_t> r = this->sched.get_result(pid);
  ASSERT_TRUE(r);
  EXPECT_EQ(to_string(*r), "(nil nil)");
  EXPECT_FALSE(pump.stdin_used());
  std::deque<value_t> held{value_t(std::string("x"))};
  EXPECT_EQ(pump.feed(held), 0u);
  EXPECT_TRUE(held.empty()) << "nobody reads it";
  EXPECT_FALSE(pump.end_stdin());
}

TEST(StdioPayload, IsTheEnvelopesPayloadOrTheValuesText) {
  EXPECT_EQ(stdio_payload(value_t(std::string("x\n"))), "x\n");
  EXPECT_EQ(stdio_payload(line_msg("k", "y")), "y");
  EXPECT_EQ(stdio_payload(value_t(int64_t{5})), "5");
  const value_t env = stdin_envelope("k", value_t(std::string("z\n")));
  EXPECT_EQ(field_text(env, "content_type"), "\"text/plain\"");
  EXPECT_EQ(payload_of(env), "z\n");
}

TEST(StdioNames, ParseTheThreeNamesOnly) {
  stdio_name n{};
  EXPECT_TRUE(parse_stdio_name("stdin", n));
  EXPECT_EQ(n, stdio_name::in);
  EXPECT_TRUE(parse_stdio_name("stdout", n));
  EXPECT_EQ(n, stdio_name::out);
  EXPECT_TRUE(parse_stdio_name("stderr", n));
  EXPECT_EQ(n, stdio_name::err);
  EXPECT_FALSE(is_stdio_name("stdio"));
  EXPECT_FALSE(is_stdio_name("stdouts"));
  EXPECT_FALSE(is_stdio_name("/stdout"));
  EXPECT_STREQ(to_string(stdio_name::err), "stderr");
  EXPECT_EQ(default_stdio_policy(stdio_name::err),
            (channel_flow_policy{kStdioCapacityBytes, true, channel_full::drop}));
}

// IO-4 (docs/roadmap/ARIADNE_STDIO.md 5.5): the value a `stdio:` key gives one name, read the same
// way for a document's `load:` and `mounts:` and for a program's options.

value_t text(const std::string &s) { return value_t(s); }
value_t to(const std::string &ch) { return make_dict({{"to", text(ch)}}); }
value_t tee(std::vector<value_t> v) { return make_dict({{"tee", make_list(std::move(v))}}); }

// The spec `v` is for `n`, or its refusal as "! why".
std::string spec_of(stdio_name n, const value_t &v) {
  stdio_spec s;
  std::string why;
  if (!parse_stdio_spec(n, v, s, why))
    return "! " + why;
  EXPECT_EQ(why, "");
  std::string out = to_string(s.primary);
  for (const stdio_target &c : s.copies)
    out += " + " + to_string(c);
  return out;
}

TEST(StdioSpec, TakesTheFourPlainValues) {
  for (const stdio_name n : {stdio_name::in, stdio_name::out, stdio_name::err}) {
    EXPECT_EQ(spec_of(n, text("inherit")), "inherit");
    EXPECT_EQ(spec_of(n, text("own")), "own");
    EXPECT_EQ(spec_of(n, text("null")), "null");
    EXPECT_EQ(spec_of(n, to("build.out")), "{to: build.out}");
  }
}

TEST(StdioSpec, ATeeHasAPrimaryAndCopiesOnStdoutAndStderrOnly) {
  for (const stdio_name n : {stdio_name::out, stdio_name::err}) {
    EXPECT_EQ(spec_of(n, tee({text("own"), to("log")})), "own + {to: log}");
    EXPECT_EQ(spec_of(n, tee({text("null"), text("inherit"), to("a")})),
              "null + inherit + {to: a}");
    EXPECT_EQ(spec_of(n, tee({to("a"), to("b")})), "{to: a} + {to: b}");
  }
  EXPECT_EQ(spec_of(stdio_name::in, tee({text("own"), to("log")})).rfind("! stdin ", 0), 0u);
}

TEST(StdioSpec, ATeeHasOneToEightDifferentCopies) {
  std::vector<value_t> v{text("own")};
  EXPECT_EQ(spec_of(stdio_name::out, tee({})).front(), '!');
  EXPECT_EQ(spec_of(stdio_name::out, tee(v)).front(), '!') << "a tee with no copy";
  for (std::size_t i = 0; i < kMaxChannelCopies; ++i)
    v.push_back(to("c" + std::to_string(i)));
  EXPECT_NE(spec_of(stdio_name::out, tee(v)).front(), '!');
  v.push_back(to("one-more"));
  EXPECT_EQ(spec_of(stdio_name::out, tee(v)).front(), '!');

  // The same place twice would get every message twice.
  EXPECT_EQ(spec_of(stdio_name::out, tee({to("a"), to("a")})).front(), '!');
  EXPECT_EQ(spec_of(stdio_name::out, tee({text("own"), to("a"), to("a")})).front(), '!');
  EXPECT_EQ(spec_of(stdio_name::out, tee({text("inherit"), text("inherit")})).front(), '!');
  // A copy that goes nowhere, or to the stream itself, and a tee in a tee.
  EXPECT_EQ(spec_of(stdio_name::out, tee({text("own"), text("null")})).front(), '!');
  EXPECT_EQ(spec_of(stdio_name::out, tee({to("a"), text("own")})).front(), '!');
  EXPECT_EQ(spec_of(stdio_name::out, tee({text("own"), tee({to("a"), to("b")})})).front(), '!');
}

TEST(StdioSpec, RefusesEverythingElseAndSaysWhat) {
  const auto refused = [](const value_t &v, const std::string &says) {
    const std::string got = spec_of(stdio_name::out, v);
    EXPECT_EQ(got.rfind("! stdout ", 0), 0u) << got;
    EXPECT_NE(got.find(says), std::string::npos) << got;
  };
  refused(text("parent"), "'parent'");
  refused(text(""), "''");
  refused(text("build.out"), "{to: build.out}"); // a bare channel name: say how to write it
  refused(nil_value(), "nil");
  refused(value_t(int64_t{1}), "int");
  refused(make_list({text("own")}), "list");
  refused(make_dict({}), "to");
  refused(make_dict({{"from", text("x")}}), "'from'");
  refused(make_dict({{"to", text("x")}, {"tee", make_list({})}}), "one");
  refused(to(""), "empty");
  refused(to("a#b"), "#");
  refused(make_dict({{"to", value_t(int64_t{3})}}), "int");
  refused(make_dict({{"tee", text("own")}}), "list");
  // stdin, stdout and stderr are not channels to send a stream to: `inherit` is the word for the
  // loading document's own.
  refused(to("stdout"), "inherit");
  refused(to("stderr"), "inherit");
}

TEST(StdioSpec, ARefusalLeavesTheSpecAsItWas) {
  stdio_spec s;
  s.primary = {stdio_target::kind::to, "kept"};
  std::string why;
  EXPECT_FALSE(parse_stdio_spec(stdio_name::out, text("nope"), s, why));
  EXPECT_EQ(to_string(s.primary), "{to: kept}");
  EXPECT_FALSE(why.empty());
}

} // namespace

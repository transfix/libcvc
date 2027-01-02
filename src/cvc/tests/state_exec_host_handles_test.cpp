// IO-9b, part 3 (docs/roadmap/ARIADNE_STDIO.md 5.10; host_handles.h): a host's live resources that
// a process started, as the OS programs proc-spawn starts. (ps) and (inspect) name them in `os`,
// and a move that would leave one behind is refused (IO-P7): a group move, a snapshot, a family's
// snapshot, and the coordinator's migrate (state_exec_coordinator_test.cpp).

#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/group_scheduler_ref.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/scheduler.h>
#include <gtest/gtest.h>
#include <string>
#include <type_traits>
#include <vector>

namespace {

using namespace cvc::state_exec;

template <class S> class HostHandles : public ::testing::Test {
protected:
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  S sched;
  memory_tracker tracker;
  intrinsics_context ictx;
  environment_ptr env;

  static constexpr bool kSync = std::is_same_v<S, scheduler>;

  void SetUp() override {
    sched.set_watch_root(&tree);
    ictx.sched = &sched;
    ictx.tracker = &tracker;
    ictx.proc = make_process();
    apply_chroot(ictx, tree, "doc");
    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
  }

  int start(const std::string &script) {
    execute_options opts;
    opts.env = env;
    opts.root_path = "doc";
    return sched.execute(script, opts);
  }
  // Run until nothing can run (parked processes stay parked).
  void run() {
    if constexpr (kSync)
      sched.run(1000000, 5.0);
    else
      sched.sync_run(1000000, 5.0);
  }
  std::string text(int pid) const {
    const std::optional<value_t> r = sched.get_result(pid);
    const auto *s = r ? std::get_if<std::string>(&r->v) : nullptr;
    return s ? *s : "<" + sched.get_exit_error(pid).value_or("no text") + ">";
  }
  std::vector<std::string> os(int pid) const {
    const std::optional<process_info> i = sched.get_process_info(pid);
    return i ? i->os : std::vector<std::string>{"<no such process>"};
  }
  // Why a snapshot of `pid`, or of a family of it with the keys under "doc", is refused, or "".
  std::string snapshot_refusal(int pid) {
    std::string why;
    if constexpr (kSync) {
      why = sched.channel_move_refusal(pid);
    } else {
      family_options fo;
      fo.key_roots = {"doc"};
      const int pids[] = {pid};
      const family_check c = sched.can_snapshot(pids, fo);
      if (!c.ok())
        why = to_string(c.what) + ": " + c.message;
    }
    return why;
  }
  host_handle program(const std::string &name, int pid) const {
    const std::string at = resolve_channel_key("doc", name);
    return {name, pid, {at + ".stdin", at + ".stdout", at + ".exit"}};
  }
};

using Schedulers = ::testing::Types<scheduler, async_scheduler>;
TYPED_TEST_SUITE(HostHandles, Schedulers);

TYPED_TEST(HostHandles, PsAndInspectNameThemForTheProcessThatStartedThem) {
  const int a = this->start(R"S((begin (msg-recv "never") 1))S");
  const int b = this->start(R"S((begin (msg-recv "never") 1))S");
  this->run();
  EXPECT_TRUE(this->os(a).empty());
  ASSERT_TRUE(this->sched.hold_handle(this->program("proc:1", a)));
  ASSERT_TRUE(this->sched.hold_handle(this->program("proc:2", b)));
  ASSERT_TRUE(this->sched.hold_handle(this->program("proc:3", a)));
  EXPECT_FALSE(this->sched.hold_handle(this->program("proc:3", b))) << "a name is one program's";
  EXPECT_FALSE(this->sched.hold_handle({"", a, {}}));
  EXPECT_EQ(this->os(a), (std::vector<std::string>{"proc:1", "proc:3"}));
  EXPECT_EQ(this->os(b), (std::vector<std::string>{"proc:2"}));
  const std::string script = "(begin (set rows (list)) (set i 0) (set all (ps))"
                             " (while (< i (length all)) (begin"
                             "   (set rows (append rows (get-attr (nth all i) \"os\")))"
                             "   (set i (+ i 1))))"
                             " (json-encode (list rows (get-attr (inspect " +
                             std::to_string(a) + ") \"os\"))))";
  const int p = this->start(script);
  this->run();
  EXPECT_EQ(this->text(p), R"([[["proc:1","proc:3"],["proc:2"],[]],["proc:1","proc:3"]])");

  EXPECT_TRUE(this->sched.drop_handle("proc:1"));
  EXPECT_FALSE(this->sched.drop_handle("proc:1")) << "once";
  EXPECT_FALSE(this->sched.drop_handle("proc:9"));
  EXPECT_EQ(this->os(a), (std::vector<std::string>{"proc:3"}));
}

TYPED_TEST(HostHandles, AForkedChildHasNone) {
  const int a = this->start(R"S((begin (set c (fork)) (msg-recv "never") 1))S");
  ASSERT_TRUE(this->sched.hold_handle(this->program("proc:1", a)));
  this->run();
  std::size_t children = 0;
  for (const process_info &p : this->sched.list_processes())
    if (p.pid != a) {
      ++children;
      EXPECT_TRUE(p.os.empty()) << "pid " << p.pid;
    }
  EXPECT_EQ(children, 1u);
  EXPECT_EQ(this->os(a), (std::vector<std::string>{"proc:1"}));
}

// A snapshot of the process that started a live program is refused, and allowed once it is over.
TYPED_TEST(HostHandles, ASnapshotOfItsStarterIsRefused) {
  const int a = this->start(R"S((begin (msg-recv "never") 1))S");
  this->run();
  ASSERT_EQ(this->snapshot_refusal(a), "");
  // Its channels elsewhere ("/log"): the process alone is why.
  ASSERT_TRUE(this->sched.hold_handle({"proc:1", a, {"log"}}));
  const std::string why = this->snapshot_refusal(a);
  EXPECT_NE(why.find("has a live program (proc:1)"), std::string::npos) << why;
  EXPECT_FALSE(this->sched.snapshot(a, this->tree("moves.before")));
  ASSERT_TRUE(this->sched.drop_handle("proc:1"));
  EXPECT_EQ(this->snapshot_refusal(a), "");
  EXPECT_TRUE(this->sched.snapshot(a, this->tree("moves.after")));
}

// A program outlives the handler that started it. Its channels are its document's, so the rest of
// that document still can't move without it.
TYPED_TEST(HostHandles, AFamilyWithItsChannelsIsRefusedWhoeverStartedIt) {
  const int starter = this->start(R"S((+ 1 1))S");
  const int other = this->start(R"S((begin (msg-recv "never") 1))S");
  ASSERT_TRUE(this->sched.hold_handle(this->program("proc:7", starter)));
  this->run();
  ASSERT_TRUE(is_finished(this->sched.get_process_info(starter)->status));
  const std::string why = this->snapshot_refusal(other);
  EXPECT_NE(why.find("live program (proc:7)"), std::string::npos) << why;
  ASSERT_TRUE(this->sched.drop_handle("proc:7"));
  EXPECT_EQ(this->snapshot_refusal(other), "");
  // Another document's program is no reason.
  ASSERT_TRUE(this->sched.hold_handle({"proc:8", starter, {"docs.channels.proc.8.stdin"}}));
  EXPECT_EQ(this->snapshot_refusal(other), "") << "\"docs\" is not under \"doc\"";
}

// --- The host's own channels: a reserved prefix (channel_flow.h) ---

// A program that came and went left nothing behind, so a name of the host's with no channel has
// ended: a late reader is told so, and never waits.
TYPED_TEST(HostHandles, AReservedNameWithNoChannelHasEnded) {
  const std::string prefix = resolve_channel_key("doc", "proc.");
  const int before = this->start(R"S((begin (msg-recv "proc.1.stdout") "woken"))S");
  this->run();
  EXPECT_EQ(this->sched.get_process_info(before)->status, process_status::waiting)
      << "an ordinary channel until the host reserves it";
  ASSERT_TRUE(this->sched.reserve_channels(prefix));
  EXPECT_TRUE(this->sched.channel_reserved(prefix + "2.stdout"));
  EXPECT_FALSE(this->sched.channel_reserved(resolve_channel_key("doc", "process")));
  const int p = this->start(
      R"S((json-encode (list (msg-recv "proc.2.stdout") (msg-recv "proc.2.stdout")
                             (get-attr (msg-send "proc.2.stdin" "x") "reason")
                             (msg-close "proc.2.stdin" "done")
                             (get-attr (msg-stats "proc.2.stdout") "closed"))))S");
  this->run();
  EXPECT_EQ(this->text(p), R"([null,null,"closed",false,true])");
}

TYPED_TEST(HostHandles, AReservedChannelIsForgottenOnceItIsClosedAndDrained) {
  const std::string key = resolve_channel_key("doc", "proc.1.stdout");
  ASSERT_TRUE(this->sched.reserve_channels(resolve_channel_key("doc", "proc.")));
  ASSERT_TRUE(this->sched.declare_channel(key, {64, true, channel_full::wait, {}, true}));
  using kind = host_send_result::kind;
  ASSERT_EQ(this->sched.host_send(key, value_t(std::string("one")), nullptr).what, kind::taken);
  ASSERT_EQ(this->sched.host_send(key, value_t(std::string("two")), nullptr).what, kind::taken);
  ASSERT_EQ(this->sched.close_channel(key, "done", ""), 1);
  EXPECT_TRUE(this->sched.get_channel_stats(key).declared) << "what it holds is still to be read";
  const int a = this->start(R"S((msg-recv "proc.1.stdout"))S");
  this->run();
  EXPECT_EQ(this->text(a), "one");
  EXPECT_TRUE(this->sched.get_channel_stats(key).declared);
  const int b = this->start(R"S((begin (set two (msg-recv "proc.1.stdout"))
                                       (json-encode (list two (msg-recv "proc.1.stdout")
                                                          (msg-recv "proc.1.stdout")))))S");
  this->run();
  EXPECT_EQ(this->text(b), R"(["two",null,null])");
  const channel_stats after = this->sched.get_channel_stats(key);
  EXPECT_FALSE(after.state);
  EXPECT_TRUE(after.closed);
  // So nothing of it keeps its document from a snapshot.
  const int c = this->start(R"S((begin (msg-recv "never") 1))S");
  this->run();
  EXPECT_EQ(this->snapshot_refusal(c), "");
}

// One closed with nothing queued is forgotten at once, and the readers waiting on it are told.
TYPED_TEST(HostHandles, AReservedChannelClosedEmptyIsForgottenAtOnce) {
  const std::string key = resolve_channel_key("doc", "proc.1.stdout");
  ASSERT_TRUE(this->sched.reserve_channels(resolve_channel_key("doc", "proc.")));
  ASSERT_TRUE(this->sched.declare_channel(key, {64, true, channel_full::wait, {}, true}));
  const int a = this->start(R"S((json-encode (list (msg-recv "proc.1.stdout"))))S");
  this->run();
  EXPECT_EQ(this->sched.close_channel(key, "done", ""), 1);
  EXPECT_EQ(this->sched.close_channel(key, "done", ""), 0);
  this->run();
  EXPECT_EQ(this->text(a), "[null]");
  EXPECT_FALSE(this->sched.get_channel_stats(key).state);
}

// A document can't write a program's output for it.
TYPED_TEST(HostHandles, OnlyTheHostSendsOnItsOwnChannel) {
  const std::string key = resolve_channel_key("doc", "proc.1.exit");
  ASSERT_TRUE(this->sched.declare_channel(key, {64, true, channel_full::wait, {}, true}));
  const int p = this->start(
      R"S((try (begin (msg-send "proc.1.exit" "forged") "sent")
               (catch (PermissionError e) (str-concat "refused: " (get-attr e "message")))))S");
  this->run();
  const std::string said = this->text(p);
  EXPECT_EQ(said.rfind("refused: msg-send: 'proc.1.exit'", 0), 0u) << said;
  EXPECT_EQ(this->sched.pending_message_count(key), 0u);
  using kind = host_send_result::kind;
  EXPECT_EQ(this->sched.host_send(key, value_t(int64_t{0}), nullptr).what, kind::taken);
  if constexpr (!TestFixture::kSync) { // what another group's send comes to, and a host's post
    this->sched.post_message(key, value_t(std::string("posted")));
    this->run();
  }
  EXPECT_EQ(this->sched.pending_message_count(key), 1u);
}

// A strict channels: block lists the document's own channels, which these are not.
TYPED_TEST(HostHandles, AStrictChannelPolicyLetsTheHostsChannelsThrough) {
  channel_policy strict;
  strict.enforce = true;
  this->ictx.channels = &strict;
  const std::string recv = R"S((try (json-encode (list (msg-recv "proc.1.stdout")))
                                    (catch (e) (get-attr e "message"))))S";
  const int before = this->start(recv);
  this->run();
  EXPECT_EQ(this->text(before).rfind("channel policy: undeclared channel", 0), 0u)
      << this->text(before);
  ASSERT_TRUE(this->sched.reserve_channels(resolve_channel_key("doc", "proc.")));
  const int after = this->start(recv);
  this->run();
  EXPECT_EQ(this->text(after), "[null]");
  this->ictx.channels = nullptr;
}

// A document's load or unload takes its channels back, the reserved names with them.
TYPED_TEST(HostHandles, AReleaseOfTheDocumentsChannelsEndsTheReservation) {
  const std::string prefix = resolve_channel_key("doc", "proc.");
  ASSERT_TRUE(this->sched.reserve_channels(prefix));
  this->sched.release_channels("doc.channels.");
  EXPECT_FALSE(this->sched.channel_reserved(prefix + "1.stdin"));
}

TEST(HostHandlesMoves, AGroupMoveOfItsStarterIsRefusedAsOsProcess) {
  async_scheduler sched;
  const int pid = sched.execute(std::string("(while #t nil)"), {});
  const move_refusal before = sched.can_move(pid); // not movable: one of the later checks
  EXPECT_NE(before, move_refusal::os_process);
  ASSERT_TRUE(sched.hold_handle({"proc:1", pid, {}}));
  EXPECT_EQ(sched.can_move(pid), move_refusal::os_process);
  EXPECT_EQ(to_string(move_refusal::os_process), "os process");
  ASSERT_TRUE(sched.drop_handle("proc:1"));
  EXPECT_EQ(sched.can_move(pid), before);
}

// What another group's (ps) reads: the rows its group publishes, republished as one starts or ends.
TEST(HostHandlesMoves, AGroupPublishesThemInItsRows) {
  cvc::app app;
  exec_group::options o;
  o.name = "io9b-handles";
  o.owner = "io9b";
  o.app = &app;
  exec_group g(std::move(o));
  async_scheduler &sched = g.sched();
  const auto published = [&](int pid) {
    std::vector<std::string> os{"<no row>"};
    sched.sync_run(1000, 5.0);
    for (const published_process &r : sched.published_rows())
      if (r.pid == pid)
        os = r.os;
    return os;
  };
  const int pid = sched.execute(std::string("(begin (sleep 60) 1)"), {});
  EXPECT_TRUE(published(pid).empty());
  group_scheduler_ref forwarder(g); // as a movable process's context calls it
  ASSERT_TRUE(forwarder.hold_handle({"proc:4", pid, {}}));
  EXPECT_EQ(published(pid), (std::vector<std::string>{"proc:4"}));
  ASSERT_TRUE(forwarder.drop_handle("proc:4"));
  EXPECT_TRUE(published(pid).empty());
}

} // namespace

/// @file state_exec_snapshot_verbs_test.cpp
/// @brief The snapshot and restore verbs (docs/STATE_EXEC_DEVELOPER_GUIDE.md section 9): a
/// program moves a process itself, and the process ends as an unmoved one does; the refusals; and
/// what a restore takes from a snapshot (nothing its restorer doesn't have).

#include <chrono>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/channel_flow.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/process_snapshot.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/snapshot_digest.h>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

using namespace cvc::state_exec;

namespace {

// A busy child: 300 turns of a loop, then its sum.
constexpr const char *kBusy =
    "(begin (set n 0) (set i 0) (while (< i 300) (begin (set i (+ i 1)) (set n (+ n i)))) n)";
constexpr int64_t kBusySum = 45150;

std::string quoted(const std::string &script) {
  std::string out = "\"";
  for (const char c : script) {
    if (c == '"' || c == '\\')
      out += '\\';
    out += c;
  }
  return out + "\"";
}

int64_t int_of(const value_t &v) {
  const auto *n = std::get_if<int64_t>(&v.v);
  EXPECT_NE(n, nullptr) << v.type_name();
  return n ? *n : -1;
}

std::vector<value_t> list_of(const value_t &v) {
  const auto *l = std::get_if<list_ptr>(&v.v);
  EXPECT_TRUE(l && *l) << v.type_name();
  return l && *l ? **l : std::vector<value_t>{};
}

std::string text_of(const value_t &v) {
  const auto *s = std::get_if<std::string>(&v.v);
  EXPECT_NE(s, nullptr) << v.type_name();
  return s ? *s : std::string();
}

// A program host on one app: a scheduler (sync or async) whose programs run chrooted at "doc" as
// user "u", with the plain spawn context.
template <typename Sched> class host {
public:
  explicit host(cvc::app &app, scheduling_policy policy = scheduling_policy::round_robin)
      : tree(cvc::state::instance(app)), sched(policy) {
    sched.set_watch_root(&tree);
    ictx.sched = &sched;
    ictx.tracker = &tracker;
    ictx.proc = make_process();
    ictx.uid = "u";
    apply_chroot(ictx, tree, "doc");
    ictx.spawn_context = make_spawn_context();
  }

  int start(const std::string &script, execute_options opts = {}) {
    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
    opts.env = env;
    if (opts.uid.empty())
      opts.uid = ictx.uid;
    if (opts.root_path.empty())
      opts.root_path = ictx.root_path;
    return sched.execute(script, opts);
  }

  void run_all() {
    if constexpr (std::is_same_v<Sched, scheduler>) {
      // Bounded by steps, so it returns at once when only processes that wait forever are left.
      sched.run(std::uint64_t{1} << 24, 10.0);
    } else {
      for (int i = 0; i < 200000; ++i) {
        sched.drain_ingress();
        if (sched.sync_step() == 0 && !sched.has_pending_control())
          break;
      }
    }
  }

  std::optional<value_t> result(int pid) const { return sched.get_result(pid); }
  std::string error(int pid) const { return sched.get_exit_error(pid).value_or(""); }
  process_info info(int pid) const {
    const std::optional<process_info> i = sched.get_process_info(pid);
    EXPECT_TRUE(i.has_value()) << "pid " << pid;
    return i ? *i : process_info{};
  }

  // `script`'s result, once everything ran.
  value_t run(const std::string &script, execute_options opts = {}) {
    const int pid = start(script, std::move(opts));
    run_all();
    const std::optional<value_t> r = result(pid);
    EXPECT_TRUE(r.has_value()) << error(pid);
    return r ? *r : value_t();
  }

  cvc::state &tree;
  Sched sched;
  memory_tracker tracker;
  intrinsics_context ictx;
  environment_ptr env;
};

template <typename Sched> class SnapshotVerbs : public ::testing::Test {
protected:
  cvc::app app_ctx;
  host<Sched> h{app_ctx};
};

using Schedulers = ::testing::Types<scheduler, async_scheduler>;
TYPED_TEST_SUITE(SnapshotVerbs, Schedulers);

// The test's question, asked of both schedulers: a child moved mid-run ends with the result and
// step count of the same child left alone.
TYPED_TEST(SnapshotVerbs, AMovedChildEndsAsAnUnmovedOne) {
  auto &h = this->h;
  const int alone = static_cast<int>(int_of(h.run("(spawn " + quoted(kBusy) + ")")));
  ASSERT_EQ(int_of(*h.result(alone)), kBusySum) << h.error(alone);
  const uint64_t steps = h.info(alone).step_count;

  const std::vector<value_t> r = list_of(h.run("(begin (set c (spawn " + quoted(kBusy) +
                                               ")) (sleep 0) (sleep 0) (sleep 0)"
                                               " (set s (snapshot c #t)) (list c (restore s)))"));
  ASSERT_EQ(r.size(), 2u);
  const int original = static_cast<int>(int_of(r[0]));
  const int moved = static_cast<int>(int_of(r[1]));
  // The original was mid-run when it was taken, and ended there.
  EXPECT_EQ(h.info(original).status, process_status::killed);
  EXPECT_EQ(h.sched.get_exit_error(original), std::optional<std::string>(kMovedExitError));
  EXPECT_GT(h.info(original).step_count, 0u);
  EXPECT_LT(h.info(original).step_count, steps);
  ASSERT_TRUE(h.result(moved).has_value()) << h.error(moved);
  EXPECT_EQ(int_of(*h.result(moved)), kBusySum);
  EXPECT_EQ(h.info(moved).step_count, steps);
}

TYPED_TEST(SnapshotVerbs, WithoutEndBothRun) {
  auto &h = this->h;
  const std::vector<value_t> r = list_of(h.run("(begin (set c (spawn " + quoted(kBusy) +
                                               ")) (sleep 0) (list c (restore (snapshot c))))"));
  ASSERT_EQ(r.size(), 2u);
  for (const value_t &pid : r) {
    const int p = static_cast<int>(int_of(pid));
    ASSERT_TRUE(h.result(p).has_value()) << h.error(p);
    EXPECT_EQ(int_of(*h.result(p)), kBusySum);
  }
}

// A receiver parked on its channel waits there again once restored, and gets the message sent
// after the move.
TYPED_TEST(SnapshotVerbs, AParkedReceiverGetsItsMessage) {
  auto &h = this->h;
  const std::vector<value_t> r = list_of(h.run(R"S((begin
                  (set c (spawn "(+ 1 (int (get-attr (msg-recv \"inbox\") \"payload\")))"))
                  (sleep 0) (sleep 0)
                  (set waiting (get-attr (inspect c) "waiting_on"))
                  (set n (restore (snapshot c #t)))
                  (msg-send "inbox" "41")
                  (list waiting n)))S"));
  ASSERT_EQ(r.size(), 2u);
  EXPECT_NE(text_of(r[0]).find("inbox"), std::string::npos) << text_of(r[0]);
  const int moved = static_cast<int>(int_of(r[1]));
  ASSERT_TRUE(h.result(moved).has_value()) << h.error(moved);
  EXPECT_EQ(int_of(*h.result(moved)), 42);
}

// What snapshot gives: bytes, a restore's pid is a new one, and the restored process is the
// caller's child.
TYPED_TEST(SnapshotVerbs, RestoreGivesANewChild) {
  auto &h = this->h;
  const int parent =
      h.start("(begin (set c (spawn " + quoted(kBusy) +
              ")) (set s (snapshot c #t)) (list c (restore s \"moved\") (type-of s)))");
  h.run_all();
  ASSERT_TRUE(h.result(parent).has_value()) << h.error(parent);
  const std::vector<value_t> r = list_of(*h.result(parent));
  ASSERT_EQ(r.size(), 3u);
  EXPECT_EQ(text_of(r[2]), "bytes");
  const int moved = static_cast<int>(int_of(r[1]));
  EXPECT_NE(moved, int_of(r[0]));
  const process_info i = h.info(moved);
  EXPECT_EQ(i.parent_pid, parent);
  EXPECT_EQ(i.name, "moved");
  EXPECT_EQ(i.uid, "u");
}

// ---------------------------------------------------------------------------
// Refusals: catchable, naming the reason; the process goes on, even with `end`.
// ---------------------------------------------------------------------------

// (try (snapshot <pid> #t) (catch (RuntimeError e) (get-attr e "reason"))), as a program asks.
std::string refused(const std::string &pid) {
  return "(try (snapshot " + pid + " #t) (catch (RuntimeError e) (get-attr e \"reason\")))";
}

TYPED_TEST(SnapshotVerbs, ItselfIsRefused) {
  EXPECT_EQ(text_of(this->h.run(refused("(self-pid)"))), "current");
}

TYPED_TEST(SnapshotVerbs, AHolderIsRefusedAndGoesOn) {
  auto &h = this->h;
  const std::vector<value_t> r = list_of(h.run(
      R"S((begin
            (set c (spawn "(with-lock \"k\" (msg-recv \"go\") 5)"))
            (sleep 0) (sleep 0)
            (set why )S" +
      refused("c") + R"S()
            (msg-send "go" "1")
            (list c why)))S"));
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(text_of(r[1]), "holder");
  const int c = static_cast<int>(int_of(r[0]));
  ASSERT_TRUE(h.result(c).has_value()) << h.error(c);
  EXPECT_EQ(int_of(*h.result(c)), 5);
}

TYPED_TEST(SnapshotVerbs, ALockWaiterIsRefused) {
  auto &h = this->h;
  const std::vector<value_t> r = list_of(h.run(
      R"S((begin
            (set a (spawn "(with-lock \"k\" (msg-recv \"go\") 1)"))
            (sleep 0) (sleep 0)
            (set b (spawn "(with-lock \"k\" 2)"))
            (sleep 0) (sleep 0)
            (set why )S" +
      refused("b") + R"S()
            (msg-send "go" "1")
            (list b why)))S"));
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(text_of(r[1]), "lock wait");
  const int b = static_cast<int>(int_of(r[0]));
  ASSERT_TRUE(h.result(b).has_value()) << h.error(b);
  EXPECT_EQ(int_of(*h.result(b)), 2);
}

// A fork child shares its frames' values with its parent, the caller.
TYPED_TEST(SnapshotVerbs, AForkChildIsSharedWithItsParent) {
  auto &h = this->h;
  const value_t r = h.run(
      R"S((begin
            (set data (list 1 2 3))
            (set k (fork))
            (if (= k 0)
                (begin (msg-recv "go") 0)
                (begin
                  (sleep 0)
                  (set why )S" +
      refused("k") + R"S()
                  (msg-send "go" "1")
                  why))))S");
  EXPECT_EQ(text_of(r), "shared");
}

TYPED_TEST(SnapshotVerbs, AClosureGeneratorIsUnwritable) {
  auto &h = this->h;
  const value_t r = h.run(
      R"S((begin
            (set c (spawn "(begin (set g (generator (lambda () (yield 1)))) (msg-recv \"go\") 3)"))
            (sleep 0) (sleep 0)
            (set why )S" +
      refused("c") + R"S()
            (msg-send "go" "1")
            why))S");
  EXPECT_EQ(text_of(r), "unwritable");
}

// A receiver on a channel with a capacity: the codec carries no channel state yet.
TYPED_TEST(SnapshotVerbs, AWaitOnAFlowChannelIsRefused) {
  auto &h = this->h;
  channel_flow_policy capped;
  capped.capacity = 4;
  h.sched.declare_channel(resolve_channel_key("doc", "flow"), capped);
  const std::vector<value_t> r = list_of(h.run(
      R"S((begin
            (set c (spawn "(begin (msg-recv \"flow\") 6)"))
            (sleep 0) (sleep 0)
            (set why )S" +
      refused("c") + R"S()
            (msg-send "flow" "1")
            (list c why)))S"));
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(text_of(r[1]), "channel flow");
  const int c = static_cast<int>(int_of(r[0]));
  ASSERT_TRUE(h.result(c).has_value()) << h.error(c);
  EXPECT_EQ(int_of(*h.result(c)), 6);
}

// Another owner's pid is unknown, as kill finds it: nil. So is one that never was.
TYPED_TEST(SnapshotVerbs, AnUnknownPidIsNil) {
  auto &h = this->h;
  execute_options other;
  other.owner = "someone-else";
  const int theirs = h.start("(begin (msg-recv \"never\") 0)", other);
  execute_options mine;
  mine.owner = "me";
  const std::vector<value_t> r =
      list_of(h.run("(list (snapshot " + std::to_string(theirs) + ") (snapshot 999999))", mine));
  ASSERT_EQ(r.size(), 2u);
  EXPECT_TRUE(r[0].is_nil());
  EXPECT_TRUE(r[1].is_nil());
  EXPECT_FALSE(is_finished(h.info(theirs).status));
  h.sched.kill(theirs);
}

// Another user's process, or one outside the caller's chroot, holds values the caller may not
// read: a PermissionError.
TYPED_TEST(SnapshotVerbs, AnotherUsersOrScopesIsAPermissionError) {
  auto &h = this->h;
  execute_options as_admin;
  as_admin.uid = "admin";
  const int admins = h.start("(begin (msg-recv \"never\") 0)", as_admin);
  execute_options outside;
  outside.root_path = "elsewhere";
  const int outsiders = h.start("(begin (msg-recv \"never\") 0)", outside);
  const auto why = [](int pid) {
    return "(try (snapshot " + std::to_string(pid) +
           " #t) (catch (PermissionError e) (get-attr e \"reason\")))";
  };
  const std::vector<value_t> r =
      list_of(h.run("(list " + why(admins) + " " + why(outsiders) + ")"));
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(text_of(r[0]), "uid");
  EXPECT_EQ(text_of(r[1]), "scope");
  EXPECT_FALSE(is_finished(h.info(admins).status));
  EXPECT_FALSE(is_finished(h.info(outsiders).status));
  h.sched.kill(admins);
  h.sched.kill(outsiders);
}

TYPED_TEST(SnapshotVerbs, BothAreIntrinsics) {
  environment_ptr env = builtins::make_default_environment();
  register_intrinsics(env, &this->h.ictx);
  EXPECT_NE(env->lookup("snapshot"), nullptr);
  EXPECT_NE(env->lookup("restore"), nullptr);
}

// An async call in flight (the async scheduler's: the sync scheduler runs a call's kernel in the
// step that makes it) can't resume after a restore: refused.
TEST(SnapshotVerbsAsync, AnAsyncCallInFlightIsRefused) {
  cvc::app app;
  host<async_scheduler> h(app);
  async_host calls(h.sched, &app);
  h.ictx.host = &calls;
  h.ictx.spawn_context =
      make_spawn_context(nullptr, [&calls](const environment_ptr &env, intrinsics_context &) {
        register_async_fn(env, calls, "hold", [](std::span<const value_t>) -> async_kernel {
          return [](async_call &call) -> value_t {
            while (!call.cancelled())
              std::this_thread::sleep_for(std::chrono::milliseconds(1));
            throw std::runtime_error("hold: cancelled");
          };
        });
      });
  const int parent = h.start(R"S((begin
        (set c (spawn "(begin (await (hold)) 0)"))
        (while (not (= (get-attr (inspect c) "status") "waiting")) (sleep 0))
        (list c )S" + refused("c") +
                             "))");
  for (int i = 0; i < 100000 && !h.result(parent); ++i) {
    h.sched.drain_ingress();
    h.sched.sync_step();
  }
  ASSERT_TRUE(h.result(parent).has_value()) << h.error(parent);
  const std::vector<value_t> r = list_of(*h.result(parent));
  ASSERT_EQ(r.size(), 2u);
  EXPECT_EQ(text_of(r[1]), "async call");
  const int c = static_cast<int>(int_of(r[0]));
  EXPECT_FALSE(is_finished(h.info(c).status));
  h.sched.kill(c); // cancels its call
  for (int i = 0; i < 1000 && calls.in_flight() > 0; ++i) {
    h.sched.drain_ingress();
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

// ---------------------------------------------------------------------------
// Forged and edited snapshots
// ---------------------------------------------------------------------------

// Bytes that changed after the snapshot was taken fail its checksum; bytes this app didn't seal
// fail its seal. Either is a ValueError naming which, and nothing is restored.
TYPED_TEST(SnapshotVerbs, EditedOrForgedBytesAreRefused) {
  auto &h = this->h;
  // The layout (process_snapshot.h): "cvcsnap1", 71 bytes of checksum, a 32-byte tag, the entries.
  const std::vector<value_t> r = list_of(h.run(
      R"S((begin
            (set c (spawn ")S" +
      std::string(kBusy) + R"S("))
            (set s (snapshot c #t))
            (set why (lambda (b) (try (restore b) (catch (ValueError e) (get-attr e "reason")))))
            (set n (bytes.length s))
            (set bumped (lambda (k) (bytes.from-list (list (% (+ (bytes.byte-at s k) 1) 256)))))
            (set at (lambda (k)
                      (bytes.concat (bytes.slice s 0 k) (bumped k) (bytes.slice s (+ k 1)))))
            (list
              (why (at (- n 1)))                                  ; its state's last byte
              (why (at 10))                                       ; its checksum
              (why (bytes.slice s 0 (- n 1)))                     ; cut short
              (why (bytes.concat (bytes.slice s 0 20) (bytes.slice s 21))) ; a byte gone
              (why (at 90))                                       ; its seal
              (why (string.encode "cvcsnap1 is not enough"))
              (try (restore "a string") (catch (TypeError e) "type"))
              (try (restore (at (- n 1))) (catch (ValueError e) (get-attr e "message")))
              (restore s))))S"));
  ASSERT_EQ(r.size(), 9u);
  for (std::size_t i = 0; i < 4; ++i)
    EXPECT_EQ(text_of(r[i]), "checksum") << i;
  EXPECT_EQ(text_of(r[4]), "seal");
  EXPECT_EQ(text_of(r[5]), "seal");
  EXPECT_EQ(text_of(r[6]), "type");
  const std::string said = text_of(r[7]);
  EXPECT_NE(said.find("checksum mismatch: sent sha256:"), std::string::npos) << said;
  EXPECT_NE(said.find("nothing was restored"), std::string::npos) << said;
  const int moved = static_cast<int>(int_of(r[8])); // the unedited one restores
  ASSERT_TRUE(h.result(moved).has_value()) << h.error(moved);
  EXPECT_EQ(int_of(*h.result(moved)), kBusySum);
}

// A refused restore starts nothing and leaves the source as it was: a paused source, snapshotted
// without `end`, stays paused with the steps it had, and goes on when resumed.
TYPED_TEST(SnapshotVerbs, AChecksumMismatchRestoresNothingAndLeavesTheSourceAlone) {
  auto &h = this->h;
  const std::vector<value_t> r = list_of(h.run(
      R"S((begin
            (set c (spawn ")S" +
      std::string(kBusy) + R"S("))
            (sleep 0) (sleep 0)
            (pause c)
            (set s (snapshot c))
            (set steps (get-attr (inspect c) "steps"))
            (set n (bytes.length s))
            (set last (% (+ (bytes.byte-at s (- n 1)) 1) 256))
            (set edited (bytes.concat (bytes.slice s 0 (- n 1)) (bytes.from-list (list last))))
            (set before (length (ps)))
            (set why (try (restore edited) (catch (ValueError e) (get-attr e "reason"))))
            (list c why (length (ps)) before (get-attr (inspect c) "status") steps
                  (get-attr (inspect c) "steps"))))S"));
  ASSERT_EQ(r.size(), 7u);
  const int c = static_cast<int>(int_of(r[0]));
  EXPECT_EQ(text_of(r[1]), "checksum");
  EXPECT_EQ(int_of(r[2]), int_of(r[3])) << "no process was started";
  EXPECT_EQ(text_of(r[4]), "paused");
  EXPECT_GT(int_of(r[5]), 0);
  EXPECT_EQ(int_of(r[6]), int_of(r[5])) << "the source took no step";
  EXPECT_EQ(h.info(c).status, process_status::paused);
  ASSERT_TRUE(h.sched.resume(c));
  h.run_all();
  ASSERT_TRUE(h.result(c).has_value()) << h.error(c);
  EXPECT_EQ(int_of(*h.result(c)), kBusySum);
}

// A move that ends the source only once the restore took: pause it, snapshot it without `end`,
// restore, then kill the source. The restored one ends as an unmoved one does.
TYPED_TEST(SnapshotVerbs, ACheckedMoveEndsTheSourceAfterTheRestore) {
  auto &h = this->h;
  const int alone = static_cast<int>(int_of(h.run("(spawn " + quoted(kBusy) + ")")));
  ASSERT_TRUE(h.result(alone).has_value()) << h.error(alone);
  const std::vector<value_t> r =
      list_of(h.run("(begin (set c (spawn " + quoted(kBusy) +
                    ")) (sleep 0) (sleep 0) (pause c)"
                    " (set m (restore (snapshot c))) (kill c) (list c m))"));
  ASSERT_EQ(r.size(), 2u);
  const int source = static_cast<int>(int_of(r[0]));
  const int moved = static_cast<int>(int_of(r[1]));
  EXPECT_EQ(h.info(source).status, process_status::killed);
  ASSERT_TRUE(h.result(moved).has_value()) << h.error(moved);
  EXPECT_EQ(int_of(*h.result(moved)), kBusySum);
  EXPECT_EQ(h.info(moved).step_count, h.info(alone).step_count);
}

// A skip leaves out the named children of the node itself, with their subtrees, and nothing else:
// a deeper node of the same name stays, and no skip (or a name the node lacks) is the same bytes.
TEST(SnapshotSeal, EntriesLeaveOutOnlyTheNodesOwnChildrenNamed) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("doc.a").value("1");
  root("doc.argv.0").value("x");
  root("doc.args").value("y");
  root("doc.b.argv").value("deep");
  cvc::state &doc = root("doc");
  const std::string all = encode_state_entries(doc);
  EXPECT_EQ(encode_state_entries(doc, {}), all);
  EXPECT_EQ(encode_state_entries(doc, {"nothing-here"}), all);
  const std::string some = encode_state_entries(doc, {"argv", "args"});
  EXPECT_LT(some.size(), all.size());
  decode_state_entries(some, root("back"), "a test's entries");
  const std::vector<std::string> kids = root("back").childNames();
  EXPECT_EQ(kids, (std::vector<std::string>{"a", "b"}));
  EXPECT_EQ(root("back.a").value(), "1");
  EXPECT_EQ(root("back.b.argv").value(), "deep");
}

// The checksum is snapshot_digest over the encoded state, carried in the bytes. It shows the bytes
// are the ones taken; it is not a seal: bytes edited with their checksum made again still fail.
TEST(SnapshotSeal, AChecksumIsNotASeal) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  root("snap.a").value("1");
  root("snap.b.c").value("two");
  cvc::state &node = root("snap");
  const std::string entries = encode_state_entries(node);
  const std::string sealed = seal_snapshot(app, node);
  EXPECT_EQ(snapshot_checksum(sealed), snapshot_digest(entries));
  EXPECT_EQ(snapshot_checksum("not a snapshot"), "");
  unseal_snapshot(app, sealed, root("back")); // the bytes as taken restore
  EXPECT_EQ(root("back.b.c").value(), "two");
  // One byte of the state changed: the checksum says so.
  std::string edited = sealed;
  edited.back() = static_cast<char>(edited.back() ^ 1);
  try {
    unseal_snapshot(app, edited, root("x1"));
    ADD_FAILURE() << "an edited snapshot restored";
  } catch (const snapshot_refused &e) {
    EXPECT_EQ(e.reason, "checksum");
    EXPECT_EQ(std::string(e.what()).rfind("checksum mismatch: sent sha256:", 0), 0u) << e.what();
  }
  // The same edit with its checksum made again: the checksum matches, the seal doesn't.
  const std::size_t header = 8 + 71 + 32;
  std::string forged = edited;
  forged.replace(8, 71, snapshot_digest(std::string_view(edited).substr(header)));
  EXPECT_EQ(snapshot_checksum(forged), snapshot_digest(std::string_view(forged).substr(header)));
  try {
    unseal_snapshot(app, forged, root("x2"));
    ADD_FAILURE() << "a forged snapshot restored";
  } catch (const snapshot_refused &e) {
    EXPECT_EQ(e.reason, "seal") << e.what();
  }
  EXPECT_EQ(root("x1").childNames().size(), 0u) << "nothing written";
  EXPECT_EQ(root("x2").childNames().size(), 0u) << "nothing written";
}

// ---------------------------------------------------------------------------
// A restore takes nothing from the snapshot its restorer doesn't have
// ---------------------------------------------------------------------------

// A process run by the host with more than any program has: user "admin", no caps, a native of
// its own ("secret"), priority -10, chrooted at `root`; parked on "go" under its root. Its sealed
// snapshot, taken as a host takes one (between steps).
template <typename Sched>
std::string privileged_snapshot(host<Sched> &h, cvc::app &app, const std::string &root,
                                const std::string &script) {
  auto ictx = std::make_shared<intrinsics_context>();
  ictx->sched = &h.sched;
  ictx->tracker = &h.tracker;
  ictx->proc = make_process();
  ictx->uid = "admin";
  apply_chroot(*ictx, h.tree, root);
  environment_ptr env = builtins::make_default_environment();
  register_intrinsics(env, ictx.get());
  builtins::register_fn(env, "secret",
                        [](std::span<const value_t>) { return value_t(std::string("secret")); });
  execute_options opts;
  opts.env = env;
  opts.keep_alive = ictx;
  opts.uid = "admin";
  opts.root_path = root;
  opts.priority = -10;
  const int pid = h.sched.execute(script, opts);
  for (int i = 0; i < 50; ++i) { // until it waits on its channel
    if constexpr (std::is_same_v<Sched, scheduler>) {
      h.sched.step();
    } else {
      h.sched.drain_ingress();
      h.sched.sync_step();
    }
    if (h.info(pid).waiting_on)
      break;
  }
  EXPECT_TRUE(h.info(pid).waiting_on.has_value());
  cvc::state &node = cvc::state::instance(app)("test_snapshot");
  EXPECT_TRUE(h.sched.snapshot(pid, node));
  const std::string bytes = seal_snapshot(app, node);
  cvc::state::instance(app).removeChild("test_snapshot");
  h.sched.kill(pid);
  return bytes;
}

TYPED_TEST(SnapshotVerbs, ARestoreGetsTheRestorersIdentityCapsAndNatives) {
  auto &h = this->h;
  const std::string snap = privileged_snapshot(
      h, this->app_ctx, "doc", "(begin (msg-recv \"go\") (list (self-uid) (secret)))");
  h.ictx.spawn_context = make_spawn_context();
  execute_options limited;
  limited.owner = "doc-owner";
  limited.max_steps = 5000;
  limited.max_time = 30.0;
  limited.max_messages = 7;
  limited.priority = 5;
  const int restorer = h.start("(restore snap)", limited);
  h.env->set("snap", make_bytes(snap));
  h.run_all();
  ASSERT_TRUE(h.result(restorer).has_value()) << h.error(restorer);
  const int moved = static_cast<int>(int_of(*h.result(restorer)));
  const std::optional<process_info> i = h.sched.get_process_info(moved);
  ASSERT_TRUE(i.has_value());
  EXPECT_EQ(i->uid, "u");
  EXPECT_EQ(i->owner, "doc-owner");
  EXPECT_EQ(i->parent_pid, restorer);
  EXPECT_EQ(i->max_messages, 7u);
  EXPECT_DOUBLE_EQ(i->max_time, 30.0);
  // It waits where it waited.
  EXPECT_EQ(i->scope, "doc");
  ASSERT_TRUE(i->waiting_on.has_value());
  EXPECT_NE(i->waiting_on->find("doc.channels.go"), std::string::npos) << *i->waiting_on;
  h.sched.deliver_to_receivers(resolve_channel_key("doc", "go"), value_t(int64_t{1}));
  h.run_all();
  // The native the snapshot's host had is not the restorer's: a NameError.
  EXPECT_FALSE(h.result(moved).has_value());
  EXPECT_NE(h.error(moved).find("secret"), std::string::npos) << h.error(moved);
}

TYPED_TEST(SnapshotVerbs, ARestoreCapsStepsAndPriority) {
  cvc::app app;
  host<TypeParam> h(app, scheduling_policy::priority);
  const std::string snap =
      privileged_snapshot(h, app, "doc", "(begin (msg-recv \"go\") (while #t (sleep 0)))");
  execute_options limited;
  limited.max_steps = 5000;
  limited.priority = 5;
  const int restorer = h.start("(restore snap)", limited);
  h.env->set("snap", make_bytes(snap));
  h.run_all();
  ASSERT_TRUE(h.result(restorer).has_value()) << h.error(restorer);
  const int moved = static_cast<int>(int_of(*h.result(restorer)));
  const process_info i = h.info(moved);
  EXPECT_GE(i.priority, 5); // never better than its restorer's
  h.sched.deliver_to_receivers(resolve_channel_key("doc", "go"), value_t(int64_t{1}));
  h.run_all();
  // Its loop never ends: the restorer's step cap ends it.
  EXPECT_TRUE(is_finished(h.info(moved).status));
  EXPECT_LE(h.info(moved).step_count, 5001u);
}

// A restore runs at its restorer's chroot: a snapshot taken at another, outside it or inside it,
// is refused rather than run where its paths name other nodes.
TYPED_TEST(SnapshotVerbs, ARestoreAtAnotherChrootIsRefused) {
  auto &h = this->h;
  for (const char *root : {"other", "doc.sub"}) {
    const std::string snap =
        privileged_snapshot(h, this->app_ctx, root, "(begin (msg-recv \"go\") 0)");
    const int restorer =
        h.start("(try (restore snap) (catch (PermissionError e) (get-attr e \"reason\")))");
    h.env->set("snap", make_bytes(snap));
    h.run_all();
    ASSERT_TRUE(h.result(restorer).has_value()) << h.error(restorer);
    EXPECT_EQ(text_of(*h.result(restorer)), "scope") << root;
  }
}

// A sandboxed restorer's process may wait only on its own channels: one the snapshot's process
// waited on elsewhere (a '#' key that isn't its own) is refused.
TYPED_TEST(SnapshotVerbs, ASandboxedRestorerWaitsOnlyOnItsOwnChannels) {
  auto &h = this->h;
  const std::string snap =
      privileged_snapshot(h, this->app_ctx, "doc", "(begin (msg-recv \"#someone-elses\") 0)");
  channel_policy sandbox;
  sandbox.sandbox = "file:test";
  h.ictx.channels = &sandbox;
  const int restorer =
      h.start("(try (restore snap) (catch (PermissionError e) (get-attr e \"reason\")))");
  h.env->set("snap", make_bytes(snap));
  h.run_all();
  h.ictx.channels = nullptr;
  ASSERT_TRUE(h.result(restorer).has_value()) << h.error(restorer);
  EXPECT_EQ(text_of(*h.result(restorer)), "channel");
}

// ---------------------------------------------------------------------------
// Two apps: each seals with its own key
// ---------------------------------------------------------------------------

TYPED_TEST(SnapshotVerbs, AnotherAppsSnapshotIsRefusedUntilTheyShareAKey) {
  cvc::app other_app;
  host<TypeParam> other(other_app);
  auto &h = this->h;
  // Taken in this app.
  const value_t snap = h.run("(begin (set c (spawn " + quoted(kBusy) + ")) (snapshot c #t))");
  ASSERT_NE(std::get_if<bytes_value>(&snap.v), nullptr);
  const std::string restore_it =
      "(try (restore snap) (catch (ValueError e) (get-attr e \"reason\")))";
  const int refused_pid = other.start(restore_it);
  other.env->set("snap", snap);
  other.run_all();
  ASSERT_TRUE(other.result(refused_pid).has_value()) << other.error(refused_pid);
  EXPECT_EQ(text_of(*other.result(refused_pid)), "seal");

  // With one key on both, the bytes restore in the other app, and end there as they would here.
  const std::string key(32, 'k');
  set_snapshot_key(this->app_ctx, key);
  set_snapshot_key(other_app, key);
  const value_t shared = h.run("(begin (set c (spawn " + quoted(kBusy) + ")) (snapshot c #t))");
  const int restorer = other.start("(restore snap)");
  other.env->set("snap", shared);
  other.run_all();
  ASSERT_TRUE(other.result(restorer).has_value()) << other.error(restorer);
  const int moved = static_cast<int>(int_of(*other.result(restorer)));
  ASSERT_TRUE(other.result(moved).has_value()) << other.error(moved);
  EXPECT_EQ(int_of(*other.result(moved)), kBusySum);
  EXPECT_THROW(set_snapshot_key(other_app, "short"), std::invalid_argument);
}

} // namespace

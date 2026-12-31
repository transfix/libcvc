/// @file state_exec_function_spawn_test.cpp
/// @brief spawn, spawn-opts, spawn-isolated and spawn-isolated-opts with a function as the source
/// (docs/ARIADNE_SPEC.md "Processes"; function_spawn.h). The child runs (f a...) with copies of
/// the function's code, the scopes it captured and its arguments: it calls its parent's defuns by
/// name, and nothing it holds is its parent's. What a copy can't hold, or what would give an
/// isolated child its parent's authority, is refused before anything starts. A function's child
/// is snapshotted and restored as any other. Each case runs on both schedulers (the sync one of
/// cvc exec and pycvc, the async one of Ariadne), in s-expressions or clew or both.

#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/process_snapshot.h>
#include <cvc/state/state_exec/scheduler.h>
#include <gtest/gtest.h>
#include <optional>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

using namespace cvc::state_exec;

namespace {

// A program host on one app: a scheduler (sync or async) whose programs run chrooted at "doc" as
// user "u", with the intrinsics and the plain spawn context (a child gets the intrinsics too).
template <typename Sched> class fs_host {
public:
  explicit fs_host(cvc::app &app) : tree(cvc::state::instance(app)) {
    sched.set_watch_root(&tree);
    ictx.sched = &sched;
    ictx.tracker = &tracker;
    ictx.proc = make_process();
    ictx.uid = "u";
    apply_chroot(ictx, tree, "doc");
    ictx.spawn_context = make_spawn_context();
  }

  int start(const std::string &script, text_dialect dialect = text_dialect::sexp) {
    env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
    execute_options opts;
    opts.env = env;
    opts.uid = ictx.uid;
    opts.root_path = ictx.root_path;
    opts.dialect = dialect;
    return sched.execute(script, opts);
  }

  void run_all() {
    if constexpr (std::is_same_v<Sched, scheduler>) {
      sched.run(std::uint64_t{1} << 24, 10.0);
    } else {
      for (int i = 0; i < 200000; ++i) {
        sched.drain_ingress();
        if (sched.sync_step() == 0 && !sched.has_pending_control())
          break;
      }
    }
  }

  // The result of `pid` as it prints, or why it has none.
  std::string text(int pid) const {
    const std::optional<value_t> r = sched.get_result(pid);
    if (!r)
      return "<no result: " + sched.get_exit_error(pid).value_or("none") + ">";
    if (const auto *s = std::get_if<std::string>(&r->v))
      return *s;
    return to_string(*r);
  }

  // `script`'s result as it prints, once everything ran.
  std::string run(const std::string &script, text_dialect dialect = text_dialect::sexp) {
    last = start(script, dialect);
    run_all();
    return text(last);
  }

  // The last program's result's `i`th element, a child's pid.
  int pid_at(std::size_t i) const {
    const std::optional<value_t> r = sched.get_result(last);
    const auto *l = r ? std::get_if<list_ptr>(&r->v) : nullptr;
    if (!l || !*l || (*l)->size() <= i)
      return -1;
    const auto *n = std::get_if<int64_t>(&(**l)[i].v);
    return n ? static_cast<int>(*n) : -1;
  }

  std::size_t processes() const { return sched.list_processes().size(); }

  cvc::state &tree;
  Sched sched;
  memory_tracker tracker;
  intrinsics_context ictx;
  environment_ptr env;
  int last = -1;
};

template <typename Sched> class FunctionSpawn : public ::testing::Test {
protected:
  cvc::app app_ctx;
  fs_host<Sched> h{app_ctx};
};

using FsSchedulers = ::testing::Types<scheduler, async_scheduler>;
TYPED_TEST_SUITE(FunctionSpawn, FsSchedulers);

// The white paper's filter (clew-language-overview.tex, Listing 10), with squares an ordinary
// defun that calls another: its stdin and stdout are channels its parent picks.
constexpr const char *kSquaresClew = R"(defun square (x)
  x * x

defun squares ()
  ; a filter: it prints the square of each number it reads
  l <- (read-line)
  while l
    print (square (int l))
    l <- (read-line)

defun through-squares (lines)
  io <- dict "stdio" (dict "stdin" "f.in" "stdout" "f.out")
  spawn-opts io squares
  for l lines
    msg-send "f.in" l
  msg-close "f.in"
  got <- (list)
  for l lines
    m <- msg-recv "f.out"
    got <- append got (int (string.trim m["payload"]))
  got

through-squares (list "2" "3" "4")
)";

constexpr const char *kSquaresSexp = R"((defun square (x) (* x x))
(defun squares ()
  (set l (read-line))
  (while l (begin (print (square (int l))) (set l (read-line)))))
(defun through-squares (lines)
  (set io (dict "stdio" (dict "stdin" "f.in" "stdout" "f.out")))
  (spawn-opts io squares)
  (for l lines (msg-send "f.in" l))
  (msg-close "f.in")
  (set got (list))
  (for l lines
    (begin (set m (msg-recv "f.out"))
           (set got (append got (int (string.trim (get-attr m "payload")))))))
  got)
(through-squares (list "2" "3" "4")))";

TYPED_TEST(FunctionSpawn, AFilterDefunWithStdioBoundClew) {
  EXPECT_EQ(this->h.run(kSquaresClew, text_dialect::clew), "(4 9 16)");
}

TYPED_TEST(FunctionSpawn, AFilterDefunWithStdioBoundSexp) {
  EXPECT_EQ(this->h.run(kSquaresSexp), "(4 9 16)");
}

// The same filter as program text names square, which its child doesn't have (the text form is
// unchanged): only the function form takes the parent's defuns along.
TYPED_TEST(FunctionSpawn, TheTextFormStillLacksTheParentsDefuns) {
  auto &h = this->h;
  h.run("(begin (defun sq (x) (* x x)) (defun f () (sq 7)) (list (spawn f) (spawn \"(sq 7)\")))");
  const int fn_child = h.pid_at(0), text_child = h.pid_at(1);
  EXPECT_EQ(h.text(fn_child), "49");
  EXPECT_NE(h.sched.get_exit_error(text_child).value_or("").find("NameError"), std::string::npos)
      << h.text(text_child);
}

// A closure's captured values are copies taken at the spawn: the parent's later change is unseen
// by the child, and the child's change to its copy is unseen by the parent.
TYPED_TEST(FunctionSpawn, AClosureCapturesCopiesClew) {
  auto &h = this->h;
  const std::string got = h.run(R"(xs <- list 1 2 3
n <- 41
c <- spawn (lambda () (begin (set-nth xs 0 99) (msg-send "done" "ok") (list (+ n 1) xs)))
n <- 0
msg-recv "done"
list c n xs
)",
                                text_dialect::clew);
  const int child = h.pid_at(0);
  EXPECT_EQ(got, "(" + std::to_string(child) + " 0 (1 2 3))");
  EXPECT_EQ(h.text(child), "(42 (99 2 3))");
}

TYPED_TEST(FunctionSpawn, AClosureCapturesAParameter) {
  auto &h = this->h;
  h.run("(begin (defun worker (k) (lambda () (* k 10))) (list (spawn (worker 7) \"w\")))");
  const int child = h.pid_at(0);
  EXPECT_EQ(h.text(child), "70");
  const std::optional<process_info> i = h.sched.get_process_info(child);
  ASSERT_TRUE(i.has_value());
  EXPECT_EQ(i->name, "w");
  EXPECT_EQ(i->parent_pid, h.last);
}

// Arguments: spawn-opts' and spawn-isolated-opts' args, spawn-isolated's fourth, a list of the
// call's arguments, copied with the function. With program text spawn-opts still takes no args.
TYPED_TEST(FunctionSpawn, ArgumentsAreTheCallsArguments) {
  auto &h = this->h;
  h.run(R"((begin (set add (lambda (a b) (+ a b)))
    (list (spawn-opts (dict "args" (list 3 4)) add)
          (spawn-isolated add "i" 0 (list 10 20))
          (spawn-isolated-opts (dict "args" (list (list 1) 2)) (lambda (l n) (append l n))))))");
  EXPECT_EQ(h.text(h.pid_at(0)), "7");
  EXPECT_EQ(h.text(h.pid_at(1)), "30");
  EXPECT_EQ(h.text(h.pid_at(2)), "(1 2)");
  EXPECT_EQ(h.run(R"((try (spawn-opts (dict "args" (list 1)) "1")
                        (catch (ValueError e) "refused")))"),
            "refused");
  EXPECT_EQ(h.run(R"((try (spawn-opts (dict "args" 5) (lambda (x) x))
                        (catch (TypeError e) "refused")))"),
            "refused");
}

// spawn-isolated with a function: the copy, as plain spawn's, and the defuns it calls.
TYPED_TEST(FunctionSpawn, SpawnIsolatedRunsAFunction) {
  auto &h = this->h;
  h.run(R"((begin (defun sq (x) (* x x)) (set k 5)
    (list (spawn-isolated (lambda () (sq k))))))");
  EXPECT_EQ(h.text(h.pid_at(0)), "25");
}

// What a copy can't hold is refused before anything starts, naming where it is: a generator
// (other than a range) for every spawn; for an isolated child, a native function held as a value,
// which would give it its parent's verb. A plain spawn's child gets nil there, as a restored
// process does. A native function is no source.
TYPED_TEST(FunctionSpawn, RefusalsStartNothing) {
  auto &h = this->h;
  const std::size_t before = h.processes();
  const std::string gen = h.run(R"((begin (set g (generator (lambda () (yield 1))))
    (defun f () 1)
    (try (spawn f)
      (catch (RuntimeError e) (list (get-attr e "reason") (get-attr e "message"))))))");
  EXPECT_NE(gen.find("unwritable"), std::string::npos) << gen;
  EXPECT_NE(gen.find("bound to 'g'"), std::string::npos) << gen;
  const std::string native = h.run(R"((begin (set ops (list +)) (defun f () (length ops))
    (try (spawn-isolated f)
      (catch (RuntimeError e) (list (get-attr e "reason") (get-attr e "message"))))))");
  EXPECT_NE(native.find("authority"), std::string::npos) << native;
  EXPECT_NE(native.find("bound to 'ops'"), std::string::npos) << native;
  const std::string in_args =
      h.run(R"((try (spawn-isolated-opts (dict "args" (list print)) (lambda (p) 1))
    (catch (RuntimeError e) (get-attr e "reason"))))");
  EXPECT_EQ(in_args, "authority");
  EXPECT_EQ(h.processes(), before + 3) << "only the three parents ran";
  EXPECT_NE(h.run("(try (spawn print) (catch (RuntimeError e) (get-attr e \"message\")))")
                .find("expected program text or a function, got a native function"),
            std::string::npos);
  // Plain spawn: the native in a list is nil in the copy; the child's own verbs work.
  h.run("(begin (set ops (list +)) (list (spawn (lambda () (list ops (+ 1 2))))))");
  EXPECT_EQ(h.text(h.pid_at(0)), "((nil) 3)");
}

// A function's child is snapshotted, moved and restored as any other: it ends with its result.
TYPED_TEST(FunctionSpawn, SnapshotAndRestoreAFunctionsChild) {
  auto &h = this->h;
  const std::string got = h.run(R"((begin
    (defun bump (n i) (+ n i))
    (set top 300)
    (defun busy () (begin (set n 0) (set i 0)
      (while (< i top) (begin (set i (+ i 1)) (set n (bump n i))))
      (msg-send "sums" (str n)) n))
    (set c (spawn busy))
    (sleep 0)
    (set m (restore (snapshot c #t)))
    (list m (get-attr (msg-recv "sums") "payload") (get-attr (inspect c) "exit_error"))))");
  const int moved = h.pid_at(0);
  EXPECT_EQ(got, "(" + std::to_string(moved) + " \"45150\" \"moved\")");
  EXPECT_EQ(h.text(moved), "45150");
}

// No state of its own outside each app: two apps run a function's child at once, each on its own
// thread, and each gets its own answer; neither tree keeps a scratch node.
TEST(FunctionSpawnApps, TwoAppsAtOnce) {
  std::string got[2];
  std::size_t left[2] = {0, 0};
  std::thread threads[2];
  for (int k = 0; k < 2; ++k)
    threads[k] = std::thread([k, &got, &left] {
      cvc::app app;
      fs_host<scheduler> h(app);
      for (int round = 0; round < 20; ++round)
        got[k] = h.run("(begin (set base " + std::to_string(100 * (k + 1)) +
                       ") (defun f (x) (+ base x)) (spawn-opts (dict \"stdio\" "
                       "(dict \"stdout\" \"o\") \"args\" (list 1)) (lambda (x) (print (f x)))) "
                       "(string.trim (get-attr (msg-recv \"o\") \"payload\")))");
      for (const std::string &name : h.tree.childNames())
        if (name.rfind("__state_exec_snapshot_", 0) == 0)
          ++left[k];
    });
  for (std::thread &t : threads)
    t.join();
  EXPECT_EQ(got[0], "101");
  EXPECT_EQ(got[1], "201");
  EXPECT_EQ(left[0], 0u);
  EXPECT_EQ(left[1], 0u);
}

} // namespace

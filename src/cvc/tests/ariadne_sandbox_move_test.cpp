/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// docs/roadmap/ARIADNE_SHELL_SH17.md SH17f (4.14): a sandboxed application running in the shell's
// process moves to a process of its own without a restart. Against a real ari-sandbox-test,
// through the shell (an AppRuntime whose slot runs sandboxed documents in process until it moves
// one):
//   - a family moved mid-run ends as an unmoved one does (its result and its step count);
//   - scopes and values that forks share stay shared;
//   - parked receivers get their messages, those waiting on their keys included, and one taken
//     here while the snapshot crossed;
//   - a move is refused while a call is in flight, a lock is held, or an object is shared with the
//     shell (a message of its own holds it), and made once it is free; after a second it is given
//     up, saying why;
//   - a failure (the process refuses, or does not answer in 5 s) leaves the family running here;
//   - turning the setting on moves a running application, its on_tick: resident with it, and the
//     shell's (kill pid) for a moved pid reaches it there;
//   - a moved application's members are on its mount's budget there (4.11), as an opened one's are:
//     its resident's heap is measured by that budget's cap, and its steps are charged to it, an
//     idle one's (nothing running as it moved) and an idle nested mount's too, and after its
//     document left group 0 for a group of its own;
//   - a main window look a moved application sets, with a credential its principal holds, is
//     fetched as its principal, as an unmoved one's is (ARIADNE_SHELL_SH18b.md 9.2);
//   - SH17d-5 once moved, its rasters (its resident's and a new program's) are painted there and
//     shown here at the tokens they have in process;
//   - SH17d-7c a stream it holds here refuses a move, naming it; once moved, a stream it opens at
//     its call keeps nothing in state;
//   - SH17d once moved, what it binds is decoded there and what it bound before stays here, and a
//     move starts the binary an open starts (ari-sandbox-media in a shell that plays media);
//   - SH17d a binary from another build, with a fallback, falls back for an open and a move.

#include "temp_path.h"

#include <algorithm>
#include <atomic>
#include <boost/any.hpp>
#include <chrono>
#include <cstdlib>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/media_player.h>
#include <cvc/ariadne/net_host.h>
#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/sandbox_move.h>
#include <cvc/ariadne/sandbox_players.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_readers.h>
#include <cvc/ariadne/sandbox_replica.h>
#include <cvc/ariadne/stream/raster.h>
#include <cvc/ariadne/stream/stream_channel.h>
#include <cvc/ariadne/stream/stream_registry.h>
#include <cvc/ariadne/stream_intrinsics.h>
#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h>
#include <cvc/core/notify.h>
#include <cvc/core/process.h>
#include <cvc/net/credentials.h>
#include <cvc/net/net_policy.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_call.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/snapshot_digest.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace ca = cvc::ariadne;
namespace se = cvc::state_exec;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

fs::path test_binary() {
  fs::path p = cvc::process::self_path().parent_path() / "ari-sandbox-test";
#if defined(_WIN32)
  p += ".exe";
#endif
  return p;
}

bool contains(const std::string &s, const std::string &part) {
  return s.find(part) != std::string::npos;
}

std::string val(cvc::app &app, const std::string &path) {
  cvc::state *n = cvc::state::instance(app).findDescendant(path);
  return n ? n->value() : std::string();
}

std::string posted(cvc::app &app, const std::string &part) {
  for (const cvc::notification_entry &e : cvc::notifications(app))
    if (contains(e.text, part))
      return e.text;
  return std::string();
}

fs::path write_doc(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories((dir / name).parent_path());
  std::ofstream(dir / name, std::ios::binary) << text;
  return dir / name;
}

// A backend that draws nothing; the menu item named in `pick` is picked once.
struct NoteBackend : ca::Backend {
  std::string pick;
  ca::Capabilities capabilities() const override {
    ca::Capabilities c;
    c.windows = true;
    c.menubar = true;
    return c;
  }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return true; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const ca::Size &, float, bool *) override {
    return false;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const ca::Layout &, const char *) override { return false; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  void separator() override {}
  bool button(const char *) override { return false; }
  bool menu_item_action(const char *label) override {
    if (pick != label)
      return false;
    pick.clear();
    return true;
  }
  ca::BoolEdit menu_item_toggle(const char *, bool current) override {
    return {false, false, current};
  }
  ca::BoolEdit checkbox(const char *, bool current) override { return {false, false, current}; }
  ca::IntEdit slider_int(const char *, const char *, int current, int, int) override {
    return {false, false, current};
  }
  ca::DoubleEdit slider_double(const char *, const char *, double current, double, double,
                               const char *) override {
    return {false, false, current};
  }
  ca::IndexEdit combo(const char *, int current, const std::vector<std::string> &) override {
    return {false, false, current};
  }
  ca::StringEdit input_text(const char *, const char *, const std::string &current, bool) override {
    ca::StringEdit e;
    e.value = current;
    return e;
  }
};

const char *const kShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
menubar:
  - menu: File
    items:
      - menu_item: Nothing
        on: (+ 1 1)
root:
  - mounts: apps
    processes: { bind: settings.processes }
)";

// An application with no programs of its own: the tests start them (run_program_in_mount).
const char *const kQuiet = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
root:
  - window: Boxed
    id: main
    children:
      - text: "boxed"
)";

// One with init: and an on_tick: resident, which writes its pid each tick.
const char *const kTicking = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
state: { ticks: 0, inits: 0 }
init: |
  (state-set "inits" (+ (int (state-get "inits")) 1))
on_tick: |
  (begin (state-set "ticks" (+ (int (state-get "ticks")) 1)) (state-set "rpid" (self-pid)))
root:
  - window: Boxed
    id: main
    children:
      - text: "boxed"
)";

// An on_tick: resident with no max_memory of its own, so only its mount's budget has its heap
// measured (a data step each time): each tick it writes its own data steps and max_memory.
const char *const kMeasured = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
state: { ticks: 0 }
on_tick: |
  (begin
    (set i 0)
    (while (< i 600) (set i (+ i 1)))
    (state-set "ticks" (+ (int (state-get "ticks")) 1))
    (set me (inspect (self-pid)))
    (state-set "ds" (get-attr me "data_steps"))
    (state-set "mm" (get-attr me "max_memory")))
root:
  - window: Boxed
    id: main
    children:
      - text: "boxed"
)";

// The shell with a main window look an application may ask to change (ARIADNE_SHELL_SH18b.md),
// its slot granting request.main_window, as shell.ari's does, and one origin.
const char *const kLookShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
main_window:
  bind: settings.main_window
  show: color
menubar:
  - menu: File
    items:
      - menu_item: Nothing
        on: (+ 1 1)
root:
  - mounts: apps
    processes: { bind: settings.processes }
    grants: [request.main_window, {net.origin: ["http://127.0.0.1:9"]}]
)";

// An application that asks for request.main_window and the origin of its pictures; the tests start
// its programs.
const char *const kLooking = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
requires:
  - {name: request.main_window, optional: true}
  - {name: net.origin, origins: ["http://127.0.0.1:9"]}
root:
  - window: Boxed
    id: main
    children:
      - text: "boxed"
)";

// One whose on_tick: resident paints a raster each tick once "go" is set (one painted in the shell
// keeps data under the mount, which refuses a move).
const char *const kPainting = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
state: { ticks: 0 }
on_tick: |
  (begin
    (state-set "ticks" (+ (int (state-get "ticks")) 1))
    (if (= (state-get "go") "1")
      (let ((r (raster-open (dict "id" "board" "w" 32 "h" 16))))
        (raster-fill r (list 0 0 32 16) (list 0 200 0 255))
        (raster-fill r (list 0 0 4 4) (list 9 0 0 255))
        (state-set "painted" (raster-publish r)))))
root:
  - window: Boxed
    id: main
    children:
      - text: "boxed"
)";

constexpr const char *kMove = "Move to its own process";

namespace sx = cvc::ariadne::stream;

// The raster at `token` in `app`'s registry, drawn from a new subscription until `done` holds of
// it: false if it never does.
template <class Shell, class Pred>
bool shown(Shell &s, const std::string &token, Pred done, int ms = 30000) {
  sx::stream_channel *ch = nullptr;
  if (!s.pump_until(
          [&] { return (ch = sx::stream_registry::for_app(s.app).lookup(token)) != nullptr; }, ms))
    return false;
  std::shared_ptr<sx::subscription> sub = ch->subscribe(sx::deliver_mode::ring, 8);
  if (!sub)
    return false;
  sx::raster_canvas c;
  return s.pump_until(
      [&] {
        sx::frame_ptr f;
        while (sub->try_pop(f)) {
          sx::raster_frame_view v;
          if (sx::decode_raster_frame(f->data, f->size, v))
            c.apply(v);
        }
        return c.synced() && done(c.image());
      },
      ms);
}

// How a program the test started ended.
struct Ending {
  bool ended = false;
  std::string how = "unset";
};

// A shell whose apps: slot runs sandboxed documents in its own process (`own` off), until one is
// moved out, or in their own process (`own` on).
struct Shell {
  fs::path dir;
  cvc::app app;
  NoteBackend be;
  std::unique_ptr<ca::AppRuntime> art;
  const std::string sub = "ui.shell.includes.boxed";
  bool host_frames = false; // each frame as a host drives it: the app's groups pumped too
  Shell(const fs::path &d, const std::vector<std::string> &verbs = {},
        const std::vector<std::string> &extra_args = {}, bool host = false)
      : dir(d), host_frames(host) {
    fs::create_directories(dir);
    // The app's pool before anything makes the lock manager (S1-Q1), with no workers: the frames
    // pump its groups, group 0's among them.
    if (host_frames) {
      cvc::pool_options po;
      po.threads = 0;
      app.exec_pool(po);
    }
    art = std::make_unique<ca::AppRuntime>(app, "ui.shell");
    art->set_backend(be);
    ca::SandboxOptions o;
    o.binary = test_binary();
    o.extra_args = extra_args;
    art->runtime().set_sandbox_options(o);
    cvc::state &t = cvc::state::instance(app);
    t("ui.shell.settings.processes.own").value("0");
    t("ariadne.limits.action_max_time").value(30.0);
    t("ariadne.limits.action_max_steps").value(std::string("100000000"));
    std::string joined;
    for (const std::string &v : verbs)
      joined += (joined.empty() ? "" : ",") + v;
    if (!joined.empty())
      t("ui.shell.apps.boxed.verbs").value(joined);
  }
  ~Shell() { art.reset(); }
  ca::Runtime &rt() { return art->runtime(); }
  void load(const char *doc = kShell) { art->load(write_doc(dir, "shell.ari", doc).string()); }
  void frame() {
    rt().render();
    if (!host_frames) {
      art->drain();
      return;
    }
    art->drain_begin();
    app.exec_pump_frame();
    art->drain_end();
  }
  template <class Pred> bool pump_until(Pred pred, int ms = 60000) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    while (std::chrono::steady_clock::now() < end) {
      frame();
      if (pred())
        return true;
      std::this_thread::sleep_for(2ms);
    }
    return pred();
  }
  void pump_for(std::chrono::milliseconds d) {
    const auto end = std::chrono::steady_clock::now() + d;
    while (std::chrono::steady_clock::now() < end) {
      frame();
      std::this_thread::sleep_for(2ms);
    }
  }
  std::string status() { return val(app, "ui.shell.apps.boxed.status"); }
  std::string get(const std::string &key) { return val(app, sub + "." + key); }
  std::shared_ptr<ca::SandboxProcess> process() { return rt().sandbox_process(sub); }
  bool open(const std::string &doc = kQuiet) {
    const fs::path p = write_doc(dir, "apps/boxed.ari", doc);
    cvc::state::instance(app)("ui.shell.apps.boxed.uri").value(p.generic_string());
    return pump_until([&] { return status() == "open"; });
  }
  // Starts `program` in the application, as a host's program; `Ending` says how it ended.
  std::shared_ptr<Ending> start(const std::string &program) {
    auto r = std::make_shared<Ending>();
    if (!rt().run_program_in_mount("boxed", program, [r](const std::string &h) {
          r->ended = true;
          r->how = h;
        }))
      r->how = "not running";
    return r;
  }
  // Runs `program` to its end: "" or how it failed.
  std::string run(const std::string &program, int ms = 30000) {
    const std::shared_ptr<Ending> r = start(program);
    if (!pump_until([&] { return r->ended; }, ms))
      return "timed out";
    return r->how;
  }
  // Picks its menu's Move to its own process.
  void pick_move() {
    be.pick = kMove;
    frame();
  }
  // The shell's own live processes under the application's scope.
  std::size_t shell_processes_in_app() {
    std::size_t n = 0;
    for (const se::process_info &p : app.exec_scheduler().list_processes())
      n += !se::is_finished(p.status) && contains(p.scope, "includes.boxed") ? 1 : 0;
    return n;
  }
  // Starts a process of the shell's own (its document's scope).
  void shell_program(const std::string &program, const std::string &name) {
    ca::LaneProcess p;
    p.program = program;
    p.name = name;
    p.scope = "ui.shell";
    rt().start_process(std::move(p));
  }
};

struct Move : ::testing::Test {
  fs::path dir;
  void SetUp() override {
    dir = cvc_test::own_temp_path(
        "ari_sandbox_move_" +
        std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    fs::remove_all(dir);
    fs::create_directories(dir);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

// 400 frames of work, each a step past an (await): its result and its own step count at its end.
const char *const kCounting =
    "(begin (set acc (list)) (set i 0) "
    "(while (< i 400) (set acc (append acc (* i i))) (set i (+ i 1)) (await #f)) "
    "(state-set \"result\" (json-encode acc)) "
    "(state-set \"steps\" (get-attr (inspect (self-pid)) \"steps\")))";

} // namespace

// A family moved mid-run ends as an unmoved one does: the same result and the same step count,
// and once it moved nothing of it runs in the shell's process.
TEST_F(Move, AFamilyMovedMidRunEndsAsAnUnmovedOneDoes) {
  std::string result, steps;
  {
    Shell s(dir / "unmoved");
    s.load();
    ASSERT_TRUE(s.open()) << s.status();
    EXPECT_EQ(s.run(kCounting), "");
    result = s.get("result");
    steps = s.get("steps");
    ASSERT_FALSE(result.empty());
    ASSERT_FALSE(steps.empty());
  }
  Shell s(dir / "moved");
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  EXPECT_FALSE(s.process()) << "it runs in the shell's process until it moves";
  const std::shared_ptr<Ending> r = s.start(kCounting);
  s.pump_for(50ms);
  ASSERT_FALSE(r->ended);
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr || r->ended; }, 30000));
  ASSERT_TRUE(s.process()) << "moved";
  EXPECT_FALSE(r->ended) << "moved mid-run";
  EXPECT_EQ(s.shell_processes_in_app(), 0u) << "nothing of it runs in the shell's process";
  ASSERT_TRUE(s.pump_until([&] { return r->ended; }, 60000));
  EXPECT_EQ(r->how, "");
  EXPECT_TRUE(s.pump_until([&] { return !s.get("steps").empty(); }));
  EXPECT_EQ(s.get("result"), result);
  EXPECT_EQ(s.get("steps"), steps);
  EXPECT_EQ(posted(s.app, "was not moved"), "");
}

// FM-2 through the shell: a forked child and its parent, moved while both wait, still share the
// list and the closure-captured scope they shared.
TEST_F(Move, ScopesThatForksShareStayShared) {
  Shell s(dir);
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  const std::shared_ptr<Ending> r = s.start(
      "(begin (set shared (list 0)) "
      "(set box (let ((cell (list 0))) (lambda (v) (if (< v 0) (car cell) (set-nth cell 0 v))))) "
      "(set child (fork)) "
      "(if (= child 0) "
      "  (begin (msg-recv \"go.c\") (set-nth shared 0 1) (box 7) (msg-send \"go.p\" \"1\")) "
      "  (begin (msg-recv \"go.p\") "
      "    (state-set \"seen\" (json-encode (list (car shared) (box -1)))))))");
  s.pump_for(100ms);
  ASSERT_FALSE(r->ended) << r->how;
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  EXPECT_EQ(s.shell_processes_in_app(), 0u);
  EXPECT_EQ(s.run("(msg-send \"go.c\" \"1\")"), "");
  ASSERT_TRUE(s.pump_until([&] { return r->ended; }, 30000));
  EXPECT_EQ(r->how, "");
  EXPECT_TRUE(s.pump_until([&] { return !s.get("seen").empty(); }));
  EXPECT_EQ(s.get("seen"), "[1,7]")
      << "the child's changes reach the parent through what they share";
}

// FM-3 through the shell: a receiver parked when it moved gets, in order, the messages that waited
// on its keys (sent in the shell before the move) and those sent there after it. (msg-send delivers
// an envelope: {status, path, content_type, payload}.)
TEST_F(Move, ParkedReceiversGetTheirMessages) {
  Shell s(dir);
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  const std::shared_ptr<Ending> r =
      s.start("(begin (msg-recv \"gate\") (set take (lambda () (get-attr (msg-recv \"box\") "
              "\"payload\"))) (set got (list (take) (take) (take))) "
              "(state-set \"got\" (json-encode got)))");
  EXPECT_EQ(s.run("(begin (msg-send \"box\" \"a\") (msg-send \"box\" \"b\"))"), "");
  ASSERT_FALSE(r->ended) << r->how;
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  EXPECT_EQ(s.run("(begin (msg-send \"box\" \"c\") (msg-send \"gate\" \"1\"))"), "");
  ASSERT_TRUE(s.pump_until([&] { return r->ended; }, 30000));
  EXPECT_EQ(r->how, "");
  EXPECT_TRUE(s.pump_until([&] { return !s.get("got").empty(); }));
  EXPECT_EQ(s.get("got"), "[\"a\",\"b\",\"c\"]");
}

// A message the shell posts to a receiver here while its snapshot crosses (a frozen receiver still
// takes one) is not lost: that try is void, the receiver runs here with it, and the next try moves
// what is left.
TEST_F(Move, AMessageTakenWhileItCrossesIsNotLost) {
  Shell s(dir, {}, {"--test-slow-adopt", "400"});
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  const std::shared_ptr<Ending> r =
      s.start("(begin (set got (msg-recv \"box\")) (state-set \"got\" (json-encode got)))");
  int pid = -1;
  ASSERT_TRUE(s.pump_until(
      [&] {
        for (const se::process_info &p : s.app.exec_scheduler().list_processes())
          if (contains(p.scope, "includes.boxed") && p.waiting_on && contains(*p.waiting_on, "box"))
            pid = p.pid;
        return pid >= 0;
      },
      10000))
      << r->how;
  s.pick_move();
  // Frozen from one frame to the next only while its snapshot crosses: a try that is refused thaws
  // it in the same frame.
  ASSERT_TRUE(s.pump_until([&] { return s.app.exec_scheduler().is_frozen(pid); }, 30000))
      << posted(s.app, "was not moved");
  s.app.exec_scheduler().post_message(s.sub + ".channels.box", se::value_t(std::string("x")));
  ASSERT_TRUE(s.pump_until([&] { return r->ended; }, 30000)) << "its message was lost";
  EXPECT_EQ(r->how, "");
  EXPECT_TRUE(s.pump_until([&] { return !s.get("got").empty(); }));
  EXPECT_EQ(s.get("got"), "\"x\"");
  EXPECT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  EXPECT_EQ(posted(s.app, "was not moved"), "");
}

// Refused while an async call is in flight (it cannot resume elsewhere), tried again each frame,
// and made once the call has ended.
TEST_F(Move, RefusedWhileACallIsInFlightThenMadeOnceItEnds) {
  Shell s(dir, {"slow-wait"});
  auto started = std::make_shared<std::atomic<bool>>(false);
  auto release = std::make_shared<std::atomic<bool>>(false);
  s.art->register_async_function(
      "slow-wait", [started, release](std::span<const se::value_t>) -> se::async_kernel {
        return [started, release](se::async_call &) -> se::value_t {
          started->store(true);
          const auto end = std::chrono::steady_clock::now() + 20s;
          while (!release->load() && std::chrono::steady_clock::now() < end)
            std::this_thread::sleep_for(2ms);
          return se::value_t(std::int64_t{1});
        };
      });
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  const std::shared_ptr<Ending> r =
      s.start("(begin (slow-wait) (state-set \"after\" 1) (while t (await #f)))");
  ASSERT_TRUE(s.pump_until([&] { return started->load() || r->ended; }, 10000)) << r->how;
  ASSERT_FALSE(r->ended) << r->how;
  s.pick_move();
  s.pump_for(400ms);
  EXPECT_FALSE(s.process()) << "not while its call is in flight";
  release->store(true);
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  EXPECT_EQ(s.get("after"), "1") << "its call ended here before it moved";
  EXPECT_EQ(s.shell_processes_in_app(), 0u);
  EXPECT_EQ(posted(s.app, "was not moved"), "");
}

// Refused while a lock is held, and made once it is let go.
TEST_F(Move, RefusedWhileALockIsHeldThenMadeOnceItIsLetGo) {
  Shell s(dir);
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  const std::shared_ptr<Ending> r =
      s.start("(begin (with-lock \"l\" (begin (state-set \"holding\" 1) (sleep 0.6))) "
              "(state-set \"released\" 1) (while t (await #f)))");
  ASSERT_TRUE(s.pump_until([&] { return s.get("holding") == "1" || r->ended; }, 10000)) << r->how;
  ASSERT_FALSE(r->ended) << r->how;
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  EXPECT_EQ(s.get("released"), "1") << "it moved only once the lock was let go";
  EXPECT_EQ(s.shell_processes_in_app(), 0u);
}

// Refused while it holds an object that a message of the shell's holds too (a list the shell
// posted both to its channel and to one of its own, where it waits), and made once the shell's
// program has taken that message; the list arrives intact.
TEST_F(Move, RefusedWhileAnObjectIsSharedWithTheShellThenMadeOnceItIsNot) {
  Shell s(dir);
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  const std::shared_ptr<Ending> r = s.start("(begin (set got (msg-recv \"box\")) "
                                            "(msg-recv \"more\") (state-set \"got\" "
                                            "(json-encode got)))");
  {
    const se::value_t shared = se::make_list(
        {se::value_t(std::int64_t{1}), se::value_t(std::int64_t{2}), se::value_t(std::int64_t{3})});
    s.app.exec_scheduler().post_message(s.sub + ".channels.box", shared);
    s.app.exec_scheduler().post_message("ui.shell.channels.keep", shared);
  }
  s.pump_for(100ms);
  ASSERT_FALSE(r->ended) << r->how;
  s.pick_move();
  s.pump_for(400ms);
  EXPECT_FALSE(s.process()) << "not while a message of the shell's holds what it holds";
  s.shell_program("(begin (msg-recv \"keep\") (state-set \"dropped\" 1))", "taker");
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  EXPECT_EQ(val(s.app, "ui.shell.dropped"), "1");
  EXPECT_EQ(s.run("(msg-send \"more\" \"1\")"), "");
  ASSERT_TRUE(s.pump_until([&] { return r->ended; }, 30000));
  EXPECT_EQ(r->how, "");
  EXPECT_TRUE(s.pump_until([&] { return !s.get("got").empty(); }));
  EXPECT_EQ(s.get("got"), "[1,2,3]");
}

// Still not eligible after a second: given up, saying why, and its family runs on here to its end.
TEST_F(Move, GivenUpAfterASecondWithTheReason) {
  Shell s(dir);
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  const std::shared_ptr<Ending> r =
      s.start("(begin (with-lock \"l\" (begin (state-set \"holding\" 1) (sleep 2.5))) "
              "(state-set \"released\" 1))");
  ASSERT_TRUE(s.pump_until([&] { return s.get("holding") == "1" || r->ended; }, 10000)) << r->how;
  const auto picked = std::chrono::steady_clock::now();
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return !posted(s.app, "was not moved").empty(); }, 10000));
  const double after =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - picked).count();
  EXPECT_GE(after, ca::kMoveTrySeconds * 0.9);
  const std::string notice = posted(s.app, "was not moved");
  EXPECT_TRUE(contains(notice, "lock")) << notice;
  EXPECT_FALSE(s.process());
  ASSERT_TRUE(s.pump_until([&] { return r->ended; }, 30000));
  EXPECT_EQ(r->how, "") << "its family ran on here";
  EXPECT_EQ(s.get("released"), "1");
}

// Its process refuses the family: the process goes, and the family runs on here as it was.
TEST_F(Move, AFailureLeavesTheInProcessFamilyRunning) {
  Shell s(dir, {}, {"--test-refuse-adopt"});
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  const std::shared_ptr<Ending> r = s.start(kCounting);
  s.pump_for(50ms);
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return !posted(s.app, "was not moved").empty(); }, 30000));
  EXPECT_TRUE(contains(posted(s.app, "was not moved"), "the test's hook refuses it"))
      << posted(s.app, "was not moved");
  EXPECT_FALSE(s.process());
  EXPECT_FALSE(r->ended) << "it was frozen, not stopped";
  ASSERT_TRUE(s.pump_until([&] { return r->ended; }, 60000));
  EXPECT_EQ(r->how, "");
  EXPECT_TRUE(s.pump_until([&] { return !s.get("steps").empty(); }));
  EXPECT_FALSE(s.get("result").empty());
}

// A byte of the snapshot changed on its way (the process's hook flips one as it comes): the
// checksum the process computes over what came is not the shell's, so it restores nothing and
// refuses the move, saying both; the shell thaws its copies and the family runs on here.
TEST_F(Move, AChecksumMismatchRefusesItAndTheFamilyRunsOnHere) {
  Shell s(dir, {}, {"--test-corrupt-adopt"});
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  const std::shared_ptr<Ending> r = s.start(kCounting);
  s.pump_for(50ms);
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return !posted(s.app, "was not moved").empty(); }, 30000));
  const std::string why = posted(s.app, "was not moved");
  EXPECT_TRUE(contains(why, "its process refused it: checksum mismatch: sent sha256:")) << why;
  EXPECT_TRUE(contains(why, ", got sha256:")) << why;
  EXPECT_FALSE(s.process());
  EXPECT_FALSE(r->ended) << "it was frozen, not stopped";
  ASSERT_TRUE(s.pump_until([&] { return r->ended; }, 60000));
  EXPECT_EQ(r->how, "");
  EXPECT_FALSE(s.get("result").empty());
}

// Its process never answers: after 5 s the shell rolls back, and the family runs on here.
TEST_F(Move, NoAnswerIn5sRollsItBack) {
  Shell s(dir, {}, {"--test-ignore-adopt"});
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  const std::shared_ptr<Ending> r =
      s.start("(begin (set i 0) (while (< i 100000) (state-set \"i\" i) (set i (+ i 1)) "
              "(await #f)))");
  s.pump_for(50ms);
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return !posted(s.app, "was not moved").empty(); }, 30000));
  EXPECT_TRUE(contains(posted(s.app, "was not moved"), "did not answer in 5 s"))
      << posted(s.app, "was not moved");
  EXPECT_FALSE(s.process());
  const int before = std::atoi(s.get("i").c_str());
  ASSERT_TRUE(s.pump_until([&] { return std::atoi(s.get("i").c_str()) > before + 5; }, 10000))
      << "its family runs on here";
  EXPECT_FALSE(r->ended);
}

// SH17 turned on while it runs here: it moves, its on_tick: resident with it (the same pid, so
// not started again) and its init: not run again; then the shell's (kill pid) for that pid stops
// it there, where it is restarted with a pid of its process's own. Its badge, empty here, stays
// empty there where the OS confines that process (4.7, SH17e; the fixture starts ari-sandbox-test,
// confined as ari-sandbox is) and says "not isolated" elsewhere.
TEST_F(Move, TurningTheSettingOnMovesARunningApplication) {
  Shell s(dir);
  s.load();
  ASSERT_TRUE(s.open(kTicking)) << s.status();
  ASSERT_TRUE(s.pump_until([&] { return std::atoi(s.get("ticks").c_str()) > 3; }));
  const std::string rpid = s.get("rpid");
  ASSERT_FALSE(rpid.empty());
  EXPECT_FALSE(s.process());
  EXPECT_EQ(val(s.app, "ui.shell.apps.boxed.badge"), "");
  cvc::state::instance(s.app)("ui.shell.settings.processes.own").value("1");
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  EXPECT_EQ(s.shell_processes_in_app(), 0u);
  EXPECT_EQ(s.process()->confined(), ca::sandbox_processes_confined());
  EXPECT_EQ(val(s.app, "ui.shell.apps.boxed.badge"),
            ca::sandbox_processes_confined() ? "" : "not isolated");
  const int ticks = std::atoi(s.get("ticks").c_str());
  ASSERT_TRUE(s.pump_until([&] { return std::atoi(s.get("ticks").c_str()) > ticks + 3; }))
      << "its resident ticks there";
  EXPECT_EQ(s.get("rpid"), rpid) << "the same resident, its pid kept";
  EXPECT_EQ(s.get("inits"), "1") << "its init: did not run again";
  // The shell's own (kill) of the moved pid reaches its process.
  s.shell_program("(state-set \"killed\" (kill " + rpid + "))", "killer");
  ASSERT_TRUE(s.pump_until([&] { return !val(s.app, "ui.shell.killed").empty(); }));
  EXPECT_NE(val(s.app, "ui.shell.killed"), "0");
  ASSERT_TRUE(s.pump_until([&] { return s.get("rpid") != rpid; }, 30000));
  EXPECT_EQ(std::atoll(s.get("rpid").c_str()) >> ca::kSandboxPidShift, s.process()->slot())
      << "restarted there, with a pid from its own range";
}

namespace {
// The steps the budget of the mount at `scope` was charged in the last frame, as measure_mounts and
// the Budgets window read them.
std::uint64_t charged(Shell &s, const std::string &scope) {
  for (const ca::Runtime::MountState &m : s.rt().mounts())
    if (m.scope == scope)
      return m.steps;
  return 0;
}
std::uint64_t charged(Shell &s) { return charged(s, s.sub); }

// kMeasured's resident is on its mount's budget where it runs (4.11): with no max_memory of its
// own, its heap is measured by that budget's cap (its data steps go on), and its steps are charged
// to it and read back here.
void expect_on_its_budget(Shell &s, const std::string &where) {
  SCOPED_TRACE(where);
  const auto ticks = [&] { return std::atoi(s.get("ticks").c_str()); };
  const auto data_steps = [&] { return std::atoll(s.get("ds").c_str()); };
  const int t = ticks();
  ASSERT_TRUE(s.pump_until([&] { return ticks() > t + 3; })) << "its resident ticks";
  EXPECT_EQ(s.get("mm"), "0") << "no cap of its own: only its budget's measures it";
  const long long ds = data_steps();
  EXPECT_TRUE(s.pump_until([&] { return data_steps() > ds; }, 30000))
      << "its heap is measured: its data steps stay at " << ds;
  EXPECT_TRUE(s.pump_until([&] { return charged(s) > 0; }, 30000))
      << "its steps are charged to its mount's budget";
}
} // namespace

// Moved, its members are on its mount's budget there, as they were in the shell's process and as
// an application opened there is (the control below): the budget goes before the adopt, so each
// is restored on its mount's account, and the shell's scheduler lets that account go, so no frame
// here resets what its process reports into it. Before, the budget went only once the move
// finished: nothing restored was on it, and its resident's data steps stayed flat.
TEST_F(Move, AMovedApplicationIsOnItsMountsBudget) {
  Shell s(dir);
  s.load();
  ASSERT_TRUE(s.open(kMeasured)) << s.status();
  expect_on_its_budget(s, "in the shell's process");
  cvc::state::instance(s.app)("ui.shell.settings.processes.own").value("1");
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  expect_on_its_budget(s, "moved to its own process");
}

// The control: the same application opened straight in its own process is on its budget there.
TEST_F(Move, AnApplicationOpenedInItsOwnProcessIsOnItsMountsBudget) {
  Shell s(dir);
  s.load();
  cvc::state::instance(s.app)("ui.shell.settings.processes.own").value("1");
  ASSERT_TRUE(s.open(kMeasured)) << s.status();
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000));
  expect_on_its_budget(s, "opened in its own process");
}

// One with nothing running as it moves (no resident; a program of it ran here and ended) is on its
// budget there too: its account, noted here by that program, goes from the shell's scheduler
// though no program of it held it as it moved, so no frame here resets what its process reports.
TEST_F(Move, AnIdleApplicationMovedIsOnItsMountsBudget) {
  Shell s(dir);
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  EXPECT_EQ(s.run("(begin (set i 0) (while (< i 1000) (set i (+ i 1))) i)"), "")
      << "a program of it ran here, on its budget";
  for (const cvc::state_exec::process_info &p : s.app.exec_scheduler().list_processes())
    EXPECT_TRUE(cvc::state_exec::is_finished(p.status))
        << "pid " << p.pid << " (" << p.scope << ") runs as it moves";
  cvc::state::instance(s.app)("ui.shell.settings.processes.own").value("1");
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  const std::shared_ptr<Ending> busy = s.start("(begin (set i 0) (while t (set i (+ i 1))))");
  EXPECT_TRUE(s.pump_until([&] { return charged(s) > 0; }, 30000))
      << "its steps there are charged to its mount's budget (" << busy->how << ")";
}

// So is a nested mount of it (its own mounts: entry) with nothing running as it moves: a program of
// it ran here and ended, so its own account is noted here, and it goes with the application's.
TEST_F(Move, AnIdleNestedMountMovedIsOnItsOwnBudget) {
  const fs::path inner =
      write_doc(dir, "apps/inner.ari", R"(meta: { name: Inner, min_libcvc: "0.0.0" }
root:
  - text: inner
)");
  const std::string outer = std::string(R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
init: |
  (state-set "inner.x.uri" ")") +
                            inner.generic_string() +
                            R"(")
root:
  - mounts: inner
)";
  Shell s(dir);
  s.load();
  ASSERT_TRUE(s.open(outer)) << s.status();
  const std::string nested = s.sub + ".includes.x";
  const auto mounted = [&] {
    for (const ca::Runtime::MountState &m : s.rt().mounts())
      if (m.scope == nested)
        return true;
    return false;
  };
  ASSERT_TRUE(s.pump_until(mounted, 30000)) << "its nested mount never opened";
  const auto in_nested = [&](const std::string &program) { // as Shell::start, in its mount `x`
    auto r = std::make_shared<Ending>();
    if (!s.rt().run_program_in_mount("x", program, [r](const std::string &h) {
          r->ended = true;
          r->how = h;
        }))
      r->how = "not running";
    return r;
  };
  const std::shared_ptr<Ending> ran =
      in_nested("(begin (set i 0) (while (< i 1000) (set i (+ i 1))) i)");
  ASSERT_TRUE(s.pump_until([&] { return ran->ended; }, 30000)) << ran->how;
  EXPECT_EQ(ran->how, "") << "a program of the nested mount ran here, on its budget";
  cvc::state::instance(s.app)("ui.shell.settings.processes.own").value("1");
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  const std::shared_ptr<Ending> busy = in_nested("(begin (set i 0) (while t (set i (+ i 1))))");
  EXPECT_TRUE(s.pump_until([&] { return charged(s, nested) > 0; }, 30000))
      << "its steps there are charged to the nested mount's budget (" << busy->how << ")";
}

// SH17f a document that leaves group 0 for a group of its own (ariadne.exec.isolate_documents, its
// placement decided again after a late registration) takes its mounts' accounts out of group 0,
// whose frames go on while another program lives there: each would reset them, so an application's
// budget read 0 in the document's new group, and again once the application moved to its own
// process.
TEST_F(Move, AfterItsDocumentLeavesGroup0AnApplicationIsOnItsMountsBudget) {
  Shell s(dir, {}, {}, /*host=*/true);
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  EXPECT_EQ(s.run("(begin (set i 0) (while (< i 1000) (set i (+ i 1))) i)"), "")
      << "a program of it ran in group 0, on its budget";
  ASSERT_EQ(s.rt().current_group(), nullptr) << "the shell runs in group 0";
  cvc::state::instance(s.app)("ariadne.exec.isolate_documents").value(std::string("true"));
  s.art->register_verb("sh17f-late", [] {});
  EXPECT_EQ(s.run("(+ 1 1)"), "") << "placed again as it is submitted, with nothing running";
  ASSERT_NE(s.rt().current_group(), nullptr) << s.rt().isolation_reason();
  // Another program in group 0 (the loop exec_pool_test runs there): the app's frames pump group 0
  // only while one lives there.
  cvc::state_exec::async_scheduler &group0 = s.app.exec_scheduler();
  const int holder = group0.execute(std::string("(while #t nil)"));
  const auto lives = [&](int pid) {
    for (const cvc::state_exec::process_info &p : group0.list_processes())
      if (p.pid == pid)
        return !cvc::state_exec::is_finished(p.status);
    return false;
  };
  s.frame();
  ASSERT_TRUE(lives(holder)) << "the program in group 0 ended: "
                             << group0.get_exit_error(holder).value_or("");
  const std::shared_ptr<Ending> busy = s.start("(begin (set i 0) (while t (set i (+ i 1))))");
  EXPECT_TRUE(s.pump_until([&] { return charged(s) > 0; }, 30000))
      << "in the document's own group (" << busy->how << ")";
  cvc::state::instance(s.app)("ui.shell.settings.processes.own").value("1");
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  EXPECT_TRUE(s.pump_until([&] { return charged(s) > 0; }, 30000))
      << "moved to its own process (" << busy->how << ")";
  EXPECT_TRUE(lives(holder)) << "group 0's frames went on throughout";
  group0.kill(holder);
  group0.reap(holder);
}

// SH17d-5 an application moved out paints its rasters there, as one started in its own process
// does: its on_tick: resident (restored there) and a program started after the move bind the
// raster verbs themselves, and the shell shows each at the token it has in process, holding
// nothing of them in its copy of the application.
TEST_F(Move, AMovedApplicationsRastersArePaintedThereAndShownHere) {
  Shell s(dir);
  ca::register_stream_intrinsics(s.app);
  s.load();
  ASSERT_TRUE(s.open(kPainting)) << s.status();
  ASSERT_TRUE(s.pump_until([&] { return std::atoi(s.get("ticks").c_str()) > 3; }));
  EXPECT_FALSE(s.process());
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  EXPECT_EQ(s.shell_processes_in_app(), 0u);

  // Its resident, moved, paints once told to.
  EXPECT_EQ(s.run("(state-set \"go\" \"1\")"), "");
  ASSERT_TRUE(s.pump_until([&] { return std::atoi(s.get("painted").c_str()) > 0; }))
      << "its resident paints there (raster-open is bound there)";
  const std::string board = s.sub + ".streams.board";
  EXPECT_TRUE(shown(s, board, [](const cvc::image &im) {
    return im.width() == 32 && im.data()[(8 * 32 + 8) * 4 + 1] == 200 && im.data()[0] == 9;
  })) << "the resident's raster, shown here";

  // A program started now paints one too.
  EXPECT_EQ(s.run("(let ((r (raster-open (dict \"id\" \"note\" \"w\" 8 \"h\" 8))))"
                  " (raster-fill r (list 0 0 8 8) (list 0 0 255 255)) (raster-publish r))"),
            "");
  EXPECT_TRUE(shown(s, s.sub + ".streams.note",
                    [](const cvc::image &im) { return im.width() == 8 && im.data()[2] == 255; }));

  const std::vector<std::string> kids = cvc::state::instance(s.app)(s.sub).childNames();
  EXPECT_EQ(std::count(kids.begin(), kids.end(), "streams"), 0) << "nothing of them in state";
  const ca::SandboxReplica *r = s.rt().sandbox_replica(s.sub);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;
}

// SH17d-7c a stream it holds here refuses a move, naming it: its producer is here and its
// descriptor in its state. Closed, and its descriptor deleted (a closed stream's stats are data,
// which a move does not carry, 5.6), it moves; there, a stream it opens at its call is the shell's
// and keeps nothing in state, and the replica refuses nothing.
TEST_F(Move, AStreamItHoldsRefusesAMoveAndOnceMovedItsStreamsKeepNothingInState) {
  Shell s(dir, {"stream-open", "stream-close"});
  ca::register_stream_intrinsics(s.app);
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  const std::string cam = s.sub + ".streams.cam";
  EXPECT_EQ(s.run("(stream-open (dict \"id\" \"cam\" \"w\" 16 \"h\" 16))"), "");
  EXPECT_EQ(val(s.app, cam), "live");
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return !posted(s.app, "was not moved").empty(); }, 10000));
  const std::string notice = posted(s.app, "was not moved");
  EXPECT_TRUE(contains(notice, "it has 1 stream open (" + cam + "), which a move does not carry"))
      << notice;
  EXPECT_FALSE(s.process());
  EXPECT_EQ(s.run("(begin (stream-close \"" + cam + "\") (state-delete \"streams\"))"), "");
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  const std::string moved = s.sub + ".streams.moved";
  EXPECT_EQ(s.run("(stream-open (dict \"id\" \"moved\" \"w\" 16 \"h\" 16))"), "");
  EXPECT_TRUE(s.pump_until([&] { return sx::stream_registry::for_app(s.app).lookup(moved); }));
  const std::vector<std::string> kids = cvc::state::instance(s.app)(s.sub).childNames();
  EXPECT_EQ(std::count(kids.begin(), kids.end(), "streams"), 0) << "nothing of it in state";
  const ca::SandboxReplica *r = s.rt().sandbox_replica(s.sub);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;
}

// The writer's Point (DI's tests'), with its constructor and a method naming the class it ran in.
const char *const kPoint =
    "(defclass Point (init (self x y) (set-attr self \"x\" x) (set-attr self \"y\" y) self) "
    "(describe (self) (list \"global\" (get-attr self \"x\")))) ";

// Object instances (DI-1..DI-7) across a move: one in the family's heap keeps its class and its
// methods there, and one state-data-set stores there is rebuilt by state-data-get with the class
// its name means where it is called, in a frame the move restored. The same as an unmoved run.
TEST_F(Move, AnObjectInstanceKeepsItsClassAndIsRebuiltWithTheReadersThere) {
  const std::string program =
      std::string("(begin ") + kPoint +
      "(set p (Point 5 6)) "
      "(defun local-read () (begin (defclass Point (describe (self) (list \"local\" "
      "(get-attr self \"x\")))) (msg-recv \"go\") (state-data-set \"kept\" p) "
      "(send (state-data-get \"kept\") \"describe\"))) "
      "(set seen (list (local-read) (send p \"describe\") "
      "(send (state-data-get \"kept\") \"describe\") "
      "(isinstance (state-data-get \"kept\") Point))) "
      "(state-set \"seen\" (json-encode seen)))";
  const std::string expected = R"([["local",5],["global",5],["global",5],true])";
  for (const bool moved : {false, true}) {
    SCOPED_TRACE(moved ? "moved" : "unmoved");
    Shell s(dir / (moved ? "moved" : "unmoved"));
    s.load();
    ASSERT_TRUE(s.open()) << s.status();
    const std::shared_ptr<Ending> r = s.start(program);
    s.pump_for(100ms);
    ASSERT_FALSE(r->ended) << r->how;
    if (moved) {
      s.pick_move();
      ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
          << posted(s.app, "was not moved");
      EXPECT_EQ(s.shell_processes_in_app(), 0u);
    }
    EXPECT_EQ(s.run("(msg-send \"go\" \"1\")"), "");
    ASSERT_TRUE(s.pump_until([&] { return r->ended; }, 30000));
    EXPECT_EQ(r->how, "");
    EXPECT_TRUE(s.pump_until([&] { return !s.get("seen").empty(); }));
    EXPECT_EQ(s.get("seen"), expected);
  }
}

// What an application stored on a node's data channel (state-data-set's: here an object
// instance) does not cross with its state, which the replica carries as values: the move is
// given up with the node's path, and the family runs on here with it. Once it is deleted the
// application moves.
TEST_F(Move, DataItStoredHoldsTheMoveUntilItIsDeleted) {
  Shell s(dir);
  s.load();
  ASSERT_TRUE(s.open()) << s.status();
  const std::shared_ptr<Ending> r =
      s.start(std::string("(begin ") + kPoint +
              "(state-data-set \"kept\" (Point 7 8)) (state-set \"stored\" 1) (msg-recv \"go\") "
              "(state-set \"x\" (json-encode (get-attr (state-data-get \"kept\") \"x\"))) "
              "(state-delete \"kept\") (msg-recv \"go\") (state-set \"done\" 1))");
  ASSERT_TRUE(s.pump_until([&] { return s.get("stored") == "1" || r->ended; }, 10000)) << r->how;
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return !posted(s.app, "was not moved").empty(); }, 10000));
  const std::string notice = posted(s.app, "was not moved");
  EXPECT_TRUE(contains(notice, "data at " + s.sub + ".kept")) << notice;
  EXPECT_FALSE(s.process());
  EXPECT_EQ(s.run("(msg-send \"go\" \"1\")"), "");
  ASSERT_TRUE(s.pump_until([&] { return s.get("x") == "7" || r->ended; }, 10000)) << r->how;
  EXPECT_FALSE(r->ended) << r->how;
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  EXPECT_EQ(s.shell_processes_in_app(), 0u);
  EXPECT_EQ(s.run("(msg-send \"go\" \"1\")"), "");
  ASSERT_TRUE(s.pump_until([&] { return r->ended; }, 30000));
  EXPECT_EQ(r->how, "");
  EXPECT_TRUE(s.pump_until([&] { return s.get("done") == "1"; }));
}

// ARIADNE_SHELL_SH18b.md 9.2 across a move: a program of an application moved to its own process
// asks for a main window look whose picture names a credential its principal holds. Only a local
// application has a network policy or store of its own, and only a sandboxed one moves, so a moved
// one's credential is in the shell's store under its own principal (file:<its directory>), for an
// origin its slot granted it; the shell's own principal holds none there. The request comes to the
// shell as a call at its scope (SH17.md 4.5), where the shell recorded its principal when it
// mounted it, so the look keeps the same image.fetched_as as an unmoved run's, and the shell
// fetches the picture as that principal (MainWindowPrincipal's tests fetch one), not as its own.
TEST_F(Move, ALookItAsksForOnceMovedIsFetchedAsItsOwnPrincipal) {
  const cvc::net::Origin site = *cvc::net::parse_origin("http://127.0.0.1:9");
  const fs::path policy = dir / "shell.policy";
  std::ofstream(policy) << "allow " << site.str() << "\ncredential txwtf " << site.str() << "\n";
  // Its source and credential only: the look stays a colour, so nothing is fetched here.
  const std::string look =
      "(dict \"image.src\" \"" + site.str() + "/private.png\" \"image.auth\" \"txwtf\")";
  const std::string at = "ui.shell.settings.main_window.image.";
  for (const bool moved : {false, true}) {
    SCOPED_TRACE(moved ? "moved" : "unmoved");
    Shell s(dir / (moved ? "moved" : "unmoved"));
    ca::NetHostConfig net;
    net.enabled = true;
    net.policy_files = {policy.string()};
    ASSERT_EQ(s.art->enable_net(net), "");
    s.load(kLookShell);
    ASSERT_TRUE(s.open(kLooking)) << s.status() << ": " << val(s.app, "ui.shell.apps.boxed.error");
    cvc::state &t = cvc::state::instance(s.app);
    t("ui.shell.settings.main_window.change").value(std::string("always"));
    const ca::ScopePrincipal who = ca::scope_principal(s.app, s.sub);
    ASSERT_FALSE(who.local()) << "sandboxed";
    ASSERT_EQ(who.net_origins, std::vector<std::string>{site.str()}) << "the origin it was granted";
    // Its sign-in to the site, as its principal's.
    const std::optional<ca::NetAccess> own = ca::net_host_access(s.app, s.sub);
    ASSERT_TRUE(own && own->credentials);
    std::string error;
    ASSERT_TRUE(own->credentials->capture("txwtf", site, "boxeds-own-token-0123456789", &error))
        << error;
    const std::optional<ca::NetAccess> shells = ca::net_host_access(s.app);
    ASSERT_TRUE(shells && shells->credentials);
    EXPECT_FALSE(shells->credentials->has("txwtf", site)) << "the shell's own holds none";
    const std::shared_ptr<Ending> r = s.start(
        "(begin (msg-recv \"go\") (state-set \"answer\" (app-set-main-window " + look + ")))");
    s.pump_for(100ms);
    ASSERT_FALSE(r->ended) << r->how;
    if (moved) {
      s.pick_move();
      ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
          << posted(s.app, "was not moved");
      EXPECT_EQ(s.shell_processes_in_app(), 0u);
      EXPECT_EQ(ca::scope_principal(s.app, s.sub), who) << "a move leaves its principal";
    }
    EXPECT_EQ(s.run("(msg-send \"go\" \"1\")"), "");
    ASSERT_TRUE(s.pump_until([&] { return r->ended; }, 30000));
    EXPECT_EQ(r->how, "");
    ASSERT_TRUE(s.pump_until([&] { return !s.get("answer").empty(); }));
    EXPECT_EQ(s.get("answer"), "granted");
    ASSERT_TRUE(s.pump_until([&] { return !val(s.app, at + "fetched_as.principal").empty(); }))
        << "written at the next frame";
    EXPECT_EQ(val(s.app, at + "auth"), "txwtf");
    EXPECT_EQ(val(s.app, at + "fetched_as.principal"), who.principal);
    EXPECT_EQ(val(s.app, at + "fetched_as.net_origins"), site.str());
    EXPECT_EQ(val(s.app, at + "fetched_as.credential_store"), "") << "the shell's store";
  }
}

// SH17d a moved application's decodes follow it: once moved, its slot has the routes an application
// that opened in a process of its own has (route_decodes), given its new process, so what it binds
// from then on is decoded there. A request takes its process when it is bound, so what it bound
// before the move stays decoded here, a reload too.
TEST_F(Move, WhatItBindsOnceMovedIsDecodedThereAndWhatItBoundBeforeStaysHere) {
  Shell s(dir, {"data-load"});
  s.load();
  write_doc(s.dir, "apps/before.json", "{\"a\": 1}");
  write_doc(s.dir, "apps/after.json", "{\"a\": 2}");
  ASSERT_TRUE(s.open()) << s.status();
  const std::shared_ptr<ca::DataStore> store = ca::DataStore::of(s.app);
  const auto error = [&](const std::string &name) {
    return val(s.app, s.sub + ".data." + name + ".error");
  };
  EXPECT_FALSE(s.rt().sandbox_decodes(s.sub)) << "in this process it has no route";
  EXPECT_EQ(s.run("(data-load \"before\" \"before.json\")"), "");
  ASSERT_TRUE(store->wait(s.sub + ".data.before", 30)) << error("before");
  s.pick_move();
  ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
      << posted(s.app, "was not moved");
  const std::shared_ptr<ca::SandboxDecodeRoute> decodes = s.rt().sandbox_decodes(s.sub);
  ASSERT_TRUE(decodes);
  EXPECT_TRUE(decodes->buffers()) << "given its new process, it has buffers on offer there";
  ASSERT_TRUE(s.rt().sandbox_players(s.sub));
  EXPECT_TRUE(ca::media::player_route(s.app, s.sub + ".main")) << "its widgets' players too";
  EXPECT_EQ(s.run("(data-load \"after\" \"after.json\")"), "");
  ASSERT_TRUE(store->wait(s.sub + ".data.after", 30)) << error("after");
  EXPECT_EQ(decodes->stats().asked, 1u) << "what it bound once moved, decoded there";
  EXPECT_EQ(decodes->stats().decoded, 1u);
  store->reload(s.sub + ".data.before");
  ASSERT_TRUE(store->wait(s.sub + ".data.before", 30)) << error("before");
  EXPECT_EQ(decodes->stats().asked, 1u) << "what it bound before, decoded here";
}

// SH17d (SH17-Q17) a move starts the process an open starts: in a shell that plays media, that is
// ari-sandbox-media where it is built beside ari-sandbox, whose Hello names players, so a moved
// application's players decode in its process too. The move starts the shell's first process.
TEST_F(Move, AMoveStartsTheSandboxAnOpenStarts) {
  if (ca::sandbox_binary("ari-sandbox-media").empty())
    GTEST_SKIP() << "ari-sandbox-media is not built beside libcvc";
  for (const bool moved : {true, false}) {
    SCOPED_TRACE(moved ? "moved" : "opened in its own process");
    Shell s(dir / (moved ? "moved" : "opened"));
    ca::media::register_player_factory(s.app, [](const ca::media::PlayerSource &) {
      return std::unique_ptr<ca::media::Player>();
    });
    s.rt().set_sandbox_options(ca::SandboxOptions{}); // the binary the shell picks
    cvc::state::instance(s.app)("ui.shell.settings.processes.own").value(moved ? "0" : "1");
    s.load();
    ASSERT_TRUE(s.open()) << s.status();
    if (moved) {
      EXPECT_FALSE(s.process());
      s.pick_move();
      ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
          << posted(s.app, "was not moved");
    }
    ASSERT_TRUE(s.process());
    ASSERT_TRUE(s.process()->wait(ca::SandboxState::running, 30.0)) << s.process()->reason();
    const std::vector<std::string> caps = s.process()->hello().capabilities;
    EXPECT_NE(std::find(caps.begin(), caps.end(), ca::kSandboxPlayersCapability), caps.end())
        << ::testing::PrintToString(caps);
    // 4.7 (SH17e-1): ari-sandbox-media is confined as ari-sandbox is, the win32k lockdown on
    // Windows included (cvcpkg's ffmpeg-lgpl 7.1.2+cvc.4 imports neither user32, gdi32 nor ole32),
    // so its application is "not isolated" only where the platform does not confine.
    const bool confined = ca::sandbox_processes_confined();
    EXPECT_EQ(s.process()->confined(), confined);
    const std::string badge = confined ? "" : "not isolated";
    EXPECT_TRUE(s.pump_until([&] { return val(s.app, "ui.shell.apps.boxed.badge") == badge; }))
        << val(s.app, "ui.shell.apps.boxed.badge");
  }
}

// SH17d a sandbox binary from another build than the shell's libcvc, with a fallback (a stale
// ari-sandbox-media, ari-sandbox beside it): its first refusal switches the launcher to the
// fallback for good, the refused start is tried once more from it, and the shell says why. An
// application opened in its own process and one moved there alike start and run.
TEST_F(Move, ABinaryFromAnotherBuildFallsBackForAnOpenAndAMove) {
  const std::string other = "4.0.0+0123456789ab.Other-1.0";
  for (const bool moved : {false, true}) {
    SCOPED_TRACE(moved ? "a move" : "an open");
    Shell s(dir / (moved ? "move" : "open"));
    ca::SandboxOptions o;
    o.binary = test_binary();
    o.extra_args = {"--test-build-id", other};
    o.fallback = test_binary();
    s.rt().set_sandbox_options(o);
    cvc::state::instance(s.app)("ui.shell.settings.processes.own").value(moved ? "0" : "1");
    s.load();
    ASSERT_TRUE(s.open()) << s.status();
    if (moved) {
      EXPECT_FALSE(s.process());
      s.pick_move();
      ASSERT_TRUE(s.pump_until([&] { return s.process() != nullptr; }, 30000))
          << posted(s.app, "was not moved");
    }
    ASSERT_TRUE(s.process());
    ASSERT_TRUE(s.process()->wait(ca::SandboxState::running, 30.0)) << s.process()->reason();
    EXPECT_EQ(s.process()->hello().build_id, ca::sandbox_build_id());
    // 4.7 (SH17e): confined by its fallback's own plan, the win32k lockdown included on Windows.
    EXPECT_EQ(s.process()->confined(), ca::sandbox_processes_confined());
    const std::string said = posted(s.app, "is from another build");
    EXPECT_TRUE(contains(said, other)) << said;
    EXPECT_TRUE(contains(said, "start from ari-sandbox-test")) << said;
    EXPECT_EQ(posted(s.app, "was not moved"), "");
    EXPECT_EQ(s.run("(state-set \"ran\" 1)"), "");
    EXPECT_TRUE(s.pump_until([&] { return s.get("ran") == "1"; })) << "it runs there";
  }
}

// The snapshot's bytes: a subtree crosses as it is; a host object refuses it, naming its type.
// The checksum (snapshot_digest.h): SHA-256 over the parts, each with its length, so a part's
// bytes cannot slide into the next; a mismatch says both digests, shortened.
TEST(MoveSnapshot, TheChecksumCoversEachPartAndItsLength) {
  const std::string one = se::snapshot_digest(std::string_view("abc"));
  EXPECT_EQ(one, "sha256:ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  EXPECT_EQ(se::snapshot_digest({"ab", "c"}), se::snapshot_digest({"ab", "c"}));
  EXPECT_NE(se::snapshot_digest({"ab", "c"}), se::snapshot_digest({"a", "bc"}));
  EXPECT_NE(se::snapshot_digest({"abc"}), one) << "a part carries its length";
  EXPECT_EQ(se::check_snapshot_digest(one, one), "");
  EXPECT_EQ(se::check_snapshot_digest(one, se::snapshot_digest(std::string_view("abd"))),
            "checksum mismatch: sent sha256:ba7816bf8f01, got sha256:a52d159f262b");
  EXPECT_EQ(se::check_snapshot_digest("", one), "checksum missing");
  EXPECT_EQ(se::short_digest("not one"), "not one");
}

TEST(MoveSnapshot, ASubtreeCrossesAndAHostObjectDoesNot) {
  cvc::app app;
  cvc::state &t = cvc::state::instance(app);
  t("from.a").value(std::string("1"));
  t("from.a.b").value(std::string("two"));
  t("from.c.0").value(std::string(""));
  t("from.c.1").value(std::string("x"));
  const std::string bytes = ca::encode_move_snapshot(t("from"));
  ca::decode_move_snapshot(bytes, t("to"));
  EXPECT_EQ(val(app, "to.a"), "1");
  EXPECT_EQ(val(app, "to.a.b"), "two");
  EXPECT_EQ(val(app, "to.c.1"), "x");
  EXPECT_NE(t.findDescendant("to.c.0"), nullptr);
  EXPECT_THROW(ca::decode_move_snapshot("not cbor", t("bad")), std::runtime_error);
  t("obj.__data_type__").value(std::string("cvc.volume.v1"));
  t("obj").data(boost::any(42));
  try {
    (void)ca::encode_move_snapshot(t("obj"));
    ADD_FAILURE() << "a host object crossed";
  } catch (const std::runtime_error &e) {
    EXPECT_TRUE(contains(e.what(), "cvc.volume.v1")) << e.what();
  }
}

// The application's state at its mount moves as values: data on a node under it (bytes, a value,
// a host's object) refuses a move, naming the node; a link under it is not followed.
TEST(MoveSnapshot, DataUnderTheMountRefusesAMoveAndALinkIsNotFollowed) {
  cvc::app app;
  cvc::state &t = cvc::state::instance(app);
  t("m.a.b").value(std::string("1"));
  t("outside").data(boost::any(2));
  t("m.hole").linkTo("outside");
  EXPECT_EQ(ca::move_state_refusal(t("m")), "");
  t("m.a.b").data(boost::any(std::string("bytes")));
  const std::string why = ca::move_state_refusal(t("m"));
  EXPECT_TRUE(contains(why, "data at m.a.b")) << why;
}

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// docs/roadmap/ARIADNE_SHELL_SH17.md SH17h (4.15): a running application, or a whole document,
// moves to another ari that runs on. Two ari in this process, each its own cvc::app, AppRuntime
// and move host (no singletons: what one holds the other never sees), over a TCP port on
// loopback:
//   - an application moved mid-run ends there as an unmoved one ends here (its result and its
//     step count), and nothing of it runs here after;
//   - its on_tick: resident moves with it and ticks on there, its count carried, its init: not
//     run again;
//   - a checksum mismatch refuses the move: the target restores nothing and it runs on here;
//   - a target that does not accept moves, or whose token the sender's proof fails, refuses it;
//     one that never answers rolls it back after kAriMoveAckSeconds;
//   - a document from a file stays sandboxed there (its principal, what it is refused);
//   - the whole document moves into a shell there, and this ari quits;
//   - an application or a document that plays an arena is not moved, and its game goes on here;
//   - a move is off by default: no move host, no Move to ari at, and (app-move) says why;
//   - ari_move.h on its own: its frames, its HMAC, and the handshake both ways.

#include "temp_path.h"

#include <algorithm>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ari_move.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/conference/relay_session.h>
#include <cvc/ariadne/input.h>
#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/core/app.h>
#include <cvc/core/notify.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/snapshot_digest.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <deque>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// windows.h first
#include <aclapi.h>
#include <sddl.h>
#else
#include <sys/stat.h>
#endif

namespace ca = cvc::ariadne;
namespace se = cvc::state_exec;
namespace fs = std::filesystem;
using namespace std::chrono_literals;

namespace {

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

// A backend that draws nothing; the menu item named in `pick` is picked once, and every item
// drawn is kept in `items`.
struct NoteBackend : ca::Backend {
  std::string pick;
  std::vector<std::string> items;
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
    items.emplace_back(label);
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

// Two with a game that four bots play: in itself, and in the fragment kGameFragment that it loads,
// outside a window: NoteBackend draws none, and a load: starts as it is first drawn.
const char *const kGame = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
requires: [arena]
arena: { kind: bricks@1, bots: [1, 2, 3, 4], draw: { bind: board } }
root:
  - window: Boxed
    id: main
    children:
      - text: "boxed"
)";
const char *const kWaitsForLevels = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
requires: [arena]
arena: { kind: bricks@1, bots: [1, 2, 3, 4], draw: { bind: board }, levels: { rows: boards } }
root:
  - text: "boxed"
)";
const char *const kGameFragment = R"(meta: { name: Game, min_libcvc: "0.0.0" }
requires: [arena]
arena: { kind: bricks@1, bots: [1, 2, 3, 4], draw: { bind: board } }
root:
  - text: "a game"
)";
const char *const kLoadsGame = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
root:
  - load: ./game.ari
    as: game
)";

// 400 frames of work, each a step past an (await): its result and its own step count at its end.
const char *const kCounting =
    "(begin (set acc (list)) (set i 0) "
    "(while (< i 400) (set acc (append acc (* i i))) (set i (+ i 1)) (await #f)) "
    "(state-set \"result\" (json-encode acc)) "
    "(state-set \"steps\" (get-attr (inspect (self-pid)) \"steps\")))";

const std::string kToken = "a shared secret of the two ari, never sent";

// How a program the test started ended.
struct Ending {
  bool ended = false;
  std::string how = "unset";
};

// One ari: its app, its runtime, its move host. `prefix` is its document's state root.
struct Ari {
  fs::path dir;
  cvc::app app;
  NoteBackend be;
  std::unique_ptr<ca::AppRuntime> art;
  std::string prefix;
  bool quit = false;
  explicit Ari(const fs::path &d, std::string p = "ui.shell") : dir(d), prefix(std::move(p)) {
    fs::create_directories(dir);
    art = std::make_unique<ca::AppRuntime>(app, prefix);
    art->set_backend(be);
    art->runtime().on("quit", [this] { quit = true; });
    cvc::state &t = cvc::state::instance(app);
    t(prefix + ".settings.processes.own").value("0"); // in this process, as the SH17f tests
    t("ariadne.limits.action_max_time").value(30.0);
    t("ariadne.limits.action_max_steps").value(std::string("100000000"));
  }
  ~Ari() { art.reset(); }
  ca::Runtime &rt() { return art->runtime(); }
  // Its move host, made from `o`: "" or why not.
  std::string host(ca::MoveHost::Options o) {
    std::string error;
    std::shared_ptr<ca::MoveHost> h = ca::MoveHost::make(app, std::move(o), nullptr, error);
    if (h)
      ca::install_move_host(app, h);
    return error;
  }
  std::string accepting() {
    const std::shared_ptr<ca::MoveHost> h = ca::move_host(app);
    return h ? h->accepting() : std::string();
  }
  void load(const char *doc = kShell, const std::string &name = "shell.ari") {
    art->load(write_doc(dir, name, doc).string());
  }
  void frame() {
    rt().render();
    art->drain();
  }
  std::string get(const std::string &key) { return val(app, prefix + "." + key); }
  std::string status(const std::string &as = "boxed") { return get("apps." + as + ".status"); }
  bool open(const std::string &doc = kQuiet, const std::string &as = "boxed");
  std::shared_ptr<Ending> start(const std::string &program, const std::string &as = "boxed") {
    auto r = std::make_shared<Ending>();
    if (!rt().run_program_in_mount(as, program, [r](const std::string &h) {
          r->ended = true;
          r->how = h;
        }))
      r->how = "not running";
    return r;
  }
  // The document's own program (its (app-move), its (document-move)).
  std::shared_ptr<Ending> run_own(const std::string &program) {
    auto r = std::make_shared<Ending>();
    rt().run_program(program, [r](const std::string &h) {
      r->ended = true;
      r->how = h;
    });
    return r;
  }
  // Its live processes under `part` of their scope.
  std::size_t processes_in(const std::string &part) {
    std::size_t n = 0;
    for (const se::process_info &p : app.exec_scheduler().list_processes())
      n += !se::is_finished(p.status) && contains(p.scope, part) ? 1 : 0;
    return n;
  }
};

// Frames on every ari given until `pred` holds, or `ms` pass.
template <class Pred>
bool pump_until(std::initializer_list<Ari *> aris, Pred pred, int ms = 60000) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (std::chrono::steady_clock::now() < end) {
    for (Ari *a : aris)
      a->frame();
    if (pred())
      return true;
    std::this_thread::sleep_for(2ms);
  }
  return pred();
}

void pump_for(std::initializer_list<Ari *> aris, std::chrono::milliseconds d) {
  const auto end = std::chrono::steady_clock::now() + d;
  while (std::chrono::steady_clock::now() < end) {
    for (Ari *a : aris)
      a->frame();
    std::this_thread::sleep_for(2ms);
  }
}

bool Ari::open(const std::string &doc, const std::string &as) {
  const fs::path p = write_doc(dir, "apps/" + as + ".ari", doc);
  cvc::state::instance(app)(prefix + ".apps." + as + ".uri").value(p.generic_string());
  return pump_until({this}, [&] { return status(as) == "open"; });
}

ca::MoveHost::Options accepting_opts(const std::string &token = kToken) {
  ca::MoveHost::Options o;
  o.accept = "127.0.0.1:0";
  o.name = "target";
  o.creds.token = token;
  return o;
}

ca::MoveHost::Options sending_opts(const std::string &to, const std::string &token = kToken) {
  ca::MoveHost::Options o;
  o.to = to;
  o.name = "source";
  o.creds.token = token;
  return o;
}

struct AriMove : ::testing::Test {
  fs::path dir;
  void SetUp() override {
    dir = cvc_test::own_temp_path(
        "ari_move_" + std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    fs::remove_all(dir);
    fs::create_directories(dir);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

// The two ari, the target accepting with the token and the source sending to it.
struct Pair {
  Ari src, dst;
  Pair(const fs::path &dir, ca::MoveHost::Options target = accepting_opts(),
       const std::string &token = kToken)
      : src(dir / "src"), dst(dir / "dst") {
    EXPECT_EQ(dst.host(std::move(target)), "");
    EXPECT_FALSE(dst.accepting().empty());
    EXPECT_EQ(src.host(sending_opts(dst.accepting(), token)), "");
    src.load();
    dst.load();
  }
};

} // namespace

// An application moved mid-run ends there as an unmoved one ends here: the same result and the
// same step count. Once moved, nothing of it runs here, its entry here is gone, and the target
// said its checksum matched.
TEST_F(AriMove, AnApplicationMovedMidRunEndsThereAsAnUnmovedOneDoes) {
  std::string result, steps;
  {
    Ari a(dir / "unmoved");
    a.load();
    ASSERT_TRUE(a.open()) << a.status();
    const std::shared_ptr<Ending> r = a.start(kCounting);
    ASSERT_TRUE(pump_until({&a}, [&] { return r->ended; }));
    EXPECT_EQ(r->how, "");
    result = a.get("includes.boxed.result");
    steps = a.get("includes.boxed.steps");
    ASSERT_FALSE(result.empty());
    ASSERT_FALSE(steps.empty());
  }
  Pair p(dir);
  ASSERT_TRUE(p.src.open()) << p.src.status();
  const std::shared_ptr<Ending> r = p.src.start(kCounting);
  pump_for({&p.src, &p.dst}, 50ms);
  ASSERT_FALSE(r->ended);
  p.src.run_own("(app-move \"boxed\")");
  ASSERT_TRUE(pump_until({&p.src, &p.dst}, [&] {
    return !p.dst.get("includes.boxed.steps").empty() || r->ended;
  })) << posted(p.src.app, "was not moved");
  EXPECT_TRUE(r->ended);
  EXPECT_TRUE(contains(r->how, "moved to ari at " + p.dst.accepting())) << r->how;
  ASSERT_TRUE(pump_until({&p.src, &p.dst}, [&] {
    return !p.dst.get("includes.boxed.steps").empty();
  })) << posted(p.src.app, "was not moved");
  EXPECT_EQ(p.dst.get("includes.boxed.result"), result);
  EXPECT_EQ(p.dst.get("includes.boxed.steps"), steps);
  EXPECT_EQ(p.src.processes_in("includes.boxed"), 0u) << "nothing of it runs here";
  EXPECT_EQ(p.src.get("apps.boxed.uri"), "") << "its entry here went";
  EXPECT_EQ(p.dst.status(), "open");
  EXPECT_TRUE(contains(posted(p.dst.app, "checksum sha256:"), "matches"))
      << posted(p.dst.app, "move");
  EXPECT_NE(posted(p.src.app, "moved to ari at " + p.dst.accepting() + " (checksum sha256:"), "");
  EXPECT_EQ(posted(p.src.app, "was not moved"), "");
  // No singletons: each app has its own host, and the target's took nothing from the source's.
  EXPECT_NE(ca::move_host(p.src.app), ca::move_host(p.dst.app));
  EXPECT_EQ(ca::move_host(p.src.app)->accepting(), "");
}

// Its on_tick: resident moves with it, its menu's Move to ari at moving it: it ticks on there from
// where it was, its init: not run again, and its resident here is gone.
TEST_F(AriMove, ItsResidentMovesWithItAndTicksOnThere) {
  Pair p(dir);
  ASSERT_TRUE(p.src.open(kTicking)) << p.src.status();
  ASSERT_TRUE(pump_until(
      {&p.src, &p.dst}, [&] { return std::atoi(p.src.get("includes.boxed.ticks").c_str()) >= 5; }));
  p.src.be.pick = "Move to ari at " + p.dst.accepting();
  ASSERT_TRUE(pump_until({&p.src, &p.dst}, [&] { return p.dst.status() == "open"; }))
      << posted(p.src.app, "was not moved");
  const int there = std::atoi(p.dst.get("includes.boxed.ticks").c_str());
  EXPECT_GE(there, 5) << "its count came with it";
  ASSERT_TRUE(pump_until({&p.src, &p.dst}, [&] {
    return std::atoi(p.dst.get("includes.boxed.ticks").c_str()) >= there + 5;
  })) << "it ticks there";
  EXPECT_EQ(p.dst.get("includes.boxed.inits"), "1") << "its init: ran once, here";
  EXPECT_EQ(p.src.processes_in("includes.boxed"), 0u);
  EXPECT_EQ(p.src.get("apps.boxed.uri"), "");
  const std::string rpid = p.dst.get("includes.boxed.rpid");
  ASSERT_FALSE(rpid.empty());
  const auto info = p.dst.app.exec_scheduler().get_process_info(std::atoi(rpid.c_str()));
  ASSERT_TRUE(info.has_value()) << "its resident is a process there";
  EXPECT_TRUE(contains(info->scope, "includes.boxed")) << info->scope;
}

// A transfer the target's checksum does not match is refused there, restoring nothing, and the
// application runs on here to its end.
TEST_F(AriMove, AChecksumMismatchRefusesItAndItRunsOnHere) {
  Ari src(dir / "src"), dst(dir / "dst");
  ASSERT_EQ(dst.host(accepting_opts()), "");
  ca::MoveHost::Options o = sending_opts(dst.accepting());
  o.test = "corrupt"; // a byte flipped after its checksum is made
  ASSERT_EQ(src.host(std::move(o)), "");
  src.load();
  dst.load();
  ASSERT_TRUE(src.open()) << src.status();
  const std::shared_ptr<Ending> r = src.start(kCounting);
  pump_for({&src, &dst}, 50ms);
  src.run_own("(app-move \"boxed\")");
  ASSERT_TRUE(pump_until({&src, &dst}, [&] { return posted(src.app, "was not moved") != ""; }));
  const std::string why = posted(src.app, "was not moved");
  EXPECT_TRUE(contains(why, "checksum mismatch: sent sha256:")) << why;
  EXPECT_TRUE(contains(why, ", got sha256:")) << why;
  EXPECT_TRUE(contains(posted(dst.app, "refused moving"), "checksum mismatch"))
      << posted(dst.app, "move");
  ASSERT_TRUE(pump_until({&src, &dst}, [&] { return r->ended; }));
  EXPECT_EQ(r->how, "") << "it ran on here";
  EXPECT_FALSE(src.get("includes.boxed.result").empty());
  EXPECT_EQ(dst.get("apps.boxed.uri"), "") << "the target opened nothing";
  EXPECT_EQ(dst.processes_in("includes.boxed"), 0u);
}

// SH17e-6 (SH17-Q9) a target whose shell refuses documents that would run not isolated refuses
// one moving in that would run so there (here its shell starts no process of its own), as it
// refuses one opening there, before any of it runs there: the move is refused, and it runs on here.
TEST_F(AriMove, AShellThatRefusesUnconfinedDocumentsRefusesOneMovingInThatWouldRunSo) {
  Ari src(dir / "src"), dst(dir / "dst");
  ASSERT_EQ(dst.host(accepting_opts()), "");
  ASSERT_EQ(src.host(sending_opts(dst.accepting())), "");
  ca::SandboxOptions o;
  o.available = false; // as a build without protobuf is
  dst.rt().set_sandbox_options(o);
  cvc::state &t = cvc::state::instance(dst.app);
  t(dst.prefix + ".settings.processes.own").value("1");
  t(dst.prefix + ".settings.processes.refuse_unconfined").value("1");
  src.load();
  dst.load();
  ASSERT_TRUE(src.open()) << src.status();
  const std::shared_ptr<Ending> r = src.start(kCounting);
  pump_for({&src, &dst}, 50ms);
  src.run_own("(app-move \"boxed\")");
  ASSERT_TRUE(pump_until({&src, &dst}, [&] { return posted(src.app, "was not moved") != ""; }));
  const std::string why = posted(src.app, "was not moved");
  EXPECT_TRUE(contains(why, "it did not open here: this shell starts no process of its own for "
                            "it, and the shell refuses documents that would run not isolated"))
      << why;
  ASSERT_TRUE(pump_until({&src, &dst}, [&] { return r->ended; }));
  EXPECT_EQ(r->how, "") << "it ran on here";
  EXPECT_FALSE(src.get("includes.boxed.result").empty());
  EXPECT_EQ(dst.processes_in("includes.boxed"), 0u) << "nothing of it ran there";
}

// A sender whose token is not the target's is refused at the handshake, before anything is sent.
TEST_F(AriMove, AWrongTokenIsRefused) {
  Pair p(dir, accepting_opts(), "not the target's token");
  ASSERT_TRUE(p.src.open()) << p.src.status();
  p.src.run_own("(app-move \"boxed\")");
  ASSERT_TRUE(
      pump_until({&p.src, &p.dst}, [&] { return posted(p.src.app, "was not moved") != ""; }));
  EXPECT_TRUE(contains(posted(p.src.app, "was not moved"), "its proof did not check"))
      << posted(p.src.app, "was not moved");
  EXPECT_EQ(p.dst.get("apps.boxed.uri"), "");
  EXPECT_EQ(p.src.status(), "open") << "it runs on here";
}

// An ari that did not opt in (no --accept-moves) has nothing listening: the move fails to reach
// it, and the application runs on here.
TEST_F(AriMove, AnAriThatDidNotOptInRefuses) {
  std::string closed;
  {
    Ari gone(dir / "gone");
    ASSERT_EQ(gone.host(accepting_opts()), "");
    closed = gone.accepting(); // a port nothing listens on once it goes
  }
  Ari src(dir / "src");
  ASSERT_EQ(src.host(sending_opts(closed)), "");
  src.load();
  ASSERT_TRUE(src.open()) << src.status();
  src.run_own("(app-move \"boxed\")");
  ASSERT_TRUE(pump_until({&src}, [&] { return posted(src.app, "was not moved") != ""; }, 30000));
  EXPECT_EQ(src.status(), "open");
}

// A target that never answers the offer: after kAriMoveAckSeconds the family is thawed here and
// runs on to its end.
TEST_F(AriMove, NoAnswerRollsItBack) {
  ca::MoveHost::Options t = accepting_opts();
  t.test = "ignore";
  Pair p(dir, std::move(t));
  ASSERT_TRUE(p.src.open()) << p.src.status();
  const std::shared_ptr<Ending> r = p.src.start(kCounting);
  pump_for({&p.src, &p.dst}, 50ms);
  p.src.run_own("(app-move \"boxed\")");
  ASSERT_TRUE(pump_until(
      {&p.src, &p.dst}, [&] { return posted(p.src.app, "was not moved") != ""; }, 60000));
  EXPECT_TRUE(contains(posted(p.src.app, "was not moved"), "did not answer in 15 s"))
      << posted(p.src.app, "was not moved");
  ASSERT_TRUE(pump_until({&p.src, &p.dst}, [&] { return r->ended; }));
  EXPECT_EQ(r->how, "");
  EXPECT_EQ(p.dst.get("apps.boxed.uri"), "");
}

// A document from a file runs sandboxed there as it did here: its principal is its directory's,
// and what the sandbox refuses it is refused it there.
TEST_F(AriMove, ADocumentFromAFileStaysSandboxedThere) {
  Pair p(dir);
  ASSERT_TRUE(p.src.open(kTicking)) << p.src.status();
  const std::string here =
      ca::scope_principal(p.src.app, p.src.prefix + ".includes.boxed").principal;
  ASSERT_EQ(here.rfind("file:", 0), 0u) << here;
  p.src.run_own("(app-move \"boxed\")");
  ASSERT_TRUE(pump_until({&p.src, &p.dst}, [&] { return p.dst.status() == "open"; }))
      << posted(p.src.app, "was not moved");
  EXPECT_EQ(ca::scope_principal(p.dst.app, p.dst.prefix + ".includes.boxed").principal, here);
  const std::shared_ptr<Ending> r = p.dst.start("(spawn-isolated \"(+ 1 1)\")");
  ASSERT_TRUE(pump_until({&p.dst}, [&] { return r->ended; }));
  EXPECT_TRUE(contains(r->how, "not allowed in a sandbox")) << r->how;
}

// The whole document moves into a shell there, as an application of its own, its state and its
// resident with it; this ari quits once that one runs it.
TEST_F(AriMove, TheWholeDocumentMovesIntoAShellThere) {
  Ari dst(dir / "dst");
  ASSERT_EQ(dst.host(accepting_opts()), "");
  dst.load();
  Ari src(dir / "src", "ui.docs.ari");
  ASSERT_EQ(src.host(sending_opts(dst.accepting())), "");
  src.load(kTicking, "ticker.ari");
  ASSERT_TRUE(pump_until({&src, &dst}, [&] { return std::atoi(src.get("ticks").c_str()) >= 5; }));
  src.run_own("(document-move)");
  ASSERT_TRUE(pump_until({&src, &dst}, [&] { return src.quit; }))
      << posted(src.app, "was not moved");
  EXPECT_EQ(dst.status("ticker"), "open");
  const int there = std::atoi(dst.get("includes.ticker.ticks").c_str());
  EXPECT_GE(there, 5);
  ASSERT_TRUE(pump_until(
      {&dst}, [&] { return std::atoi(dst.get("includes.ticker.ticks").c_str()) >= there + 5; }));
  EXPECT_EQ(dst.get("includes.ticker.inits"), "1");
  EXPECT_NE(posted(src.app, "runs in ari at " + dst.accepting()), "");
}

// A key that goes down while the whole document is frozen for its move is not written to it then,
// and is once it runs on here: the move was not answered.
TEST_F(AriMove, AKeyPressedWhileTheDocumentsMoveWaitsIsWrittenOnceItRunsOnHere) {
  ca::MoveHost::Options t = accepting_opts();
  t.test = "ignore";
  Ari dst(dir / "dst");
  ASSERT_EQ(dst.host(std::move(t)), "");
  dst.load();
  Ari src(dir / "src", "ui.docs.ari");
  ASSERT_EQ(src.host(sending_opts(dst.accepting())), "");
  src.load(kTicking, "ticker.ari");
  ASSERT_TRUE(pump_until({&src, &dst}, [&] { return std::atoi(src.get("ticks").c_str()) >= 5; }));
  src.run_own("(document-move)");
  ASSERT_TRUE(pump_until({&src, &dst}, [&] { return !posted(src.app, ": sent ").empty(); }, 30000));
  ca::InputEvent down;
  down.kind = ca::InputEvent::Kind::KeyDown;
  down.key = "D";
  src.rt().post_input(down);
  pump_for({&src, &dst}, 100ms);
  EXPECT_FALSE(contains(src.get("ariadne.input.keys"), "D")) << "it is frozen";
  ASSERT_TRUE(
      pump_until({&src, &dst}, [&] { return !posted(src.app, "was not moved").empty(); }, 60000));
  EXPECT_TRUE(pump_until(
      {&src}, [&] { return src.get("ariadne.input.keys") == R"(["D"])"; }, 10000))
      << src.get("ariadne.input.keys");
}

// The game an application plays is not in its state, so a move would lose it: it is refused, saying
// why, and the same game goes on here.
TEST_F(AriMove, AnApplicationThatPlaysAnArenaIsNotMoved) {
  Pair p(dir);
  ASSERT_TRUE(p.src.open(kGame)) << p.src.status();
  const std::string sub = p.src.prefix + ".includes.boxed";
  ASSERT_TRUE(pump_until({&p.src, &p.dst}, [&] { return p.src.art->arena(sub) != nullptr; }));
  const ca::arena_host *const game = p.src.art->arena(sub);
  p.src.run_own("(app-move \"boxed\")");
  ASSERT_TRUE(pump_until(
      {&p.src, &p.dst}, [&] { return !posted(p.src.app, "was not moved").empty(); }, 30000));
  const std::string why = posted(p.src.app, "was not moved");
  EXPECT_TRUE(contains(why, "it plays an arena, which a move does not carry yet")) << why;
  pump_for({&p.src, &p.dst}, 100ms);
  EXPECT_EQ(p.src.art->arena(sub), game) << "the same game goes on";
  EXPECT_EQ(p.src.status(), "open");
  EXPECT_EQ(p.dst.get("apps.boxed.uri"), "") << "nothing opened there";
}

// Nor is the whole document, whether the game is its own or a fragment's that it loads.
TEST_F(AriMove, ADocumentThatPlaysAnArenaIsNotMoved) {
  for (const bool loaded : {false, true}) {
    SCOPED_TRACE(loaded ? "a fragment's game" : "its own game");
    const fs::path here = dir / (loaded ? "loaded" : "own");
    Ari dst(here / "dst");
    ASSERT_EQ(dst.host(accepting_opts()), "");
    dst.load();
    Ari src(here / "src", "ui.docs.ari");
    ASSERT_EQ(src.host(sending_opts(dst.accepting())), "");
    write_doc(src.dir, "game.ari", kGameFragment);
    src.load(loaded ? kLoadsGame : kGame, "player.ari");
    const std::string scope = src.prefix + (loaded ? ".includes.game" : "");
    ASSERT_TRUE(pump_until({&src, &dst}, [&] { return src.art->arena(scope) != nullptr; }, 30000));
    const ca::arena_host *const game = src.art->arena(scope);
    src.run_own("(document-move)");
    ASSERT_TRUE(
        pump_until({&src, &dst}, [&] { return !posted(src.app, "was not moved").empty(); }, 30000));
    const std::string why = posted(src.app, "was not moved");
    EXPECT_TRUE(contains(why, "it plays an arena")) << why;
    EXPECT_EQ(contains(why, "(" + scope + ")"), loaded) << why;
    pump_for({&src, &dst}, 100ms);
    EXPECT_EQ(src.art->arena(scope), game) << "the same game goes on";
    EXPECT_FALSE(src.quit);
    EXPECT_EQ(dst.status("player"), "") << "nothing opened there";
  }
}

// A game whose levels come while its document is frozen for a move does not start until the move
// has ended: one that began meanwhile would be lost as it goes through.
TEST_F(AriMove, AGameDoesNotStartWhileItsDocumentIsFrozenForAMove) {
  ca::MoveHost::Options t = accepting_opts();
  t.test = "ignore";
  Ari dst(dir / "dst");
  ASSERT_EQ(dst.host(std::move(t)), "");
  dst.load();
  Ari src(dir / "src", "ui.docs.ari");
  ASSERT_EQ(src.host(sending_opts(dst.accepting())), "");
  src.load(kWaitsForLevels, "player.ari");
  pump_for({&src, &dst}, 100ms);
  ASSERT_EQ(src.art->arena(src.prefix), nullptr) << "it has no levels yet";
  src.run_own("(document-move)");
  ASSERT_TRUE(pump_until({&src, &dst}, [&] { return !posted(src.app, ": sent ").empty(); }, 30000));
  std::string rows = "1...........";
  for (int i = 0; i < 7; ++i)
    rows += ",............";
  cvc::state::instance(src.app)(src.prefix + ".boards.1.rows").value(rows);
  pump_for({&src, &dst}, 200ms);
  ASSERT_EQ(posted(src.app, "was not moved"), "") << "the move still waits for its answer";
  EXPECT_EQ(src.art->arena(src.prefix), nullptr) << "it is frozen";
  ASSERT_TRUE(
      pump_until({&src, &dst}, [&] { return !posted(src.app, "was not moved").empty(); }, 60000));
  EXPECT_TRUE(pump_until({&src}, [&] { return src.art->arena(src.prefix) != nullptr; }, 10000));
}

// Off by default: with no move host there is no Move to ari at, and (app-move) says why.
TEST_F(AriMove, AMoveIsOffByDefault) {
  Ari a(dir);
  a.load();
  ASSERT_TRUE(a.open()) << a.status();
  pump_for({&a}, 50ms);
  for (const std::string &item : a.be.items)
    EXPECT_FALSE(contains(item, "Move to ari")) << item;
  a.run_own("(app-move \"boxed\")");
  ASSERT_TRUE(pump_until({&a}, [&] { return posted(a.app, "was not moved") != ""; }));
  EXPECT_TRUE(contains(posted(a.app, "was not moved"), "this ari moves nothing"));
  EXPECT_EQ(a.status(), "open");
}

// The move host does not keep its relay session: the host that joined it holds it, and the session
// leaves when that host lets it go, while its runtime is still there. ari's main declares its relay
// after its runtime; kept by the move host on the app, the session went with ~app instead, after
// the runtime, and its leave() wrote into freed memory: glibc aborted both ari of a move through
// the relay as they exited.
TEST_F(AriMove, TheMoveHostDoesNotKeepItsRelaySession) {
  Ari a(dir);
  auto relay = std::make_shared<ca::conference::relay_session>(a.app);
  const std::weak_ptr<ca::conference::relay_session> held = relay;
  ca::MoveHost::Options o;
  o.accept = "relay:target";
  o.to = "relay:target";
  o.creds.insecure = true;
  std::string error;
  std::shared_ptr<ca::MoveHost> h = ca::MoveHost::make(a.app, std::move(o), relay, error);
  ASSERT_TRUE(h) << error;
  ca::install_move_host(a.app, std::move(h));
  relay.reset();
  EXPECT_TRUE(held.expired()) << "the move host kept the relay session alive";
  // With its session gone it says so, not that it never joined one.
  ASSERT_TRUE(ca::move_host(a.app));
  std::string why;
  EXPECT_EQ(ca::move_host(a.app)->dial("relay:target", why), nullptr);
  EXPECT_EQ(why, "its relay has gone");
}

// --- ari_move.h on its own -------------------------------------------------------------------

TEST(AriMoveFrames, AFrameRoundTripsInPieces) {
  const se::value_t v =
      se::make_dict({{"k", se::value_t("part")},
                     {"bytes", se::value_t(se::bytes_value{std::string(70000, 'x')})}});
  const std::string wire = ca::encode_move_frame(v) + ca::encode_move_frame(v);
  ca::MoveFrameReader r;
  for (std::size_t i = 0; i < wire.size(); i += 777)
    ASSERT_TRUE(r.feed(wire.substr(i, 777))) << r.error();
  se::value_t a, b, c;
  ASSERT_TRUE(r.next(a));
  ASSERT_TRUE(r.next(b));
  EXPECT_FALSE(r.next(c));
  EXPECT_EQ(se::encode_cbor(a), se::encode_cbor(v));
  EXPECT_EQ(se::encode_cbor(b), se::encode_cbor(v));
}

TEST(AriMoveFrames, AFramePastItsLimitIsRefused) {
  std::string huge(4, '\0');
  const std::uint32_t n = static_cast<std::uint32_t>(ca::kAriMoveFrameMax + 1);
  for (int i = 0; i < 4; ++i)
    huge[i] = static_cast<char>((n >> (8 * i)) & 0xff);
  ca::MoveFrameReader r;
  EXPECT_FALSE(r.feed(huge));
  EXPECT_FALSE(r.error().empty());
}

// RFC 4231 test case 2.
TEST(AriMoveFrames, ItsHmacIsHmacSha256) {
  EXPECT_EQ(ca::move_hex(ca::move_hmac("Jefe", "what do ya want for nothing?")),
            "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
}

namespace {
// Two MoveLinks joined in memory: what one sends the other takes.
struct Wire {
  std::mutex m;
  std::deque<se::value_t> to_a, to_b;
  bool closed = false;
  std::string why;
};
struct MemLink : ca::MoveLink {
  std::shared_ptr<Wire> w;
  bool a;
  MemLink(std::shared_ptr<Wire> wire, bool side) : w(std::move(wire)), a(side) {}
  bool send(const se::value_t &f) override {
    std::lock_guard<std::mutex> lock(w->m);
    if (w->closed)
      return false;
    (a ? w->to_b : w->to_a).push_back(f);
    return true;
  }
  std::vector<se::value_t> take() override {
    std::lock_guard<std::mutex> lock(w->m);
    std::deque<se::value_t> &q = a ? w->to_a : w->to_b;
    std::vector<se::value_t> out(q.begin(), q.end());
    q.clear();
    return out;
  }
  bool up() const override { return true; }
  bool open() const override {
    std::lock_guard<std::mutex> lock(w->m);
    return !w->closed;
  }
  std::string why() const override {
    std::lock_guard<std::mutex> lock(w->m);
    return w->why;
  }
  void close(const std::string &why) override {
    std::lock_guard<std::mutex> lock(w->m);
    if (!w->closed)
      w->why = why;
    w->closed = true;
  }
  std::string peer() const override { return a ? "b" : "a"; }
};

struct Handshake {
  std::unique_ptr<ca::MoveChannel> sender, receiver;
  Handshake(const ca::MoveCredentials &from, const ca::MoveCredentials &to, bool accepting) {
    auto w = std::make_shared<Wire>();
    sender = ca::MoveChannel::sender(std::make_unique<MemLink>(w, true), from, "source");
    receiver =
        ca::MoveChannel::receiver(std::make_unique<MemLink>(w, false), to, "target", accepting);
    for (int i = 0; i < 10; ++i) {
      sender->pump();
      receiver->pump();
    }
  }
};
} // namespace

TEST(AriMoveHandshake, TheSharedTokenProvesTheSender) {
  ca::MoveCredentials c;
  c.token = kToken;
  Handshake h(c, c, true);
  EXPECT_EQ(h.sender->phase(), ca::MoveChannel::Phase::ready) << h.sender->why();
  EXPECT_EQ(h.receiver->phase(), ca::MoveChannel::Phase::ready) << h.receiver->why();
  EXPECT_EQ(h.receiver->how(), "token");
  EXPECT_EQ(h.receiver->peer_name(), "source");
  EXPECT_EQ(h.sender->peer_name(), "target");
}

TEST(AriMoveHandshake, AnotherTokenIsRefused) {
  ca::MoveCredentials from, to;
  from.token = "one";
  to.token = "another";
  Handshake h(from, to, true);
  EXPECT_EQ(h.receiver->phase(), ca::MoveChannel::Phase::closed);
  EXPECT_EQ(h.sender->phase(), ca::MoveChannel::Phase::closed);
  EXPECT_TRUE(contains(h.sender->why(), "its proof did not check")) << h.sender->why();
}

TEST(AriMoveHandshake, AnAriThatDoesNotAcceptMovesRefuses) {
  ca::MoveCredentials c;
  c.token = kToken;
  Handshake h(c, c, false);
  EXPECT_EQ(h.sender->phase(), ca::MoveChannel::Phase::closed);
  EXPECT_TRUE(contains(h.sender->why(), "this ari does not accept moves")) << h.sender->why();
}

TEST(AriMoveHandshake, ATrustedKeyProvesTheSenderAndAnUntrustedOneDoesNot) {
  std::string seed(32, '\x07');
  const std::string pub = ca::move_public_key(seed);
  if (pub.empty())
    GTEST_SKIP() << "built without Ed25519";
  ca::MoveCredentials from, trusting, not_trusting;
  from.seed = seed;
  trusting.trusted = {pub};
  not_trusting.trusted = {ca::move_public_key(std::string(32, '\x08'))};
  {
    Handshake h(from, trusting, true);
    EXPECT_EQ(h.receiver->phase(), ca::MoveChannel::Phase::ready) << h.receiver->why();
    EXPECT_EQ(h.receiver->how(), "key " + ca::move_hex(pub).substr(0, 16));
  }
  {
    Handshake h(from, not_trusting, true);
    EXPECT_EQ(h.sender->phase(), ca::MoveChannel::Phase::closed);
    EXPECT_TRUE(contains(h.sender->why(), "its proof did not check")) << h.sender->why();
  }
}

// The checksum alone does not say who sent the bytes: the offer's seal binds it to the link's
// proof. A seal checks for the checksum it was made for, on its own link, and no other.
TEST(AriMoveHandshake, TheOffersSealBindsItsChecksumToTheProof) {
  const std::string digest = se::snapshot_digest(std::string_view("state"));
  const std::string other = se::snapshot_digest(std::string_view("forged"));
  const auto sealed = [](const ca::MoveChannel &from, const std::string &d) {
    return se::make_dict(from.seal(d));
  };
  ca::MoveCredentials c;
  c.token = kToken;
  Handshake h(c, c, true), h2(c, c, true);
  ASSERT_EQ(h.receiver->phase(), ca::MoveChannel::Phase::ready) << h.receiver->why();
  EXPECT_TRUE(h.receiver->seal_ok(sealed(*h.sender, digest), digest));
  EXPECT_FALSE(h.receiver->seal_ok(sealed(*h.sender, digest), other)) << "another checksum";
  EXPECT_FALSE(h.receiver->seal_ok(sealed(*h.sender, other), digest));
  EXPECT_FALSE(h.receiver->seal_ok(sealed(*h2.sender, digest), digest)) << "another link's";
  EXPECT_FALSE(h.receiver->seal_ok(se::make_dict(), digest)) << "none";
  std::string seed(32, '\x07');
  const std::string pub = ca::move_public_key(seed);
  if (pub.empty())
    return; // built without Ed25519
  ca::MoveCredentials from, trusting;
  from.seed = seed;
  trusting.trusted = {pub};
  Handshake k(from, trusting, true);
  ASSERT_EQ(k.receiver->phase(), ca::MoveChannel::Phase::ready) << k.receiver->why();
  EXPECT_TRUE(k.receiver->seal_ok(sealed(*k.sender, digest), digest));
  EXPECT_FALSE(k.receiver->seal_ok(sealed(*k.sender, digest), other));
}

// The token an accepting ari makes for --move-token FILE: 256 random bits in hex, in a file only
// the user may read from the moment it exists. A token file others may read is refused, as the
// credential store's is (private_file.h).
struct AriMoveToken : AriMove {};

#if defined(_WIN32)
// The SID of the user this process runs as, in SDDL's text.
std::wstring me_sid() {
  HANDLE token = nullptr;
  if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token))
    return std::wstring();
  DWORD n = 0;
  ::GetTokenInformation(token, TokenUser, nullptr, 0, &n);
  std::vector<BYTE> buf(n);
  std::wstring out;
  LPWSTR text = nullptr;
  if (n > 0 && ::GetTokenInformation(token, TokenUser, buf.data(), n, &n) &&
      ::ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(buf.data())->User.Sid, &text)) {
    out = text;
    ::LocalFree(text);
  }
  ::CloseHandle(token);
  return out;
}
// The file's access list, in SDDL's text ("D:P(A;;FA;;;SY)...").
std::wstring access_list(const fs::path &p) {
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (::GetNamedSecurityInfoW(p.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                              nullptr, nullptr, nullptr, &sd) != ERROR_SUCCESS)
    return std::wstring();
  LPWSTR text = nullptr;
  std::wstring out;
  if (::ConvertSecurityDescriptorToStringSecurityDescriptorW(
          sd, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr)) {
    out = text;
    ::LocalFree(text);
  }
  ::LocalFree(sd);
  return out;
}
// Give the file an access list of `sddl`, nothing inherited.
bool set_access_list(const fs::path &p, const std::wstring &sddl) {
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd,
                                                              nullptr))
    return false;
  BOOL present = FALSE, defaulted = FALSE;
  PACL dacl = nullptr;
  const bool ok =
      ::GetSecurityDescriptorDacl(sd, &present, &dacl, &defaulted) && present &&
      ::SetNamedSecurityInfoW(const_cast<LPWSTR>(p.c_str()), SE_FILE_OBJECT,
                              DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                              nullptr, nullptr, dacl, nullptr) == ERROR_SUCCESS;
  ::LocalFree(sd);
  return ok;
}
// The SIDs the file's access list allows, as "S-1-5-..." text. SDDL's own text names some SIDs by
// an alias instead: the machine's Administrator account (RID 500), which GitHub's Windows runners
// run as, is "LA", so the user's SID can't be looked for in it.
std::vector<std::wstring> allowed_sids(const fs::path &p) {
  std::vector<std::wstring> out;
  PSECURITY_DESCRIPTOR sd = nullptr;
  PACL dacl = nullptr;
  if (::GetNamedSecurityInfoW(p.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr,
                              nullptr, &dacl, nullptr, &sd) != ERROR_SUCCESS)
    return out;
  for (DWORD i = 0; dacl != nullptr && i < dacl->AceCount; ++i) {
    void *ace = nullptr;
    if (!::GetAce(dacl, i, &ace) ||
        static_cast<const ACE_HEADER *>(ace)->AceType != ACCESS_ALLOWED_ACE_TYPE)
      continue;
    LPWSTR text = nullptr;
    if (::ConvertSidToStringSidW(&static_cast<ACCESS_ALLOWED_ACE *>(ace)->SidStart, &text)) {
      out.emplace_back(text);
      ::LocalFree(text);
    }
  }
  ::LocalFree(sd);
  return out;
}
std::size_t count_of(const std::wstring &s, const std::wstring &part) {
  std::size_t n = 0;
  for (std::size_t at = s.find(part); at != std::wstring::npos; at = s.find(part, at + 1))
    ++n;
  return n;
}
#endif

TEST_F(AriMoveToken, AnAcceptingAriMakesItForTheUserAlone) {
  const fs::path file = dir / "keys" / "move.token"; // its folder is made too
  std::string token;
  ASSERT_EQ(ca::read_move_token(file.string(), true, token), "");
  ASSERT_EQ(token.size(), 64u);
  EXPECT_EQ(token.find_first_not_of("0123456789abcdef"), std::string::npos) << token;
  {
    std::ifstream in(file, std::ios::binary);
    const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    EXPECT_EQ(text, token + "\n");
  }
#if defined(_WIN32)
  const std::wstring acl = access_list(file);
  const std::wstring me = me_sid();
  ASSERT_FALSE(me.empty());
  EXPECT_EQ(acl.rfind(L"D:P", 0), 0u) << "its own list, nothing inherited";
  EXPECT_EQ(count_of(acl, L"(A;"), 2u) << "the user and SYSTEM, no one else: " << acl;
  const std::vector<std::wstring> sids = allowed_sids(file);
  EXPECT_EQ(std::count(sids.begin(), sids.end(), L"S-1-5-18"), 1) << "SYSTEM: " << acl;
  EXPECT_EQ(std::count(sids.begin(), sids.end(), me), 1) << "the user, " << me << ": " << acl;
#else
  struct stat st {};
  ASSERT_EQ(::stat(file.c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & 0777, 0600u);
#endif
  // The sender, or the target started again, reads the same one: none is made over it.
  std::string again;
  EXPECT_EQ(ca::read_move_token(file.string(), true, again), "");
  EXPECT_EQ(again, token);
  std::string other;
  ASSERT_EQ(ca::read_move_token((dir / "other.token").string(), true, other), "");
  EXPECT_NE(other, token);
}

TEST_F(AriMoveToken, ATokenFileOthersMayReadIsRefused) {
  const fs::path file = dir / "move.token";
  std::ofstream(file) << std::string(64, 'a') << "\n";
#if defined(_WIN32)
  ASSERT_TRUE(set_access_list(file, L"D:P(A;;FA;;;" + me_sid() + L")(A;;FR;;;BU)"));
  const std::string open = "may be read by another account";
#else
  ASSERT_EQ(::chmod(file.c_str(), 0644), 0);
  const std::string open = "is open to other users";
#endif
  std::string token;
  for (const bool accepting : {true, false}) {
    const std::string why = ca::read_move_token(file.string(), accepting, token);
    EXPECT_TRUE(contains(why, "--move-token: the file")) << why;
    EXPECT_TRUE(contains(why, open)) << why;
  }
  // Made the user's alone, it is read.
#if defined(_WIN32)
  ASSERT_TRUE(set_access_list(file, L"D:P(A;;FA;;;" + me_sid() + L")"));
#else
  ASSERT_EQ(::chmod(file.c_str(), 0600), 0);
#endif
  EXPECT_EQ(ca::read_move_token(file.string(), false, token), "");
  EXPECT_EQ(token, std::string(64, 'a'));
}

// --move-insecure, for testing on one machine or a trusted LAN: both ari give it, and a move goes
// with no proof of who sent it. The target says so; the checksum is still checked.
TEST(AriMoveHandshake, InsecureOnBothTakesAMoveWithNoProof) {
  ca::MoveCredentials c;
  c.insecure = true;
  Handshake h(c, c, true);
  ASSERT_EQ(h.receiver->phase(), ca::MoveChannel::Phase::ready) << h.receiver->why();
  ASSERT_EQ(h.sender->phase(), ca::MoveChannel::Phase::ready) << h.sender->why();
  EXPECT_EQ(h.receiver->how(), "insecure");
  EXPECT_EQ(h.sender->how(), "insecure");
  const std::string digest = se::snapshot_digest(std::string_view("state"));
  EXPECT_TRUE(h.receiver->seal_ok(se::make_dict(h.sender->seal(digest)), digest))
      << "nothing proved, so no seal is asked for";
}

TEST(AriMoveHandshake, InsecureTakesAProofItCanCheckAsAProof) {
  ca::MoveCredentials target, right, wrong;
  target.insecure = true;
  target.token = kToken;
  right.token = kToken;
  wrong.token = "not the target's token";
  {
    Handshake h(right, target, true);
    ASSERT_EQ(h.receiver->phase(), ca::MoveChannel::Phase::ready) << h.receiver->why();
    EXPECT_EQ(h.receiver->how(), "token") << "a proof that checks is still a proof";
  }
  {
    Handshake h(wrong, target, true);
    ASSERT_EQ(h.receiver->phase(), ca::MoveChannel::Phase::ready) << h.receiver->why();
    EXPECT_EQ(h.receiver->how(), "insecure");
  }
}

TEST(AriMoveHandshake, AnAriNotStartedInsecureRefusesAMoveThatProvesNothing) {
  ca::MoveCredentials from, to;
  from.insecure = true;
  to.token = kToken;
  Handshake h(from, to, true);
  EXPECT_EQ(h.receiver->phase(), ca::MoveChannel::Phase::closed);
  EXPECT_EQ(h.sender->phase(), ca::MoveChannel::Phase::closed);
  EXPECT_TRUE(contains(h.sender->why(), "it was not started with --move-insecure"))
      << h.sender->why();
}

TEST_F(AriMove, InsecureOnBothMovesItWithNoTokenAndStillChecksTheChecksum) {
  // Without --move-insecure, neither end may be made with no token or key.
  {
    Ari a(dir / "strict");
    ca::MoveHost::Options o = accepting_opts("");
    EXPECT_TRUE(contains(a.host(std::move(o)), "--move-insecure")) << "the error names it";
  }
  ca::MoveHost::Options target = accepting_opts("");
  target.creds.insecure = true;
  {
    Ari src(dir / "src"), dst(dir / "dst");
    ASSERT_EQ(dst.host(target), "");
    ca::MoveHost::Options o = sending_opts(dst.accepting(), "");
    o.creds.insecure = true;
    ASSERT_EQ(src.host(std::move(o)), "");
    src.load();
    dst.load();
    ASSERT_TRUE(src.open(kTicking)) << src.status();
    src.run_own("(app-move \"boxed\")");
    ASSERT_TRUE(pump_until({&src, &dst}, [&] { return dst.status() == "open"; }))
        << posted(src.app, "was not moved");
    EXPECT_NE(posted(dst.app, "with no proof of who it is (--move-insecure)"), "");
    EXPECT_NE(posted(src.app, "(insecure: it took it with no proof)"), "");
    EXPECT_TRUE(contains(posted(dst.app, "checksum sha256:"), "matches"));
    EXPECT_TRUE(pump_until({&src, &dst}, [&] { return src.get("apps.boxed.uri").empty(); }))
        << "its entry here goes once the target has it";
  }
  {
    Ari src(dir / "src2"), dst(dir / "dst2");
    ASSERT_EQ(dst.host(target), "");
    ca::MoveHost::Options o = sending_opts(dst.accepting(), "");
    o.creds.insecure = true;
    o.test = "corrupt"; // a byte flipped after its checksum is made
    ASSERT_EQ(src.host(std::move(o)), "");
    src.load();
    dst.load();
    ASSERT_TRUE(src.open()) << src.status();
    src.run_own("(app-move \"boxed\")");
    ASSERT_TRUE(pump_until({&src, &dst}, [&] { return posted(src.app, "was not moved") != ""; }));
    EXPECT_TRUE(contains(posted(src.app, "was not moved"), "checksum mismatch"))
        << posted(src.app, "was not moved");
    EXPECT_EQ(dst.get("apps.boxed.uri"), "") << "the target opened nothing";
    EXPECT_EQ(src.status(), "open") << "it runs on here";
  }
}

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// docs/roadmap/ARIADNE_SHELL_SH17.md SH17c: a sandboxed application's programs run in its own
// process (sandbox_programs.h), its host verbs come back as calls through the shell's call gate
// (sandbox_calls.h). Against a real ari-sandbox-test, through the shell (an AppRuntime whose slot
// runs sandboxed documents in their own process):
//   - its init: and on_tick: run there, and nothing of it runs in the shell's process;
//   - every SH12 refusal holds out of process with the same text as in process;
//   - a load:'s read-write link to a read-only settings hole writes nothing of the shell's, out
//     of process as in (SH12);
//   - a granted verb works, and a withdrawn one refuses at its next call; has? follows at once;
//   - a granted data-load is checked as in process (#1758's URI and format checks, same text);
//   - each quantity of the call gate refuses its excess;
//   - (ps) is confined in it, and merged into the shell's; the shell's (kill) stops its process;
//   - a busy loop leaves the shell's frame time unchanged and posts the notice;
//   - init:'s windows are held as starting, then shown;
//   - 4.3's differences: a call where its program cannot park says it needs the shell; Quit kills
//     its spawned children with it;
//   - 5.4 a nested load:'s links behave the same out of process as in: its module reads through
//     them, the shell's writes to their targets reach it, and writes through them land where they
//     land in process, with nothing refused;
//   - SH17d-11 the action caps it asks for itself are a request, held to what the shell allows, as
//     in process, and it asks for nobody else's;
//   - SH17d-5 its rasters are painted there and shown here, at the token they have in process;
//   - SH17d-7c its streams are the shell's, opened at its calls: fed and drawn here, read by
//     stream-info there, with nothing of them in its state; bounded; closed when its process stops
//     or it quits (in process too, where they keep their descriptors).
// And, with SandboxPrograms alone (no process, no shell): its arenas (docs/roadmap/
// ARIADNE_CANVAS_CV10.md 10.3) play one frame a tick message, as they do in process.

#include "temp_path.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/arena_host.h>
#include <cvc/ariadne/arena_spec.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/conference/room_intrinsics.h>
#include <cvc/ariadne/data.h>         // DataStore: what a granted data-load bound
#include <cvc/ariadne/doc_coverage.h> // ACV-5: its process's own shard
#include <cvc/ariadne/files.h>        // picked_files: a picked file's handle
#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/sandbox.h>
#include <cvc/ariadne/sandbox_calls.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/sandbox_programs.h>
#include <cvc/ariadne/sandbox_replica.h>
#include <cvc/ariadne/stream/raster.h>
#include <cvc/ariadne/stream/stream.h>
#include <cvc/ariadne/stream/stream_channel.h>
#include <cvc/ariadne/stream/stream_registry.h>
#include <cvc/ariadne/stream/synthetic_source.h> // SH17d-7c a camera's frames, without a camera
#include <cvc/ariadne/stream_intrinsics.h>
#include <cvc/core/app.h>
#include <cvc/core/notify.h>
#include <cvc/core/process.h>
#include <cvc/core/text.h> // read_number
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h> // register_fn: test-stream-feed
#include <cvc/state/state_exec/coverage_file.h>
#include <cvc/state/state_exec/intrinsics.h> // intrinsics_context, document_scope
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <span>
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

// Whether a JSON list of pids has `pid`.
bool has_pid(const std::string &json, const std::string &pid) {
  const std::regex number("[0-9]+");
  for (auto it = std::sregex_iterator(json.begin(), json.end(), number);
       it != std::sregex_iterator(); ++it)
    if (it->str() == pid)
      return true;
  return false;
}

bool posted(cvc::app &app, const std::string &part) {
  for (const cvc::notification_entry &e : cvc::notifications(app))
    if (contains(e.text, part))
      return true;
  return false;
}

fs::path write_doc(const fs::path &dir, const std::string &name, const std::string &text) {
  fs::create_directories((dir / name).parent_path());
  std::ofstream(dir / name, std::ios::binary) << text;
  return dir / name;
}

// A backend that draws nothing, and notes the windows it was asked to draw.
struct NoteBackend : ca::Backend {
  std::set<std::string> windows;
  std::string pick; // the menu item picked this frame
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
  bool begin_window(const char *title, const char *, const ca::Size &, float, bool *) override {
    windows.insert(title ? title : "");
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
  bool menu_item_action(const char *label) override { return pick == label; }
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

const char *const kBoxed = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
state: { ticks: 0 }
init: |
  (state-set "ran" 1)
on_tick: |
  (state-set "ticks" (+ (int (state-get "ticks")) 1))
root:
  - window: Boxed
    id: main
    children:
      - text: "boxed"
)";

// A shell whose apps: slot runs sandboxed documents in their own process (`own`) or in its own
// process (SH12's sandbox, for the texts to compare with).
struct Shell {
  fs::path dir;
  cvc::app app;
  NoteBackend be;
  std::unique_ptr<ca::AppRuntime> art;
  const std::string sub = "ui.shell.includes.boxed";
  Shell(const fs::path &d, bool own, const std::vector<std::string> &verbs = {}) : dir(d) {
    art = std::make_unique<ca::AppRuntime>(app, "ui.shell");
    art->set_backend(be);
    ca::SandboxOptions o;
    o.binary = test_binary();
    art->runtime().set_sandbox_options(o);
    cvc::state &t = cvc::state::instance(app);
    t("ui.shell.settings.processes.own").value(own ? "1" : "0");
    // Enough time for a program that spawns 64 children (ariadne_sandbox_test explains).
    t("ariadne.limits.action_max_time").value(30.0);
    std::string joined;
    for (const std::string &v : verbs)
      joined += (joined.empty() ? "" : ",") + v;
    if (!joined.empty())
      t("ui.shell.apps.boxed.verbs").value(joined);
  }
  ~Shell() { art.reset(); }
  ca::Runtime &rt() { return art->runtime(); }
  void load(const std::string &shell = kShell) {
    art->load(write_doc(dir, "shell.ari", shell).string());
  }
  void frame() {
    rt().render();
    art->drain();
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
  void click_menu(const std::string &label) {
    be.pick = label;
    frame();
    be.pick.clear();
  }
  std::string status() { return val(app, "ui.shell.apps.boxed.status"); }
  std::string error() { return val(app, "ui.shell.apps.boxed.error"); }
  std::shared_ptr<ca::SandboxProcess> process() { return rt().sandbox_process(sub); }
  bool open(const std::string &doc = kBoxed) {
    const fs::path p = write_doc(dir, "apps/boxed.ari", doc);
    cvc::state::instance(app)("ui.shell.apps.boxed.uri").value(p.generic_string());
    return pump_until([&] { return status() == "open"; });
  }
  // Runs `program` in the application, as a host's program, to its end: "" or how it failed.
  std::string run(const std::string &program, int ms = 60000) {
    bool ended = false;
    std::string how = "unset";
    if (!rt().run_program_in_mount("boxed", program, [&](const std::string &h) {
          ended = true;
          how = h;
        }))
      return "not running";
    if (!pump_until([&] { return ended; }, ms))
      return "timed out";
    return how;
  }
  // What a wait on its programs has and lacks: its status, its init:'s write, its ticks, its
  // process (after a restart from `first`, whether another one runs it, and both states), and what
  // the feed says.
  std::string programs_now(const std::shared_ptr<ca::SandboxProcess> &first = nullptr) {
    const std::shared_ptr<ca::SandboxProcess> now = process();
    std::string out = "status " + status() + " (" + error() + "), ran '" + val(app, sub + ".ran") +
                      "', ticks '" + val(app, sub + ".ticks") + "', ";
    if (!now)
      out += "no process";
    else
      out += std::string(!first         ? "its process "
                         : now == first ? "still the first process "
                                        : "a new process ") +
             ca::sandbox_state_name(now->state());
    if (first)
      out += ", the first " + std::string(ca::sandbox_state_name(first->state()));
    for (const cvc::notification_entry &e : cvc::notifications(app))
      out += "\n  feed: " + e.text;
    return out;
  }
  // The shell's own processes under the application's scope.
  std::size_t shell_processes_in_app() {
    std::size_t n = 0;
    for (const se::process_info &p : app.exec_scheduler().list_processes())
      n += !se::is_finished(p.status) && contains(p.scope, "includes.boxed") ? 1 : 0;
    return n;
  }
};

// SH17d-7c the camera's synthetic path (stream-capture-camera synthetic: #t) without cvcGL: a host
// verb an application may be granted, which starts a producer here for a stream its document holds.
void register_feed_verb(cvc::app &app) {
  namespace sx = cvc::ariadne::stream;
  ca::register_action_intrinsics(
      app, "test.stream-feed",
      [](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        se::document_scope *doc = ictx.document;
        se::builtins::register_fn(
            env, "test-stream-feed", [doc](std::span<const se::value_t> args) -> se::value_t {
              const auto *token = args.empty() ? nullptr : std::get_if<std::string>(&args[0].v);
              sx::stream *s = token ? ca::document_stream(doc, *token) : nullptr;
              if (!s)
                return se::value_t(false);
              s->start_producer(
                  std::make_unique<sx::synthetic_source>(s->format().w, s->format().h, 30.0), 30.0);
              return se::value_t(true);
            });
      });
}

const std::vector<std::string> kStreamVerbs = {"stream-open", "stream-info", "stream-close",
                                               "test-stream-feed"};

struct Programs : ::testing::Test {
  fs::path dir;
  void SetUp() override {
    dir = cvc_test::own_temp_path(
        "ari_sandbox_programs_" +
        std::string(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    fs::remove_all(dir);
    fs::create_directories(dir);
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
};

} // namespace

// Its init: and on_tick: run in its process: their writes reach the shell's copy, and the shell's
// scheduler runs nothing of it.
TEST_F(Programs, ItsProgramsRunInItsProcess) {
  Shell s(dir, true);
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  ASSERT_TRUE(s.process());
  ASSERT_TRUE(s.pump_until([&] {
    return val(s.app, s.sub + ".ran") == "1" && std::atoi(val(s.app, s.sub + ".ticks").c_str()) > 3;
  })) << "ran="
      << val(s.app, s.sub + ".ran") << " ticks=" << val(s.app, s.sub + ".ticks");
  EXPECT_EQ(s.shell_processes_in_app(), 0u) << "nothing of it runs in the shell's process";
  // A program the shell starts in it runs there too, and its writes come back.
  EXPECT_EQ(s.run("(state-set \"hello\" (+ 40 2))"), "");
  EXPECT_TRUE(s.pump_until([&] { return val(s.app, s.sub + ".hello") == "42"; }));
  EXPECT_EQ(s.run("(state-set \"self\" (self-pid))"), "");
  ASSERT_TRUE(s.pump_until([&] { return !val(s.app, s.sub + ".self").empty(); }));
  const long long pid = std::atoll(val(s.app, s.sub + ".self").c_str());
  EXPECT_EQ(pid >> ca::kSandboxPidShift, s.process()->slot()) << "a pid from its own range";
  // A failure is reported as in process.
  EXPECT_TRUE(contains(s.run("(raise (ValueError \"no\"))"), "failed: ValueError: no"));
}

// ACV-5: with CVC_ARI_COVERAGE set, the application's process writes a shard of its own as it
// ends, its programs counted there (the shell counts none of them) where the shell says they are
// written: its on_tick: resident in apps/boxed.ari, started and parked on its channel.
TEST_F(Programs, ItsProcessWritesItsOwnCoverageShard) {
  const fs::path shards = dir / "shards";
  ca::set_coverage_env(shards.string());
  {
    Shell s(dir, true);
    s.load();
    ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
    ASSERT_TRUE(s.pump_until([&] { return std::atoi(val(s.app, s.sub + ".ticks").c_str()) > 3; }));
  } // the shell closes it; its process ends, then the shell's app goes
  ca::set_coverage_env(std::string());
  // Its process writes its shard as it exits, which may be a moment after the shell has gone.
  se::coverage_sum sum;
  const auto end = std::chrono::steady_clock::now() + 20s;
  for (;;) {
    sum = se::coverage_sum{};
    std::vector<std::string> errors;
    for (const se::coverage_file &f : se::read_shards(shards.string(), &errors))
      sum.add(f);
    bool child = false;
    for (const auto &[host, n] : sum.hosts())
      child = child || host.rfind("ari-sandbox", 0) == 0;
    if (child || std::chrono::steady_clock::now() > end)
      break;
    std::this_thread::sleep_for(50ms);
  }
  std::string hosts;
  for (const auto &[host, n] : sum.hosts())
    hosts += host + " ";
  ASSERT_GE(sum.shards(), 2u) << "the shell's and its process's: " << hosts;
  std::uint64_t runs = 0, parked = 0;
  for (const auto &[k, c] : sum.get("runtime"))
    if (k.kind == "program" && contains(k.file, "apps/boxed.ari")) {
      runs += c.count("runs") ? c.at("runs") : 0;
      parked += c.count("parked") ? c.at("parked") : 0;
    }
  EXPECT_GE(runs, 2u) << "its init: and its on_tick: ran in its process: " << hosts;
  EXPECT_GE(parked, 1u) << "its on_tick: waits on its channel between ticks";
}

// Every SH12 refusal holds out of process, with the same text (rule 1). Each program runs in the
// same document, in process and out, and the two runs' outcomes are compared, a pid in the text
// aside.
TEST_F(Programs, EverySH12RefusalHoldsWithTheSameText) {
  const std::vector<std::string> programs = {
      "(data-load \"d\" \"x.json\")",
      "(file-pick)",
      "(notify-list)",
      "(notify-read-all)",
      "(data-save \"x\" \"y\")",
      "(save-url \"https://x.org/a.png\")",
      "(fullscreen)",
      "(spawn-isolated \"1\")",
      "(spawn-isolated-opts (dict) \"1\")",
      "(msg-recv \"oidc#txwtf\")",
      "(msg-send \"/everyone\" \"x\")",
      "(await (dict \"__future__\" \"ari#1:shell#key\"))",
      "(msg-recv (dict \"__future__\" \"ui.shell.channels.secret\"))",
      "(with-lock \"/shell.lock\" (state-set \"held\" 1))",
      "(raise (ValueError (json-encode (list (has? \"data-load\") (has? \"notify\")"
      " (has? \"spawn-isolated\") (has? \"spawn-isolated-opts\")))))",
      "(begin (set i 0) (while (< i 100) (spawn \"(while t (await #f))\") (set i (+ i 1))))",
  };
  const auto outcomes = [&](bool own) {
    Shell s(dir, own);
    s.load();
    EXPECT_TRUE(s.open()) << s.status() << ": " << s.error();
    EXPECT_EQ(bool(s.process()), own);
    // The shell's own long-running program: a pid the application may not stop.
    ca::LaneProcess loop;
    loop.program = "(begin (state-set \"pid\" (self-pid)) (while t (await #f)))";
    loop.name = "shell-loop";
    loop.scope = "ui.shell";
    s.rt().start_process(std::move(loop));
    EXPECT_TRUE(s.pump_until([&] { return !val(s.app, "ui.shell.pid").empty(); }));
    const std::string theirs = val(s.app, "ui.shell.pid");
    std::vector<std::string> out;
    for (const std::string &p : programs)
      out.push_back(s.run(p));
    for (const char *verb : {"kill", "pause", "resume"})
      out.push_back(std::regex_replace(s.run("(" + std::string(verb) + " " + theirs + ")"),
                                       std::regex("\\b" + theirs + "\\b"),
                                       "<pid>")); // the shell's pid aside
    return out;
  };
  const std::vector<std::string> in = outcomes(false), out = outcomes(true);
  ASSERT_EQ(in.size(), out.size());
  for (std::size_t i = 0; i < in.size(); ++i) {
    EXPECT_EQ(in[i], out[i]) << (i < programs.size() ? programs[i] : "a process verb");
    EXPECT_TRUE(contains(in[i], "PermissionError") || contains(in[i], "[false,true,false,false]"))
        << "a refusal: " << in[i];
  }
}

// ariadne_sandbox_test's ALinkThroughAReadOnlyHoleDoesNotWriteItsTarget, out of process: a load:
// inside the application links what it loads read-write to its read-only settings hole. The writes
// its process makes through the link are refused where they land, the seed of a widget bound below
// the link (which the shell draws, from its copy) is refused as in process, and the shell's setting
// is as it was.
TEST_F(Programs, ALinkThroughAReadOnlyHoleDoesNotWriteItsTargetOutOfProcess) {
  const char *const shell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
shares:
  settings:
    theme: settings.theme
state:
  settings.theme: light
root:
  - mounts: apps
    processes: { bind: settings.processes }
    grants: [access.settings.read]
)";
  write_doc(dir, "apps/inner.ari", R"(meta: { name: Inner, min_libcvc: "0.0.0" }
root:
  - checkbox: mine
    bind: own.flag
    def: true
  - checkbox: theirs
    bind: s.flag
    def: true
)");
  Shell s(dir, true);
  cvc::state &tree = cvc::state::instance(s.app);
  tree("ui.shell.apps.boxed.grants").value("access.settings.read");
  s.load(shell);
  const char *const boxed = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
requires: [{name: access.settings.read, optional: true}]
state: { mine: m }
root:
  - load: ./inner.ari
    as: inner
    link:
      s: { to: host.settings.theme, mode: rw }
      own: mine
)";
  ASSERT_TRUE(s.open(boxed)) << s.status() << ": " << s.error();
  ASSERT_TRUE(s.process()) << "in a process of its own";
  const std::string hole = s.sub + ".host.settings.theme";
  ASSERT_TRUE(s.pump_until([&] {
    cvc::state *l = tree.findDescendant(s.sub + ".includes.inner.s");
    cvc::state *h = tree.findDescendant(hole);
    return l && l->isLink() && h && h->isLink() && val(s.app, s.sub + ".mine.flag") == "1";
  })) << "the hole, the load:'s links, and its widgets drawn";
  const ca::SandboxReplica *r = s.rt().sandbox_replica(s.sub);
  ASSERT_TRUE(r);
  const std::uint64_t refused0 = r->stats().refused;
  std::uint64_t writes = 0;
  for (const std::string program :
       {"(state-set \"includes.inner.s\" \"dark\")", "(state-set \"includes.inner.s.x\" \"1\")"}) {
    EXPECT_EQ(s.run(program), "") << program << ": taken in its process";
    ++writes;
    EXPECT_TRUE(s.pump_until([&] { return r->stats().refused >= refused0 + writes; }, 30000))
        << program << ": refused " << r->stats().refused - refused0;
  }
  EXPECT_EQ(val(s.app, "ui.shell.settings.theme"), "light") << "the shell's setting is as it was";
  EXPECT_EQ(tree.findDescendant("ui.shell.settings.theme.x"), nullptr) << "nothing below it";
  EXPECT_EQ(tree.findDescendant("ui.shell.settings.theme.flag"), nullptr) << "nor its seed";
  EXPECT_EQ(s.run("(state-set \"includes.inner.own\" \"x\")"), "");
  EXPECT_TRUE(s.pump_until([&] { return val(s.app, s.sub + ".mine") == "x"; }, 30000))
      << "the read-write link to its own key writes it: " << r->stats().last_refusal;
}

// A granted verb works; a grant withdrawn while a program runs refuses at its next call, with
// SH12's text; has? follows the grant at once (4.3).
TEST_F(Programs, AGrantedVerbWorksAndAWithdrawnOneRefusesAtItsNextCall) {
  Shell s(dir, true, {"notify-list"});
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  EXPECT_EQ(s.run("(begin (notify \"from the box\") (state-set \"seen\" (length (notify-list)))"
                  " (state-set \"has\" (has? \"notify-list\")))"),
            "");
  EXPECT_TRUE(s.pump_until([&] { return !val(s.app, s.sub + ".seen").empty(); }));
  EXPECT_EQ(val(s.app, s.sub + ".has"), "true");
  EXPECT_TRUE(posted(s.app, "from the box")) << "notify is a call, posted by the shell";
  // A program that waits, then calls it again; meanwhile the grant is withdrawn.
  bool ended = false;
  std::string how;
  ASSERT_TRUE(s.rt().run_program_in_mount(
      "boxed",
      "(begin (state-set \"waiting\" 1) (while (= (state-get \"go\") nil) (await #f))"
      " (state-set \"has_after\" (has? \"notify-list\")) (notify-list))",
      [&](const std::string &h) {
        ended = true;
        how = h;
      }));
  ASSERT_TRUE(s.pump_until([&] { return val(s.app, s.sub + ".waiting") == "1"; }));
  ca::ScopePrincipal who = ca::scope_principal(s.app, s.sub);
  who.host_verbs.clear();
  ASSERT_EQ(ca::set_scope_principal(s.app, s.sub, who), "");
  for (int i = 0; i < 5; ++i) // the new description reaches its process
    s.frame();
  cvc::state::instance(s.app)(s.sub + ".go").value("1");
  ASSERT_TRUE(s.pump_until([&] { return ended; }));
  EXPECT_TRUE(contains(how, "PermissionError: notify-list: a sandboxed document (" + who.principal))
      << how;
  EXPECT_EQ(val(s.app, s.sub + ".has_after"), "false") << "has? followed the withdrawal";
}

// A granted (data-load) is checked out of process as in process (#1758): its call comes back to the
// shell, whose data-load refuses a URI outside its directory and a format off the list with the
// same text, binds nothing for them, and loads one on the list.
TEST_F(Programs, AGrantedDataLoadIsCheckedOutOfProcessAsInProcess) {
  write_doc(dir, "secret.json", "{}");
  write_doc(dir, "apps/m.vtk", "# vtk DataFile Version 3.0\n");
  write_doc(dir, "apps/t.json", "{\"a\": 1}");
  const std::vector<std::string> programs = {
      "(data-load \"out\" \"../secret.json\")",
      "(data-load \"vtk\" \"m.vtk\")",
      "(data-load \"t\" \"t.json\")",
  };
  const auto outcomes = [&](bool own) {
    Shell s(dir, own, {"data-load"});
    s.load();
    EXPECT_TRUE(s.open()) << s.status() << ": " << s.error();
    EXPECT_EQ(bool(s.process()), own);
    std::vector<std::string> out;
    for (const std::string &p : programs)
      out.push_back(s.run(p));
    const std::shared_ptr<ca::DataStore> data = ca::DataStore::of(s.app);
    EXPECT_TRUE(data->resolve(s.sub + ".data.out").empty()) << "nothing was bound";
    EXPECT_TRUE(data->resolve(s.sub + ".data.vtk").empty()) << "nothing was bound";
    EXPECT_TRUE(data->wait(s.sub + ".data.t", 10))
        << (own ? "out of" : "in")
        << " process, the one on the list loads: " << val(s.app, s.sub + ".data.t.status") << " "
        << val(s.app, s.sub + ".data.t.error");
    return out;
  };
  const std::vector<std::string> in = outcomes(false), out = outcomes(true);
  ASSERT_EQ(in.size(), out.size());
  for (std::size_t i = 0; i < in.size(); ++i)
    EXPECT_EQ(in[i], out[i]) << programs[i];
  EXPECT_TRUE(contains(out[0], "PermissionError: data-load: ")) << out[0];
  EXPECT_TRUE(contains(out[0], "outside its own directory")) << out[0];
  EXPECT_TRUE(contains(out[1], "'m.vtk' is a .vtk file")) << out[1];
  EXPECT_EQ(out[2], "") << "the one on the list is called";
}

// 4.5 the call gate's checks, each refusing its excess.
// SH17d-5 its raster is painted in its process, not by calls, and shown here: the shell's registry
// has it at the token it has in process, with the pixels it painted, and the shell's copy of the
// application holds nothing of it (a raster the shell painted keeps its frames at its token), with
// nothing refused. A mirror refuses there. Closed, it goes here too.
TEST_F(Programs, ARasterIsPaintedInItsProcessAndShownHere) {
  namespace sx = cvc::ariadne::stream;
  Shell s(dir, true);
  ca::register_stream_intrinsics(s.app);
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  ASSERT_TRUE(s.process());
  const std::string token = s.sub + ".streams.board";
  EXPECT_EQ(s.run("(let ((r (raster-open (dict \"id\" \"board\" \"w\" 64 \"h\" 32))))"
                  " (raster-fill r (list 0 0 64 32) (list 255 0 0 255))"
                  " (raster-fill r (list 8 4 2 2) (list 0 0 255 255)) (raster-publish r)"
                  " (state-set \"token\" (get-attr r \"token\"))"
                  " (state-set \"mirror\" (get-attr (raster-open (dict \"id\" \"m\" \"w\" 4"
                  " \"h\" 4 \"mirror\" \"out\")) \"error\")))"),
            "");
  ASSERT_TRUE(s.pump_until([&] { return val(s.app, s.sub + ".token") == token; }))
      << val(s.app, s.sub + ".token");
  EXPECT_TRUE(contains(val(s.app, s.sub + ".mirror"), "keeps no mirror"))
      << val(s.app, s.sub + ".mirror");
  sx::stream_channel *ch = nullptr;
  ASSERT_TRUE(s.pump_until(
      [&] { return (ch = sx::stream_registry::for_app(s.app).lookup(token)) != nullptr; }));
  EXPECT_EQ(ch->format().codec, sx::kRasterCodec);
  std::shared_ptr<sx::subscription> sub = ch->subscribe(sx::deliver_mode::ring, 8);
  ASSERT_NE(sub, nullptr);
  sx::raster_canvas c;
  ASSERT_TRUE(s.pump_until([&] {
    sx::frame_ptr f;
    while (sub->try_pop(f)) {
      sx::raster_frame_view v;
      if (sx::decode_raster_frame(f->data, f->size, v))
        c.apply(v);
    }
    return c.synced() && c.image().width() == 64;
  })) << "a key frame of its picture, for a subscriber that joins";
  const std::uint8_t *px = c.image().data();
  EXPECT_EQ(px[0], 255);
  EXPECT_EQ(px[(4 * 64 + 8) * 4 + 2], 255) << "the blue square it painted";
  const std::vector<std::string> kids = cvc::state::instance(s.app)(s.sub).childNames();
  EXPECT_EQ(std::count(kids.begin(), kids.end(), "streams"), 0) << "not painted by the shell";
  const ca::SandboxReplica *r = s.rt().sandbox_replica(s.sub);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;
  EXPECT_EQ(s.run("(raster-close \"" + token + "\")"), "");
  EXPECT_TRUE(s.pump_until([&] { return !sx::stream_registry::for_app(s.app).lookup(token); }));
  EXPECT_EQ(s.status(), "open");
}

TEST(SandboxCallGate, EachQuantityRefusesItsExcess) {
  ca::ScopePrincipal who;
  who.principal = "file:/tmp/apps";
  who.host_verbs = {"ws-open", "ws-close"};
  ca::SandboxCallGate gate;
  const auto t0 = std::chrono::steady_clock::now();
  // A verb it may not call, with SH12's text.
  auto no = gate.admit(who, "notify-list", 10, t0);
  ASSERT_TRUE(no);
  EXPECT_EQ(no->cls, "PermissionError");
  EXPECT_EQ(no->message, ca::sandbox_verb_refusal(who.principal, "notify-list"));
  // Arguments past 64 KiB.
  no = gate.admit(who, "notify", ca::kSandboxCallArgsMax + 1, t0);
  ASSERT_TRUE(no);
  EXPECT_TRUE(contains(no->message, "more than 64 KiB")) << no->message;
  EXPECT_EQ(gate.admit(who, "notify", ca::kSandboxCallArgsMax, t0), std::nullopt);
  gate.answered("notify", true);
  // 32 in flight.
  for (int i = 0; i < 32; ++i)
    ASSERT_EQ(gate.admit(who, "notify", 10, t0 + 2s), std::nullopt) << i;
  no = gate.admit(who, "notify", 10, t0 + 2s);
  ASSERT_TRUE(no);
  EXPECT_TRUE(contains(no->message, "resource_exhausted: 32 calls in flight")) << no->message;
  for (int i = 0; i < 32; ++i)
    gate.answered("notify", true);
  // 100 a second: the 101st within the second is refused; a second later it is admitted.
  for (int i = 0; i < 68; ++i) {
    ASSERT_EQ(gate.admit(who, "notify", 10, t0 + 2s), std::nullopt) << i;
    gate.answered("notify", true);
  }
  no = gate.admit(who, "notify", 10, t0 + 2s);
  ASSERT_TRUE(no);
  EXPECT_TRUE(contains(no->message, "resource_exhausted: 100 calls in a second")) << no->message;
  EXPECT_EQ(gate.admit(who, "notify", 10, t0 + 3s), std::nullopt);
  gate.answered("notify", true);
  // 8 WebSockets open: a 9th ws-open is refused until one closes.
  for (int i = 0; i < 8; ++i) {
    ASSERT_EQ(gate.admit(who, "ws-open", 10, t0 + 5s), std::nullopt) << i;
    gate.answered("ws-open", true);
  }
  no = gate.admit(who, "ws-open", 10, t0 + 5s);
  ASSERT_TRUE(no);
  EXPECT_TRUE(contains(no->message, "resource_exhausted: 8 WebSockets open")) << no->message;
  ASSERT_EQ(gate.admit(who, "ws-close", 10, t0 + 5s), std::nullopt);
  gate.answered("ws-close", true);
  EXPECT_EQ(gate.admit(who, "ws-open", 10, t0 + 5s), std::nullopt);
}

// ... and through the shell: past 32 calls in flight, the rest are refused, named.
TEST_F(Programs, CallsPastThe32InFlightAreRefused) {
  Shell s(dir, true, {"slow-echo", "slow-echo-async"});
  s.art->register_async_verb("slow-echo", [] {
    std::this_thread::sleep_for(300ms); // in flight across frames
    return std::string("echoed");
  });
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  EXPECT_EQ(s.run("(begin (set fs (list)) (set i 0)"
                  " (while (< i 40) (set fs (append fs (slow-echo-async))) (set i (+ i 1)))"
                  " (state-set \"ok\" 0) (state-set \"refused\" 0)"
                  " (for f fs (try (begin (await f) (state-incr \"ok\" 1))"
                  "   (catch (Exception e) (state-incr \"refused\" 1)"
                  "     (state-set \"why\" (get-attr e \"message\")))))"
                  " (state-set \"done\" 1))"),
            "");
  ASSERT_TRUE(s.pump_until([&] { return val(s.app, s.sub + ".done") == "1"; }));
  EXPECT_EQ(val(s.app, s.sub + ".ok"), "32");
  EXPECT_EQ(val(s.app, s.sub + ".refused"), "8");
  EXPECT_TRUE(contains(val(s.app, s.sub + ".why"), "resource_exhausted: 32 calls in flight"))
      << val(s.app, s.sub + ".why");
}

// 4.4 (ps) in it lists its own processes alone; the shell's (ps) has them too, and the shell's
// (kill) stops one.
TEST_F(Programs, PsIsConfinedAndMergedAndTheShellsKillStopsOne) {
  Shell s(dir, true);
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  ca::LaneProcess loop;
  loop.program = "(begin (state-set \"pid\" (self-pid)) (while t (await #f)))";
  loop.name = "shell-loop";
  loop.scope = "ui.shell";
  s.rt().start_process(std::move(loop));
  ASSERT_TRUE(s.pump_until([&] { return !val(s.app, "ui.shell.pid").empty(); }));
  const std::string theirs = val(s.app, "ui.shell.pid");
  EXPECT_EQ(s.run("(begin (state-set \"child\" (spawn \"(while t (await #f))\"))"
                  " (state-set \"pids\" (json-encode (collections.map (ps) (lambda (r)"
                  " (get-attr r \"pid\"))))))"),
            "");
  ASSERT_TRUE(s.pump_until([&] { return !val(s.app, s.sub + ".pids").empty(); }));
  const std::string child = val(s.app, s.sub + ".child");
  EXPECT_FALSE(has_pid(val(s.app, s.sub + ".pids"), theirs)) << "not the shell's";
  EXPECT_TRUE(has_pid(val(s.app, s.sub + ".pids"), child)) << val(s.app, s.sub + ".pids");
  // The shell's (ps) merges the rows its process pushed (at most twice a second).
  const auto shell_ps = [&] {
    bool ended = false;
    s.rt().run_program("(state-set \"all\" (json-encode (collections.map (ps) (lambda (r)"
                       " (get-attr r \"pid\")))))",
                       [&](const std::string &) { ended = true; });
    s.pump_until([&] { return ended; });
    return val(s.app, "ui.shell.all");
  };
  ASSERT_TRUE(s.pump_until([&] { return has_pid(shell_ps(), child); }, 20000)) << shell_ps();
  EXPECT_TRUE(has_pid(shell_ps(), theirs));
  // processes.ari's Kill: the shell's (kill PID) on its process.
  bool ended = false;
  s.rt().run_program("(state-set \"killed\" (kill " + child + "))",
                     [&](const std::string &) { ended = true; });
  ASSERT_TRUE(s.pump_until([&] { return ended; }));
  EXPECT_EQ(val(s.app, "ui.shell.killed"), "true");
  EXPECT_TRUE(s.pump_until([&] { return !has_pid(shell_ps(), child); }, 20000)) << shell_ps();
}

// A busy loop in it leaves the shell's frame time as it was, and its budget's notice is posted.
TEST_F(Programs, ABusyLoopLeavesTheShellsFrameAndPostsTheNotice) {
  Shell s(dir, true);
  s.load();
  ASSERT_TRUE(s.open(R"(meta: { name: Busy, min_libcvc: "0.0.0" }
on_tick: |
  (set n 0)
  (while t (set n (+ n 1)))
root:
  - text: busy
)")) << s.status()
     << ": " << s.error();
  std::vector<double> frames;
  double clock = 100.0;
  bool noticed = false;
  for (int i = 0; i < 400 && !noticed; ++i) {
    clock += 0.05;
    s.rt().set_frame_clock(clock);
    const auto t0 = std::chrono::steady_clock::now();
    s.frame();
    frames.push_back(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
    noticed = posted(s.app, "is using all the time it is allowed");
    std::this_thread::sleep_for(5ms);
  }
  EXPECT_TRUE(noticed) << "its budget's notice";
  std::sort(frames.begin(), frames.end());
  EXPECT_LT(frames[frames.size() / 2], 0.02) << "the shell's frame holds";
  bool found = false;
  for (const ca::Runtime::MountState &m : s.rt().mounts())
    if (m.as == "boxed") {
      found = true;
      EXPECT_GT(m.steps, 0u) << "its process's readings";
    }
  EXPECT_TRUE(found);
}

// 4.3 init:'s windows wait as starting while it runs in its process, then show. Its init: is long
// enough for frames to see it starting, and well inside the 5 s an init: may run in a debug build
// too (where 400000 turns went past it and init: was stopped before its write).
TEST_F(Programs, InitsWindowsAreHeldThenShown) {
  Shell s(dir, true);
  s.load();
  const fs::path p = write_doc(dir, "apps/boxed.ari", R"(meta: { name: Slow, min_libcvc: "0.0.0" }
init: |
  (set i 0)
  (while (< i 10000) (set i (+ i 1)))
  (state-set "ran" 1)
root:
  - window: Slow window
    id: main
    children:
      - text: slow
)");
  cvc::state::instance(s.app)("ui.shell.apps.boxed.uri").value(p.generic_string());
  // Its window, whatever its badge adds to the title ("not isolated" where the OS does not confine
  // its process, 4.7).
  const auto shown = [&] {
    for (const std::string &t : s.be.windows)
      if (t.starts_with("Slow window"))
        return true;
    return false;
  };
  bool held = false;
  ASSERT_TRUE(s.pump_until([&] {
    if (s.process() && s.status() == "starting" && !val(s.app, s.sub + ".ran").size()) {
      held = held || !shown();
      s.be.windows.clear();
    }
    return val(s.app, s.sub + ".ran") == "1" && s.status() == "open";
  })) << s.status()
      << ": " << s.error();
  EXPECT_TRUE(held) << "its window waited while its init: ran";
  s.be.windows.clear();
  ASSERT_TRUE(s.pump_until(shown));
}

// SH17d-8 (coordinator 2026-12-19) init: runs to run_init's caps (10M steps, 5 s) and draws on no
// frame budget, in its process as in the shell's. One that needs more steps than a frame has (a
// document from a file's 20000) runs to its end and is never held; one that never ends is stopped
// at those caps, and says so in the same words, both ways. The busy one is sized in steps, several
// frames' worth and no more, so a slow debug build on a loaded runner ends it far inside run_init's
// 5 s too (60000 turns, near a million steps, went past it there). The endless one
// ends on whichever cap comes first, and the test asks only that it ended.
TEST_F(Programs, ItsInitRunsToRunInitsCapsAsInTheShellsProcess) {
  const std::uint64_t frame = ca::Runtime::default_mount_budget("file:").steps;
  ASSERT_GT(frame, 0u);
  // A turn of its loop is 16 steps: frame / 3 turns is about five frames' steps.
  const std::string busy = "meta: { name: Busy, min_libcvc: \"0.0.0\" }\n"
                           "init: |\n"
                           "  (set i 0)\n"
                           "  (while (< i " +
                           std::to_string(frame / 3) +
                           ") (set i (+ i 1)))\n"
                           "  (state-set \"steps\" (step-count))\n"
                           "  (state-set \"ran\" 1)\n"
                           "root:\n  - text: busy\n";
  const std::string endless = "meta: { name: Endless, min_libcvc: \"0.0.0\" }\n"
                              "init: |\n"
                              "  (set i 0)\n"
                              "  (while 1 (set i (+ i 1)))\n"
                              "root:\n  - text: endless\n";
  const std::string stopped = "ari: mount init at 'ui.shell.includes.boxed': ari: init: script did "
                              "not complete normally";
  for (const bool own : {false, true}) {
    SCOPED_TRACE(own ? "in its own process" : "in the shell's");
    {
      Shell s(dir / (own ? "busy_own" : "busy_here"), own);
      s.load();
      ASSERT_TRUE(s.open(busy)) << s.status() << ": " << s.error();
      ASSERT_TRUE(s.pump_until([&] { return val(s.app, s.sub + ".ran") == "1"; }));
      const std::uint64_t steps = std::stoull("0" + val(s.app, s.sub + ".steps"));
      EXPECT_GT(steps, 2 * frame) << "more than a frame's steps";
      EXPECT_LT(steps, 10 * frame) << "and several frames', not millions";
      EXPECT_EQ(s.process() != nullptr, own);
      bool found = false;
      for (const ca::Runtime::MountState &m : s.rt().mounts())
        if (m.scope == s.sub) {
          found = true;
          EXPECT_FALSE(m.held) << "its init: is on no frame budget";
          EXPECT_EQ(m.holds, 0u);
        }
      EXPECT_TRUE(found);
      EXPECT_FALSE(posted(s.app, "did not complete"));
    }
    {
      Shell s(dir / (own ? "endless_own" : "endless_here"), own);
      s.load();
      const fs::path doc = write_doc(s.dir, "apps/boxed.ari", endless);
      cvc::state::instance(s.app)("ui.shell.apps.boxed.uri").value(doc.generic_string());
      EXPECT_TRUE(s.pump_until([&] { return posted(s.app, stopped); }, 60000))
          << "stopped at run_init's caps, as in the shell's process";
    }
  }
}

// SH17d-8 (coordinator 2026-12-19, Joe can say no) its program closes its own window and picks its
// own tab set's tab, in its process as in the shell's: the last write the shell applies wins. In
// its process, a window its document does not give, and another leaf of its own window's, stay
// the shell's.
TEST_F(Programs, ItsOwnWindowsOpenAndTabAreItsAsInTheShellsProcess) {
  const std::string doc = R"(meta: { name: Windows, min_libcvc: "0.0.0" }
root:
  - window: Main window
    id: main
    children:
      - tabs: Pages
        id: pages
        options: [One, Two]
)";
  for (const bool own : {false, true}) {
    SCOPED_TRACE(own ? "in its own process" : "in the shell's");
    Shell s(dir / (own ? "own" : "here"), own);
    s.load();
    ASSERT_TRUE(s.open(doc)) << s.status() << ": " << s.error();
    EXPECT_EQ(s.process() != nullptr, own);
    // The shell's values first (as drawing seeds them; this backend draws no window's body).
    const std::string tree = s.sub + ".tree.";
    cvc::state::instance(s.app)(tree + "main.open").value("1");
    cvc::state::instance(s.app)(tree + "pages.tab").value("One");
    s.frame();
    ASSERT_EQ(s.run(R"((state-set "tree.main.open" 0) (state-set "tree.pages.tab" "Two"))"), "");
    EXPECT_TRUE(s.pump_until([&] {
      return val(s.app, tree + "main.open") == "0" && val(s.app, tree + "pages.tab") == "Two";
    })) << val(s.app, tree + "main.open")
        << " " << val(s.app, tree + "pages.tab");
    if (!own)
      continue;
    const ca::SandboxReplica *r = s.rt().sandbox_replica(s.sub);
    ASSERT_TRUE(r);
    EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;
    ASSERT_EQ(s.run(R"((state-set "tree.other.open" 0) (state-set "tree.main.raise" 1))"), "");
    EXPECT_TRUE(s.pump_until([&] {
      const ca::SandboxReplicaStats st = r->stats();
      const auto it = st.refused_by.find("a key the shell owns (tree)");
      return it != st.refused_by.end() && it->second == 2;
    })) << r->stats().last_refusal;
    EXPECT_EQ(val(s.app, tree + "other.open"), "");
    EXPECT_NE(val(s.app, tree + "main.raise"), "1");
  }
}

// SH17d-11 the action caps it asks for itself (its own ariadne.limits.action_max_*, ARIADNE_SPEC.md
// 7.5) count as they do in the shell's process: once the shell lets it set them, up to the shell's
// most, and never past the shell's own. It writes nobody else's: another application's, the root's
// or the shell's leaves for it. The loop fits in 5000 steps and not in 100 (as in
// AriadneMounts.AnEntrysActionCapsAreItsOuterDocumentsToGive); time is no cap here.
TEST_F(Programs, ItsOwnActionCapsAreARequestAsInTheShellsProcess) {
  const std::string loop =
      "(begin (set i 0) (while (< i 200) (set i (+ i 1))) (state-set \"r\" (str i)))";
  const std::string caps = ".ariadne.limits.";
  std::map<bool, std::vector<std::string>> attempts; // how its writes elsewhere ended, each way
  for (const bool own : {false, true}) {
    SCOPED_TRACE(own ? "in its own process" : "in the shell's");
    Shell s(dir / (own ? "own" : "here"), own);
    s.load();
    cvc::state &t = cvc::state::instance(s.app);
    const std::string root = "ariadne.limits.action_max_steps";
    const std::string leaf = "ui.shell.apps.boxed.limits.action_max_steps";
    const std::string most = "ui.shell.apps.boxed.limits.own_max.action_max_steps";
    t(root).value(std::string("0"));
    t(leaf).value(std::string("100"));
    ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
    ASSERT_EQ(s.process() != nullptr, own);
    // Its program asks for `value`: whether that reached the shell's tree.
    const auto asks = [&](const std::string &cap, const std::string &value) {
      EXPECT_EQ(s.run("(state-set \"ariadne.limits." + cap + "\" \"" + value + "\")"), "") << cap;
      const bool there = s.pump_until([&] { return val(s.app, s.sub + caps + cap) == value; });
      EXPECT_TRUE(there) << cap << "='" << val(s.app, s.sub + caps + cap) << "', not '" << value
                         << "'";
      return there;
    };
    const auto killed = [&] { return contains(s.run(loop), "max_steps_exceeded"); };
    const auto finishes = [&] { return s.run(loop).empty(); };

    EXPECT_TRUE(killed()) << "the shell's 100";
    ASSERT_TRUE(asks("action_max_steps", "5000"));
    EXPECT_TRUE(killed()) << "asked, and not allowed to set it";
    t(most).value(std::string("6000"));
    EXPECT_TRUE(finishes()) << "allowed up to 6000, its 5000 count";
    ASSERT_TRUE(asks("action_max_steps", "100"));
    EXPECT_TRUE(killed()) << "its own 100";
    ASSERT_TRUE(asks("action_max_steps", "0"));
    EXPECT_TRUE(finishes()) << "no cap asked: the 6000";
    ASSERT_TRUE(asks("action_max_steps", ""));
    EXPECT_TRUE(killed()) << "nothing asked: the shell's 100 again";

    // A request above the most does not raise it, nor does one above the shell's own cap.
    t(most).value(std::string("100"));
    for (const char *more : {"5000", "0"}) {
      ASSERT_TRUE(asks("action_max_steps", more));
      EXPECT_TRUE(killed()) << more << ", held to the most, 100";
    }
    t(most).value(std::string("6000"));
    t(root).value(std::string("100"));
    ASSERT_TRUE(asks("action_max_steps", "5000"));
    EXPECT_TRUE(killed()) << "the shell has 100 itself";
    t(root).value(std::string("0"));
    EXPECT_TRUE(finishes());

    // The other two reach the shell the same way.
    ASSERT_TRUE(asks("action_max_time", "5"));
    ASSERT_TRUE(asks("action_max_memory", "1048576"));
    if (const ca::SandboxReplica *r = own ? s.rt().sandbox_replica(s.sub) : nullptr)
      EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;

    // Nobody else's: another application's request, its own most and leaf, and the root's.
    const fs::path other = write_doc(s.dir, "apps/other.ari", kBoxed);
    t("ui.shell.apps.other.uri").value(other.generic_string());
    ASSERT_TRUE(s.pump_until([&] { return val(s.app, "ui.shell.apps.other.status") == "open"; }))
        << val(s.app, "ui.shell.apps.other.error");
    for (const std::string &key :
         {std::string("ui.shell.includes.other.ariadne.limits.action_max_steps"),
          std::string("ui.shell.apps.other.limits.own_max.action_max_steps"), most, leaf, root}) {
      const std::string before = val(s.app, key);
      attempts[own].push_back(s.run("(state-set \"/" + key + "\" \"77\")"));
      for (int i = 0; i < 20; ++i)
        s.frame();
      EXPECT_EQ(val(s.app, key), before) << key;
    }
  }
  EXPECT_EQ(attempts[false], attempts[true]) << "ended the same way in both";
}

// 4.3: where its program cannot park (a generator's body), a host verb says it needs the shell.
TEST_F(Programs, ACallWhereItCannotParkSaysItNeedsTheShell) {
  Shell s(dir, true);
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  EXPECT_TRUE(contains(s.run("(next (generator (lambda () (yield (notify \"x\")))))"),
                       "RuntimeError: notify: it needs the shell, and the program cannot wait for "
                       "it here"));
}

// 4.3: Quit kills its spawned children with it (in process they lived until Close).
TEST_F(Programs, QuitKillsItsSpawnedChildren) {
  Shell s(dir, true);
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  EXPECT_EQ(s.run("(state-set \"child\" (spawn \"(while t (begin (state-incr \\\"beats\\\" 1)"
                  " (await #f)))\"))"),
            "");
  ASSERT_TRUE(s.pump_until([&] { return std::atoi(val(s.app, s.sub + ".beats").c_str()) > 2; }));
  const auto p = s.process();
  ASSERT_TRUE(p);
  s.click_menu("Quit Boxed"); // the shell's Apps menu
  ASSERT_TRUE(s.pump_until([&] { return p->state() == ca::SandboxState::stopped; }, 30000))
      << s.status();
  const std::string beats = val(s.app, s.sub + ".beats");
  for (int i = 0; i < 20; ++i)
    s.frame();
  EXPECT_EQ(val(s.app, s.sub + ".beats"), beats) << "its child went with its process";
}

// Restart (the shell's Apps menu): its state goes, another process starts, and its init: and
// on_tick: run again there. While its process is starting again, nothing of it runs in the shell's
// process, on any frame (its programs wait for the new one).
TEST_F(Programs, ARestartRunsItAgainInANewProcessAndNeverHere) {
  Shell s(dir, true);
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  ASSERT_TRUE(s.pump_until([&] { return std::atoi(val(s.app, s.sub + ".ticks").c_str()) > 3; }))
      << s.programs_now();
  const auto first = s.process();
  ASSERT_TRUE(first);
  cvc::state::instance(s.app)(s.sub + ".note").value("before");
  s.click_menu("Restart Boxed");
  std::size_t here = 0;
  ASSERT_TRUE(s.pump_until([&] {
    here = std::max(here, s.shell_processes_in_app());
    return s.process() && s.process() != first && val(s.app, s.sub + ".ran") == "1" &&
           std::atoi(val(s.app, s.sub + ".ticks").c_str()) > 3;
  })) << s.programs_now(first);
  EXPECT_EQ(here, 0u) << "nothing of it ran in the shell's process";
  EXPECT_EQ(first->state(), ca::SandboxState::stopped);
  EXPECT_EQ(val(s.app, s.sub + ".note"), "") << "its state went with the restart";
}

// ── SH17c-3: files, SH14's one-second rule, signals and shutdown, hot reload ──────────────────

// 4.5 a name an application gives a file the user saves is made safe for any file system.
TEST(SandboxCallGate, ANameForASavedFileIsCleaned) {
  EXPECT_EQ(ca::sandbox_clean_file_name("photo.png"), "photo.png");
  EXPECT_EQ(ca::sandbox_clean_file_name("../../etc/passwd"), "_.._etc_passwd");
  EXPECT_EQ(ca::sandbox_clean_file_name("C:\\Windows\\x.dll"), "C__Windows_x.dll");
  EXPECT_EQ(ca::sandbox_clean_file_name("a\x01"
                                        "b"),
            "a_b");
  EXPECT_EQ(ca::sandbox_clean_file_name("con"), "_con");
  EXPECT_EQ(ca::sandbox_clean_file_name("NUL.txt"), "_NUL.txt");
  EXPECT_EQ(ca::sandbox_clean_file_name("com7.log"), "_com7.log");
  EXPECT_EQ(ca::sandbox_clean_file_name("console.txt"), "console.txt");
  EXPECT_EQ(ca::sandbox_clean_file_name(" .hidden. "), "hidden");
  const std::string longer = std::string(300, 'a');
  EXPECT_EQ(ca::sandbox_clean_file_name(longer).size(), 255u);
  std::string accents;
  for (int i = 0; i < 200; ++i)
    accents += "\xC3\xA9"; // é, two bytes each
  const std::string cut = ca::sandbox_clean_file_name(accents);
  EXPECT_LE(cut.size(), 255u);
  EXPECT_EQ(cut.size() % 2, 0u) << "cut at a whole character";
  EXPECT_TRUE(ca::sandbox_file_handle("file:12"));
  EXPECT_FALSE(ca::sandbox_file_handle("file:"));
  EXPECT_FALSE(ca::sandbox_file_handle("file:1x"));
}

// 4.5 a picked file is a capability: its calls may name only the files the shell gave it, and
// they are let go when its process stops.
TEST_F(Programs, APickedFileIsACapability) {
  Shell s(dir, true, {"give-file", "file-info"});
  std::string given;
  s.art->register_function("give-file", [&](se::call_args) -> se::value_t {
    given = ca::picked_files(s.app).add(ca::memory_file_source("notes.txt", "hello"));
    return se::value_t(given);
  });
  const std::string other = ca::picked_files(s.app).add(ca::memory_file_source("x.txt", "secret"));
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  EXPECT_TRUE(contains(s.run("(file-info \"" + other + "\")"),
                       "PermissionError: file-info: the file '" + other +
                           "' is not one this application was given"));
  EXPECT_EQ(s.run("(begin (set h (give-file)) (state-set \"name\" (get-attr (file-info h) "
                  "\"name\")))"),
            "");
  ASSERT_TRUE(s.pump_until([&] { return !val(s.app, s.sub + ".name").empty(); }));
  EXPECT_EQ(val(s.app, s.sub + ".name"), "notes.txt");
  ASSERT_TRUE(ca::picked_files(s.app).find(given));
  const auto p = s.process();
  s.click_menu("Quit Boxed");
  ASSERT_TRUE(s.pump_until([&] { return p->state() == ca::SandboxState::stopped; }));
  EXPECT_TRUE(s.pump_until([&] { return !ca::picked_files(s.app).find(given); }))
      << "let go with its process";
  EXPECT_TRUE(ca::picked_files(s.app).find(other)) << "another's stays";
}

// SH14's one-second rule is the shell's: a request.open with no input of the user's before it is
// dropped, out of process as in process.
TEST_F(Programs, ARequestOpenWithNoInputBeforeItIsDropped) {
  const char *const shell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
menubar:
  - menu: File
    items:
      - menu_item: Nothing
        on: (+ 1 1)
root:
  - mounts: apps
    grants:
      grant: [request.open]
    processes: { bind: settings.processes }
)";
  const char *const doc = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
requires: [{name: request.open, optional: true}]
root:
  - text: boxed
)";
  write_doc(dir, "apps/other.ari", "meta: { name: Other, min_libcvc: \"0.0.0\" }\nroot: []\n");
  std::string why[2];
  for (const bool own : {false, true}) {
    Shell s(dir, own);
    s.load(shell);
    ASSERT_TRUE(s.open(doc)) << s.status() << ": " << s.error();
    EXPECT_EQ(bool(s.process()), own);
    EXPECT_EQ(s.run("(begin (set r (app-open \"other.ari\")) (state-set \"why\" (get-attr r "
                    "\"error\")))"),
              "");
    ASSERT_TRUE(s.pump_until([&] { return !val(s.app, s.sub + ".why").empty(); }));
    why[own] = val(s.app, s.sub + ".why");
  }
  EXPECT_TRUE(contains(why[1], "dropped: the shell takes a request to open a document only within "
                               "a second of the requester's own input"))
      << why[1];
  EXPECT_EQ(why[0], why[1]);
}

const char *const kSignalShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    grants:
      grant: [delegate.signals]
    processes: { bind: settings.processes }
)";

// 4.8 a SIGTERM to the shell reaches a granted application's handler in its process, which the
// shell waits for (up to 2 s), then its process goes.
TEST_F(Programs, ASigtermReachesItsHandlerThenItsProcessGoes) {
  Shell s(dir, true);
  s.load(kSignalShell);
  ASSERT_TRUE(s.open(R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
requires: [delegate.signals]
on_signal: |
  (set i 0)
  (while (< i 50) (set i (+ i 1)))
  (state-set "saved" (get-attr event "signal"))
root:
  - text: boxed
)")) << s.status()
     << ": " << s.error();
  const auto p = s.process();
  ASSERT_TRUE(p);
  EXPECT_FALSE(s.rt().post_signal("SIGTERM", "os")) << "the host's default still ends the shell";
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_TRUE(s.rt().finish_signals(2.0)) << "its handler ended in time";
  EXPECT_LT(std::chrono::steady_clock::now() - t0, 2s);
  EXPECT_TRUE(s.pump_until([&] { return val(s.app, s.sub + ".saved") == "SIGTERM"; }, 5000))
      << "what it saved reached the shell's copy";
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 10.0));
  EXPECT_TRUE(contains(p->reason(), "closed")) << p->reason();
}

// ... and one whose handler does not end within the 2 s is killed.
TEST_F(Programs, AHandlerThatRunsPastTwoSecondsIsKilled) {
  Shell s(dir, true);
  // Its handler waits a frame at a time and never ends on its own: no step cap. The default 5000
  // steps are about 1000 turns, which finish_signals' 2 ms ticks reach in 1.5 s on Linux, where the
  // cap, not the 2 s, would end it.
  cvc::state::instance(s.app)("ariadne.limits.action_max_steps").value(std::string("0"));
  s.load(kSignalShell);
  ASSERT_TRUE(s.open(R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
requires: [delegate.signals]
on_signal: |
  (while t (await #f))
root:
  - text: boxed
)")) << s.status()
     << ": " << s.error();
  const auto p = s.process();
  ASSERT_TRUE(p);
  s.rt().post_signal("SIGTERM", "os");
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_FALSE(s.rt().finish_signals(2.0));
  const double waited =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_GE(waited, 1.9);
  EXPECT_LT(waited, 4.0);
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 10.0));
  EXPECT_TRUE(contains(p->reason(), "ran past 2")) << p->reason();
}

// Hot reload: its document changed on disk is parsed again (the host's watch). A change that leaves
// its on_tick: and functions: as they were keeps its resident running, the same process; a changed
// functions: reaches its process as a new define (and restarts the resident, as in process: it is
// keyed by its functions and its body).
TEST_F(Programs, HotReloadSendsANewDefineAndKeepsAnUnchangedResident) {
  const auto doc = [](int answer, const std::string &label) {
    return std::string(R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
functions: |
  (defun answer () )") +
           std::to_string(answer) + R"()
on_tick: |
  (state-set "rpid" (self-pid))
  (state-incr "ticks" 1)
root:
  - text: )" +
           label + "\n";
  };
  Shell s(dir, true);
  s.load();
  ASSERT_TRUE(s.open(doc(1, "one"))) << s.status() << ": " << s.error();
  ASSERT_TRUE(s.pump_until([&] { return !val(s.app, s.sub + ".rpid").empty(); }));
  const std::string rpid = val(s.app, s.sub + ".rpid");
  const auto p = s.process();
  const fs::path file = dir / "apps" / "boxed.ari";
  const auto rewrite = [&](const std::string &text) {
    const auto was = fs::last_write_time(file);
    std::ofstream(file, std::ios::binary) << text;
    fs::last_write_time(file, was + 5s); // seen as changed
    return s.rt().reload_mounts_if_changed();
  };
  // Its widgets changed, its programs did not: its resident runs on.
  ASSERT_TRUE(rewrite(doc(1, "two"))) << "the host's watch saw it change";
  int ticks = std::atoi(val(s.app, s.sub + ".ticks").c_str());
  ASSERT_TRUE(
      s.pump_until([&] { return std::atoi(val(s.app, s.sub + ".ticks").c_str()) > ticks + 3; }));
  EXPECT_EQ(val(s.app, s.sub + ".rpid"), rpid) << "its resident runs on";
  // Its functions: changed: the new one reaches its process.
  EXPECT_EQ(s.run("(state-set \"a\" (answer))"), "");
  ASSERT_TRUE(s.pump_until([&] { return val(s.app, s.sub + ".a") == "1"; }));
  ASSERT_TRUE(rewrite(doc(2, "two")));
  ASSERT_TRUE(s.pump_until([&] {
    s.run("(state-set \"a\" (answer))", 5000);
    return val(s.app, s.sub + ".a") == "2";
  })) << "the new functions: reached its process";
  EXPECT_EQ(s.process(), p) << "in the same process";
}

// 5.4 a nested load:'s links behave the same out of process as in. Its module reads through them
// (a read-write one to a key, a read-only one to a subtree); the shell's write to a target reaches
// its read; the application's writes through them land where they land in process (on the target
// through the read-write one, on the link node's own value and children through the read-only
// one); and nothing is refused. The same document runs in process and out, and what each run
// sees, and what it leaves in the shell's tree, are compared.
TEST_F(Programs, ANestedLoadsLinksBehaveTheSameOutOfProcess) {
  const char *const nested = R"(meta: { name: Boxed, min_libcvc: "0.0.0" }
state: { counter: 1, prefs: { color: red } }
root:
  - window: Boxed
    id: main
    children:
      - text: "boxed"
  - load: ./inner.ari
    as: inner
    link:
      count: counter
      cfg: { to: prefs, mode: ro }
)";
  write_doc(dir, "apps/inner.ari", R"(meta: { name: Inner, min_libcvc: "0.0.0" }
on_tick: |
  (state-set "seen" (state-get "count"))
  (state-set "color" (state-get "cfg.color"))
root:
  - text: inner
)");
  const auto outcomes = [&](bool own) {
    Shell s(dir, own);
    s.load();
    std::vector<std::string> out;
    EXPECT_TRUE(s.open(nested)) << s.status() << ": " << s.error();
    EXPECT_EQ(bool(s.process()), own);
    const std::string in = s.sub + ".includes.inner";
    const auto seen = [&](const std::string &v) {
      return s.pump_until([&] { return val(s.app, in + ".seen") == v; }, 30000);
    };
    // What the shell has of it, when a step fails: its mounts' warnings and its keys.
    const auto shown = [&] {
      std::string out;
      for (const ca::Runtime::MountState &m : s.rt().mounts())
        for (const std::string &w : m.warnings)
          out += "\n  warning (" + m.scope + "): " + w;
      cvc::state::instance(s.app)(s.sub).traverse(
          [&](std::string path) { out += "\n  " + path + " = " + val(s.app, path); });
      return out;
    };
    // Its module reads through both links.
    EXPECT_TRUE(seen("1")) << "seen=" << val(s.app, in + ".seen") << shown();
    EXPECT_TRUE(s.pump_until([&] { return val(s.app, in + ".color") == "red"; }, 30000));
    // The shell writes a target (as a widget bound to it would): the read follows.
    cvc::state::instance(s.app)(s.sub + ".counter").value("7");
    EXPECT_TRUE(seen("7")) << "seen=" << val(s.app, in + ".seen");
    // The application writes through them.
    out.push_back(s.run("(state-set \"includes.inner.count\" 8)"));
    out.push_back(s.run("(state-set \"includes.inner.cfg.color\" \"blue\")"));
    out.push_back(s.run("(state-set \"includes.inner.cfg\" \"mine\")"));
    EXPECT_TRUE(seen("8")) << "seen=" << val(s.app, in + ".seen");
    // What a program reads there, through them and not.
    out.push_back(s.run("(raise (ValueError (json-encode (list (state-get \"includes.inner.count\")"
                        " (state-get \"includes.inner.cfg.color\") (state-get \"counter\")"
                        " (state-get \"prefs.color\") (state-get \"includes.inner.color\")))))"));
    // What the shell's tree holds.
    for (const std::string key :
         {s.sub + ".counter", s.sub + ".prefs.color", in + ".cfg", in + ".cfg.color", in + ".seen"})
      out.push_back(key.substr(s.sub.size()) + "=" + val(s.app, key));
    cvc::state *count = cvc::state::instance(s.app).findDescendant(in + ".count");
    out.push_back(count && count->isLink() ? count->linkTarget().substr(s.sub.size()) : "no link");
    if (own) {
      const ca::SandboxReplica *r = s.rt().sandbox_replica(s.sub);
      EXPECT_TRUE(r);
      if (r) {
        EXPECT_EQ(r->links().size(), 2u);
        EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;
      }
    }
    EXPECT_FALSE(posted(s.app, "refused")) << "nothing was refused";
    return out;
  };
  const std::vector<std::string> in = outcomes(false), out = outcomes(true);
  ASSERT_EQ(in.size(), out.size());
  for (std::size_t i = 0; i < in.size(); ++i)
    EXPECT_EQ(in[i], out[i]) << i;
  // And each is what the tree does in process.
  ASSERT_EQ(in.size(), 10u);
  EXPECT_EQ(in[0], "");
  EXPECT_EQ(in[1], "");
  EXPECT_EQ(in[2], "");
  EXPECT_TRUE(contains(in[3], "[\"8\",\"red\",\"8\",\"red\",\"red\"]")) << in[3];
  EXPECT_EQ(in[4], ".counter=8");
  EXPECT_EQ(in[5], ".prefs.color=red");
  EXPECT_EQ(in[6], ".includes.inner.cfg=mine") << "the read-only link's own value";
  EXPECT_EQ(in[7], ".includes.inner.cfg.color=blue") << "its own child";
  EXPECT_EQ(in[8], ".includes.inner.seen=8");
  EXPECT_EQ(in[9], ".counter");
}

// ── SH17d-7c its streams ─────────────────────────────────────────────────────────────────────────

// A stream it opens is the shell's, opened at its call: a producer here feeds it (as a camera's
// would), a consumer here draws it, and stream-info from its process says so. It keeps no
// descriptor: nothing of it is in the shell's copy of the application or crosses into its process's
// tree, and the replica refused nothing. Closed from there, it goes here.
TEST_F(Programs, ItsStreamsAreTheShellsAndNothingOfThemCrossesIntoItsTree) {
  namespace sx = cvc::ariadne::stream;
  Shell s(dir, true, kStreamVerbs);
  ca::register_stream_intrinsics(s.app);
  register_feed_verb(s.app);
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  ASSERT_TRUE(s.process());
  const std::string token = s.sub + ".streams.cam";
  const std::string open_and_feed =
      "(let ((h (stream-open (dict \"id\" \"cam\" \"w\" 64 \"h\" 32))))"
      " (state-set \"token\" (get-attr h \"token\"))"
      " (state-set \"fed\" (if (test-stream-feed (get-attr h \"token\")) \"yes\" \"no\")))";
  EXPECT_EQ(s.run(open_and_feed), "");
  ASSERT_TRUE(s.pump_until([&] { return val(s.app, s.sub + ".token") == token; }))
      << val(s.app, s.sub + ".token");
  EXPECT_EQ(val(s.app, s.sub + ".fed"), "yes");
  sx::stream_channel *ch = sx::stream_registry::for_app(s.app).lookup(token);
  ASSERT_NE(ch, nullptr) << "the shell's";
  // At the depth its pool was sized for (stream-open's subscriber_depth, 3).
  std::shared_ptr<sx::subscription> sub = ch->subscribe(sx::deliver_mode::ring, 3);
  ASSERT_NE(sub, nullptr);
  sx::frame_ptr f;
  ASSERT_TRUE(s.pump_until([&] { return sub->try_pop(f); })) << "its frames, drawn here";
  EXPECT_EQ(f->size, 64u * 32u * 4u);
  const std::string info = "(let ((i (stream-info \"" + token + "\")))" +
                           " (state-set \"live\" (if (get-attr i \"live\") \"yes\" \"no\"))"
                           " (state-set \"published\" (get-attr i \"published\"))"
                           " (state-set \"seen\" (if (state-exists \"streams.cam\") \"yes\""
                           " \"no\")))";
  EXPECT_EQ(s.run(info), "");
  ASSERT_TRUE(s.pump_until([&] { return val(s.app, s.sub + ".live") == "yes"; }))
      << val(s.app, s.sub + ".live");
  EXPECT_GT(std::atoi(val(s.app, s.sub + ".published").c_str()), 0);
  EXPECT_EQ(val(s.app, s.sub + ".seen"), "no") << "nothing of it in its process's tree";
  const std::vector<std::string> kids = cvc::state::instance(s.app)(s.sub).childNames();
  EXPECT_EQ(std::count(kids.begin(), kids.end(), "streams"), 0) << "nor in the shell's copy";
  const ca::SandboxReplica *r = s.rt().sandbox_replica(s.sub);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->stats().refused, 0u) << r->stats().last_refusal;
  EXPECT_EQ(s.run("(stream-close \"" + token + "\")"), "");
  EXPECT_TRUE(s.pump_until([&] { return !sx::stream_registry::for_app(s.app).lookup(token); }));
}

// Its streams go with its process: when it stops on its own, their producers stop and they close
// here, and the shell holds none for it.
TEST_F(Programs, ItsStreamsCloseWhenItsProcessStops) {
  namespace sx = cvc::ariadne::stream;
  Shell s(dir, true, kStreamVerbs);
  ca::register_stream_intrinsics(s.app);
  register_feed_verb(s.app);
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  const std::string token = s.sub + ".streams.cam";
  EXPECT_EQ(s.run("(test-stream-feed (get-attr (stream-open (dict \"id\" \"cam\" \"w\" 16 \"h\""
                  " 16)) \"token\"))"),
            "");
  ASSERT_TRUE(s.pump_until([&] { return sx::stream_registry::for_app(s.app).lookup(token); }));
  ASSERT_TRUE(s.process()->send(se::make_dict({{"k", se::value_t(std::string("test.crash"))}})));
  ASSERT_TRUE(s.pump_until([&] { return s.status() == "stopped"; })) << s.status();
  EXPECT_EQ(sx::stream_registry::for_app(s.app).lookup(token), nullptr);
  EXPECT_TRUE(ca::scope_streams(&s.rt().document_scope(), s.sub).empty());
}

// ... and when it quits, which ends its process.
TEST_F(Programs, ItsStreamsCloseWhenItQuits) {
  namespace sx = cvc::ariadne::stream;
  Shell s(dir, true, kStreamVerbs);
  ca::register_stream_intrinsics(s.app);
  register_feed_verb(s.app);
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  const auto p = s.process();
  ASSERT_TRUE(p);
  const std::string token = s.sub + ".streams.cam";
  EXPECT_EQ(s.run("(test-stream-feed (get-attr (stream-open (dict \"id\" \"cam\" \"w\" 16 \"h\""
                  " 16)) \"token\"))"),
            "");
  ASSERT_TRUE(s.pump_until([&] { return sx::stream_registry::for_app(s.app).lookup(token); }));
  s.click_menu("Quit Boxed");
  EXPECT_TRUE(s.pump_until([&] { return !sx::stream_registry::for_app(s.app).lookup(token); }));
  EXPECT_TRUE(ca::scope_streams(&s.rt().document_scope(), s.sub).empty());
  EXPECT_TRUE(s.pump_until([&] { return p->state() == ca::SandboxState::stopped; }, 30000));
}

// What it opens is bounded as its rasters are: a picture within the sandbox's caps, at most
// kSandboxStreamsMax open at once, and their frames within kSandboxStreamBytes. Each refusal says
// why, and what it opened stays.
TEST_F(Programs, WhatItOpensIsBounded) {
  Shell s(dir, true, kStreamVerbs);
  ca::register_stream_intrinsics(s.app);
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  const auto open = [&](const std::string &id, const std::string &opts) {
    const std::string key = "e_" + id;
    const std::string how = s.run("(let ((h (stream-open (dict \"id\" \"" + id + "\" " + opts +
                                  "))))" + " (state-set \"" + key +
                                  "\" (if (get-attr h \"ok\") \"ok\" (get-attr h \"error\"))))");
    if (!how.empty())
      return how;
    s.pump_until([&] { return !val(s.app, s.sub + "." + key).empty(); });
    return val(s.app, s.sub + "." + key);
  };
  const std::string wide = open("wide", "\"w\" 9000 \"h\" 10");
  EXPECT_TRUE(contains(wide, "a 9000 x 10 stream is past the 8192 a side")) << wide;
  // 4096 x 4096 RGBA is 64 MiB a frame; two subscribers' rings and the producer's are 10 frames.
  const std::string deep = open("deep", "\"w\" 4096 \"h\" 4096 \"expected_subscribers\" 2");
  EXPECT_TRUE(contains(deep, "would hold 640 MiB of frames, past the 512 MiB")) << deep;
  for (std::size_t i = 0; i < ca::kSandboxStreamsMax; ++i)
    EXPECT_EQ(open("s" + std::to_string(i), "\"w\" 16 \"h\" 16"), "ok") << i;
  const std::string more = open("more", "\"w\" 16 \"h\" 16");
  EXPECT_TRUE(contains(more, "has 32 streams open, the most one in its own process may")) << more;
  EXPECT_EQ(ca::scope_streams(&s.rt().document_scope(), s.sub).size(), ca::kSandboxStreamsMax);
}

// In the shell's process (its own process off) its scope is no process's: its stream keeps its
// descriptor in its state as before, and is not bounded so; it goes when it quits, its descriptor
// saying so.
TEST_F(Programs, InProcessItsStreamsKeepTheirDescriptorAndGoWhenItQuits) {
  namespace sx = cvc::ariadne::stream;
  Shell s(dir, false, kStreamVerbs);
  ca::register_stream_intrinsics(s.app);
  register_feed_verb(s.app);
  s.load();
  ASSERT_TRUE(s.open()) << s.status() << ": " << s.error();
  EXPECT_FALSE(s.process());
  const std::string token = s.sub + ".streams.cam";
  EXPECT_EQ(s.run("(test-stream-feed (get-attr (stream-open (dict \"id\" \"cam\" \"w\" 9000"
                  " \"h\" 10)) \"token\"))"),
            "");
  ASSERT_TRUE(s.pump_until([&] { return sx::stream_registry::for_app(s.app).lookup(token); }));
  EXPECT_EQ(val(s.app, token), "live") << "its descriptor";
  s.click_menu("Quit Boxed");
  EXPECT_TRUE(s.pump_until([&] { return !sx::stream_registry::for_app(s.app).lookup(token); }))
      << "closed when it quit";
  EXPECT_EQ(val(s.app, token), "closed");
}

// ── its arenas ──────────────────────────────────────────────────────────────────────────────────

namespace {

const char *const kGame = "ui.shell.includes.game";
const char *const kInner = "ui.shell.includes.game.includes.inner"; // a document it mounts
const char *const kGameRoom = "local:ui:shell:includes:game";       // a mount's room, by its scope
constexpr double kFrame = 1.0 / 60.0;
// Level 1 of the generator's default seed (arena_levels_test.cpp pins its rows).
const char *const kLevel1 = "6eba073629c378b2d14bbe79e03a996a869ced28081738c517a63f0df7f3b5a7";

ca::Value scalar(std::string text) {
  ca::Value v;
  v.scalar = std::move(text);
  return v;
}
ca::Value list_of(const std::vector<std::string> &texts) {
  ca::Value v;
  v.kind = ca::Value::Kind::Sequence;
  for (const std::string &t : texts)
    v.items.push_back(scalar(t));
  return v;
}
ca::Value map_of(std::vector<ca::Value::Entry> entries) {
  ca::Value v;
  v.kind = ca::Value::Kind::Map;
  v.entries = std::move(entries);
  return v;
}
// Four bots and quick balls, launched after a quarter of a second: they reach level 1's bricks
// within 1.4 s of the start, and the lowest rows break at one hit.
ca::Value bots_block() {
  return map_of(
      {{"kind", scalar("bricks@1")},
       {"bots", list_of({"1", "2", "3", "4"})},
       {"rules", map_of({{"ball_speed", scalar("18")}, {"autolaunch_s", scalar("0.25")}})},
       {"draw", map_of({{"bind", scalar("board")}})}});
}
// The user alone, whose ball leaves the paddle only when launched.
ca::Value player_block() {
  return map_of({{"kind", scalar("bricks@1")},
                 {"rules", map_of({{"autolaunch_s", scalar("0")}})},
                 {"draw", map_of({{"bind", scalar("board")}})}});
}

// The process's side with no process: an app of its own for the replica, each message handed in as
// its pipe hands them, and what it would send kept. When it runs is the test's to say.
struct Child {
  cvc::app app;
  std::vector<se::value_t> sent;
  std::string why;
  std::int64_t frame = 0;
  std::unique_ptr<ca::SandboxPrograms> programs; // goes before the app
  Child() {
    programs = std::make_unique<ca::SandboxPrograms>(
        app, kGame,
        [this](const se::value_t &m) {
          sent.push_back(m);
          return true;
        },
        std::make_shared<std::atomic<int>>((1 << ca::kSandboxPidShift) + 1));
  }
  bool give(const se::value_t &msg) {
    const se::value_t got = ca::decode_sandbox_control(ca::encode_sandbox_control(msg));
    why.clear();
    return programs->on_control(ca::sandbox_kind(got), got, why);
  }
  bool arena(const std::string &scope, const ca::Value *block,
             const std::vector<ca::arena::level> &levels = {}) {
    return give(ca::arena_message(scope, block, levels));
  }
  void ticks(int n, double dt) {
    for (int i = 0; i < n; ++i)
      EXPECT_TRUE(give(se::make_dict(
          {{"k", se::value_t("tick")}, {"frame", se::value_t(++frame)}, {"dt", se::value_t(dt)}})))
          << why;
  }
  bool kill(const std::string &scope) {
    return give(se::make_dict({{"k", se::value_t("kill")}, {"scope", se::value_t(scope)}}));
  }
  void put(const std::string &path, const std::string &value) {
    cvc::state::instance(app)(path).value(value);
  }
  std::vector<se::value_t> said(const std::string &kind) const {
    std::vector<se::value_t> out;
    for (const se::value_t &m : sent)
      if (ca::sandbox_kind(m) == kind)
        out.push_back(m);
    return out;
  }
  std::vector<std::string> warnings() const {
    std::vector<std::string> out;
    for (const se::value_t &m : said("warn")) {
      const se::value_t text = ca::sandbox_field(m, "text");
      const auto *t = std::get_if<std::string>(&text.v);
      out.push_back(t ? *t : std::string("a warn with no text"));
    }
    return out;
  }
};

// The same game played in process, as AppRuntime plays one: what the child's has to look like.
struct Alone {
  cvc::app app;
  std::unique_ptr<ca::arena_host> host;
  Alone(const std::string &scope, const ca::Value &block,
        const std::vector<ca::arena::level> &levels = {}) {
    const auto spec = std::make_shared<ca::arena_spec>();
    std::vector<std::string> warnings;
    EXPECT_TRUE(ca::parse_arena_spec(block, *spec, warnings)) << ::testing::PrintToString(warnings);
    ca::arena_host::options opt;
    opt.scope = scope;
    opt.levels = levels;
    std::string why;
    host = ca::arena_host::make(app, spec, std::move(opt), &why);
    EXPECT_TRUE(host) << why;
  }
  void frames(int n, double dt) {
    for (int i = 0; host && i < n; ++i)
      host->frame(dt);
  }
  std::uint32_t broken() const {
    std::uint32_t n = 0;
    if (host && host->game())
      for (const ca::arena::seat &t : host->game()->state().seats)
        n += t.bricks;
    return n;
  }
};

// What an arena keeps in its document's scope, by path: its canvas and its status.
std::map<std::string, std::string> picture(cvc::app &app, const std::string &scope) {
  std::map<std::string, std::string> out;
  for (const char *part : {".board", ".arena"})
    if (cvc::state *n = cvc::state::instance(app).findDescendant(scope + part))
      n->traverse([&](std::string path) { out[path] = val(app, path); });
  return out;
}

// The numbers of a list a canvas reads: "x,y,x,y".
std::vector<double> numbers(const std::string &text) {
  std::vector<double> out;
  std::string_view rest(text);
  while (!rest.empty()) {
    double v = 0.0;
    const std::size_t n = cvc::text::read_number(rest, v);
    if (n > 0)
      out.push_back(v);
    rest.remove_prefix(n > 0 ? n : 1);
  }
  return out;
}

} // namespace

// A tick is a frame of its `dt`: after as many, the child's game is where the one in process is,
// leaf for leaf, bricks broken. It plays in the room a mount has, which it leaves before its app
// goes.
TEST(SandboxArena, PlaysAFrameATickAsInProcess) {
  Child c;
  const ca::Value block = bots_block();
  Alone alone(kGame, block);
  ASSERT_TRUE(alone.host);
  ASSERT_TRUE(c.arena(kGame, &block)) << c.why;
  EXPECT_TRUE(picture(c.app, kGame).empty()) << "nothing plays before a tick";
  c.ticks(1, 0.0); // the first plays the start, whatever its time
  c.programs->run();
  alone.frames(1, 0.0);
  EXPECT_EQ(val(c.app, std::string(kGame) + ".arena.status.digest"), kLevel1);
  EXPECT_EQ(picture(c.app, kGame), picture(alone.app, kGame));
  const std::vector<cvc::ariadne::conference::room_participant> here =
      cvc::ariadne::conference::room_roster(c.app, kGameRoom);
  ASSERT_EQ(here.size(), 1u);
  EXPECT_EQ(here[0].pid, "you");
  for (int i = 0; i < 240; ++i) {
    c.ticks(1, kFrame);
    c.programs->run();
  }
  alone.frames(240, kFrame);
  EXPECT_GT(alone.broken(), 0u);
  EXPECT_EQ(picture(c.app, kGame), picture(alone.app, kGame));
  EXPECT_EQ(c.said("ack").size(), 241u) << "each tick is still answered";
  EXPECT_EQ(c.warnings(), std::vector<std::string>());
  c.programs.reset();
  EXPECT_TRUE(cvc::ariadne::conference::room_roster(c.app, kGameRoom).empty());
}

// Ticks the pipe brings together are a frame each, not one for the run() that follows them.
TEST(SandboxArena, TicksThatComeTogetherEachPlay) {
  Child c;
  const ca::Value block = bots_block();
  Alone alone(kGame, block);
  ASSERT_TRUE(alone.host);
  ASSERT_TRUE(c.arena(kGame, &block)) << c.why;
  c.ticks(1, 0.0);
  c.programs->run();
  for (int i = 0; i < 30; ++i) {
    c.ticks(2, kFrame);
    c.programs->run();
  }
  alone.frames(1, 0.0);
  alone.frames(60, kFrame);
  EXPECT_EQ(picture(c.app, kGame), picture(alone.app, kGame));
  alone.frames(1, kFrame);
  EXPECT_NE(picture(c.app, kGame), picture(alone.app, kGame)) << "a frame more shows";
}

// Each tick plays with the keys written before it: a launch pressed for one tick and let go for
// the next, both there before the process runs, still launches.
TEST(SandboxArena, APressAndItsReleaseBeforeOneRunLaunch) {
  Child c;
  const ca::Value block = player_block();
  const std::string scope = kGame, keys = scope + ".ariadne.input.keys",
                    ball = scope + ".board.shapes.balls.at";
  c.put(scope + ".ariadne.input.on", "1");
  c.put(keys, "[]");
  ASSERT_TRUE(c.arena(scope, &block)) << c.why;
  c.ticks(1, 0.0);
  c.programs->run();
  ASSERT_EQ(val(c.app, scope + ".arena.status.seats.s4"), "you");
  std::vector<double> at = numbers(val(c.app, ball));
  ASSERT_EQ(at.size(), 2u) << val(c.app, ball);
  EXPECT_NEAR(at[1], 1.75, 1e-9) << "held on the goalie's paddle";
  c.put(keys, "[\"Space\"]");
  c.ticks(1, kFrame);
  c.put(keys, "[]");
  c.ticks(1, kFrame);
  c.programs->run();
  c.ticks(30, kFrame);
  at = numbers(val(c.app, ball));
  ASSERT_EQ(at.size(), 2u) << val(c.app, ball);
  EXPECT_GT(at[1], 5.0) << "half a second up, at 11 a second";
}

// A tick that says no time is one of none: the game stands still, and goes on with the next.
TEST(SandboxArena, ATickWithoutATimeMovesNothing) {
  Child c;
  const ca::Value block = bots_block();
  ASSERT_TRUE(c.arena(kGame, &block)) << c.why;
  c.ticks(1, 0.0);
  c.ticks(60, kFrame); // the balls are in flight
  const std::map<std::string, std::string> before = picture(c.app, kGame);
  ASSERT_FALSE(before.empty());
  for (int i = 0; i < 3; ++i)
    ASSERT_TRUE(c.give(
        se::make_dict({{"k", se::value_t("tick")}, {"frame", se::value_t(std::int64_t{100 + i})}})))
        << c.why;
  EXPECT_EQ(picture(c.app, kGame), before);
  c.ticks(1, kFrame);
  EXPECT_NE(picture(c.app, kGame), before);
}

// kill {scope} ends the arenas at the scope and under it, and no other; one sent again plays.
TEST(SandboxArena, KillEndsTheArenasAtAndUnderAScope) {
  Child c;
  const ca::Value block = bots_block();
  ASSERT_TRUE(c.arena(kGame, &block)) << c.why;
  ASSERT_TRUE(c.arena(kInner, &block)) << c.why;
  c.ticks(1, 0.0);
  c.ticks(60, kFrame);
  std::map<std::string, std::string> outer = picture(c.app, kGame), inner = picture(c.app, kInner);
  ASSERT_FALSE(outer.empty());
  ASSERT_FALSE(inner.empty());
  ASSERT_TRUE(c.kill(kInner)) << c.why;
  c.ticks(1, kFrame);
  EXPECT_NE(picture(c.app, kGame), outer) << "the one above plays on";
  EXPECT_EQ(picture(c.app, kInner), inner);
  ASSERT_TRUE(c.arena(kInner, &block)) << c.why;
  c.ticks(1, kFrame);
  EXPECT_NE(picture(c.app, kInner), inner) << "a new game";
  c.ticks(60, kFrame);
  outer = picture(c.app, kGame);
  inner = picture(c.app, kInner);
  ASSERT_TRUE(c.kill(kGame)) << c.why;
  c.ticks(1, kFrame);
  EXPECT_EQ(picture(c.app, kGame), outer);
  EXPECT_EQ(picture(c.app, kInner), inner);
}

// A second order is another game in the first one's place and its room, here on a hand-made level;
// one without a block ends it and leaves what it drew.
TEST(SandboxArena, ASecondOrderReplacesTheFirst) {
  Child c;
  const ca::Value first = bots_block();
  ca::Value second = bots_block();
  second.entries.emplace_back("levels", map_of({{"rows", scalar("mine")}}));
  std::vector<ca::arena::level> mine(1);
  std::string why;
  ASSERT_TRUE(
      ca::arena::parse_level_rows({"............", "............", "............", "............",
                                   "............", "............", "............", "....1111...."},
                                  mine[0], &why))
      << why;
  ASSERT_TRUE(c.arena(kGame, &first)) << c.why;
  c.ticks(1, 0.0);
  c.ticks(60, kFrame);
  const std::string digest = std::string(kGame) + ".arena.status.digest";
  ASSERT_EQ(val(c.app, digest), kLevel1);
  ASSERT_TRUE(c.arena(kGame, &second, mine)) << c.why;
  c.ticks(1, 0.0);
  c.ticks(30, kFrame);
  EXPECT_EQ(val(c.app, digest), mine[0].digest);
  Alone alone(kGame, second, mine);
  ASSERT_TRUE(alone.host);
  alone.frames(1, 0.0);
  alone.frames(30, kFrame);
  EXPECT_EQ(picture(c.app, kGame), picture(alone.app, kGame)) << "the first plays no more";
  EXPECT_EQ(cvc::ariadne::conference::room_roster(c.app, kGameRoom).size(), 1u);
  EXPECT_TRUE(cvc::ariadne::conference::room_roster(c.app, std::string(kGameRoom) + "-2").empty())
      << "the first had left its room when the second came";
  const std::map<std::string, std::string> left = picture(c.app, kGame);
  ASSERT_TRUE(c.arena(kGame, nullptr)) << c.why;
  c.ticks(2, kFrame);
  EXPECT_EQ(picture(c.app, kGame), left);
  EXPECT_TRUE(cvc::ariadne::conference::room_roster(c.app, kGameRoom).empty());
  EXPECT_EQ(c.warnings(), std::vector<std::string>());
}

// While its document's init: runs no tick plays it: its game starts at the first one after.
TEST(SandboxArena, ItWaitsForAnInitOverItsScope) {
  Child c;
  const ca::Value block = bots_block();
  const std::string scope = kGame;
  ASSERT_TRUE(c.give(se::make_dict({{"k", se::value_t("scope")},
                                    {"scope", se::value_t(scope)},
                                    {"owner", se::value_t("ari#1:shell")},
                                    {"root", se::value_t("ui.shell")},
                                    {"principal", se::value_t("local")}})))
      << c.why;
  ASSERT_TRUE(c.give(se::make_dict({{"k", se::value_t("start")},
                                    {"id", se::value_t(std::int64_t{7})},
                                    {"kind", se::value_t("init")},
                                    {"scope", se::value_t(scope)},
                                    {"source", se::value_t("(state-set \"ran\" 1)")}})))
      << c.why;
  ASSERT_TRUE(c.arena(scope, &block)) << c.why;
  c.ticks(1, 0.0); // the init: has not had a run yet
  c.ticks(1, kFrame);
  EXPECT_TRUE(picture(c.app, scope).empty());
  for (int i = 0; i < 1000 && c.said("ended").empty(); ++i)
    c.programs->run();
  ASSERT_EQ(c.said("ended").size(), 1u);
  ASSERT_EQ(val(c.app, scope + ".ran"), "1");
  c.ticks(1, kFrame);
  Alone alone(scope, block);
  ASSERT_TRUE(alone.host);
  alone.frames(1, kFrame);
  EXPECT_EQ(picture(c.app, scope), picture(alone.app, scope)) << "its first frame, not its third";
}

// A block with no game here is one warning that says whose, and no error: the process answers its
// ticks, and plays the next block. A key the block is played without is the shell's to warn of.
TEST(SandboxArena, ABlockItCannotPlayWarnsAndTheLinkLives) {
  Child c;
  const ca::Value bad =
      map_of({{"kind", scalar("chess@9")}, {"draw", map_of({{"bind", scalar("b")}})}});
  EXPECT_TRUE(c.arena(kGame, &bad)) << c.why;
  ASSERT_EQ(c.warnings().size(), 1u);
  EXPECT_TRUE(contains(c.warnings()[0], "'" + std::string(kGame) + "'")) << c.warnings()[0];
  EXPECT_TRUE(contains(c.warnings()[0], "bricks@1")) << "what it runs: " << c.warnings()[0];
  c.ticks(2, kFrame);
  c.programs->run();
  EXPECT_EQ(c.said("ack").size(), 1u);
  EXPECT_TRUE(picture(c.app, kGame).empty());
  ca::Value odd = bots_block();
  odd.entries.emplace_back("colour", scalar("blue"));
  EXPECT_TRUE(c.arena(kGame, &odd)) << c.why;
  c.ticks(1, 0.0);
  EXPECT_EQ(val(c.app, std::string(kGame) + ".arena.status.digest"), kLevel1);
  EXPECT_EQ(c.warnings().size(), 1u) << c.warnings().back();
}

// An arena is played at the application's scope or under it. Any other is refused as a start for a
// scope it was not told of is: a protocol error, which closes the pipe.
TEST(SandboxArena, AScopeOutsideTheApplicationIsRefused) {
  Child c;
  const ca::Value block = bots_block();
  for (const char *scope : {"ui.shell.includes.gamer", "ui.shell.includes", "ui.shell", "other"}) {
    EXPECT_FALSE(c.arena(scope, &block)) << scope;
    EXPECT_TRUE(contains(c.why, scope)) << c.why;
  }
  EXPECT_FALSE(c.give(se::make_dict({{"k", se::value_t("arena")}}))) << "nor one that names none";
  EXPECT_FALSE(c.why.empty());
  c.ticks(2, kFrame);
  EXPECT_TRUE(picture(c.app, "ui.shell.includes.gamer").empty());
  EXPECT_TRUE(picture(c.app, "other").empty());
}

// A game that throws ends with one warning, and neither the ticks nor the other games with it.
TEST(SandboxArena, OneThatThrowsStopsAndTheOthersPlayOn) {
  Child c;
  const ca::Value block = bots_block();
  ASSERT_TRUE(c.arena(kGame, &block)) << c.why;
  ASSERT_TRUE(c.arena(kInner, &block)) << c.why;
  // Its room's lanes cannot be written: the first frame's throws.
  cvc::state::instance(c.app)("conf.rooms." + std::string(kGameRoom) + ".arena.lanes")
      .readOnly(true);
  c.ticks(1, 0.0);
  c.ticks(60, kFrame);
  ASSERT_EQ(c.warnings().size(), 1u) << ::testing::PrintToString(c.warnings());
  EXPECT_TRUE(contains(c.warnings()[0], "'" + std::string(kGame) + "'")) << c.warnings()[0];
  Alone alone(kInner, block);
  ASSERT_TRUE(alone.host);
  alone.frames(1, 0.0);
  alone.frames(60, kFrame);
  EXPECT_EQ(picture(c.app, kInner), picture(alone.app, kInner));
}

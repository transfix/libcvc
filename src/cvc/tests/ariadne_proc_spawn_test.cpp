/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// proc-spawn and proc-kill (docs/roadmap/ARIADNE_STDIO.md 5.10, IO-9b; cvc/ariadne/proc_host.h):
// OS programs whose stdin, stdout and stderr a document uses while they run. Each case runs a
// document's own programs in an AppRuntime, as ari does, against proc_echo, built beside it. What a
// program does is waited for, never timed: the long limits are room for a sanitizer build on a busy
// runner.

#include <algorithm>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/proc_host.h>
#include <cvc/core/app.h>
#include <cvc/core/process.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace ari = cvc::ariadne;
namespace se = cvc::state_exec;
namespace pr = cvc::process;
namespace fs = std::filesystem;
using steady = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr auto kPatience = 60s;

// proc_echo, by the path a line names it with (forward slashes, so a DSL string holds it).
std::string echo() {
#if defined(_WIN32)
  std::string s = pr::path_utf8(pr::self_path().parent_path() / "proc_echo.exe");
  std::replace(s.begin(), s.end(), '\\', '/');
  return s;
#else
  return pr::path_utf8(pr::self_path().parent_path() / "proc_echo");
#endif
}

bool has(const std::string &text, const std::string &part) {
  return text.find(part) != std::string::npos;
}

ari::ProcHostConfig any_echo() {
  ari::ProcHostConfig c;
  c.allow = {echo() + " *"};
  return c;
}

// What every script here may use.
std::string prelude() {
  return "(defun echo () \"" + echo() +
         "\")\n"
         // The payloads of CH, to its end, as one string.
         "(defun read-all (ch)\n"
         "  (let ((out \"\") (m (msg-recv ch)))\n"
         "    (while (not (is-null m))\n"
         "      (begin (set out (str-concat out (get-attr m \"payload\"))) (set m (msg-recv "
         "ch))))\n"
         "    out))\n"
         // How much that is, for what a document has no memory to keep.
         "(defun read-size (ch)\n"
         "  (let ((n 0) (m (msg-recv ch)))\n"
         "    (while (not (is-null m))\n"
         "      (begin (set n (+ n (length (get-attr m \"payload\")))) (set m (msg-recv ch))))\n"
         "    n))\n"
         // A program's exit, as "code signal stopped".
         "(defun exit-of (p)\n"
         "  (let ((x (msg-recv (get-attr p \"exit\"))))\n"
         "    (str-concat (str (get-attr x \"code\")) \" \"\n"
         "                (if (is-null (get-attr x \"signal\")) \"-\" (get-attr x \"signal\")) \" "
         "\"\n"
         "                (if (get-attr x \"stopped\") \"stopped\" \"ended\"))))\n"
         "(defun stat (ch name) (get-attr (msg-stats ch) name))\n"
         // Why a msg-send was refused, or "sent".
         "(defun sent (r) (try (get-attr r \"reason\") (catch (KeyError e) \"sent\")))\n"
         // What THUNK raises, as "<class>: <message>".
         "(defun raised (thunk)\n"
         "  (try (begin (thunk) \"no error\")\n"
         "    (catch (PermissionError e) (str-concat \"PermissionError: \" (get-attr e "
         "\"message\")))\n"
         "    (catch (TypeError e) (str-concat \"TypeError: \" (get-attr e \"message\")))\n"
         "    (catch (ValueError e) (str-concat \"ValueError: \" (get-attr e \"message\")))\n"
         "    (catch (RuntimeError e) (str-concat \"RuntimeError: \" (get-attr e \"message\")))\n"
         "    (catch (Exception e) (str-concat \"Exception: \" (get-attr e \"message\")))))\n";
}

// A document at ui.s whose host allows `config`'s programs, and the lines its host logs.
struct Doc {
  cvc::app app;
  ari::FtxuiBackend backend;
  std::unique_ptr<ari::AppRuntime> art;
  std::string error;
  std::mutex m;
  std::vector<std::string> lines;
  std::shared_ptr<void> log;
  steady::duration pause = 2ms; // between two looks; Windows makes it 15 ms and more
  int asked = 0;

  explicit Doc(const ari::ProcHostConfig &config = any_echo()) {
    error = ari::enable_proc(app, config);
    EXPECT_EQ(error, "");
    log = ari::log_proc_events(app, [this](const std::string &l) {
      std::lock_guard<std::mutex> lock(m);
      lines.push_back(l);
    });
    open();
  }
  ~Doc() {
    art.reset();
    log.reset();
  }
  void open() {
    // Some read a great deal in one action, past the caps an action has by default.
    cvc::state::instance(app)("ariadne.limits.action_max_steps").value(std::string("0"));
    cvc::state::instance(app)("ariadne.limits.action_max_time").value(std::string("0"));
    art = std::make_unique<ari::AppRuntime>(app, "ui.s");
    art->set_backend(backend);
  }

  cvc::state &at(const std::string &key) { return cvc::state::instance(app)("ui.s." + key); }

  // Draw and drain until `done` holds, for up to `limit`.
  template <class F> bool until(F done, steady::duration limit = kPatience) {
    const auto end = steady::now() + limit;
    for (;;) {
      art->drain();
      if (done())
        return true;
      if (steady::now() >= end)
        return false;
      std::this_thread::sleep_for(pause);
    }
  }
  // Start `body`, whose value (made a string) is kept at the key it returns.
  std::string start(const std::string &body) {
    const std::string key = "t.r" + std::to_string(++asked);
    art->run_program(prelude() + "(state-set \"" + key + "\" (str-concat \"=\" (try (str (begin " +
                     body +
                     ")) (catch (Exception e) (str-concat \"error: \" (get-attr e "
                     "\"message\"))))))");
    return key;
  }
  // What the program that start() gave `key` for said, once it has.
  std::string said(const std::string &key) {
    if (!until([&] { return !at(key).value().empty(); }))
      return "<nothing: " + processes() + ">";
    return at(key).value().substr(1);
  }
  std::string run(const std::string &body) { return said(start(body)); }
  // Read `expr` until it gives `want`, or time is up: what it gave last.
  std::string wait_for(const std::string &expr, const std::string &want) {
    std::string got;
    const auto end = steady::now() + kPatience;
    do {
      got = run(expr);
    } while (got != want && steady::now() < end);
    return got;
  }
  std::string processes() { return run_quick("(json-encode (ps))"); }
  std::string run_quick(const std::string &body) {
    const std::string key = start(body);
    until([&] { return !at(key).value().empty(); }, 5s);
    return at(key).value();
  }
  std::vector<std::string> logged() {
    std::lock_guard<std::mutex> lock(m);
    return lines;
  }
  bool logged_line(const std::string &part) {
    for (const std::string &l : logged())
      if (has(l, part))
        return true;
    return false;
  }
};

fs::path write_doc(const std::string &name, const std::string &text) {
  const fs::path dir = fs::temp_directory_path() / "cvc_proc_spawn_test";
  fs::create_directories(dir);
  const fs::path p = dir / name;
  std::ofstream(p) << text;
  return p;
}

// Write `text` over `file`, whose time moves on: what reload_if_changed looks at.
void rewrite(const fs::path &file, const std::string &text) {
  const fs::file_time_type was = fs::last_write_time(file);
  std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
  fs::last_write_time(file, was + 5s);
}

// A plain document with no program of its own, whose text shows `text`.
std::string plain_doc(const std::string &text) {
  return "meta: {min_libcvc: 3.4.0}\nroot:\n  - text: " + text + "\n";
}

// An application (it has a menu) that may run proc_echo's sleep: each start of its on_tick: starts
// one program, and leaves its handle at `h`.
std::string worker_doc(const std::string &text) {
  return "meta: {name: Worker, min_libcvc: 3.4.0}\n"
         "menubar:\n  - menu: Work\n    items:\n      - menu_item: Hi\n"
         "requires:\n  - {name: proc.run, programs: [\"" +
         echo() +
         " sleep {int}\"]}\n"
         "root:\n  - text: " +
         text +
         "\n"
         "on_tick: |\n"
         "  (if (= (state-get \"by\") (str (self-pid))) nil\n"
         "    (begin (state-set \"by\" (str (self-pid)))\n"
         "     (state-set \"h\" (get-attr (proc-spawn \"" +
         echo() + "\" (list \"sleep\" \"60000\")) \"handle\"))))\n";
}
std::string worker_grant() { return "grants: [{proc.run: [\"" + echo() + " sleep {int}\"]}]\n"; }

// ── what it gives, and a program's whole life ─────────────────────────────────────────────────

TEST(ProcSpawn, WithoutAFlagThereIsNone) {
  ari::ProcHostConfig off;
  Doc d(off);
  EXPECT_FALSE(d.art->runtime().has("proc-spawn"));
  EXPECT_FALSE(d.art->runtime().has("proc-kill"));
  Doc on;
  EXPECT_TRUE(on.art->runtime().has("proc-spawn"));
  EXPECT_TRUE(on.art->runtime().has("proc-kill"));
}

TEST(ProcSpawn, GivesAHandleAndItsChannels) {
  Doc d;
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"print\" \"hi\"))))"
                  " (str-concat (get-attr p \"handle\") \" \" (get-attr p \"stdin\") \" \""
                  "  (get-attr p \"stdout\") \" \" (get-attr p \"stderr\") \" \""
                  "  (get-attr p \"exit\")))"),
            "proc:1 proc.1.stdin proc.1.stdout proc.1.stderr proc.1.exit");
  // A message is a msg-send's, as the other verbs give one.
  EXPECT_EQ(d.run("(let ((m (msg-recv \"proc.1.stdout\")))"
                  " (str-concat (get-attr m \"status\") \" \" (get-attr m \"path\") \" \""
                  "  (get-attr m \"content_type\")))"),
            "delivered proc.1.stdout text/plain");
  EXPECT_EQ(d.run("(exit-of (dict \"exit\" \"proc.1.exit\"))"), "0 - ended");
}

TEST(ProcSpawn, LinesGoRoundWhileItRuns) {
  Doc d;
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"lines\"))) (got \"\"))"
                  " (for i (list \"a\" \"b\" \"c\")"
                  "  (begin (msg-send (get-attr p \"stdin\") (str-concat i \"\\n\"))"
                  "   (set got (str-concat got (get-attr (msg-recv (get-attr p \"stdout\")) "
                  "\"payload\")))))"
                  " (msg-close (get-attr p \"stdin\"))"
                  " (set got (str-concat got \"|\" (read-all (get-attr p \"stdout\"))))"
                  " (str-concat got \"|\" (exit-of p)))"),
            "a\nb\nc\n||0 - ended");
}

// msg-close is the program's end of input; what was sent before it arrives first.
TEST(ProcSpawn, ClosingStdinIsItsEndOfInput) {
  Doc d;
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"count\"))))"
                  " (msg-send (get-attr p \"stdin\") \"12345\")"
                  " (msg-send (get-attr p \"stdin\") \"678\")"
                  " (msg-close (get-attr p \"stdin\"))"
                  " (read-all (get-attr p \"stdout\")))"),
            "8\n");
}

// The exit comes once, after every byte of both outputs, and the channels read as ended however
// late: they never leave a reader waiting.
TEST(ProcSpawn, TheExitComesAfterEveryByteAndLateReadersSeeTheEnd) {
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 4096;
  Doc d(c);
  // 100 000 bytes through 4 KiB, by a reader that starts late and after the program could be gone.
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"out\" \"100000\" \"exit\" \"3\"))))"
                  " (sleep 0.5)"
                  " (let ((out (read-all (get-attr p \"stdout\"))))"
                  "  (str-concat (str (length out)) \" \" (exit-of p))))"),
            "100000 3 - ended");
  EXPECT_EQ(
      d.run("(str-concat (str (msg-recv \"proc.1.stdout\")) (str (msg-recv \"proc.1.stderr\"))"
            " (str (msg-recv \"proc.1.exit\")))"),
      "nilnilnil");
  EXPECT_EQ(d.run("(sent (msg-send \"proc.1.stdin\" \"x\"))"), "closed");
}

// ── every queue is bounded ────────────────────────────────────────────────────────────────────

TEST(ProcSpawn, AnUnreadStdoutStopsTheProgramAndNothingElse) {
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 8192;
  Doc d(c);
  const std::string p = d.start("(let ((p (proc-spawn (echo) (list \"out\" \"4000000\")))) "
                                "(get-attr p \"handle\"))");
  ASSERT_EQ(d.said(p), "proc:1");
  // Full, and the sender waits: the channel holds its capacity at most, and the program is stuck.
  ASSERT_EQ(d.wait_for("(str (stat \"proc.1.stdout\" \"senders\"))", "1"), "1");
  std::this_thread::sleep_for(200ms);
  const std::string held = d.run("(str (stat \"proc.1.stdout\" \"bytes\"))");
  EXPECT_LE(std::stoll(held), 8192) << held;
  EXPECT_GT(std::stoll(held), 0) << held;
  EXPECT_FALSE(d.logged_line("proc:1 exit"));
  // The document goes on, and so does another of its programs.
  EXPECT_EQ(d.run("(read-all (get-attr (proc-spawn (echo) (list \"print\" \"on\")) \"stdout\"))"),
            "on\n");
  // Read, all of it arrives.
  EXPECT_EQ(d.run("(let ((n 0) (m (msg-recv \"proc.1.stdout\")))"
                  " (while (not (is-null m)) (begin (set n (+ n (length (get-attr m \"payload\"))))"
                  "  (set m (msg-recv \"proc.1.stdout\")))) n)"),
            "4000000");
}

TEST(ProcSpawn, AProgramThatReadsNothingParksTheSender) {
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 8192;
  Doc d(c);
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"sleep\" \"60000\")) \"handle\")"),
            "proc:1");
  const std::string sender =
      d.start("(let ((text \"" + std::string(4096, 'x') +
              "\") (last \"\"))"
              " (for i (range 200) (if (= last \"closed\") nil"
              "  (set last (sent (msg-send \"proc.1.stdin\" text))))) last)");
  ASSERT_EQ(d.wait_for("(str (stat \"proc.1.stdin\" \"senders\"))", "1"), "1");
  EXPECT_LE(std::stoll(d.run("(str (stat \"proc.1.stdin\" \"bytes\"))")), 8192);
  EXPECT_EQ(d.at(sender).value(), "") << "still waiting";
  EXPECT_EQ(d.run("(proc-kill \"proc:1\")"), "#t");
  EXPECT_EQ(d.said(sender), "closed") << "its program ended";
}

// Nobody reads stderr: it drops what does not fit and counts it, so waiting for `exit` never hangs
// (Joe, 2026-12-31).
TEST(ProcSpawn, AnUnreadStderrIsDroppedAndCounted) {
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 8192;
  Doc d(c);
  EXPECT_EQ(d.run("(exit-of (proc-spawn (echo) (list \"err\" \"1000000\")))"), "0 - ended");
  EXPECT_EQ(d.run("(let ((s (msg-stats \"proc.1.stderr\")))"
                  " (str-concat (get-attr s \"full\") \" \""
                  "  (if (> (get-attr s \"dropped\") 0) \"dropped\" \"kept\") \" \""
                  "  (if (> (get-attr s \"bytes\") 8192) \"over\" \"bounded\")))"),
            "drop dropped bounded");
}

// The count is right: one line is one message here, and each is sent once the one before counted.
TEST(ProcSpawn, TheCountOfAnUnreadStderrsDropsIsExact) {
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 1024; // two lines fit
  Doc d(c);
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"lines-err\")) \"handle\")"), "proc:1");
  const std::string send =
      "(sent (msg-send \"proc.1.stdin\" (str-concat \"" + std::string(499, 'x') + "\" \"\\n\")))";
  for (int i = 1; i <= 20; ++i) {
    ASSERT_EQ(d.run(send), "sent");
    const std::string n = std::to_string(i);
    ASSERT_EQ(d.wait_for("(str (+ (stat \"proc.1.stderr\" \"sent\") (stat \"proc.1.stderr\" "
                         "\"dropped\")))",
                         n),
              n);
  }
  EXPECT_EQ(d.run("(str-concat (str (stat \"proc.1.stderr\" \"sent\")) \" \""
                  " (str (stat \"proc.1.stderr\" \"dropped\")))"),
            "2 18");
  EXPECT_EQ(d.run("(begin (msg-close \"proc.1.stdin\") (exit-of (dict \"exit\" \"proc.1.exit\")))"),
            "0 - ended");
}

// ── `stdio` ───────────────────────────────────────────────────────────────────────────────────

TEST(ProcSpawn, NullIsAnEndAndADrop) {
  Doc d;
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"count\" \"err\" \"100000\")"
                  "  (dict \"stdio\" (dict \"stdin\" \"null\" \"stderr\" \"null\")))))"
                  " (str-concat (str (get-attr p \"stdin\")) (str (get-attr p \"stderr\")) \" \""
                  "  (read-all (get-attr p \"stdout\")) (exit-of p)))"),
            "nilnil 0\n0 - ended");
}

// A channel given with {to:} is the document's: two programs may share it, and it stays open.
TEST(ProcSpawn, ToAChannelSharesItAndLeavesItOpen) {
  Doc d;
  EXPECT_EQ(
      d.run(
          "(let ((o (dict \"stdio\" (dict \"stdout\" (dict \"to\" \"log\") \"stderr\" (dict "
          "\"to\" \"log\")))))"
          " (let ((a (proc-spawn (echo) (list \"print\" \"one\") o)))"
          "  (let ((first (exit-of a)))"
          "   (let ((b (proc-spawn (echo) (list \"err\" \"3\") o)))"
          "    (str-concat (str (get-attr a \"stdout\")) \" \" first \" \" (exit-of b) \" \""
          "     (get-attr (msg-recv \"log\") \"payload\") (get-attr (msg-recv \"log\") \"payload\")"
          "     \" \" (if (stat \"log\" \"closed\") \"closed\" \"open\"))))))"),
      "nil 0 - ended 0 - ended one\nxxx open");
  EXPECT_TRUE(has(d.run("(raised (lambda () (proc-spawn (echo) (list \"print\" \"x\") (dict "
                        "\"stdio\" (dict \"stdout\" (dict \"to\" \"a#b\"))))))"),
                  "ValueError: proc-spawn: stdout can't go to 'a#b'"));
}

// A channel nobody declared drops past its bound and counts; the program never waits for it.
TEST(ProcSpawn, ToAnUndeclaredChannelNeverStallsTheProgram) {
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 1024; // what one message carries at most
  Doc d(c);
  d.pause = 0ms; // some 2000 messages, one a look
  EXPECT_EQ(d.run("(exit-of (proc-spawn (echo) (list \"out\" \"2000000\")"
                  " (dict \"stdio\" (dict \"stdout\" (dict \"to\" \"log\")))))"),
            "0 - ended");
  EXPECT_EQ(
      d.run("(let ((s (msg-stats \"log\"))) (if (<= (get-attr s \"queued\") 1024) \"bounded\" "
            "\"over\"))"),
      "bounded");
}

// "inherit": the program writes where its caller's print does.
TEST(ProcSpawn, InheritIsTheCallersOwnStream) {
  Doc d;
  EXPECT_EQ(
      d.run(
          "(spawn-opts (dict \"stdio\" (dict \"stdout\" \"out\" \"stdin\" \"null\")) \"(begin "
          "(print 1) (msg-recv (get-attr (proc-spawn \\\"" +
          echo() +
          "\\\" (list \\\"print\\\" \\\"two\\\") (dict \\\"stdio\\\" (dict \\\"stdout\\\" "
          "\\\"inherit\\\" \\\"stdin\\\" \\\"inherit\\\"))) \\\"exit\\\")) (print 3))\")"
          " (str-concat (get-attr (msg-recv \"out\") \"payload\")"
          " (get-attr (msg-recv \"out\") \"payload\") (get-attr (msg-recv \"out\") \"payload\"))"),
      "1\ntwo\n3\n");
  EXPECT_TRUE(has(d.run("(raised (lambda () (proc-spawn (echo) (list \"print\" \"x\") (dict "
                        "\"stdio\" \"inherit\"))))"),
                  "TypeError: proc-spawn: stdio is a dict"));
}

TEST(ProcSpawn, ItsOptionsAreChecked) {
  Doc d;
  const auto refused = [&](const std::string &opts) {
    return d.run("(raised (lambda () (proc-spawn (echo) (list \"print\" \"x\") " + opts + ")))");
  };
  EXPECT_TRUE(has(refused("3"), "TypeError: proc-spawn: OPTS is a dict"));
  EXPECT_TRUE(
      has(refused("(dict \"timeout\" 3)"), "ValueError: proc-spawn: 'timeout' is not an option"));
  EXPECT_TRUE(
      has(refused("(dict \"stdin\" \"x\")"), "ValueError: proc-spawn: 'stdin' is not an option"));
  EXPECT_TRUE(has(refused("(dict \"stdio\" (dict \"fd3\" \"own\"))"),
                  "ValueError: proc-spawn: stdio: 'fd3' is not one of"));
  EXPECT_TRUE(has(refused("(dict \"stdio\" (dict \"stdout\" \"log\"))"),
                  "ValueError: proc-spawn: stdout takes inherit, own, null, {to: <channel>}"));
  EXPECT_TRUE(has(refused("(dict \"stdio\" (dict \"stdout\" 3))"),
                  "TypeError: proc-spawn: stdout takes inherit, own, null, {to: <channel>}"));
  EXPECT_TRUE(has(refused("(dict \"stdio\" (dict \"stdin\" (dict \"tee\" (list \"a\"))))"),
                  "ValueError: proc-spawn: stdin takes no tee"));
  EXPECT_TRUE(has(refused("(dict \"stdio\" (dict \"stdout\" \"inherit\"))"), "proc-spawn: stdout"))
      << "its caller's stdout is no channel here";
  EXPECT_EQ(ari::proc_host_status(d.app).starts, 0u);
}

TEST(ProcSpawn, IsCheckedAgainstTheHostsLinesAsProcRunIs) {
  ari::ProcHostConfig c;
  c.allow = {echo() + " print {word}"};
  Doc d(c);
  EXPECT_TRUE(has(d.run("(raised (lambda () (proc-spawn (echo) (list \"print\" \"-x\"))))"),
                  "PermissionError: proc-spawn: "));
  EXPECT_TRUE(has(d.run("(raised (lambda () (proc-spawn \"sh\" (list \"-c\" \"x\"))))"),
                  "PermissionError: proc-spawn: sh: "));
  EXPECT_TRUE(has(d.run("(raised (lambda () (proc-spawn (echo) (list \"print\" 7))))"),
                  "TypeError: proc-spawn: argument 2 is"));
  EXPECT_TRUE(
      has(d.run("(raised (lambda () (proc-spawn (echo) (list \"print\" \"a\") (dict \"cwd\" "
                "\"../x\"))))"),
          "PermissionError: proc-spawn: "));
  EXPECT_EQ(ari::proc_host_status(d.app).starts, 0u);
  EXPECT_TRUE(d.logged_line("proc refused: sh (2 args) by ui.s: "));
  EXPECT_EQ(d.run("(read-all (get-attr (proc-spawn (echo) (list \"print\" \"a\")) \"stdout\"))"),
            "a\n");
}

// ── a tee ─────────────────────────────────────────────────────────────────────────────────────

// Each message goes to the first and to every copy. The copies are this program's: what something
// else sends on the same channel is not copied.
TEST(ProcSpawn, ATeeCopiesWhatTheProgramWrites) {
  Doc d;
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"print\" \"one\") (dict \"stdio\" (dict "
                  "\"stdout\" (dict \"tee\" (list \"own\" (dict \"to\" \"a\") (dict \"to\" "
                  "\"b\"))))))))"
                  " (let ((own (read-all (get-attr p \"stdout\"))))"
                  "  (str-concat own (get-attr (msg-recv \"a\") \"payload\")"
                  "   (get-attr (msg-recv \"b\") \"payload\") (exit-of p)"
                  "   (if (stat \"a\" \"closed\") \" closed\" \" open\"))))"),
            "one\none\none\n0 - ended open");
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"lines\") (dict \"stdio\" (dict \"stdout\" "
                  "(dict \"tee\" (list (dict \"to\" \"c\") (dict \"to\" \"d\"))))))))"
                  " (msg-send \"c\" \"mine\")"
                  " (msg-send (get-attr p \"stdin\") \"its\\n\")"
                  " (str-concat (get-attr (msg-recv \"d\") \"payload\") (get-attr (msg-recv "
                  "\"c\") \"payload\") \" \" (get-attr (msg-recv \"c\") \"payload\")))"),
            "its\nmine its\n");
  // With no first place but a copy.
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"print\" \"x\") (dict \"stdio\" (dict "
                  "\"stdout\" (dict \"tee\" (list \"null\" (dict \"to\" \"e\"))))))))"
                  " (str-concat (str (get-attr p \"stdout\")) (exit-of p) (get-attr (msg-recv "
                  "\"e\") \"payload\")))"),
            "nil0 - endedx\n");
}

// A copy into a `wait` channel paces the program, as the slowest reader paces Unix tee: nothing is
// lost on any of them, and nothing grows.
TEST(ProcSpawn, AWaitCopyPacesTheProgram) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 8192;
  Doc d(c);
  d.art->load(write_doc("tee.ari", "meta: {min_libcvc: 3.4.0}\n"
                                   "channels:\n"
                                   "  - {channel: slow, capacity: 8KiB, full: wait}\n"
                                   "root:\n  - text: tee\n")
                  .string());
  const std::string fast =
      d.start("(let ((p (proc-spawn (echo) (list \"out\" \"300000\") (dict \"stdio\" (dict "
              "\"stdout\" (dict \"tee\" (list \"own\" (dict \"to\" \"slow\"))))))))"
              " (str (length (read-all (get-attr p \"stdout\")))))");
  ASSERT_EQ(d.wait_for("(str (stat \"slow\" \"senders\"))", "1"), "1");
  EXPECT_LE(std::stoll(d.run("(str (stat \"slow\" \"bytes\"))")), 8192);
  EXPECT_EQ(d.at(fast).value(), "") << "the program waits for the slow one";
  EXPECT_EQ(d.run("(let ((n 0)) (while (< n 300000) (set n (+ n (length (get-attr (msg-recv "
                  "\"slow\") \"payload\"))))) n)"),
            "300000");
  EXPECT_EQ(d.said(fast), "300000");
}

// One into any other channel never holds it up: what does not fit is dropped there, and counted by
// a channel with a policy. One without keeps 1024 messages.
TEST(ProcSpawn, ADropCopyNeverStallsTheProgram) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 1024; // so a chunk is 1 KiB at most, and 2000 or more are written
  Doc d(c);
  d.art->load(write_doc("drop.ari", "meta: {min_libcvc: 3.4.0}\n"
                                    "channels:\n"
                                    "  - {channel: log}\n"
                                    "  - {channel: few, capacity: 8KiB, full: drop}\n"
                                    "root:\n  - text: drop\n")
                  .string());
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"out\" \"2048000\") (dict \"stdio\" (dict "
                  "\"stdout\" (dict \"tee\" (list \"own\" (dict \"to\" \"log\") (dict \"to\" "
                  "\"few\"))))))))"
                  " (let ((n (read-size (get-attr p \"stdout\"))))"
                  "  (str-concat (str n) \" \" (exit-of p) \" \" (str (stat \"log\" \"queued\"))"
                  "   (if (> (stat \"few\" \"dropped\") 0) \" dropped\" \" all\"))))"),
            "2048000 0 - ended 1024 dropped");
}

// stderr's own channel drops past its capacity; a copy does not lose what it dropped.
TEST(ProcSpawn, ACopyGetsWhatADropFirstPlaceDropped) {
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 4096;
  Doc d(c);
  EXPECT_EQ(
      d.run("(let ((p (proc-spawn (echo) (list \"err\" \"40000\") (dict \"stdio\" (dict "
            "\"stderr\" (dict \"tee\" (list \"own\" (dict \"to\" \"errors\"))))))))"
            " (let ((x (exit-of p)) (n 0))"
            "  (while (> (msg-pending \"errors\") 0) (set n (+ n (length (get-attr (msg-recv "
            "\"errors\") \"payload\")))))"
            "  (str-concat (str n) \" \" (if (> (stat (get-attr p \"stderr\") \"dropped\") 0) "
            "\"dropped\" \"kept\"))))"),
      "40000 dropped");
}

TEST(ProcSpawn, ACopysEndIsItsOwn) {
  Doc d;
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"lines\") (dict \"stdio\" (dict \"stdout\" "
                  "(dict \"tee\" (list \"own\" (dict \"to\" \"a\"))))))))"
                  " (msg-close \"a\")"
                  " (msg-send (get-attr p \"stdin\") \"x\\n\")"
                  " (let ((got (get-attr (msg-recv (get-attr p \"stdout\")) \"payload\")))"
                  "  (msg-close (get-attr p \"stdin\"))"
                  "  (str-concat got (read-all (get-attr p \"stdout\")) (exit-of p))))"),
            "x\n0 - ended");
}

// A full copy that nobody reads holds the program up, as a full first place does, until it is
// stopped: then the rest goes past that copy's room, and its exit follows.
TEST(ProcSpawn, ProcKillEndsAProgramWhoseCopyNobodyReads) {
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 8192;
  c.limits.max_live = 1;
  Doc d(c);
  ASSERT_TRUE(d.app.exec_scheduler().declare_channel("ui.s.channels.slow",
                                                     {4096, true, se::channel_full::wait}));
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"out\" \"20000\") (dict \"stdio\" (dict "
                  "\"stdout\" (dict \"tee\" (list \"own\" (dict \"to\" \"slow\")))))) \"handle\")"),
            "proc:1");
  ASSERT_EQ(d.wait_for("(str (stat \"slow\" \"senders\"))", "1"), "1");
  const std::string waits = d.start("(exit-of (dict \"exit\" \"proc.1.exit\"))");
  d.run("(proc-kill \"proc:1\")"); // running, or ended with its output waiting
  const std::string exit = d.said(waits);
  EXPECT_TRUE(has(exit, " ended") || has(exit, " stopped")) << exit;
  EXPECT_EQ(d.run("(exit-of (proc-spawn (echo) (list \"print\" \"a\")))"), "0 - ended")
      << "its place is free";
  // Each place got the same, past the copy's 4096.
  const std::string own = d.run("(str (length (read-all \"proc.1.stdout\")))");
  EXPECT_GT(std::stoll(own), 4096);
  EXPECT_EQ(d.run("(str (stat \"slow\" \"bytes\"))"), own);
}

TEST(ProcSpawn, ABadTeeIsRefused) {
  Doc d;
  const auto refused = [&](const std::string &tee) {
    return d.run("(raised (lambda () (proc-spawn (echo) (list \"print\" \"x\") (dict \"stdio\" "
                 "(dict \"stdout\" (dict \"tee\" " +
                 tee + "))))))");
  };
  std::string nine = "(list \"own\"";
  for (int i = 0; i < 9; ++i)
    nine += " (dict \"to\" \"c" + std::to_string(i) + "\")";
  EXPECT_TRUE(has(refused(nine + ")"), "ValueError: proc-spawn: stdout's tee has 9 copies"));
  EXPECT_TRUE(has(refused("(list \"own\")"), "ValueError: proc-spawn: stdout's tee needs"));
  EXPECT_TRUE(has(refused("(list \"own\" \"own\")"), "ValueError: proc-spawn: stdout's tee can't"));
  EXPECT_TRUE(has(refused("(list (dict \"to\" \"a\") (dict \"to\" \"/ui.s.channels.a\"))"),
                  "ValueError: proc-spawn: stdout's tee names"));
  EXPECT_EQ(ari::proc_host_status(d.app).starts, 0u);
}

// ── its text ──────────────────────────────────────────────────────────────────────────────────

TEST(ProcSpawn, ACharacterIsNeverSplitAndBinaryIsBytes) {
  Doc d;
  const std::string all = d.run("(read-all (get-attr (proc-spawn (echo) (list \"utf8-split\")) "
                                "\"stdout\"))");
  EXPECT_EQ(all.find("\xEF\xBF\xBD"), std::string::npos) << all;
  EXPECT_NE(all.find("\xE2\x82\xAC"), std::string::npos) << all; // a euro sign, sent in two writes
  EXPECT_EQ(d.run("(let ((m (msg-recv (get-attr (proc-spawn (echo) (list \"print\" \"a\") (dict "
                  "\"binary\" #t)) \"stdout\"))))"
                  " (str-concat (get-attr m \"content_type\") \" \" (if (is-bytes (get-attr m "
                  "\"payload\")) \"bytes\" \"text\")))"),
            "application/octet-stream bytes");
}

// ── ending one ────────────────────────────────────────────────────────────────────────────────

TEST(ProcSpawn, ProcKillStopsIt) {
  Doc d;
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"print\" \"up\" \"sleep\" \"60000\")) "
                  "\"handle\")"),
            "proc:1");
  ASSERT_EQ(d.wait_for("(str (stat \"proc.1.stdout\" \"sent\"))", "1"), "1");
  const auto t0 = steady::now();
  EXPECT_EQ(d.run("(proc-kill \"proc:1\")"), "#t");
  EXPECT_TRUE(has(d.run("(exit-of (dict \"exit\" \"proc.1.exit\"))"), " stopped"));
  EXPECT_LT(steady::now() - t0, 50s);
  EXPECT_EQ(d.run("(str (proc-kill \"proc:1\"))"), d.run("(str #f)")) << "it has ended";
  EXPECT_EQ(d.run("(str (proc-kill \"proc:99\"))"), d.run("(str #f)"));
  EXPECT_TRUE(has(d.run("(raised (lambda () (proc-kill 1)))"), "TypeError: proc-kill: "));
  EXPECT_EQ(d.run("(read-all \"proc.1.stdout\")"), "up\n") << "what it wrote is still there";
}

// A program stuck on an output nobody reads is stopped like any other: its exit comes, its place is
// given back, and what it had written is still there to read.
TEST(ProcSpawn, ProcKillEndsAProgramWhoseOutputNobodyReads) {
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 8192;
  c.limits.max_live = 1;
  Doc d(c);
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"out\" \"4000000\")) \"handle\")"),
            "proc:1");
  ASSERT_EQ(d.wait_for("(str (stat \"proc.1.stdout\" \"senders\"))", "1"), "1");
  const std::string waits = d.start("(exit-of (dict \"exit\" \"proc.1.exit\"))");
  EXPECT_EQ(d.run("(proc-kill \"proc:1\")"), "#t");
  ASSERT_TRUE(has(d.said(waits), " stopped")) << d.said(waits);
  EXPECT_EQ(d.run("(str (proc-kill \"proc:1\"))"), d.run("(str #f)")) << "it has ended";
  EXPECT_EQ(d.run("(exit-of (proc-spawn (echo) (list \"print\" \"a\")))"), "0 - ended")
      << "its place is free";
  // All it had written: what the channel held, what waited for room, and what the pipe did.
  const long long read = std::stoll(d.run("(str (length (read-all \"proc.1.stdout\")))"));
  EXPECT_GT(read, 8192);
  EXPECT_LT(read, 8192 + 65536 + 2 * 1024 * 1024) << "no more than a pipe holds";
}

// The same with no proc-kill: a program that ends with more written than its channel holds has
// ended, whoever reads it, and nothing of its output is lost.
TEST(ProcSpawn, AProgramsExitDoesNotWaitForItsOwnOutputToBeRead) {
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 4096;
  c.limits.max_live = 1;
  Doc d(c);
  // 20 000 bytes: 4096 in the channel, 4096 that wait, and the rest in the pipe, if it is a small
  // one (16 KiB).
  EXPECT_EQ(d.run("(exit-of (proc-spawn (echo) (list \"out\" \"20000\" \"exit\" \"3\")))"),
            "3 - ended");
  EXPECT_EQ(d.run("(exit-of (proc-spawn (echo) (list \"print\" \"a\")))"), "0 - ended");
  EXPECT_EQ(d.run("(str (length (read-all \"proc.1.stdout\")))"), "20000");
}

// A channel of the document's own keeps its policy: what a program left for it waits for room, and
// the program keeps its place, until it is read or the program is stopped. Stopping one after
// another never fills the channel.
TEST(ProcSpawn, WhatWaitsForADocumentsOwnChannelGoesOnlyWhenStopped) {
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 4096;
  Doc d(c);
  ASSERT_TRUE(d.app.exec_scheduler().declare_channel("ui.s.channels.log",
                                                     {4096, true, se::channel_full::wait}));
  const auto start = [&] {
    return d.run("(get-attr (proc-spawn (echo) (list \"out\" \"20000\") (dict \"stdio\" (dict "
                 "\"stdout\" (dict \"to\" \"log\")))) \"handle\")");
  };
  ASSERT_EQ(start(), "proc:1");
  ASSERT_EQ(d.wait_for("(str (stat \"log\" \"senders\"))", "1"), "1");
  std::this_thread::sleep_for(300ms);
  d.art->drain();
  EXPECT_FALSE(d.logged_line("proc:1 exit ")) << "its output waits for room";
  EXPECT_LE(std::stoll(d.run("(str (stat \"log\" \"bytes\"))")), 4096);
  // Read, all of it comes, and its exit.
  EXPECT_EQ(d.run("(let ((n 0)) (while (< n 20000) (set n (+ n (length (get-attr (msg-recv "
                  "\"log\") \"payload\"))))) (str-concat (str n) \" \" (exit-of (dict \"exit\" "
                  "\"proc.1.exit\"))))"),
            "20000 0 - ended");
  // Five that wait, each stopped.
  long long most = 0;
  for (int n = 2; n <= 6; ++n) {
    const std::string h = "proc:" + std::to_string(n);
    ASSERT_EQ(start(), h);
    ASSERT_EQ(d.wait_for("(str (stat \"log\" \"senders\"))", "1"), "1") << h;
    d.run("(proc-kill \"" + h + "\")");
    ASSERT_TRUE(d.until([&] { return d.logged_line(h + " exit "); })) << h;
    most = std::max(most, std::stoll(d.run("(str (stat \"log\" \"bytes\"))")));
  }
  EXPECT_GT(most, 4096) << "the first one's rest went there";
  EXPECT_LE(most, 2 * 4096 + 20000) << "and nobody's after it";
}

// (msg-close stdout), as `head` does to what feeds it: the program's next write fails.
TEST(ProcSpawn, ClosingItsStdoutEarlyEndsThePipe) {
  Doc d;
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"write-until-fails\"))))"
                  " (msg-recv (get-attr p \"stdout\")) (msg-close (get-attr p \"stdout\"))"
                  " (str-concat (read-all (get-attr p \"stderr\")) (exit-of p)))"),
            "write failed\n0 - ended");
}

// Only the host writes a program's output and its exit.
TEST(ProcSpawn, ItsOutputAndItsExitCannotBeForged) {
  Doc d;
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"sleep\" \"60000\")) \"handle\")"),
            "proc:1");
  for (const char *ch : {"stdout", "stderr", "exit"})
    EXPECT_TRUE(
        has(d.run("(raised (lambda () (msg-send \"proc.1." + std::string(ch) + "\" \"forged\")))"),
            "PermissionError: "))
        << ch;
}

// Nor by another program: its streams go to no channel that only the host writes. One may read
// another's output as its stdin, as a shell's pipe does.
TEST(ProcSpawn, NoProgramWritesAnothersOutput) {
  Doc d;
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"sleep\" \"60000\")) \"handle\")"),
            "proc:1");
  for (const std::string name : {"stdout", "stderr"})
    for (const std::string ch : {"proc.1.stdout", "proc.1.stderr", "proc.1.exit"}) {
      const std::string said =
          d.run("(raised (lambda () (proc-spawn (echo) (list \"print\" \"forged\" \"err\" "
                "\"5\") (dict \"stdio\" (dict \"" +
                name + "\" (dict \"to\" \"" + ch + "\"))))))");
      EXPECT_TRUE(has(said, "PermissionError: proc-spawn: " + name + ": '" + ch +
                                "' is written by the host alone"))
          << name << " to " << ch << ": " << said;
    }
  EXPECT_EQ(d.run("(str (+ (stat \"proc.1.stdout\" \"queued\") (stat \"proc.1.stderr\" "
                  "\"queued\") (stat \"proc.1.exit\" \"queued\")))"),
            "0");
  EXPECT_EQ(d.run("(let ((a (proc-spawn (echo) (list \"print\" \"piped\"))))"
                  " (read-all (get-attr (proc-spawn (echo) (list \"count\") (dict \"stdio\" (dict "
                  "\"stdin\" (dict \"to\" (get-attr a \"stdout\"))))) \"stdout\")))"),
            "6\n");
}

// What fails to start, or is refused, leaves nothing: no place taken, no channel.
TEST(ProcSpawn, AFailedStartLeavesNothing) {
  const fs::path bad = write_doc(
#if defined(_WIN32)
      "not_a_program.exe",
#else
      "not_a_program",
#endif
      "no program at all\n");
  fs::permissions(bad, fs::perms::owner_all);
  std::string path = pr::path_utf8(bad);
  std::replace(path.begin(), path.end(), '\\', '/');
  ari::ProcHostConfig c = any_echo();
  c.allow.push_back(path + " *");
  c.limits.max_live = 1;
  Doc d(c);
  EXPECT_TRUE(has(d.run("(raised (lambda () (proc-spawn \"" + path + "\" (list))))"),
                  "RuntimeError: proc-spawn: " + path + " did not start: "));
  EXPECT_EQ(d.run("(get-attr (msg-stats \"proc.1.stdout\") \"queued\")"), "0");
  EXPECT_EQ(d.run("(json-encode (get-attr (inspect (self-pid)) \"os\"))"), "[]");
  EXPECT_EQ(d.run("(exit-of (proc-spawn (echo) (list \"print\" \"a\")))"), "0 - ended");
  EXPECT_FALSE(d.logged_line("proc:1 start")) << "it never ran";
}

// ── the limits ────────────────────────────────────────────────────────────────────────────────

TEST(ProcSpawn, EachCountsAgainstTheLimitsWhileItRuns) {
  ari::ProcHostConfig c = any_echo();
  c.limits.max_live = 1;
  c.limits.rate = 3;
  Doc d(c);
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"count\")) \"handle\")"), "proc:1");
  const std::string again = "(raised (lambda () (proc-spawn (echo) (list \"print\" \"a\"))))";
  EXPECT_TRUE(has(d.run(again), "RuntimeError: proc-spawn: " + echo() +
                                    ": 1 programs are running for this document already"));
  EXPECT_TRUE(has(d.run("(raised (lambda () (proc-run (echo) (list \"print\" \"a\"))))"),
                  "programs are running"))
      << "proc-run's are counted with them";
  EXPECT_EQ(d.run("(begin (msg-close \"proc.1.stdin\") (exit-of (dict \"exit\" \"proc.1.exit\")))"),
            "0 - ended");
  EXPECT_EQ(d.run("(exit-of (proc-spawn (echo) (list \"print\" \"a\")))"), "0 - ended");
  EXPECT_EQ(d.run("(exit-of (proc-spawn (echo) (list \"print\" \"a\")))"), "0 - ended");
  EXPECT_TRUE(has(d.run(again), "3 programs started for this document in the last minute"));
}

TEST(ProcSpawn, ItsStartAndItsExitAreLogged) {
  Doc d;
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"print\" \"hello\" \"exit\" \"4\"))))"
                  " (read-all (get-attr p \"stdout\")) (exit-of p))"),
            "4 - ended");
  ASSERT_TRUE(d.until([&] { return d.logged().size() >= 2; }));
  const std::vector<std::string> l = d.logged();
  EXPECT_EQ(l[0].rfind("proc:1 start ", 0), 0u) << l[0];
  EXPECT_TRUE(has(l[0], "(4 args) by ui.s pid ")) << l[0];
  EXPECT_EQ(l[1].rfind("proc:1 exit 4 after ", 0), 0u) << l[1];
  EXPECT_TRUE(has(l[1], "(6 out, 0 err)")) << l[1];
  EXPECT_EQ(ari::proc_host_status(d.app).starts, 1u);
}

// (ps) names a process's live programs, and no longer once they are over.
TEST(ProcSpawn, PsNamesItWhileItRuns) {
  Doc d;
  EXPECT_EQ(d.run("(let ((p (proc-spawn (echo) (list \"count\"))))"
                  " (let ((live (json-encode (get-attr (inspect (self-pid)) \"os\"))))"
                  "  (msg-close (get-attr p \"stdin\")) (exit-of p)"
                  "  (str-concat live (json-encode (get-attr (inspect (self-pid)) \"os\")))))"),
            "[\"proc:1\"][]");
}

// ── who may, and what ends with what ──────────────────────────────────────────────────────────

// An application that is quit takes its programs with it, at once; the document's own go on.
TEST(ProcSpawn, QuittingAnApplicationStopsItsPrograms) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  const std::string line = echo() + " sleep {int}";
  ari::ProcHostConfig c;
  c.allow = {line, echo() + " count"};
  Doc d(c);
  write_doc("quit_sub.ari", "meta: {min_libcvc: 3.4.0}\n"
                            "menubar:\n  - menu: Sub\n    items:\n      - menu_item: Hi\n"
                            "requires:\n  - {name: proc.run, programs: [\"" +
                                line +
                                "\"]}\n"
                                "root:\n  - text: sub\n"
                                "on_tick: |\n"
                                "  (if (is-null (state-get \"h\"))\n"
                                "    (begin (state-set \"h\" (get-attr (proc-spawn \"" +
                                echo() +
                                "\" (list \"sleep\" \"60000\")) \"handle\"))\n"
                                "     (state-set \"no\" (try (begin (proc-spawn \"" +
                                echo() +
                                "\" (list \"count\")) \"ran\") (catch (PermissionError e) "
                                "\"refused\")))))\n");
  const fs::path doc = write_doc("quit_parent.ari", "meta: {min_libcvc: 3.4.0}\n"
                                                    "root:\n"
                                                    "  - load: quit_sub.ari\n"
                                                    "    as: sub\n"
                                                    "    grants: [{proc.run: [\"" +
                                                        line + "\"]}]\n");
  d.art->load(doc.string());
  cvc::state &tree = cvc::state::instance(d.app);
  const std::string sub = "ui.s.includes.sub";
  ASSERT_TRUE(d.until([&] {
    d.art->runtime().render();
    return !tree(sub + ".no").value().empty();
  }));
  EXPECT_EQ(tree(sub + ".h").value(), "proc:1");
  EXPECT_EQ(tree(sub + ".no").value(), "refused") << "a line its grant does not cover";
  EXPECT_TRUE(d.logged_line("by ui.s.includes.sub pid "));
  // Another scope's handle is none of the document's.
  EXPECT_EQ(d.run("(str (proc-kill \"proc:1\"))"), d.run("(str #f)"));
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"count\")) \"handle\")"), "proc:2");
  EXPECT_EQ(ari::scope_programs(&d.art->runtime().document_scope(), "").size(), 2u);

  ASSERT_TRUE(d.art->runtime().quit_mounted(sub));
  ASSERT_TRUE(d.until([&] {
    d.art->runtime().render();
    return d.logged_line("proc:1 exit ");
  }));
  EXPECT_EQ(tree("ui.s.ariadne.apps.sub.running").value(), "0");
  ASSERT_TRUE(d.until(
      [&] { return ari::scope_programs(&d.art->runtime().document_scope(), sub).empty(); }));
  EXPECT_FALSE(d.logged_line("proc:2 exit "));
  EXPECT_EQ(d.run("(begin (msg-close \"proc.2.stdin\") (exit-of (dict \"exit\" \"proc.2.exit\")))"),
            "0 - ended");
}

// A document that closes stops its programs without waiting for them on the thread that draws; the
// app waits, as it goes.
TEST(ProcSpawn, ClosingTheDocumentStopsThemAndDoesNotWait) {
  ari::ProcHostConfig c = any_echo();
  c.limits.kill_grace = 3;
  auto d = std::make_unique<Doc>(c);
  for (int i = 0; i < 3; ++i) // on POSIX they ignore SIGTERM: the grace, then SIGKILL
    ASSERT_EQ(d->run("(let ((p (proc-spawn (echo) (list \"ignore-term\" \"print\" \"up\" \"sleep\" "
                     "\"60000\")))) (get-attr (msg-recv (get-attr p \"stdout\")) \"payload\"))"),
              "up\n");
  const auto t0 = steady::now();
  d->art.reset();
  const auto closing = steady::now() - t0;
  EXPECT_LT(closing, 2s) << "it waited out the grace";
  const auto t1 = steady::now();
  while (d->logged().size() < 6 && steady::now() - t1 < kPatience)
    std::this_thread::sleep_for(5ms);
  for (const char *e : {"proc:1 exit ", "proc:2 exit ", "proc:3 exit "})
    EXPECT_TRUE(d->logged_line(e)) << e;
}

// The same with the app going at once: its programs have ended when it has gone.
TEST(ProcSpawn, NoProgramOutlivesTheApp) {
  std::mutex m;
  int exits = 0;
  {
    Doc d;
    const std::shared_ptr<void> log = ari::log_proc_events(d.app, [&](const std::string &l) {
      std::lock_guard<std::mutex> lock(m);
      exits += has(l, " exit ") ? 1 : 0;
    });
    // One that runs, one whose output is stuck on a full channel, one being written to.
    ASSERT_EQ(
        d.run("(str-concat (get-attr (proc-spawn (echo) (list \"sleep\" \"60000\")) "
              "\"handle\") (get-attr (proc-spawn (echo) (list \"out\" \"4000000\")) \"handle\") "
              "(get-attr (proc-spawn (echo) (list \"lines\")) \"handle\"))"),
        "proc:1proc:2proc:3");
    d.start("(msg-recv \"proc.1.stdout\")");
    d.art->drain();
  }
  SUCCEED() << exits;
}

// A document started again after one closed has no handle, channel or program of the first.
TEST(ProcSpawn, AReloadedDocumentStartsClean) {
  Doc d;
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"print\" \"old\" \"sleep\" \"60000\")) "
                  "\"handle\")"),
            "proc:1");
  d.art.reset();
  d.open();
  EXPECT_EQ(d.run("(str (proc-kill \"proc:1\"))"), d.run("(str #f)"));
  EXPECT_EQ(
      d.run("(let ((p (proc-spawn (echo) (list \"print\" \"new\"))))"
            " (str-concat (get-attr p \"handle\") \" \" (read-all (get-attr p \"stdout\"))))"),
      "proc:2 new\n")
      << "a number is given once in an app";
}

// Loading a document again, its text changed, stops the programs the old text started, whatever
// they do; the new one starts with none of them, and with every place.
TEST(ProcSpawn, LoadingADocumentAgainStopsItsPrograms) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 8192;
  c.limits.max_live = 2;
  Doc d(c);
  const fs::path doc = write_doc("reload.ari", plain_doc("one"));
  d.art->load(doc.string());
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"out\" \"4000000\")) \"handle\")"),
            "proc:1");
  ASSERT_EQ(d.wait_for("(str (stat \"proc.1.stdout\" \"senders\"))", "1"), "1");
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"sleep\" \"60000\")) \"handle\")"),
            "proc:2");
  rewrite(doc, plain_doc("two"));
  ASSERT_TRUE(d.art->reload_if_changed());
  EXPECT_TRUE(ari::scope_programs(&d.art->runtime().document_scope(), "").empty());
  ASSERT_TRUE(
      d.until([&] { return d.logged_line("proc:1 exit ") && d.logged_line("proc:2 exit "); }, 20s));
  EXPECT_EQ(d.run("(str (proc-kill \"proc:2\"))"), d.run("(str #f)"));
  const std::string late = d.start("(str (msg-recv \"proc.1.stdout\"))");
  EXPECT_TRUE(d.until([&] { return !d.at(late).value().empty(); }, 10s))
      << "a handle kept in the state has ended";
  // Another document in the same runtime: the same.
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"sleep\" \"60000\")) \"handle\")"),
            "proc:3");
  d.art->load(write_doc("reload_other.ari", plain_doc("other")).string());
  ASSERT_TRUE(d.until([&] { return d.logged_line("proc:3 exit "); }, 20s));
  EXPECT_EQ(d.run("(exit-of (proc-spawn (echo) (list \"print\" \"new\")))"), "0 - ended");
}

// A load that places the document in another execution group: the old group goes, and no program is
// left that writes to it.
TEST(ProcSpawn, ALoadThatMovesTheDocumentLeavesNoProgramBehind) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  const std::string line = echo() + " sleep {int}";
  ari::ProcHostConfig c = any_echo();
  c.allow.push_back(line);
  Doc d(c);
  cvc::state &isolate = cvc::state::instance(d.app)("ariadne.exec.isolate_documents");
  isolate.value(std::string("true"));
  write_doc("move_sub.ari", worker_doc("sub"));
  const std::string parent = plain_doc("one") + "  - load: move_sub.ari\n    as: sub\n    ";
  const fs::path doc = write_doc("move.ari", parent + worker_grant());
  d.art->load(doc.string());
  const std::string h = "ui.s.includes.sub.h";
  ASSERT_TRUE(d.until([&] {
    d.art->runtime().render();
    return cvc::state::instance(d.app)(h).value() == "proc:1";
  }));
  ASSERT_NE(d.art->runtime().isolated_group(), nullptr) << d.art->runtime().isolation_reason();
  // One that writes all the while, from its own threads.
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"trickle\" \"100000\" \"1\")) "
                  "\"handle\")"),
            "proc:2");
  d.start("(read-all \"proc.2.stdout\")");
  isolate.value(std::string("false"));
  // Its pids start again there, so the first program's would be found again.
  cvc::state::instance(d.app)("ui.s.includes.sub.by").value(std::string());
  rewrite(doc, parent + worker_grant() + "  - text: two\n");
  ASSERT_TRUE(d.art->reload_if_changed());
  EXPECT_EQ(d.art->runtime().isolated_group(), nullptr);
  ASSERT_TRUE(
      d.until([&] { return d.logged_line("proc:1 exit ") && d.logged_line("proc:2 exit "); }, 20s));
  // Its load:'s on_tick: starts again, and starts another: where the document went, and once more
  // as the new tree takes its place, if it had before.
  ASSERT_TRUE(d.until([&] {
    d.art->runtime().render();
    const std::string now = cvc::state::instance(d.app)(h).value();
    return now != "proc:1" &&
           ari::scope_programs(&d.art->runtime().document_scope(), "ui.s.includes.sub") ==
               std::vector<std::string>{now};
  })) << cvc::state::instance(d.app)(h).value();
  EXPECT_EQ(d.run("(read-all (get-attr (proc-spawn (echo) (list \"print\" \"on\")) \"stdout\"))"),
            "on\n");
}

// A document's load:s are part of it: loading it again stops their programs too, and an on_tick:
// that would go on as it was starts again, since the program it holds is gone.
TEST(ProcSpawn, LoadingADocumentAgainStopsItsLoadsPrograms) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  ari::ProcHostConfig c;
  c.allow = {echo() + " sleep {int}"};
  Doc d(c);
  write_doc("load_sub.ari", worker_doc("sub"));
  const std::string load = "  - load: load_sub.ari\n    as: sub\n    " + worker_grant();
  const fs::path doc = write_doc("load_parent.ari", plain_doc("one") + load);
  d.art->load(doc.string());
  const auto handle = [&](const std::string &want) {
    return d.until([&] {
      d.art->runtime().render();
      return cvc::state::instance(d.app)("ui.s.includes.sub.h").value() == want;
    });
  };
  ASSERT_TRUE(handle("proc:1"));
  rewrite(doc, plain_doc("two") + load);
  ASSERT_TRUE(d.art->reload_if_changed());
  ASSERT_TRUE(handle("proc:2")) << "its on_tick: starts again";
  ASSERT_TRUE(d.until([&] { return d.logged_line("proc:1 exit "); }, 20s));
  // And one the new text has no more.
  rewrite(doc, plain_doc("three"));
  ASSERT_TRUE(d.art->reload_if_changed());
  ASSERT_TRUE(d.until(
      [&] {
        d.art->runtime().render();
        return d.logged_line("proc:2 exit ");
      },
      20s));
  EXPECT_TRUE(ari::scope_programs(&d.art->runtime().document_scope(), "").empty());
}

// An application in a mounts: slot is a document of its own. Loading the document around it leaves
// its programs alone; its own text, changed, stops them, and its on_tick: starts again.
TEST(ProcSpawn, AMountedApplicationsReloadStopsItsPrograms) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  ari::ProcHostConfig c;
  c.allow = {echo() + " sleep {int}"};
  Doc d(c);
  const fs::path worker = write_doc("slot_worker.ari", worker_doc("one"));
  const std::string slot = "  - mounts: apps\n    " + worker_grant();
  const fs::path shell = write_doc("slot_shell.ari", plain_doc("one") + slot);
  d.art->load(shell.string());
  d.at("apps.w.catalog").value(std::string("1")); // a file's is sandboxed, and runs no program
  d.at("apps.w.uri").value(worker.generic_string());
  const auto handle = [&](const std::string &want) {
    return d.until([&] {
      d.art->runtime().render();
      return cvc::state::instance(d.app)("ui.s.includes.w.h").value() == want;
    });
  };
  ASSERT_TRUE(handle("proc:1")) << d.at("apps.w.status").value() << d.at("apps.w.error").value();
  rewrite(shell, plain_doc("two") + slot);
  ASSERT_TRUE(d.art->reload_if_changed());
  for (int i = 0; i < 20; ++i) {
    d.art->runtime().render();
    d.art->drain();
    std::this_thread::sleep_for(5ms);
  }
  EXPECT_FALSE(d.logged_line("proc:1 exit ")) << "the shell's text changed, not its own";
  EXPECT_EQ(ari::scope_programs(&d.art->runtime().document_scope(), "ui.s.includes.w"),
            (std::vector<std::string>{"proc:1"}));
  rewrite(worker, worker_doc("two"));
  ASSERT_TRUE(d.art->reload_if_changed());
  ASSERT_TRUE(handle("proc:2")) << "its on_tick: starts again";
  ASSERT_TRUE(d.until([&] { return d.logged_line("proc:1 exit "); }, 20s));
  EXPECT_EQ(ari::scope_programs(&d.art->runtime().document_scope(), "ui.s.includes.w"),
            (std::vector<std::string>{"proc:2"}));
}

// ── what ended programs left ──────────────────────────────────────────────────────────────────

// How much is queued on the document's channel `name`, in its scheduler.
std::size_t unread(Doc &d, const std::string &name, const std::string &scope = "ui.s") {
  return d.app.exec_scheduler().pending_message_count(scope + ".channels." + name);
}

// What an ended program left unread waits for a late reader, and not for ever: past 16 MiB of it,
// the oldest program's goes. The last program's is always there.
TEST(ProcSpawn, WhatEndedProgramsLeftUnreadIsBoundedInBytes) {
  ari::ProcHostConfig c = any_echo();
  c.limits.channel_capacity = 16 * 1024 * 1024;
  Doc d(c);
  for (int n = 1; n <= 4; ++n) // 6 MiB each
    ASSERT_EQ(d.run("(exit-of (proc-spawn (echo) (list \"err\" \"6291456\")))"), "0 - ended") << n;
  EXPECT_EQ(unread(d, "proc.1.stderr"), 0u);
  EXPECT_EQ(unread(d, "proc.2.stderr"), 0u);
  EXPECT_GT(unread(d, "proc.3.stderr"), 0u);
  EXPECT_EQ(d.run("(str (read-size \"proc.4.stderr\"))"), "6291456");
  EXPECT_EQ(d.run("(str (msg-recv \"proc.1.stderr\"))"), "nil") << "it reads as ended";
  EXPECT_EQ(d.run("(exit-of (proc-spawn (echo) (list \"err\" \"16777216\")))"), "0 - ended");
  EXPECT_EQ(unread(d, "proc.3.stderr"), 0u);
  EXPECT_EQ(d.run("(str (read-size \"proc.5.stderr\"))"), "16777216");
}

// Nor past 256 programs, however little each left.
TEST(ProcSpawn, WhatEndedProgramsLeftUnreadIsBoundedInNumber) {
  ari::ProcHostConfig c = any_echo();
  c.limits.max_live = 16;
  c.limits.rate = 100000;
  Doc d(c);
  constexpr int kAll = 260;
  for (int n = 1; n <= kAll; n += 10) { // ten at a time
    ASSERT_EQ(d.run("(begin (for i (range 10) (begin (set p (proc-spawn (echo) (list \"exit\" "
                    "\"5\"))))) \"ten\")"),
              "ten")
        << n;
    ASSERT_TRUE(d.until(
        [&] { return ari::scope_programs(&d.art->runtime().document_scope(), "").empty(); }));
  }
  std::size_t kept = 0;
  for (int n = 1; n <= kAll; ++n)
    kept += unread(d, "proc." + std::to_string(n) + ".exit");
  EXPECT_EQ(kept, 256u);
}

// A scope that ends takes with it what its ended programs left: an application that is quit, and a
// document that closes.
TEST(ProcSpawn, AScopeThatEndsTakesWhatItsProgramsLeft) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  ari::ProcHostConfig c = any_echo();
  c.allow.push_back(echo() + " sleep {int}");
  Doc d(c);
  write_doc("left_sub.ari", worker_doc("sub"));
  d.art->load(
      write_doc("left_parent.ari",
                plain_doc("one") + "  - load: left_sub.ari\n    as: sub\n    " + worker_grant())
          .string());
  const std::string sub = "ui.s.includes.sub";
  ASSERT_TRUE(d.until([&] {
    d.art->runtime().render();
    return cvc::state::instance(d.app)(sub + ".h").value() == "proc:1";
  }));
  ari::disable_proc(d.app); // the sub's program ends, and nobody reads its exit
  ASSERT_TRUE(d.until([&] { return unread(d, "proc.1.exit", sub) == 1; }));
  ASSERT_TRUE(d.art->runtime().quit_mounted(sub));
  EXPECT_TRUE(d.until(
      [&] {
        d.art->runtime().render();
        return unread(d, "proc.1.exit", sub) == 0;
      },
      10s));

  Doc e;
  ASSERT_EQ(e.run("(get-attr (proc-spawn (echo) (list \"err\" \"10\")) \"handle\")"), "proc:1");
  ASSERT_TRUE(e.until([&] { return unread(e, "proc.1.exit") == 1; }));
  e.art.reset();
  EXPECT_EQ(unread(e, "proc.1.exit") + unread(e, "proc.1.stderr"), 0u);
}

TEST(ProcSpawn, TurningProgramsOffStopsThem) {
  Doc d;
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"sleep\" \"60000\")) \"handle\")"),
            "proc:1");
  const std::string waits = d.start("(exit-of (dict \"exit\" \"proc.1.exit\"))");
  ari::disable_proc(d.app);
  EXPECT_TRUE(has(d.said(waits), " stopped"));
}

// A program is not killed with the process that started it, but with its scope: an action may start
// one and end. A call whose caller is killed before it has the handle leaves none running.
TEST(ProcSpawn, ItOutlivesTheActionThatStartedIt) {
  Doc d;
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"lines\")) \"handle\")"), "proc:1");
  EXPECT_EQ(d.run("(begin (msg-send \"proc.1.stdin\" \"still here\\n\") (get-attr (msg-recv "
                  "\"proc.1.stdout\") \"payload\"))"),
            "still here\n");
}

// A program's channels live in its document's own group. A spawn-isolated child in a group of the
// spawn set has no document to own it, and an action in an action group is outside its home.
TEST(ProcSpawn, OutsideTheDocumentsOwnGroupItIsRefused) {
  for (const char *const where : {"spawn_groups", "parallel_actions"}) {
    SCOPED_TRACE(where);
    Doc d;
    cvc::state &root = cvc::state::instance(d.app);
    root("ariadne.exec.isolate_documents").value(std::string("true"));
    root(std::string("ariadne.exec.") + where).value(std::string("1"));
    d.art.reset();
    d.open();
    if (std::string(where) == "spawn_groups") {
      const std::string said = d.run(
          "(begin (spawn-isolated \"(msg-send \\\"why\\\" (try (begin (proc-spawn \\\"" + echo() +
          "\\\" (list \\\"print\\\" \\\"x\\\")) \\\"ran\\\") (catch (RuntimeError e) (get-attr e "
          "\\\"message\\\")) (catch (Exception e) \\\"other\\\")))\")"
          " (get-attr (msg-recv \"why\") \"payload\"))");
      EXPECT_TRUE(has(said, "proc-spawn: no document here")) << said;
    } else {
      const std::string said =
          d.run("(raised (lambda () (proc-spawn (echo) (list \"print\" \"x\"))))");
      EXPECT_TRUE(has(said,
                      "RuntimeError: proc-spawn: this process runs outside its document's own "
                      "group"))
          << said;
    }
    ASSERT_NE(d.art->runtime().isolated_group(), nullptr) << d.art->runtime().isolation_reason();
    EXPECT_TRUE(ari::scope_programs(&d.art->runtime().document_scope(), "").empty());
  }
}

// A live program keeps the document where it is: its pipes end in that scheduler's channels.
TEST(ProcSpawn, TheDocumentDoesNotMoveWhileItRuns) {
  Doc d;
  cvc::state::instance(d.app)("ariadne.exec.isolate_documents").value(std::string("true"));
  d.art.reset();
  d.open();
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"lines\")) \"handle\")"), "proc:1");
  const se::exec_group *const before = d.art->runtime().isolated_group();
  ASSERT_NE(before, nullptr) << d.art->runtime().isolation_reason();
  int calls = 0;
  d.art->register_verb("late-verb", [&] { ++calls; }); // would have the placement decided again
  EXPECT_EQ(d.run("(begin (msg-send \"proc.1.stdin\" \"a\\n\") (get-attr (msg-recv "
                  "\"proc.1.stdout\") \"payload\"))"),
            "a\n");
  EXPECT_EQ(d.art->runtime().isolated_group(), before);
  EXPECT_EQ(d.run("(begin (msg-close \"proc.1.stdin\") (exit-of (dict \"exit\" \"proc.1.exit\")))"),
            "0 - ended");
  ASSERT_TRUE(
      d.until([&] { return ari::scope_programs(&d.art->runtime().document_scope(), "").empty(); }));
  EXPECT_EQ(d.run("(begin (late-verb) \"called\")"), "called") << "it moves once none runs";
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(d.run("(str (msg-recv \"proc.1.stdout\"))"), "nil") << "ended there too";
}

// What waits for a live program goes on: a host that runs until nothing can (ari run --headless)
// waits for it. With no program behind it, the same wait never ends.
TEST(ProcSpawn, AWaitForALiveProgramGoesOn) {
  Doc d;
  ASSERT_EQ(d.run("(get-attr (proc-spawn (echo) (list \"count\")) \"handle\")"), "proc:1");
  const std::string reader = d.start("(read-all \"proc.1.stdout\")");
  ASSERT_TRUE(d.until([&] { return !d.art->runtime().programs_live(true) ? false : true; }));
  std::this_thread::sleep_for(50ms);
  d.art->drain();
  EXPECT_TRUE(d.art->runtime().programs_live()) << "the program may still write";
  EXPECT_EQ(d.run("(begin (msg-close \"proc.1.stdin\") \"closed\")"), "closed");
  EXPECT_EQ(d.said(reader), "0\n");
  const std::string never = d.start("(msg-recv \"nobody.sends.here\")");
  EXPECT_TRUE(d.until([&] { return !d.art->runtime().programs_live(); })) << never;
}

} // namespace

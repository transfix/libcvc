// ari's testing features end to end (docs/ARIADNE.md "Testing a document"): (quit code) as the
// exit status of check and snapshot, and `ari test` over passing, failing, quitting, timing-out
// and networked documents, in its line and TAP forms, and scripted input (a test's keys and
// clicks, and snapshot --input); and `ari run` reporting a warning while the document runs. The
// ari binary is run as a launcher would.

#include "../cvc/tests/local_http_server.h"
#include "ari_run.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iostream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;
using ari_test::ari;
using ari_test::AriRun;
using ari_test::quoted;
using ari_test::TempDir;
using cvc_test::LocalHttpServer;

namespace {

// A document with `extra` top-level blocks after its meta and root.
std::string doc(const std::string &extra) {
  return "meta: {min_libcvc: 3.7.0}\nroot:\n  - text: hi\n" + extra;
}

bool have_terminal_ari() {
  const AriRun r = ari("info");
  return r.status == 0 && r.output.find("terminal backend (FTXUI)      yes") != std::string::npos &&
         r.output.find(".ari loader (yaml-cpp)        yes") != std::string::npos;
}

#define REQUIRE_ARI()                                                                              \
  do {                                                                                             \
    if (!have_terminal_ari())                                                                      \
      GTEST_SKIP() << "ari lacks FTXUI or yaml-cpp";                                               \
  } while (0)

bool has(const AriRun &r, const std::string &text) {
  return r.output.find(text) != std::string::npos;
}

} // namespace

TEST(AriQuit, CheckAndSnapshotExitWithTheCode) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path three = dir.write("three.ari", doc("init: (quit 3)\n"));
  const fs::path zero = dir.write("zero.ari", doc("init: (quit)\n"));
  for (const char *cmd : {"check", "snapshot"}) {
    SCOPED_TRACE(cmd);
    EXPECT_EQ(ari(std::string(cmd) + " " + quoted(three)).status, 3);
    EXPECT_EQ(ari(std::string(cmd) + " " + quoted(zero)).status, 0);
  }
  // A quit from a later frame ends the snapshot on that frame, with its code.
  const fs::path later =
      dir.write("later.ari", doc("init: (state-set \"n\" 0)\n"
                                 "on_tick: |\n"
                                 "  (state-set \"n\" (+ 1 (int (state-get \"n\"))))\n"
                                 "  (if (= (int (state-get \"n\")) 2) (quit 5))\n"));
  EXPECT_EQ(ari("snapshot --frames 50 " + quoted(later)).status, 5);
  EXPECT_EQ(ari("info --json").status, 0); // info registers (quit) too and still exits 0
}

// An init: that fails fails `ari check`, as it does `arisrvx check --doc`: the document does not
// start as written (ACV-9: 4.0.19 printed the error and exited 0). One that quit with a code first
// keeps that code.
TEST(AriQuit, CheckFailsADocumentWhoseInitFailed) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path bad = dir.write("bad.ari", doc("init: (assert (= 1 2) \"no seed\")\n"));
  const AriRun c = ari("check " + quoted(bad));
  EXPECT_EQ(c.status, 1) << c.output;
  EXPECT_TRUE(has(c, "init: script failed: AssertionError: assertion failed: no seed")) << c.output;
  EXPECT_TRUE(has(c, "ari check: " + bad.string() + ": its init: failed")) << c.output;
  const fs::path quit = dir.write("quit.ari", doc("init: |\n"
                                                  "  (quit 4)\n"
                                                  "  (assert (= 1 2) \"after the quit\")\n"));
  EXPECT_EQ(ari("check " + quoted(quit)).status, 4);
  const fs::path good = dir.write("good.ari", doc("init: (state-set \"x\" \"1\")\n"));
  const AriRun g = ari("check " + quoted(good));
  EXPECT_EQ(g.status, 0) << g.output;
  EXPECT_FALSE(has(g, "its init: failed")) << g.output;
}

TEST(AriTest, PassingDocumentsAndTheSummary) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path a = dir.write(
      "a.ari", doc("init: (state-set \"x\" \"2\")\n"
                   "tests:\n"
                   "  reads_init: (assert (= (state-get \"x\") \"2\") \"init ran first\")\n"
                   "  catches: |\n"
                   "    (assert (= (try (assert false \"m\") (catch (AssertionError e) 1)) 1))\n"
                   "  waits: (sleep 0.02)\n"));
  const fs::path b = dir.write("b.ari", doc("on_tick: (quit 0)\n"));
  const AriRun r = ari("test " + quoted(a) + " " + quoted(b));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, "ok   " + a.string() + " (3 tests, ")) << r.output;
  EXPECT_TRUE(has(r, "ok   " + b.string() + " (")) << r.output;
  EXPECT_TRUE(has(r, "ari test: 2 documents, 0 failed")) << r.output;
}

TEST(AriTest, EachWayToFail) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path asserts =
      dir.write("asserts.ari", doc("tests:\n"
                                   "  good: (assert true)\n"
                                   "  bad: (assert (= (+ 1 1) 3) \"one and one\")\n"
                                   "  raises: (error \"boom\")\n"
                                   "  after: (assert true)\n"));
  const AriRun r = ari("test " + quoted(asserts));
  EXPECT_EQ(r.status, 1) << r.output;
  EXPECT_TRUE(has(r, "FAIL " + asserts.string() + " (4 tests, ")) << r.output; // all four ran
  EXPECT_TRUE(has(r, "test 'bad' failed: AssertionError: assertion failed: one and one "
                     "(at (assert (= (+ 1 1) 3) \"one and one\"))"))
      << r.output;
  EXPECT_TRUE(has(r, "test 'raises' failed: RuntimeError: boom")) << r.output;
  EXPECT_TRUE(has(r, "ari test: 1 document, 1 failed")) << r.output;

  struct Case {
    const char *name;
    std::string text;
    const char *says;
  };
  const Case cases[] = {
      {"quits", doc("init: (quit 4)\n"), "(quit 4)"},
      {"tick", doc("on_tick: (assert (= 1 2) \"tick\")\n"),
       "on_tick: resident [ari#"}, // ... failed: AssertionError: assertion failed: tick
      {"init", doc("init: (assert false \"seed\")\n"),
       "load warning: init: script failed: AssertionError: assertion failed: seed"},
      {"warns", "root:\n  - text: hi\non_tick: (quit 0)\n", "load warning: no meta.min_libcvc"},
      {"broken", "root: [ unclosed\n", "load failed: YAML parse error"},
      {"quit_early", doc("tests:\n  one: (quit 0)\n  two: (assert true)\n"),
       "quit with 1 of 2 tests not finished"},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    const fs::path p = dir.write(std::string(c.name) + ".ari", c.text);
    const AriRun f = ari("test " + quoted(p));
    EXPECT_EQ(f.status, 1) << f.output;
    EXPECT_TRUE(has(f, "FAIL " + p.string())) << f.output;
    EXPECT_TRUE(has(f, c.says)) << f.output;
  }
  const AriRun missing = ari("test " + quoted(dir.path / "nope.ari"));
  EXPECT_EQ(missing.status, 1) << missing.output;
  EXPECT_TRUE(has(missing, "load failed: cannot open")) << missing.output;
}

TEST(AriTest, FramesAndTimeout) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path idle = dir.write("idle.ari", doc(""));
  const AriRun timed = ari("test --timeout 0.5 " + quoted(idle));
  EXPECT_EQ(timed.status, 1) << timed.output;
  EXPECT_TRUE(has(timed, "timed out after 0.5 s (a document with no tests: block ends with (quit "
                         "code), or pass --frames N)"))
      << timed.output;
  const AriRun framed = ari("test --frames 3 " + quoted(idle));
  EXPECT_EQ(framed.status, 0) << framed.output;
  // The clock starts before the load, and a Debug build's load can take over a second (CI's
  // Debug job ran out of 1 s before the test began), so give it 5 s: the test never ends anyway.
  const fs::path stuck =
      dir.write("stuck.ari", doc("tests:\n  waits: (set v (msg-recv \"never\"))\n"));
  const AriRun hung = ari("test --timeout 5 " + quoted(stuck));
  EXPECT_EQ(hung.status, 1) << hung.output;
  EXPECT_TRUE(has(hung, "timed out after 5 s in test 'waits'")) << hung.output;
}

// A program's time backstop under `ari test` is the run's --timeout, not a running app's 0.1 s:
// a Debug build or a slow runner must not kill a program that is merely slow (a few thousand
// steps of the chat component's took longer than that on one). --action-time S sets it, which is
// how this shows the run's own setting is the one a program gets: a millionth of a second kills
// the same program, whatever the machine.
TEST(AriTest, AProgramMayRunAsLongAsTheTimeout) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path work = dir.write("work.ari", doc("tests:\n"
                                                  "  sums: |\n"
                                                  "    (set n 0)\n"
                                                  "    (for i (range 200) (set n (+ n i)))\n"
                                                  "    (assert (= n 19900))\n"));
  const AriRun by_default = ari("test " + quoted(work));
  EXPECT_EQ(by_default.status, 0) << by_default.output;
  const AriRun unlimited = ari("test --action-time 0 " + quoted(work));
  EXPECT_EQ(unlimited.status, 0) << unlimited.output;
  const AriRun tiny = ari("test --action-time 0.000001 " + quoted(work));
  EXPECT_EQ(tiny.status, 1) << tiny.output;
  EXPECT_TRUE(has(tiny, "test 'sums' did not complete: time_limit_exceeded")) << tiny.output;
  const AriRun bad = ari("test --action-time soon " + quoted(work));
  EXPECT_NE(bad.status, 0) << bad.output;
  EXPECT_TRUE(has(bad, "--action-time needs a number of seconds, 0 or more, not 'soon'"))
      << bad.output;
}

// A program's step cap under `ari test` is a running app's, 5000 (ariadne.limits.action_max_steps):
// --max-steps N sets it for the run, 0 for none, and a test's own max_steps: (the map form,
// {run, max_steps}) sets it for that test, in place of the run's.
TEST(AriTest, AStepCapForTheRunOrForOneTest) {
  REQUIRE_ARI();
  TempDir dir;
  // Ten thousand turns of a loop: more than 5000 steps, whatever a turn costs; indented `in`.
  const auto work = [](const std::string &in) {
    return in + "(set n 0)\n" + in + "(for i (range 10000) (set n (+ n i)))\n" + in +
           "(assert (= n 49995000))\n";
  };
  const fs::path run_cap = dir.write("run_cap.ari", doc("tests:\n  heavy: |\n" + work("    ")));
  const AriRun capped = ari("test " + quoted(run_cap));
  EXPECT_EQ(capped.status, 1) << capped.output;
  EXPECT_TRUE(has(capped, "test 'heavy' did not complete: max_steps_exceeded")) << capped.output;
  for (const char *n : {"10000000", "0"}) {
    const AriRun raised = ari(std::string("test --max-steps ") + n + " " + quoted(run_cap));
    EXPECT_EQ(raised.status, 0) << n << ": " << raised.output;
  }
  const AriRun bad = ari("test --max-steps lots " + quoted(run_cap));
  EXPECT_NE(bad.status, 0) << bad.output;
  EXPECT_TRUE(has(bad, "--max-steps needs a whole number of steps, 0 or more, not 'lots'"))
      << bad.output;

  // A test's own cap: the heavy one passes under it, the same work beside it is held to the run's.
  const fs::path own = dir.write("own.ari", doc("tests:\n"
                                                "  heavy:\n"
                                                "    max_steps: 10000000\n"
                                                "    run: |\n" +
                                                work("      ") + "  light: |\n" + work("    ")));
  const AriRun mixed = ari("test " + quoted(own));
  EXPECT_EQ(mixed.status, 1) << mixed.output;
  EXPECT_TRUE(has(mixed, "FAIL " + own.string() + " (2 tests, ")) << mixed.output;
  EXPECT_TRUE(has(mixed, "test 'light' did not complete: max_steps_exceeded")) << mixed.output;
  EXPECT_FALSE(has(mixed, "test 'heavy'")) << mixed.output;
  EXPECT_EQ(ari("test --max-steps 0 " + quoted(own)).status, 0);
  // ... and wins over the run's, a lower one too.
  const fs::path tight =
      dir.write("tight.ari", doc("tests:\n"
                                 "  tight:\n"
                                 "    max_steps: 50\n"
                                 "    run: |\n"
                                 "      (set n 0)\n"
                                 "      (for i (range 10000) (set n (+ n i)))\n"));
  const AriRun lower = ari("test --max-steps 0 " + quoted(tight));
  EXPECT_EQ(lower.status, 1) << lower.output;
  EXPECT_TRUE(has(lower, "test 'tight' did not complete: max_steps_exceeded")) << lower.output;
}

// An optional requires: entry the host lacks is the document's to cope with ((has? NAME) tells its
// programs), so `ari test` reports it as a note and does not fail the document, alone or mounted.
// So for the scene a host without one does not draw, when gl.scene is that entry. A required entry
// still fails the load, and any other load warning still fails the document.
TEST(AriTest, AnOptionalRequirementTheHostLacksIsANote) {
  REQUIRE_ARI();
  TempDir dir;
  const std::string scene = "scene:\n"
                            "  nodes:\n"
                            "    - node: board\n"
                            "      source: { plane: { size: 1 } }\n";
  const fs::path copes =
      dir.write("copes.ari", doc("requires:\n"
                                 "  - { name: gl.scene, optional: true }\n"
                                 "  - { name: no-such-verb, optional: true }\n" +
                                 scene +
                                 "tests:\n"
                                 "  without_it: |\n"
                                 "    (assert (not (has? \"gl.scene\")))\n"
                                 "    (assert (not (has? \"no-such-verb\")))\n"));
  for (const char *how : {"", "--mounted "}) {
    SCOPED_TRACE(how);
    const AriRun r = ari(std::string("test ") + how + quoted(copes));
    EXPECT_EQ(r.status, 0) << r.output;
    EXPECT_TRUE(has(r, "ok   " + copes.string() + " (1 test, ")) << r.output;
    EXPECT_TRUE(has(r, "\n     note: optional requirement gl.scene (")) << r.output;
    // Mounted, a note names the module: "no-such-verb (module 'includes.doc') is not ...".
    EXPECT_TRUE(has(r, "\n     note: optional requirement no-such-verb ")) << r.output;
    EXPECT_TRUE(has(r, " is not available on this host\n")) << r.output;
    EXPECT_FALSE(has(r, "declares a scene")) << r.output; // the gl.scene note says it
    EXPECT_FALSE(has(r, "draws no scene")) << r.output;
    EXPECT_TRUE(has(r, "ari test: 1 document, 0 failed")) << r.output;
  }
  const AriRun tap = ari("test --tap " + quoted(copes));
  EXPECT_EQ(tap.status, 0) << tap.output;
  EXPECT_TRUE(has(tap, "ok 1 - " + copes.string() + " # 1 test, ")) << tap.output;
  EXPECT_TRUE(has(tap, "\n# note: optional requirement no-such-verb is not available on this host"))
      << tap.output;

  // A scene it does not say it copes without is still a warning.
  const fs::path silent = dir.write("silent.ari", doc(scene + "tests:\n  t: (assert true)\n"));
  const AriRun s = ari("test " + quoted(silent));
  EXPECT_EQ(s.status, 1) << s.output;
  EXPECT_TRUE(has(s, "load warning: AppRuntime.load: ")) << s.output;
  EXPECT_TRUE(has(s, "declares a scene but no SceneAdapter is set; scene ignored")) << s.output;
  // A required entry the host lacks fails the load.
  const fs::path needs = dir.write(
      "needs.ari", doc("requires: [gl.scene]\n" + scene + "tests:\n  t: (assert true)\n"));
  const AriRun n = ari("test " + quoted(needs));
  EXPECT_EQ(n.status, 1) << n.output;
  EXPECT_TRUE(has(n, "load failed: this host does not provide what the document requires: "
                     "gl.scene"))
      << n.output;
  // An optional entry beside a real warning: the warning fails it, and the note is still said.
  const fs::path both = dir.write("both.ari", "root:\n"
                                              "  - text: hi\n"
                                              "requires:\n"
                                              "  - { name: no-such-verb, optional: true }\n"
                                              "tests:\n"
                                              "  t: (assert true)\n");
  const AriRun b = ari("test " + quoted(both));
  EXPECT_EQ(b.status, 1) << b.output;
  EXPECT_TRUE(has(b, "FAIL " + both.string())) << b.output;
  EXPECT_TRUE(has(b, "load warning: no meta.min_libcvc")) << b.output;
  EXPECT_TRUE(has(b, "note: optional requirement no-such-verb")) << b.output;
}

TEST(AriTest, TapAndUsage) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path good = dir.write("good.ari", doc("tests:\n  t: (assert true)\n"));
  const fs::path bad = dir.write("bad.ari", doc("tests:\n  t: (assert false \"no\")\n"));
  const AriRun r = ari("test --tap " + quoted(good) + " " + quoted(bad));
  EXPECT_EQ(r.status, 1) << r.output;
  EXPECT_TRUE(has(r, "TAP version 13\n1..2\n")) << r.output;
  EXPECT_TRUE(has(r, "ok 1 - " + good.string() + " # 1 test, ")) << r.output;
  EXPECT_TRUE(has(r, "not ok 2 - " + bad.string() + " # 1 test, ")) << r.output;
  EXPECT_TRUE(has(r, "# test 't' failed: AssertionError: assertion failed: no")) << r.output;
  EXPECT_FALSE(has(r, "ari test: ")) << r.output; // no summary line in TAP

  EXPECT_EQ(ari("test " + quoted(good) + " --tap").status, 2); // flags go first
  EXPECT_EQ(ari("check --tap " + quoted(good)).status, 2);
  EXPECT_EQ(ari("snapshot --timeout 3 " + quoted(good)).status, 2);
  EXPECT_TRUE(has(ari("--help"), "ari test [flags]"));
}

// The network is as snapshot's: off without the flags; with them, a test's request is waited for.
TEST(AriTest, NetworkRulesAreSnapshots) {
  REQUIRE_ARI();
  if (!has(ari("info"), "HTTP (cvc::net)               yes"))
    GTEST_SKIP() << "ari has no HTTP backend";
  LocalHttpServer api([](const LocalHttpServer::Request &req) {
    return req.target == "/ping" ? LocalHttpServer::Reply{200, {}, "pong"}
                                 : LocalHttpServer::Reply{404, {}, ""};
  });
  TempDir dir;
  const fs::path p = dir.write(
      "net.ari", doc("requires: [net]\n"
                     "tests:\n"
                     "  ping: |\n"
                     "    (set r (http-get \"" +
                     api.url("/ping") +
                     "\"))\n"
                     "    (assert (= (get-attr r \"status\") 200) (get-attr r \"error\"))\n"
                     "    (assert (= (bytes.decode (get-attr r \"body\")) \"pong\"))\n"));
  const AriRun off = ari("test " + quoted(p));
  EXPECT_EQ(off.status, 1) << off.output;
  EXPECT_TRUE(has(off, "does not provide what the document requires: net")) << off.output;
  const AriRun on = ari("test --net-allow " + api.origin() + " " + quoted(p));
  EXPECT_EQ(on.status, 0) << on.output;
  EXPECT_TRUE(has(on, "ok   " + p.string() + " (1 test, ")) << on.output;
}

// §6.6 functions under ari test: a library's functions imported and tested directly, and a module
// that calls what its mount granted.
TEST(AriTest, FunctionsImportedAndGranted) {
  REQUIRE_ARI();
  TempDir dir;
  dir.write("semver.ari", "functions: |\n"
                          "  (defun semver-part (v i) (int (nth (string.split v \".\") i)))\n"
                          "  (defun semver-major (v) (semver-part v 0))\n");
  dir.write("badge.ari", "init: (state-set \"major\" (str (semver-major (state-get \"v\"))))\n"
                         "root:\n  - text: badge\n");
  const std::string mount = "  - load: badge.ari\n    as: badge\n";
  const fs::path p = dir.write("semver_test.ari",
                               "meta: {min_libcvc: 3.7.0}\n"
                               "import: semver.ari\n"
                               "init: (state-set \"includes.badge.v\" \"3.7.5\")\n"
                               "root:\n" +
                                   mount + "    functions: [semver-major]\n" +
                                   "tests:\n"
                                   "  major: (assert (= (semver-major \"3.7.5\") 3))\n"
                                   "  part: (assert (= (semver-part \"3.7.5\" 2) 5))\n"
                                   "  module: |\n"
                                   "    (assert (= (state-get \"includes.badge.major\") \"3\")\n"
                                   "            (state-get \"includes.badge.major\"))\n");
  const AriRun r = ari("test " + quoted(p));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, "ok   " + p.string() + " (3 tests, ")) << r.output;

  // Without the grant the module's init: cannot call it, and the load says so.
  const fs::path q = dir.write("ungranted.ari", "meta: {min_libcvc: 3.7.0}\n"
                                                "import: semver.ari\n"
                                                "on_tick: (quit 0)\n"
                                                "root:\n" +
                                                    mount);
  const AriRun u = ari("test " + quoted(q));
  EXPECT_EQ(u.status, 1) << u.output;
  EXPECT_TRUE(has(u, "calls (semver-major ...), which this host does not provide")) << u.output;
}

// A test's calls are checked where the tests run: `ari test` fails a document whose test calls a
// function the host does not provide, while a host that skips the tests: block (`ari check` here,
// a relay in cyprty's case, ACV-9) says nothing of them. A program that runs everywhere is still
// checked everywhere.
TEST(AriTest, OnlyARunOfTheTestsChecksWhatTheyCall) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path p = dir.write("calls.ari", doc("on_tick: (quit 0)\n"
                                                "tests:\n"
                                                "  asks: (acv9-no-such-verb 1)\n"));
  const AriRun c = ari("check " + quoted(p));
  EXPECT_EQ(c.status, 0) << c.output;
  EXPECT_FALSE(has(c, "acv9-no-such-verb")) << c.output;
  const AriRun t = ari("test " + quoted(p));
  EXPECT_EQ(t.status, 1) << t.output;
  EXPECT_TRUE(has(t, "test 'asks' calls (acv9-no-such-verb ...), which this host does not "
                     "provide"))
      << t.output;
  const fs::path q = dir.write("init_calls.ari", doc("init: (acv9-no-such-verb 1)\n"));
  EXPECT_TRUE(has(ari("check " + quoted(q)), "init: calls (acv9-no-such-verb ...)"))
      << "init: runs";
}

// §6.3 a module's on_tick: under ari test: it runs at the mount, so a document testing the module
// sees it tick, and a failing one fails the document, named by its mount.
TEST(AriTest, AModulesOnTickRuns) {
  REQUIRE_ARI();
  TempDir dir;
  dir.write("poller.ari", "init: (state-set \"n\" 0)\n"
                          "on_tick: (state-set \"n\" (+ 1 (int (state-get \"n\"))))\n"
                          "root:\n  - text: poller\n");
  const fs::path p = dir.write("poller_test.ari",
                               "meta: {min_libcvc: 3.7.0}\n"
                               "root:\n  - load: poller.ari\n    as: p\n"
                               "tests:\n"
                               "  ticks: |\n"
                               "    (while (< (int (state-get \"includes.p.n\")) 3) (sleep 0.01))\n"
                               "    (assert (not (state-exists \"n\")) \"the parent's own n\")\n");
  const AriRun r = ari("test " + quoted(p));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, "ok   " + p.string() + " (1 test, ")) << r.output;

  dir.write("broken.ari", "on_tick: (assert (= 1 2))\nroot:\n  - text: broken\n");
  const fs::path q = dir.write("broken_test.ari", "meta: {min_libcvc: 3.7.0}\n"
                                                  "root:\n  - load: broken.ari\n    as: b\n");
  const AriRun f = ari("test --frames 50 " + quoted(q));
  EXPECT_EQ(f.status, 1) << f.output;
  EXPECT_TRUE(has(f, "on_tick: of mount 'ui.docs.")) << f.output;
  EXPECT_TRUE(has(f, ".includes.b' resident")) << f.output;
}

// §13 scripted input: a tests: case written as a list of steps plays keys, text and clicks through
// the terminal UI, so a test presses a button, types into a field and reads what the screen
// shows, with no terminal. A step that never happens fails the test with the step, why, and the
// screen as it was; a malformed one is a load warning. snapshot --input plays the same steps
// before it prints the frame.
namespace {
const std::string kCounter = "meta: {min_libcvc: 4.0.19}\n"
                             "init: (state-set \"ui.n\" 0)\n"
                             "root:\n"
                             "  - text: count\n"
                             "    bind: ui.n\n"
                             "  - button: Add\n"
                             "    id: add\n"
                             "    on: (state-set \"ui.n\" (+ 1 (int (state-get \"ui.n\"))))\n"
                             "  - input_text: Name\n"
                             "    id: name\n"
                             "    bind: ui.name\n";
} // namespace

TEST(AriTest, ScriptedInputPlaysThroughTheUi) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path p = dir.write(
      "counter.ari", kCounter + "tests:\n"
                                "  clicks:\n"
                                "    - click: add\n"
                                "    - click: {text: Add}\n"
                                "    - wait: {text: \"count: 2\"}\n"
                                "    - run: (assert (= (int (state-get \"ui.n\")) 2))\n"
                                "  keys:\n"
                                "    - click: name\n"
                                "    - type: Ada\n"
                                "    - key: Return\n"
                                "    - wait: (= (state-get \"ui.name\") \"Ada\")\n"
                                "  program: (assert (= (state-get \"ui.name\") \"Ada\"))\n");
  const AriRun r = ari("test " + quoted(p));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, "ok   " + p.string() + " (3 tests, ")) << r.output;
}

TEST(AriTest, ScriptedInputFailures) {
  REQUIRE_ARI();
  TempDir dir;
  // A wait that never comes true: the step, why, and the screen, in the line form and in TAP.
  const fs::path never = dir.write("never.ari", kCounter + "tests:\n"
                                                           "  never:\n"
                                                           "    - click: add\n"
                                                           "    - wait: {text: \"count: 5\", "
                                                           "timeout: 0.5}\n");
  const AriRun r = ari("test " + quoted(never));
  EXPECT_EQ(r.status, 1) << r.output;
  EXPECT_TRUE(has(r, "test 'never' failed at step 2, wait: {text: \"count: 5\", timeout: 0.5}: "
                     "not on the screen after 0.5 s"))
      << r.output;
  EXPECT_TRUE(has(r, "the screen:")) << r.output;
  EXPECT_TRUE(has(r, "| ") && has(r, "count: 1")) << r.output; // the frame, after the one click
  const AriRun tap = ari("test --tap " + quoted(never));
  EXPECT_EQ(tap.status, 1) << tap.output;
  EXPECT_TRUE(has(tap, "\n# the screen:\n# | ")) << tap.output; // every line a TAP comment

  // No widget with the id; an expression that stays false; a run: step that raises.
  struct Case {
    const char *name;
    const char *steps;
    const char *says;
  };
  const Case cases[] = {
      {"no_id", "    - click: {id: nope, timeout: 0.3}\n",
       "failed at step 1, click: {id: nope, timeout: 0.3}: no widget with that id on the screen "
       "after 0.3 s"},
      {"false", "    - wait: {until: (= 1 2), timeout: 0.3}\n", "still false after 0.3 s"},
      {"raises", "    - run: (assert false \"in a step\")\n",
       "failed at step 1, run: AssertionError: assertion failed: in a step"},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    const fs::path q =
        dir.write(std::string(c.name) + ".ari", kCounter + "tests:\n  t:\n" + c.steps);
    const AriRun f = ari("test " + quoted(q));
    EXPECT_EQ(f.status, 1) << f.output;
    EXPECT_TRUE(has(f, c.says)) << f.output;
  }

  // A step that is not one: a load warning, and the test is left out.
  const fs::path typo = dir.write("typo.ari", kCounter + "tests:\n"
                                                         "  typo:\n"
                                                         "    - key: Entr\n"
                                                         "  fine: (assert true)\n");
  const AriRun t = ari("test " + quoted(typo));
  EXPECT_EQ(t.status, 1) << t.output;
  EXPECT_TRUE(has(t, "tests: 'typo' step 1: 'Entr' is not a key")) << t.output;
}

// docs/CLEW.md: under dsl: clew, the code in a document's tests is clew wherever it is: a test
// written as a program, the run: of a test written as a map, and a scripted test's run: steps and
// wait: expressions. A false check in each fails its test (before, the steps and the map's run:
// were read as s-expressions, and passed), and a failed wait: is named as it is written. The same
// checks as s-expressions, in a document without dsl:, fail as they did, and a !clew tag makes one
// step's code clew there.
TEST(AriTest, ATestsCodeIsClewUnderDslClew) {
  REQUIRE_ARI();
  TempDir dir;
  const std::string clew = "meta: {name: Clew tests probe, min_libcvc: 4.0.24}\n"
                           "dsl: clew\n"
                           "init: |\n"
                           "  @p.n <- 1\n"
                           "windows:\n"
                           "  - window: Probe\n"
                           "    children:\n"
                           "      - text: probe\n"
                           "tests:\n";
  const std::string sexp = "meta: {name: Sexp tests probe, min_libcvc: 4.0.24}\n"
                           "init: (<- @p.n 1)\n"
                           "root:\n"
                           "  - text: probe\n"
                           "tests:\n";
  struct Case {
    const char *name;
    bool in_clew;
    const char *test;
    const char *says;
  };
  const Case cases[] = {
      {"script_body_false", true, "  t: |\n    assert {@p.n == 2} \"a script body is clew\"\n",
       "test 't' failed: AssertionError: assertion failed: a script body is clew"},
      {"step_run_false", true, "  t:\n    - run: assert {@p.n == 2} \"a run step is clew\"\n",
       "failed at step 1, run: AssertionError: assertion failed: a run step is clew"},
      {"step_wait_until_clew_false", true, "  t:\n    - wait: {until: \"@p.n == 5\", timeout: 1}\n",
       "failed at step 1, wait: {until: \"@p.n == 5\", timeout: 1}: still false after 1 s"},
      {"map_run_false", true,
       "  t:\n    run: assert {@p.n == 2} \"a test map run is clew\"\n    max_steps: 1000\n",
       "test 't' failed: AssertionError: assertion failed: a test map run is clew"},
      {"sexp_step_run_false", false, "  t:\n    - run: (assert (= @p.n 2) \"a run step\")\n",
       "failed at step 1, run: AssertionError: assertion failed: a run step"},
      {"sexp_step_wait_false", false, "  t:\n    - wait: {until: \"(= @p.n 5)\", timeout: 1}\n",
       "failed at step 1, wait: {until: (= @p.n 5), timeout: 1}: still false after 1 s"},
      {"sexp_map_run_false", false,
       "  t:\n    run: (assert (= @p.n 2) \"a test map run\")\n    max_steps: 1000\n",
       "test 't' failed: AssertionError: assertion failed: a test map run"},
      {"tagged_run_false", false, "  t:\n    - run: !clew assert {@p.n == 2} \"a tagged step\"\n",
       "failed at step 1, run: AssertionError: assertion failed: a tagged step"},
      {"tagged_wait_false", false, "  t:\n    - wait: {until: !clew \"@p.n == 5\", timeout: 1}\n",
       "failed at step 1, wait: {until: \"@p.n == 5\", timeout: 1}: still false after 1 s"},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    const fs::path q = dir.write(std::string(c.name) + ".ari", (c.in_clew ? clew : sexp) + c.test);
    const AriRun f = ari("test " + quoted(q));
    EXPECT_EQ(f.status, 1) << f.output;
    EXPECT_TRUE(has(f, c.says)) << f.output;
    EXPECT_FALSE(has(f, "load warning")) << f.output;
  }

  // The checks that hold pass, in each spelling: a wait: on a path is an expression in both, and
  // a frame count stays a number under dsl: clew.
  const fs::path in_clew =
      dir.write("clew_true.ari", clew + "  body: |\n"
                                        "    assert {@p.n == 1} \"a script body\"\n"
                                        "  steps:\n"
                                        "    - run: assert {@p.n == 1} \"a run step\"\n"
                                        "    - wait: '@p.n == 1'\n"
                                        "    - wait: 'not {@p.n == 2}'\n"
                                        "    - wait: '@p.n'\n"
                                        "    - wait: {until: \"@p.n == 1\", timeout: 1}\n"
                                        "    - wait: 1\n"
                                        "    - run: |\n"
                                        "        n <- @p.n + 1\n"
                                        "        assert {n == 2} \"a block\"\n"
                                        "  map:\n"
                                        "    run: assert {@p.n == 1} \"a test map run\"\n"
                                        "    max_steps: 1000\n");
  const fs::path in_sexp =
      dir.write("sexp_true.ari", sexp + "  steps:\n"
                                        "    - run: (assert (= @p.n 1) \"a run step\")\n"
                                        "    - wait: (= @p.n 1)\n"
                                        "    - wait: '@p.n'\n"
                                        "    - wait: {until: \"(= @p.n 1)\", timeout: 1}\n"
                                        "    - run: !clew assert {@p.n == 1} \"a tagged step\"\n"
                                        "  map:\n"
                                        "    run: (assert (= @p.n 1) \"a test map run\")\n"
                                        "    max_steps: 1000\n");
  for (const fs::path &p : {in_clew, in_sexp}) {
    SCOPED_TRACE(p.filename().string());
    const AriRun r = ari("test " + quoted(p));
    EXPECT_EQ(r.status, 0) << r.output;
    EXPECT_FALSE(has(r, "load warning")) << r.output;
  }
}

// §13 a test suite: a document's tests in a directory of their own. The suite's target: names the
// document, which runs as itself (its own import: from its own directory, its init:, its widgets
// and its own tests, which run first), with the suite's import: (from the suite's directory) and
// functions: after the document's, so a suite's function replaces the document's for every program
// of it, init: included. The suite is clew by its own dsl:, the document s-expressions by its.
namespace {
struct SuiteTree {
  TempDir dir;
  fs::path target, suite;
  SuiteTree() {
    fs::create_directories(dir.path / "app");
    fs::create_directories(dir.path / "tests");
    dir.write("app/lib.ari", "functions: |\n  (defun twice (n) (* 2 n))\n");
    target = dir.write("app/counter.ari", "meta: {name: Counter, min_libcvc: 4.0.24}\n"
                                          "import: lib.ari\n"
                                          "functions: |\n"
                                          "  (defun greeting () \"hello\")\n"
                                          "init: |\n"
                                          "  (<- @ui.n 0)\n"
                                          "  (state-set \"ui.greeting\" (greeting))\n"
                                          "root:\n"
                                          "  - text: count\n"
                                          "    bind: ui.n\n"
                                          "  - button: Add\n"
                                          "    id: add\n"
                                          "    on: (<- @ui.n (+ @ui.n 1))\n"
                                          "tests:\n"
                                          "  own_first: (state-set \"ui.order\" \"doc\")\n");
    dir.write("tests/helpers.ari", "functions: |\n  (defun forty-two () 42)\n");
    suite = write("counter.ari", "");
  }
  // A suite of the counter in tests/, `extra` after its meta:, target:, dsl:, import: and
  // functions:, its tests: first.
  fs::path write(const std::string &name, const std::string &extra) const {
    return dir.write("tests/" + name,
                     "meta: {name: counter tests, min_libcvc: 4.0.24}\n"
                     "target: ../app/counter.ari\n"
                     "dsl: clew\n"
                     "import: helpers.ari\n"
                     "functions: |\n"
                     "  defun greeting () \"stubbed\"\n"
                     "tests:\n"
                     "  then_mine: assert {(state-get \"ui.order\") == \"doc\"} \"the target's "
                     "tests ran first\"\n"
                     "  sees_its_functions: |\n"
                     "    assert {(twice 21) == 42} \"the document's import, from its directory\"\n"
                     "    assert {(forty-two) == 42} \"the suite's import, from the suite's\"\n"
                     "    assert {@ui.greeting == \"stubbed\"} \"the suite's function won\"\n"
                     "  adds_one:\n"
                     "    - click: add\n"
                     "    - wait: '@ui.n == 1'\n"
                     "    - run: assert {@ui.n == 1} \"a click adds one\"\n" +
                         extra);
  }
};
} // namespace

TEST(AriTest, ASuiteInItsOwnDirectoryRunsItsTargetsTestsThenItsOwn) {
  REQUIRE_ARI();
  const SuiteTree t;
  // The document alone: its own test, and its own greeting.
  const AriRun alone = ari("test " + quoted(t.target));
  EXPECT_EQ(alone.status, 0) << alone.output;
  EXPECT_TRUE(has(alone, "ok   " + t.target.string() + " (1 test, ")) << alone.output;
  // The suite: the document's test, then the suite's three, named by the suite's file.
  const AriRun r = ari("test " + quoted(t.suite));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, "ok   " + t.suite.string() + " (4 tests, ")) << r.output;
  EXPECT_TRUE(has(r, "ari test: 1 document, 0 failed")) << r.output;
  EXPECT_FALSE(has(r, "load warning")) << r.output;
  // --mounted: the document as the one application of a shell, the suite's functions and tests in
  // its scope.
  const AriRun m = ari("test --mounted " + quoted(t.suite));
  EXPECT_EQ(m.status, 0) << m.output;
  EXPECT_TRUE(has(m, "ok   " + t.suite.string() + " (4 tests, ")) << m.output;
  // ari validate checks a suite as a test run loads it; ari fmt converts it, target: as written.
  const AriRun v = ari("validate " + quoted(t.suite));
  EXPECT_EQ(v.status, 0) << v.output;
  EXPECT_EQ(ari("fmt --to sexp " + quoted(t.suite)).status, 0);
  std::ifstream in(t.suite, std::ios::binary);
  const std::string sexp{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
  EXPECT_NE(sexp.find("target: ../app/counter.ari\n"), std::string::npos) << sexp;
  EXPECT_EQ(sexp.find("dsl:"), std::string::npos) << sexp;
  EXPECT_NE(sexp.find("(defun greeting () \"stubbed\")"), std::string::npos) << sexp;
  const AriRun back = ari("test " + quoted(t.suite));
  EXPECT_EQ(back.status, 0) << back.output;
  EXPECT_TRUE(has(back, "(4 tests, ")) << back.output;
}

TEST(AriTest, ASuiteFailsAsItsTestsSay) {
  REQUIRE_ARI();
  const SuiteTree t;
  struct Case {
    const char *name;
    std::string text;
    const char *says;
  };
  const std::string other = "meta: {min_libcvc: 4.0.24}\ntarget: counter.ari\n";
  const Case cases[] = {
      {"fails", t.write("fails.ari", "  bad: assert {@ui.n == 5} \"not five\"\n").string(),
       "test 'bad' failed: AssertionError: assertion failed: not five"},
      {"clash", t.write("clash.ari", "  own_first: assert true\n").string(),
       "load warning: the test suite's tests: 'own_first' has the name of one of its target's "
       "tests"},
      {"widgets", t.write("widgets.ari", "root:\n  - text: a suite's widget\n").string(),
       "unknown key 'root'"},
      {"of_a_suite", t.dir.write("tests/of_a_suite.ari", other).string(), "is a test suite too"},
      {"nowhere",
       t.dir.write("tests/nowhere.ari", "meta: {min_libcvc: 4.0.24}\ntarget: no/such.ari\n")
           .string(),
       "its target 'no/such.ari' could not be resolved"},
  };
  for (const Case &c : cases) {
    SCOPED_TRACE(c.name);
    const AriRun f = ari("test " + quoted(fs::path(c.text)));
    EXPECT_EQ(f.status, 1) << f.output;
    EXPECT_TRUE(has(f, c.says)) << f.output;
  }
  const AriRun v = ari("validate " + quoted(t.dir.path / "tests" / "widgets.ari"));
  EXPECT_EQ(v.status, 1) << v.output; // a schema problem
  // Only a test run loads a suite, so its stubs never play in an application.
  for (const char *cmd : {"check", "snapshot"}) {
    SCOPED_TRACE(cmd);
    const AriRun c = ari(std::string(cmd) + " " + quoted(t.suite));
    EXPECT_NE(c.status, 0) << c.output;
    EXPECT_TRUE(has(c, "is a test suite of ../app/counter.ari, which only a test run loads"))
        << c.output;
  }
}

// §13 `ari test DIR`: each test suite and each document with tests: in the directory and below,
// in path order; a document without tests: and a hidden directory are passed over, and a
// directory with nothing to run is a usage error.
TEST(AriTest, ADirectoryRunsEverySuiteAndTestedDocument) {
  REQUIRE_ARI();
  const SuiteTree t;
  fs::create_directories(t.dir.path / "tests" / ".hidden");
  fs::create_directories(t.dir.path / "tests" / "more");
  t.dir.write("tests/.hidden/skipped.ari", doc("tests:\n  never: (assert false)\n"));
  t.dir.write("tests/more/tested.ari", doc("tests:\n  one: (assert true)\n"));
  t.dir.write("tests/untested.ari", doc("on_tick: (assert false \"not run\")\n"));
  t.dir.write("tests/notes.txt", "tests:\n  never: (assert false)\n");
  const AriRun r = ari("test " + quoted(t.dir.path / "tests"));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, "tests/counter.ari (4 tests, ")) << r.output;
  EXPECT_TRUE(has(r, "tests/more/tested.ari (1 test, ")) << r.output;
  EXPECT_FALSE(has(r, "untested.ari")) << r.output;
  EXPECT_FALSE(has(r, "skipped.ari")) << r.output;
  EXPECT_TRUE(has(r, "ari test: 2 documents, 0 failed")) << r.output;
  EXPECT_LT(r.output.find("tests/counter.ari"), r.output.find("tests/more/tested.ari")) << r.output;
  const AriRun tap = ari("test --tap " + quoted(t.dir.path / "tests"));
  EXPECT_TRUE(has(tap, "1..2\n")) << tap.output;
  // With the documents beside it: the app directory's counter, on its own.
  const AriRun both = ari("test " + quoted(t.dir.path / "tests") + " " + quoted(t.target));
  EXPECT_TRUE(has(both, "ari test: 3 documents, 0 failed")) << both.output;
  fs::create_directories(t.dir.path / "empty");
  const AriRun none = ari("test " + quoted(t.dir.path / "empty"));
  EXPECT_EQ(none.status, 2) << none.output;
  EXPECT_TRUE(has(none, "holds no test suite and no document with tests:")) << none.output;
}

TEST(AriSnapshot, InputPlaysAScriptFirst) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path p = dir.write("counter.ari", kCounter);
  const fs::path good = dir.write("good.yaml", "- click: add\n"
                                               "- click: add\n"
                                               "- click: name\n"
                                               "- type: Ada\n"
                                               "- wait: {text: \"count: 2\"}\n");
  const AriRun r = ari("snapshot --input " + quoted(good) + " " + quoted(p));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, "count: 2")) << r.output;
  EXPECT_TRUE(has(r, "Ada")) << r.output; // typed into the field, shown in the frame

  const fs::path stuck = dir.write("stuck.yaml", "- wait: {text: never shown, timeout: 0.3}\n");
  const AriRun f = ari("snapshot --input " + quoted(stuck) + " " + quoted(p));
  EXPECT_EQ(f.status, 1) << f.output;
  EXPECT_TRUE(has(f, "count: 0")) << f.output; // the frame it stopped on
  EXPECT_TRUE(has(f, "--input " + stuck.string() +
                         ": step 1, wait: {text: never shown, timeout: 0.3}: not on the screen "
                         "after 0.3 s"))
      << f.output;

  const fs::path bad = dir.write("bad.yaml", "- press: Tab\n");
  const AriRun b = ari("snapshot --input " + quoted(bad) + " " + quoted(p));
  EXPECT_EQ(b.status, 2) << b.output;
  EXPECT_TRUE(has(b, "step 1: 'press' is not a step: key, type, click")) << b.output;
  EXPECT_EQ(ari("snapshot --input " + quoted(dir.path / "missing.yaml") + " " + quoted(p)).status,
            2);
  const AriRun usage = ari("test --input " + quoted(good) + " " + quoted(p));
  EXPECT_EQ(usage.status, 2) << usage.output;
  EXPECT_TRUE(has(usage, "--input is for ari snapshot")) << usage.output;
}

#ifndef _WIN32
// docs/ARIADNE.md §2.4: `ari run` reports a warning while the document runs. Its on_tick: fails
// once (and is restarted); the document never quits. While ari is still running the warning is
// already in --log FILE and on stderr (a file here, not the terminal), and FTXUI's screen shows it
// on the bottom line. A SIGTERM ends the run; the exit summary then counts it.
TEST(AriRun, WarningsWhileTheDocumentRuns) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path d = dir.write("w.ari", doc("init: (state-set \"n\" 0)\n"
                                            "on_tick: |\n"
                                            "  (state-set \"n\" (+ 1 (int (state-get \"n\"))))\n"
                                            "  (if (= (int (state-get \"n\")) 3)\n"
                                            "      (raise (ValueError \"boom\")))\n"));
  const fs::path log = dir.path / "w.log", out = dir.path / "out.txt", err = dir.path / "err.txt";
  // Start ari, wait (at most 20 s) for the warning in the log, then see that ari is still running.
  const std::string script =
      "\"" + std::string(std::getenv("ARI_BINARY")) + "\" run --log " + quoted(log) + " " +
      quoted(d) + " </dev/null >" + quoted(out) + " 2>" + quoted(err) +
      " & pid=$!; i=0; until grep -q 'ValueError: boom' " + quoted(log) +
      " 2>/dev/null || [ $i -ge 400 ]; do i=$((i+1)); sleep 0.05; done; "
      "kill -0 $pid && echo still-running; kill -TERM $pid; wait $pid; echo \"exit $?\"";
  const std::string sh = "sh -c '" + [&] {
    std::string q;
    for (char c : script)
      q += c == '\'' ? std::string("'\\''") : std::string(1, c);
    return q;
  }() + "'";
  FILE *fp = popen(sh.c_str(), "r");
  ASSERT_NE(fp, nullptr);
  std::string said;
  char buf[256];
  while (std::fgets(buf, sizeof buf, fp))
    said += buf;
  pclose(fp);
  const auto slurp = [](const fs::path &p) {
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  };
  const std::string logged = slurp(log), stderr_text = slurp(err), screen = slurp(out);
  EXPECT_NE(said.find("still-running"), std::string::npos) << said << stderr_text;
  EXPECT_NE(said.find("exit 143"), std::string::npos) << said; // 128 + SIGTERM
  const std::string line = "ari: warning: on_tick: resident [";
  EXPECT_NE(logged.find(line), std::string::npos) << logged;
  EXPECT_NE(logged.find("failed: ValueError: boom"), std::string::npos) << logged;
  EXPECT_NE(stderr_text.find(line), std::string::npos) << stderr_text;
  EXPECT_NE(stderr_text.find("ari: 1 warning while the document ran (above)"), std::string::npos)
      << stderr_text;
  EXPECT_NE(screen.find(line), std::string::npos); // the notice line
}
#endif

// ari pack (docs/roadmap/ARIADNE_SHELL.md 4.12): a directory into an .aria archive that its own
// --check reads back as the shell does, pinned by the manifest's SHA-256 it prints and signed by a
// key of its own; a wrong pin is refused, a key is never replaced, a bad command line exits 2.
// Needs no terminal backend.
TEST(AriPack, PacksPinsSignsAndChecks) {
  TempDir dir;
  fs::create_directories(dir.path / "orrery" / "lib");
  dir.write("orrery/main.ari", "meta: { name: Orrery, version: 1.0.0 }\nimport: lib/planets.ari\n"
                               "root:\n  - include: planets\n");
  dir.write("orrery/lib/planets.ari", "units:\n  planets: { text: Mercury }\n");
  const fs::path out = dir.path / "orrery.aria";
  AriRun r = ari("pack " + quoted(dir.path / "orrery") + " -o " + quoted(out));
  ASSERT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, "2 files")) << r.output;
  const std::size_t at = r.output.find("sha256 ");
  ASSERT_NE(at, std::string::npos) << r.output;
  const std::string pin = r.output.substr(at + 7, 64);
  r = ari("pack --check " + quoted(out) + " --pin " + pin);
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_TRUE(has(r, "entry main.ari")) << r.output;
  EXPECT_TRUE(has(r, "name Orrery")) << r.output;
  EXPECT_TRUE(has(r, "signed unsigned")) << r.output;
  r = ari("pack --check " + quoted(out) + " --pin " + std::string(64, '0'));
  EXPECT_EQ(r.status, 1) << r.output;
  EXPECT_TRUE(has(r, "refused") && has(r, "pin")) << r.output;

  const fs::path key = dir.path / "signing.key";
  r = ari("pack --new-key " + quoted(key));
  if (r.status == 1 && has(r, "no Ed25519")) {
    std::cout << "[ SKIPPED ] signing: this build has no Ed25519\n";
  } else {
    ASSERT_EQ(r.status, 0) << r.output;
    const std::size_t pub_at = r.output.find("public key ");
    ASSERT_NE(pub_at, std::string::npos) << r.output;
    const std::string pub = r.output.substr(pub_at + 11, 64);
    const fs::path signed_out = dir.path / "signed.aria";
    r = ari("pack " + quoted(dir.path / "orrery") + " --sign " + quoted(key) +
            " --publisher alice@tx.wtf -o " + quoted(signed_out));
    ASSERT_EQ(r.status, 0) << r.output;
    EXPECT_TRUE(has(r, "signed")) << r.output;
    r = ari("pack --check " + quoted(signed_out));
    EXPECT_EQ(r.status, 0) << r.output;
    EXPECT_TRUE(has(r, "signed unbound by key " + pub)) << "no account to ask here\n" << r.output;
    r = ari("pack --new-key " + quoted(key));
    EXPECT_EQ(r.status, 1);
    EXPECT_TRUE(has(r, "never replaced")) << r.output;
  }
  EXPECT_EQ(ari("pack").status, 2);
  EXPECT_EQ(ari("pack a b").status, 2);
  EXPECT_EQ(ari("pack --bogus x").status, 2);
  EXPECT_EQ(ari("pack " + quoted(dir.path / "missing")).status, 1);
}

// ari fmt (docs/CLEW.md, "Converting a file") end to end: --stdout, --check and writing in place,
// and a bad command line. ariadne_fmt_test has the cases.
TEST(AriFmt, ConvertsADocumentInPlace) {
  if (!has(ari("info"), ".ari loader (yaml-cpp)        yes"))
    GTEST_SKIP() << "ari lacks yaml-cpp";
  TempDir dir;
  const fs::path path = dir.path / "doc.ari";
  const std::string sexp = "meta: { name: t }\ninit: (state-set \"a\" 1)\n";
  const std::string clew = "meta: { name: t }\ndsl: clew\ninit: state-set \"a\" 1\n";
  std::ofstream(path, std::ios::binary) << sexp;
  const auto text = [&path] {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  };
  AriRun r = ari("fmt --to clew --stdout " + quoted(path));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_EQ(r.output, clew);
  r = ari("fmt --check --to clew " + quoted(path));
  EXPECT_EQ(r.status, 1) << r.output;
  EXPECT_TRUE(has(r, "would change")) << r.output;
  EXPECT_EQ(text(), sexp);
  r = ari("fmt --to clew " + quoted(path));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_EQ(text(), clew);
  r = ari("fmt --to sexp " + quoted(path));
  EXPECT_EQ(r.status, 0) << r.output;
  EXPECT_EQ(text(), sexp);
  EXPECT_EQ(ari("fmt --to lisp " + quoted(path)).status, 2);
  EXPECT_EQ(ari("fmt").status, 2);
  EXPECT_TRUE(has(ari("fmt --help"), "usage: ari fmt"));
}

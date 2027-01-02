// IO-3b (docs/roadmap/ARIADNE_STDIO.md 5.4; document_stdio.h, headless.h): a document's stdin,
// stdout and stderr. What a host's ends hear from init: on, from the document and its mounted
// modules, in each group a document's programs run in; whose bytes reach stdout as they are and
// whose are labelled; and `ari run --headless`'s loop over real pipes: every byte, a reader that
// left, signals, the exit rules, the frame rate, and an idle document's CPU. The ari binary's own
// tests are src/ari/ari_stdio_test.cpp.

#include "cpu_time.h"
#include "os_pipe.h"
#include "temp_path.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/document_stdio.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/headless.h>
#include <cvc/ariadne/host_warnings.h>
#include <cvc/ariadne/script_engine.h>
#include <cvc/core/app.h>
#include <cvc/core/async_task.h>
#include <cvc/core/exec_pool.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/exec_router.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/stdio_edge.h>
#include <cvc/state/state_exec/stdio_pump.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include <io.h> // _dup2
#else
#include <unistd.h>
#endif

using namespace cvc::ariadne;
using namespace cvc_test; // os_pipe.h
namespace fs = std::filesystem;
namespace se = cvc::state_exec;
using namespace std::chrono_literals;

namespace {

// Every document here is a YAML file, and a module opens as a frame is laid out.
#define REQUIRE_HOST()                                                                             \
  do {                                                                                             \
    if (!AppRuntime::have_yaml() || !FtxuiBackend::available())                                    \
      GTEST_SKIP() << "libcvc built without yaml-cpp or FTXUI";                                    \
  } while (0)

bool under_sanitizer() { // the sanitizer jobs set it; their builds run several times slower
  const char *v = std::getenv("CVC_LOCKS_SANITIZER");
  return v && *v && std::string(v) != "0";
}

// One message a host's end was given.
struct Said {
  std::string mount; // "" for the document's own
  se::stdio_name name;
  std::string text;
};

// A host's ends that keep what they are given, with `room` for each write and a consumer that may
// have left.
struct Ears {
  std::vector<Said> said;
  std::size_t room = std::numeric_limits<std::size_t>::max();
  DocumentStdio stdio() {
    DocumentStdio io;
    io.sink = [this](const std::string &, const std::string &mount) {
      se::stdio_sink s;
      s.room = [this](se::stdio_name) { return room; };
      s.write = [this, mount](se::stdio_name n, const se::value_t &m) {
        said.push_back({mount, n, se::stdio_payload(m)});
      };
      return s;
    };
    return io;
  }
  std::string text(se::stdio_name n = se::stdio_name::out, const std::string &mount = {}) const {
    std::string all;
    for (const Said &s : said)
      if (s.name == n && s.mount == mount)
        all += s.text;
    return all;
  }
};

// A document in a folder of its own, laid out by a real backend as `ari run --headless` does. As it
// goes it writes what still waits to its ends, so a test declares what those use before it.
struct Doc {
  fs::path dir;
  cvc::app app;
  FtxuiBackend be;
  AppRuntime art;
  std::vector<std::string> warned;
  explicit Doc(const std::string &name)
      : dir(process_temp_path("ariadne_stdio_test_" + name)), art(app, "ui.docs.io") {
    fs::remove_all(dir);
    fs::create_directories(dir);
    art.set_backend(be);
    art.register_quit();
    art.set_warning_listener([this](const std::string &w) { warned.push_back(w); });
  }
  ~Doc() {
    std::error_code ec;
    fs::remove_all(dir, ec);
  }
  void write(const std::string &file, const std::string &text) const {
    std::ofstream(dir / file, std::ios::binary) << "meta: {min_libcvc: 3.4.0}\n" << text;
  }
  void load(const std::string &text) {
    write("doc.ari", text);
    for (const std::string &w : art.load((dir / "doc.ari").string()))
      warned.push_back(w);
  }
  void lay_out() { be.render_to_string(art.runtime(), 80, 24, false); }
  void frame() {
    art.drain();
    lay_out();
  }
  template <class Pred> bool until(Pred pred) {
    return eventually([&] {
      frame();
      return pred();
    });
  }
  std::string val(const std::string &key) {
    cvc::state *n = cvc::state::instance(app).findDescendant("ui.docs.io." + key);
    return n ? n->value() : std::string();
  }
  std::string warnings() const {
    std::string all;
    for (const std::string &w : warned)
      all += w + "\n";
    return all;
  }
};

const char *const kRoot = "root:\n  - text: x\n";

// An on_tick: that runs `body` once, at the first frame.
std::string once(const std::string &body) {
  return "on_tick: |\n  (if (not (state-exists \"once\"))\n    (begin (state-set \"once\" 1)\n    "
         " " +
         body + "))\n";
}

const char *const kRow100 = "0123456789012345678901234567890123456789012345678901234567890123456789"
                            "0123456789012345678901";

// What print_rows' program prints: a number and a string, which print quotes.
std::string rows(int from, int n) {
  std::string all;
  for (int i = from; i < from + n; ++i)
    all += std::to_string(100000 + i) + " \"" + kRow100 + "\"\n";
  return all;
}
std::string print_rows(int from, int n) {
  return "(begin (set i " + std::to_string(100000 + from) + ") (while (< i " +
         std::to_string(100000 + from + n) + ") (begin (print i \"" + kRow100 +
         "\") (set i (+ i 1)))))";
}

} // namespace

// ── a host's ends (Runtime::set_stdio) ──────────────────────────────────────────────────────────

// init:'s lines and a later program's take one path from the first, so a document never writes in
// two encodings; nothing of either reaches the process's own stdout or stderr.
TEST(DocumentStdio, InitAndLaterLinesTakeOnePath) {
  REQUIRE_HOST();
  Ears ears;
  Doc d("one_path");
  d.art.set_stdio(ears.stdio());
  testing::internal::CaptureStdout();
  testing::internal::CaptureStderr();
  d.load(
      "init: |\n  (begin (print \"one\") (eprint \"two\") (msg-send \"stdout\" \"three\\n\"))\n" +
      once("(begin (print \"four\") (state-set \"done\" 1))") + kRoot);
  EXPECT_EQ(ears.text(), "\"one\"\nthree\n") << "init:'s came with the load";
  const bool done = d.until([&] { return d.val("done") == "1"; });
  const std::string err = testing::internal::GetCapturedStderr();
  const std::string out = testing::internal::GetCapturedStdout();
  ASSERT_TRUE(done) << d.warnings();
  EXPECT_EQ(ears.text(), "\"one\"\nthree\n\"four\"\n");
  EXPECT_EQ(ears.text(se::stdio_name::err), "\"two\"\n");
  EXPECT_EQ(out, "");
  EXPECT_EQ(err, "");
}

// init: runs to its end before the document does, so its stdin is at its end: a read-line there
// gives nil at once and leaves the input to the document's programs.
TEST(DocumentStdio, InitsReadLineIsAtItsEnd) {
  REQUIRE_HOST();
  os_pipe in, out, err;
  put(in.w, "first\n");
  se::stdio_edge edge(pipes(in.r, out.w, err.w));
  Doc d("init_read");
  d.art.set_stdio(edge_stdio(edge));
  const auto from = std::chrono::steady_clock::now();
  d.load("init: (state-set \"init\" (if (is-null (read-line)) \"nil\" \"a line\"))\n" +
         once("(state-set \"got\" (read-line))") + kRoot);
  EXPECT_LT(std::chrono::steady_clock::now() - from, 4s) << "init: waited for a line";
  EXPECT_EQ(d.val("init"), "nil") << d.warnings();
  EXPECT_FALSE(d.art.init_failed()) << d.warnings();
  EXPECT_TRUE(d.until([&] { return d.val("got") == "first"; })) << d.val("got") << d.warnings();
  in.close_w();
  d.art.clear_stdio();
}

// An init: may print more than its channel holds: its host takes it as it runs.
TEST(DocumentStdio, AnInitThatPrintsMoreThanItsChannelHoldsLosesNothing) {
  REQUIRE_HOST();
  Ears ears;
  Doc d("init_flood");
  ears.room = 10000; // a pass at a time
  d.art.set_stdio(ears.stdio());
  d.load("init: |\n  " + print_rows(0, 2000) + "\n" + kRoot);
  EXPECT_FALSE(d.art.init_failed()) << d.warnings();
  EXPECT_EQ(ears.text(), rows(0, 2000));
}

// Nothing sends to init:, so one that waits for a message ends at once and says why, as it does
// with no ends set, rather than holding its host up to the lane's time limit.
TEST(DocumentStdio, AnInitThatWaitsForAMessageEndsAtOnce) {
  REQUIRE_HOST();
  const std::pair<const char *, bool> inits[] = {
      {"(begin (set m (msg-recv \"nobody\")) 1)", true},
      {"(begin (spawn \"(begin (set m (msg-recv \\\"jobs\\\")) 1)\") 1)",
       false}, // it ended; its child
  };
  for (const auto &[init, fails] : inits) {
    SCOPED_TRACE(init);
    Ears ears;
    Doc d("init_waits");
    d.art.set_stdio(ears.stdio());
    const auto from = std::chrono::steady_clock::now();
    d.load("init: |\n  " + std::string(init) + "\n" + kRoot);
    EXPECT_LT(std::chrono::steady_clock::now() - from, under_sanitizer() ? 4s : 2s);
    EXPECT_EQ(d.art.init_failed(), fails) << d.warnings();
  }
}

// The critic's first blocking issue: a mounted module that prints more than the 64 KiB its
// stdout holds. Its scope is emptied as the document's is, so it goes on; its init:'s output too.
TEST(DocumentStdio, AMountsPrintNeverParksForGood) {
  REQUIRE_HOST();
  Ears ears;
  Doc d("mount");
  d.art.set_stdio(ears.stdio());
  d.write("kid.ari", "init: |\n  " + print_rows(0, 1000) + "\n" +
                         once("(begin " + print_rows(1000, 2000) + " (state-set \"done\" 1))") +
                         kRoot);
  d.load("root:\n  - load: kid.ari\n    as: kid\n");
  ASSERT_TRUE(d.until([&] { return d.val("includes.kid.done") == "1"; }))
      << ears.text(se::stdio_name::out, "includes.kid").size() << " bytes; " << d.warnings();
  d.frame();
  EXPECT_EQ(ears.text(se::stdio_name::out, "includes.kid"), rows(0, 3000));
  EXPECT_EQ(ears.text(), "") << "a mount's output came as the document's own";
}

// A program still moves its child with the snapshot verb once a host gave the document stdio: the
// restored child has its restorer's ends again, and each line comes out once. In a mounted module
// too, whose stdin its host left at its end.
TEST(DocumentStdio, AProgramStillMovesItsChildWithTheSnapshotVerb) {
  REQUIRE_HOST();
  Ears ears;
  Doc d("move_child");
  d.art.set_stdio(ears.stdio());
  const std::string moves = once(
      "(begin (print 1)"
      " (set c (spawn-isolated \"(begin (print 2) (msg-send \\\"ready\\\" 1) (msg-recv \\\"go\\\")"
      " (print 3) (msg-send \\\"done\\\" 1))\"))"
      " (msg-recv \"ready\")"
      " (state-set \"how\" (try (begin (restore (snapshot c #t)) \"moved\")"
      " (catch (RuntimeError e) (get-attr e \"reason\"))))"
      " (msg-send \"go\" 1) (msg-recv \"done\") (state-set \"done\" 1))");
  d.write("kid.ari", moves + kRoot);
  d.load(moves + "root:\n  - load: kid.ari\n    as: kid\n");
  const bool all =
      d.until([&] { return d.val("done") == "1" && d.val("includes.kid.done") == "1"; });
  EXPECT_EQ(d.val("how"), "moved");
  EXPECT_EQ(d.val("includes.kid.how"), "moved");
  ASSERT_TRUE(all) << d.warnings();
  d.frame();
  EXPECT_EQ(ears.text(), "1\n2\n3\n");
  EXPECT_EQ(ears.text(se::stdio_name::out, "includes.kid"), "1\n2\n3\n");
}

// A host with several documents pumps the app once a frame for them all (Runtime::drain_begin and
// drain_end): each still hears its own programs, past what a channel holds.
TEST(DocumentStdio, AHostThatPumpsTheAppItselfHearsEveryLine) {
  REQUIRE_HOST();
  Ears ears;
  Doc d("one_pump");
  d.art.set_stdio(ears.stdio());
  d.load(once("(begin " + print_rows(0, 2000) + " (state-set \"done\" 1))") + kRoot);
  ASSERT_TRUE(eventually([&] {
    d.art.drain_begin();
    d.app.exec_pump_frame();
    d.art.drain_end();
    return d.val("done") == "1";
  })) << ears.text().size()
      << " bytes; " << d.warnings();
  d.frame();
  EXPECT_EQ(ears.text(), rows(0, 2000));
}

// A mount reads no stdin: it is the document's, and a mount's is at its end.
TEST(DocumentStdio, StdinIsTheDocumentsAlone) {
  REQUIRE_HOST();
  os_pipe in, out, err;
  put(in.w, "for the document\n");
  se::stdio_edge edge(pipes(in.r, out.w, err.w));
  Doc d("stdin");
  d.art.set_stdio(edge_stdio(edge));
  d.write("kid.ari",
          once("(state-set \"got\" (if (is-null (read-line)) \"nil\" \"a line\"))") + kRoot);
  d.load("root:\n  - load: kid.ari\n    as: kid\n");
  ASSERT_TRUE(d.until([&] { return !d.val("includes.kid.got").empty(); })) << d.warnings();
  EXPECT_EQ(d.val("includes.kid.got"), "nil");
  d.art.run_program("(state-set \"got\" (read-line))");
  EXPECT_TRUE(d.until([&] { return d.val("got") == "for the document"; })) << d.warnings();
  in.close_w();
  d.art.clear_stdio();
}

// IO-4: a channels: grant has a direction. A module granted one to send on hands its parent what it
// sends, and can't take back what waits there, the parent's own messages included.
TEST(ChannelGrant, ASendGrantOnlySends) {
  REQUIRE_HOST();
  Doc d("send_grant");
  const auto tried = [](const std::string &call) {
    return " (try (begin " + call + " \"allowed\") (catch (PermissionError e) \"refused\"))";
  };
  // It starts once the document's own message waits on `a`.
  d.write("kid.ari",
          once("(begin (set first (get-attr (msg-recv \"down\") \"payload\"))"
               " (msg-send \"up\" \"from the kid\") (state-set \"got\" (json-encode (list first" +
               tried("(msg-pending \"up\")") + tried("(msg-recv \"up\")") +
               tried("(msg-close \"up\")") + tried("(msg-send \"down\" 1)") + "))))") +
              kRoot);
  d.load("channels: [a, b, up, down]\n" +
         once("(begin (msg-send \"a\" \"the document's\") (msg-send \"b\" \"for the kid\"))") +
         "root:\n  - load: kid.ari\n    as: kid\n    channels:\n"
         "      up: {to: a, mode: send}\n      down: {to: b, mode: recv}\n");
  ASSERT_TRUE(d.until([&] { return !d.val("includes.kid.got").empty(); })) << d.warnings();
  EXPECT_EQ(d.val("includes.kid.got"),
            R"(["for the kid","refused","refused","refused","refused"])");
  d.art.run_program(
      "(state-set \"heard\" (json-encode (list (get-attr (msg-recv \"a\") \"payload\")"
      " (get-attr (msg-recv \"a\") \"payload\"))))");
  EXPECT_TRUE(d.until([&] { return !d.val("heard").empty(); })) << d.warnings();
  EXPECT_EQ(d.val("heard"), R"(["the document's","from the kid"])");
}

// The host's ends change under a running program: what it wrote before goes to the old ones, what
// it writes next to the new, and with none it prints to stdout again.
TEST(DocumentStdio, ARunningProgramFollowsAChangeOfItsHostsEnds) {
  REQUIRE_HOST();
  Ears first, second;
  Doc d("change");
  d.art.set_stdio(first.stdio());
  d.load("on_tick: (begin (print (state-get \"say\")) (state-set \"n\" (+ 1 (int (state-get "
         "\"n\")))))\nstate: {n: 0, say: a}\n" +
         std::string(kRoot));
  const auto ticks = [&](int more) {
    const int upto = std::atoi(d.val("n").c_str()) + more;
    return d.until([&] { return std::atoi(d.val("n").c_str()) >= upto; });
  };
  ASSERT_TRUE(ticks(2)) << d.warnings();
  d.art.set_stdio(second.stdio());
  cvc::state::instance(d.app)("ui.docs.io.say").value("b");
  ASSERT_TRUE(ticks(3)) << d.warnings();
  EXPECT_NE(first.text().find("\"a\"\n"), std::string::npos) << first.text();
  EXPECT_EQ(first.text().find("\"b\"\n"), std::string::npos) << first.text();
  EXPECT_NE(second.text().find("\"b\"\n"), std::string::npos) << second.text();
  const std::size_t heard = second.said.size();
  testing::internal::CaptureStdout();
  d.art.clear_stdio();
  cvc::state::instance(d.app)("ui.docs.io.say").value("c");
  const bool on = ticks(3);
  const std::string out = testing::internal::GetCapturedStdout();
  EXPECT_TRUE(on) << d.warnings();
  EXPECT_NE(out.find("\"c\"\n"), std::string::npos) << out;
  EXPECT_EQ(second.said.size(), heard);
}

// A reload keeps the ends: what the old document wrote is written, and the new one's follows.
TEST(DocumentStdio, AReloadKeepsTheEnds) {
  REQUIRE_HOST();
  Ears ears;
  Doc d("reload");
  d.art.set_stdio(ears.stdio());
  d.load(once("(begin (print \"old\") (state-set \"done\" 1))") + kRoot);
  ASSERT_TRUE(d.until([&] { return d.val("done") == "1"; })) << d.warnings();
  d.load("init: (print \"new init\")\non_tick: |\n  (if (not (state-exists \"again\"))\n"
         "    (begin (state-set \"again\" 1) (print \"new\") (state-set \"redone\" 1)))\n" +
         std::string(kRoot));
  ASSERT_TRUE(d.until([&] { return d.val("redone") == "1"; })) << d.warnings();
  d.frame();
  EXPECT_EQ(ears.text(), "\"old\"\n\"new init\"\n\"new\"\n");
}

// A host that goes on without its output's reader (arigl's window): what is printed after it left
// is dropped, and print doesn't raise.
TEST(DocumentStdio, AHostMayGoOnWithoutItsReader) {
  REQUIRE_HOST();
  os_pipe in, out, err;
  out.close_r();
  se::stdio_edge edge(pipes(in.r, out.w, err.w));
  Doc d("unread");
  d.art.set_stdio(edge_stdio(edge, /*read_stdin=*/true, /*drop_when_gone=*/true));
  d.load(once("(print 0)") + kRoot);
  ASSERT_TRUE(d.until([&] { return edge.gone(se::stdio_name::out); }));
  d.art.run_program("(begin (print 1) (print 2) (state-set \"done\" 1))");
  EXPECT_TRUE(d.until([&] { return d.val("done") == "1"; })) << d.warnings();
  EXPECT_FALSE(d.art.runtime().stdout_gone());
  d.art.clear_stdio();
}

// A module or an application that a reload leaves running goes on being heard: its on_tick: is the
// one that was there, and no new program starts beside it. In the app's group, and in the
// document's own.
TEST(DocumentStdio, WhatAReloadLeavesRunningIsStillHeard) {
  REQUIRE_HOST();
  for (const int i : {0, 1, 2, 3}) {
    const bool mounted = (i & 1) != 0; // an application a mounts: opened, or a load:
    const bool isolated = (i & 2) != 0;
    SCOPED_TRACE(std::string(mounted ? "mounts:" : "load:") + (isolated ? ", isolated" : ""));
    Ears ears;
    Doc d("reload_kept");
    if (isolated) {
      cvc::state::instance(d.app)("state_exec.locks.threading").value(std::string("shared"));
      cvc::pool_options o;
      o.threads = 2;
      d.app.exec_pool(o);
      cvc::state::instance(d.app)("ariadne.exec.isolate_documents").value(std::string("true"));
    }
    d.art.set_stdio(ears.stdio());
    d.write("kid.ari", "on_tick: (begin (state-set \"n\" (+ 1 (int (state-get \"n\")))) (print "
                       "(int (state-get \"n\"))))\nstate: {n: 0}\n" +
                           std::string(kRoot));
    const std::string doc =
        mounted ? "root:\n  - mounts: apps\n" : "root:\n  - load: kid.ari\n    as: kid\n";
    d.load(doc);
    if (mounted)
      cvc::state::instance(d.app)("ui.docs.io.apps.kid.uri")
          .value((d.dir / "kid.ari").generic_string());
    const auto heard = [&] { return ears.text(se::stdio_name::out, "includes.kid"); };
    ASSERT_TRUE(d.until([&] { return heard().find("3\n") != std::string::npos; }))
        << heard() << d.warnings();
    for (const char *const reload : {"first", "second"}) {
      d.load(doc);
      const std::size_t before = heard().size();
      EXPECT_TRUE(eventually(
          [&] {
            d.frame();
            return heard().size() > before + 8;
          },
          10s))
          << "after the " << reload << " reload: n is " << d.val("includes.kid.n") << "; "
          << d.warnings();
    }
  }
}

// A program of the document's own, in flight over a reload, is heard too, and still reads.
TEST(DocumentStdio, AProgramInFlightOverAReloadKeepsItsEnds) {
  REQUIRE_HOST();
  os_pipe in, out, err;
  se::stdio_edge edge(pipes(in.r, out.w, err.w));
  Doc d("reload_flight");
  d.art.set_stdio(edge_stdio(edge));
  d.load(kRoot);
  d.art.run_program("(begin (state-set \"up\" 1) (state-set \"got\" (read-line)) (print 1))");
  ASSERT_TRUE(d.until([&] { return d.val("up") == "1"; })) << d.warnings();
  d.frame();
  d.load(kRoot);
  put(in.w, "late\n");
  EXPECT_TRUE(eventually(
      [&] {
        d.frame();
        return d.val("got") == "late";
      },
      10s))
      << "'" << d.val("got") << "' " << d.warnings();
  in.close_w();
  d.art.clear_stdio();
}

// A module that the new document no longer has isn't kept for: its stdout is a name again that
// nothing reads.
TEST(DocumentStdio, AModuleTheReloadDropsLeavesNoEnds) {
  REQUIRE_HOST();
  Ears ears;
  Doc d("reload_dropped");
  d.art.set_stdio(ears.stdio());
  d.write("kid.ari", "on_tick: (print 1)\n" + std::string(kRoot));
  d.load("root:\n  - load: kid.ari\n    as: kid\n");
  const auto heard = [&] { return ears.text(se::stdio_name::out, "includes.kid"); };
  ASSERT_TRUE(d.until([&] { return !heard().empty(); })) << d.warnings();
  const std::string key = se::resolve_channel_key("ui.docs.io.includes.kid", "stdout");
  ASSERT_TRUE(d.app.exec_scheduler().channel_declared(key)) << key;
  d.load(kRoot);
  d.frame();
  d.frame();
  EXPECT_FALSE(d.app.exec_scheduler().channel_declared(key)) << key;
}

// What a new document says of its stdout (channels:) holds once the module the reload dropped has
// stopped, whose ends go with it.
TEST(DocumentStdio, AReloadThatDropsAModuleKeepsTheDocumentsPolicies) {
  REQUIRE_HOST();
  Ears ears;
  Doc d("reload_policy");
  d.art.set_stdio(ears.stdio());
  d.write("kid.ari", "on_tick: (print 1)\n" + std::string(kRoot));
  d.load(once("(print \"old\")") + "root:\n  - load: kid.ari\n    as: kid\n");
  ASSERT_TRUE(d.until([&] {
    return !ears.text().empty() && !ears.text(se::stdio_name::out, "includes.kid").empty();
  })) << d.warnings();
  d.load("channels:\n  - {channel: stdout, capacity: 8KiB, full: drop, tee: [log]}\n"
         "  - {channel: log, capacity: 64KiB, full: drop}\n" +
         std::string(kRoot));
  for (int i = 0; i < 3; ++i)
    d.frame();
  const se::channel_stats out =
      d.app.exec_scheduler().get_channel_stats(se::resolve_channel_key("ui.docs.io", "stdout"));
  EXPECT_TRUE(out.declared);
  EXPECT_EQ(out.policy.capacity, 8192u);
  EXPECT_EQ(out.policy.full, se::channel_full::drop);
  d.art.run_program("(begin (print \"new\") (state-set \"done\" 1))");
  ASSERT_TRUE(d.until([&] { return d.val("done") == "1"; })) << d.warnings();
  d.frame();
  EXPECT_EQ(ears.text(), "\"old\"\n\"new\"\n");
  EXPECT_EQ(
      d.app.exec_scheduler().pending_message_count(se::resolve_channel_key("ui.docs.io", "log")),
      1u)
      << "its copy";
}

// A host that took its ends back, and loads again: what the reload keeps running prints to the
// process's own stdout, as it did before the load.
TEST(DocumentStdio, AReloadWithNoEndsStillPrintsWhatItKeeps) {
  REQUIRE_HOST();
  Ears ears;
  Doc d("reload_no_ends");
  d.art.set_stdio(ears.stdio());
  d.write("kid.ari",
          "on_tick: (begin (print (state-get \"say\")) (state-set \"n\" (+ 1 (int (state-get "
          "\"n\")))))\nstate: {n: 0, say: a}\n" +
              std::string(kRoot));
  const std::string doc = "root:\n  - load: kid.ari\n    as: kid\n";
  d.load(doc);
  const auto ticks = [&](int more) {
    const int upto = std::atoi(d.val("includes.kid.n").c_str()) + more;
    return d.until([&] { return std::atoi(d.val("includes.kid.n").c_str()) >= upto; });
  };
  ASSERT_TRUE(ticks(2)) << d.warnings();
  testing::internal::CaptureStdout();
  d.art.clear_stdio();
  d.load(doc);
  cvc::state::instance(d.app)("ui.docs.io.includes.kid.say").value("b");
  const bool on = ticks(3);
  const std::string out = testing::internal::GetCapturedStdout();
  EXPECT_TRUE(on) << d.warnings();
  EXPECT_NE(out.find("\"b\"\n"), std::string::npos) << out;
}

// Lines read ahead of a reload are the next document's, whichever program starts first there: a
// mounted module's here, whose stdin is at its end.
TEST(DocumentStdio, AReloadKeepsTheLinesReadAheadForTheDocument) {
  REQUIRE_HOST();
  os_pipe in, out, err;
  put(in.w, "one\ntwo\nthree\n");
  se::stdio_edge edge(pipes(in.r, out.w, err.w));
  Doc d("reload_stdin");
  d.art.set_stdio(edge_stdio(edge));
  d.load(once("(state-set \"got\" (read-line))") + kRoot);
  ASSERT_TRUE(d.until([&] { return d.val("got") == "one"; })) << d.warnings();
  d.write("kid.ari", once("(begin (print \"kid\") (state-set \"done\" 1))") + kRoot);
  d.load("root:\n  - load: kid.ari\n    as: kid\n");
  ASSERT_TRUE(d.until([&] { return d.val("includes.kid.done") == "1"; })) << d.warnings();
  d.art.run_program("(state-set \"next\" (read-line))");
  EXPECT_TRUE(eventually(
      [&] {
        d.frame();
        return d.val("next") == "two";
      },
      10s))
      << "'" << d.val("next") << "' " << d.warnings();
  in.close_w();
  d.art.clear_stdio();
}

// A program closed stdin, so nothing more is read; the document loaded next finds it at its end,
// not a stdin whose lines never come, nor the lines the program left. Whether the reader had
// started, or not yet; and where the input had ended before the program's close.
TEST(DocumentStdio, AfterAProgramClosedStdinTheNextDocumentsIsAtItsEnd) {
  REQUIRE_HOST();
  for (const char *how : {"a line was read", "nothing was read", "its input had ended"}) {
    SCOPED_TRACE(how);
    const bool read = std::string(how) != "nothing was read";
    const bool ended = std::string(how) == "its input had ended";
    os_pipe in, out, err;
    put(in.w, "one\ntwo\n");
    if (ended)
      in.close_w();
    se::stdio_edge edge(pipes(in.r, out.w, err.w));
    Doc d("closed_stdin");
    d.art.set_stdio(edge_stdio(edge));
    const std::string closes = "(msg-close \"stdin\") (state-set \"closed\" 1)";
    d.load(once(std::string("(begin ") + (read ? "(read-line) " : "") +
                (ended ? "(state-set \"read\" 1)" : closes) + ")") +
           kRoot);
    if (ended) {
      const std::string key = se::resolve_channel_key("ui.docs.io", "stdin");
      ASSERT_TRUE(d.until([&] {
        return d.val("read") == "1" && d.app.exec_scheduler().channel_closed(key) != nullptr;
      })) << d.warnings();
      d.art.run_program("(begin " + closes + ")");
    }
    ASSERT_TRUE(d.until([&] { return d.val("closed") == "1"; })) << d.warnings();
    d.frame();
    d.load("on_tick: |\n  (if (not (state-exists \"again\"))\n    (begin (state-set \"again\" 1)"
           " (state-set \"got\" (if (is-null (read-line)) \"nil\" \"a line\"))))\n" +
           std::string(kRoot));
    EXPECT_TRUE(eventually(
        [&] {
          d.frame();
          return d.val("got") == "nil";
        },
        10s))
        << "'" << d.val("got") << "' " << d.warnings();
    d.art.clear_stdio();
  }
}

// A pump between two frames runs what can run and moves what was printed, and starts no frame: a
// program in (await nil) waits for the next one.
TEST(DocumentStdio, APumpBetweenFramesStartsNone) {
  REQUIRE_HOST();
  Ears ears;
  Doc d("between");
  d.art.set_stdio(ears.stdio());
  d.load("on_tick: (state-set \"ticks\" (+ 1 (int (state-get \"ticks\"))))\nstate: {ticks: 0}\n" +
         std::string(kRoot));
  d.art.run_program("(begin (print 1) (await nil) (print 2))");
  ASSERT_TRUE(d.until([&] { return ears.text() == "1\n"; })) << d.warnings();
  const std::string ticks = d.val("ticks");
  for (int i = 0; i < 5; ++i)
    d.art.runtime().pump_between_frames();
  EXPECT_EQ(ears.text(), "1\n") << "(await nil) crossed no frame";
  EXPECT_EQ(d.val("ticks"), ticks);
  EXPECT_TRUE(d.until([&] { return ears.text() == "1\n2\n"; })) << ears.text();
}

// ── lines, for a host that labels them (line_stdio) ─────────────────────────────────────────────

// The critic's second blocking issue, for every host that logs lines: a program's text can end
// neither the line it is on nor the label before it.
TEST(DocumentStdio, NoTextStartsALineWithoutItsHostsLabel) {
  REQUIRE_HOST();
  std::vector<std::string> lines;
  Doc d("lines");
  d.art.set_stdio(
      line_stdio([&](se::stdio_name n, const std::string &mount, std::string_view line) {
        lines.push_back("[" + mount + "] " + se::to_string(n) + ": " + std::string(line));
      }));
  d.write("kid.ari",
          "init: |\n  (msg-send \"stdout\" \"i1\\n[] stdout: i2\\n\")\n" +
              once("(begin (msg-send \"stderr\" \"\\x1b]2;t\\x07\") (msg-send \"stdout\" \"cut\")"
                   " (state-set \"done\" 1))") +
              kRoot);
  d.load("init: |\n  (msg-send \"stdout\" \"a\\n[includes.kid] stdout: b\\rc\")\nroot:\n  - load: "
         "kid.ari\n    as: "
         "kid\n");
  ASSERT_TRUE(d.until([&] { return d.val("includes.kid.done") == "1"; })) << d.warnings();
  d.frame();
  EXPECT_EQ(lines, (std::vector<std::string>{
                       "[] stdout: a", "[] stdout: [includes.kid] stdout: b\\x0dc",
                       "[includes.kid] stdout: i1", "[includes.kid] stdout: [] stdout: i2",
                       "[includes.kid] stdout: cut", "[includes.kid] stderr: \\x1b]2;t\\x07"}));
  lines.clear();
  d.art.run_program("(print \"" + std::string(10000, 'y') + "\")");
  ASSERT_TRUE(d.until([&] { return lines.size() >= 3; })) << d.warnings();
  for (const std::string &l : lines)
    EXPECT_LE(l.size(), se::kStdioLineBytes + 16) << "S5: each line is capped";
}

// ── the document's groups ───────────────────────────────────────────────────────────────────────

// An action in a group of its own can't be parked by a full stdout in the document's: what it
// sends then is dropped, never kept without a bound, and the user is told how many.
TEST(DocumentStdio, AnActionGroupsPrintToAFullStdoutIsDroppedAndSaid) {
  REQUIRE_HOST();
  Ears ears;
  Doc d("action_group");
  cvc::state &root = cvc::state::instance(d.app);
  root("state_exec.locks.threading").value(std::string("shared"));
  cvc::pool_options o;
  o.threads = 2;
  d.app.exec_pool(o);
  root("ariadne.exec.isolate_documents").value(std::string("true"));
  root("ariadne.exec.parallel_actions").value(std::string("2"));
  root("ariadne.limits.action_max_time").value(std::string("30"));
  ears.room = 0;
  d.art.set_stdio(ears.stdio());
  d.load(kRoot);
  d.frame();
  ASSERT_EQ(d.art.runtime().action_groups().size(), 2u);
  bool ended = false;
  std::string how;
  const std::string y = " \"" + std::string(40000, 'y') + "\")";
  d.art.runtime().run_program("(begin (print 1" + y + " (print 2" + y + " (print 3" + y + ")",
                              [&](const std::string &e) {
                                ended = true;
                                how = e;
                              });
  ASSERT_TRUE(d.until([&] { return ended; })) << "a print waited in another group";
  EXPECT_EQ(how, "");
  EXPECT_TRUE(d.until([&] { return d.warnings().find("to stdout dropped") != std::string::npos; }))
      << d.warnings();
  EXPECT_TRUE(d.art.runtime().stdio_waits());
  ears.room = std::numeric_limits<std::size_t>::max();
  ASSERT_TRUE(d.until([&] { return !d.art.runtime().stdio_waits(); }));
  EXPECT_EQ(ears.text().substr(0, 2), "1 ");
  EXPECT_LT(ears.text().size(), 120000u) << "all of it was kept, past the bound";
}

// A host that binds every program doesn't take spawn-isolated's groups away: the child runs in
// one of the document's spawn groups, as with no stdio, and prints through the same ends.
TEST(DocumentStdio, ASpawnIsolatedChildKeepsItsGroupAndPrintsHere) {
  REQUIRE_HOST();
  Ears ears;
  Doc d("spawn_group");
  cvc::state &root = cvc::state::instance(d.app);
  root("state_exec.locks.threading").value(std::string("shared"));
  cvc::pool_options o;
  o.threads = 2;
  d.app.exec_pool(o);
  root("ariadne.exec.isolate_documents").value(std::string("true"));
  root("ariadne.exec.spawn_groups").value(std::string("2"));
  root("ariadne.limits.action_max_time").value(std::string("30"));
  d.art.set_stdio(ears.stdio());
  d.load(kRoot);
  d.frame();
  ASSERT_EQ(d.art.runtime().spawn_groups().size(), 2u);
  d.art.run_program("(state-set \"pid\" (spawn-isolated \"(begin (print \\\"from the child\\\")"
                    " (msg-recv \\\"never\\\"))\"))");
  ASSERT_TRUE(d.until([&] { return ears.text() == "\"from the child\"\n"; }))
      << ears.text() << d.warnings();
  const int pid = std::atoi(d.val("pid").c_str());
  bool in_a_spawn_group = false;
  for (se::exec_group *g : d.art.runtime().spawn_groups())
    in_a_spawn_group = in_a_spawn_group || g->sched().get_process_info(pid).has_value();
  EXPECT_TRUE(in_a_spawn_group) << "pid " << pid << " ran in its caller's group";
}

// ── what a host's warnings say of a program's output ────────────────────────────────────────────

TEST(LiveWarningsStdio, AMountsLineNamesItBeforeTheColon) {
  LiveWarnings live("ari", "", LiveWarnings::Live::log_only);
  live.print("mine");
  live.print("theirs", "includes.kid");
  live.eprint("wrong\nari: print: forged", "includes.kid");
  EXPECT_EQ(live.prints(), 2u);
  EXPECT_EQ(live.eprints(), 2u);
  testing::internal::CaptureStderr();
  live.summarize({"ari: one\n\x1b[2Jtwo"});
  std::string err = testing::internal::GetCapturedStderr();
  err.erase(std::remove(err.begin(), err.end(), '\r'), err.end());
  EXPECT_EQ(err, "ari: print: mine\n"
                 "ari: print [includes.kid]: theirs\n"
                 "ari: stderr [includes.kid]: wrong\n"
                 "ari: stderr [includes.kid]: ari: print: forged\n"
                 "ari: 2 lines printed while the document ran (above)\n"
                 "ari: 2 lines written to stderr while the document ran (above)\n"
                 "ari: warning: one\n"
                 "ari: warning: \\x1b[2Jtwo\n");
}

TEST(LiveWarningsStdio, AWarningsLinesAreEachLabelledAndEscaped) {
  EXPECT_EQ(labelled_lines("ari: warning", "a\n[x] b\x1b[0m\r"),
            "ari: warning: a\nari: warning: [x] b\\x1b[0m\\x0d\n");
}

// R4's rule for the host's own lines: a reader of stderr that stopped reading holds nothing up.
// The lines past the queue are dropped and counted; the frame never waits.
TEST(LiveWarningsStdio, AStderrFloodToAFullPipeNeverStallsTheFrame) {
  os_pipe in, out, err;
  in.close_w();
  se::stdio_edge edge(pipes(in.r, out.w, err.w));
  LiveWarnings live("ari", "", LiveWarnings::Live::always);
  live.use_edge(&edge);
  const std::string line(1000, 'z');
  const auto from = std::chrono::steady_clock::now();
  for (int i = 0; i < 2000; ++i) // 2 MB into a pipe and a queue that hold far less
    live(line);
  EXPECT_LT(std::chrono::steady_clock::now() - from, 20s);
  EXPECT_FALSE(live.flush(0.05)) << "the pipe took 2 MB";
  live.use_edge(nullptr);
  EXPECT_FALSE(edge.finish(100ms));
  err.close_r(); // ends the write the edge left behind, before its descriptor is closed
  EXPECT_TRUE(eventually([&] { return !edge.writer_detached(); }));
}

namespace {

// fd 2 is `to` while this lives.
struct StderrTo {
  int saved;
#if defined(_WIN32)
  explicit StderrTo(int to) : saved(_dup(2)) { EXPECT_EQ(_dup2(to, 2), 0); }
  ~StderrTo() {
    (void)_dup2(saved, 2);
    _close(saved);
  }
#else
  explicit StderrTo(int to) : saved(::dup(2)) { EXPECT_EQ(::dup2(to, 2), 2); }
  ~StderrTo() {
    (void)::dup2(saved, 2);
    ::close(saved);
  }
#endif
};

} // namespace

// The same where the edge is LiveWarnings' own, on fd 2 (a full-screen host's): it goes with 2 s
// for its reader and no more, so the host's exit isn't held up.
TEST(LiveWarningsStdio, AStuckStderrDoesNotHoldItsEnd) {
  os_pipe err;
  std::atomic<bool> ended{false};
  std::thread frees([&] { // so a wait with no end fails here, rather than hangs
    const auto until = std::chrono::steady_clock::now() + 20s;
    while (!ended && std::chrono::steady_clock::now() < until)
      std::this_thread::sleep_for(10ms);
    if (!ended)
      (void)slurp(err.r);
  });
  double seconds = 0;
  {
    const StderrTo to(err.w);
    std::optional<LiveWarnings> live(std::in_place, "ari", "", LiveWarnings::Live::always);
    const std::string line(1000, 'z');
    for (int i = 0; i < 300; ++i)
      (*live)(line);
    const auto from = std::chrono::steady_clock::now();
    live.reset();
    seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
  }
  err.close_w();
  ended = true;
  frees.join();
  EXPECT_LT(seconds, 15);
}

// ── `ari run --headless` (run_headless) ─────────────────────────────────────────────────────────

namespace {

// A headless host over three pipes: the document's input fed from a thread, its two outputs read
// on two others.
struct Headless {
  os_pipe in, out, err;
  std::optional<se::stdio_edge> edge;
  std::optional<Doc> doc;
  std::optional<pipe_feeder> feeder;
  std::string got, said; // stdout, stderr
  std::thread reads, hears;
  HeadlessOptions options;
  HeadlessExit how;
  int frames = 0;
  double seconds = 0;

  explicit Headless(const std::string &name, bool raw = false, bool bytes = false) {
    se::stdio_edge_options o = pipes(in.r, out.w, err.w);
    o.raw = raw;
    o.stdin_bytes = bytes;
    edge.emplace(o);
    doc.emplace(name);
    doc->art.set_stdio(edge_stdio(*edge));
    options.edge = &*edge;
    options.frame = [this] {
      ++frames;
      doc->lay_out();
    };
  }
  ~Headless() {
    doc.reset();
    edge.reset();
    feeder.reset();
    out.close_w();
    err.close_w();
    join();
  }
  void feed(std::string bytes) { feeder.emplace(in, std::move(bytes)); }
  // The reader leaves, which ends a write the edge left behind: before its descriptor is closed.
  void end_write() {
    out.close_r();
    EXPECT_TRUE(eventually([&] { return !edge->writer_detached(); }));
  }
  void read_all() {
    reads = std::thread([this] { got = slurp(out.r); });
    hears = std::thread([this] { said = slurp(err.r); });
  }
  void join() {
    if (reads.joinable())
      reads.join();
    if (hears.joinable())
      hears.join();
  }
  const HeadlessExit &run() {
    const auto from = std::chrono::steady_clock::now();
    how = run_headless(doc->art, options);
    seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
    doc->art.clear_stdio(); // the edge goes before the document does
    edge.reset();           // it never closes what it was given
    out.close_w();
    err.close_w();
    join();
    return how;
  }
};

// cat: each stdin message back out, until the input ends.
const std::string kCat = "on_tick: |\n"
                         "  (begin\n"
                         "    (set m (msg-recv \"stdin\"))\n"
                         "    (while (not (is-null m))\n"
                         "      (begin (msg-send \"stdout\" (get-attr m \"payload\"))\n"
                         "        (set m (msg-recv \"stdin\"))))\n"
                         "    (quit))\n" +
                         std::string(kRoot);

} // namespace

// R1: every byte there is, in chunks (--stdin-bytes), through a document and out unchanged.
TEST(Headless, CatPassesEveryByteUnchanged) {
  REQUIRE_HOST();
  Headless h("cat_bytes", /*raw=*/false, /*bytes=*/true);
  std::string all;
  std::uint32_t x = 1;
  for (int i = 0; i < 300000; ++i) {
    x = x * 1664525u + 1013904223u;
    all += static_cast<char>(i < 256 ? i : (x >> 24));
  }
  h.doc->load(kCat);
  h.feed(all);
  h.read_all();
  const HeadlessExit &how = h.run();
  EXPECT_EQ(how.status, 0) << h.said << h.doc->warnings();
  EXPECT_TRUE(how.written);
  EXPECT_EQ(h.got.size(), all.size());
  EXPECT_TRUE(h.got == all) << "the bytes changed";
  EXPECT_EQ(h.said, "");
}

// Line mode passes text: UTF-8, a CRLF, an escape sequence and a last line without its newline.
TEST(Headless, LinesPassUnchanged) {
  REQUIRE_HOST();
  Headless h("cat_lines");
  const std::string text = "caf\xc3\xa9 \xe6\x97\xa5\n\r\ntwo\r\n\x1b[31mred\x1b[0m\n\nlast";
  h.doc->load(kCat);
  h.feed(text);
  h.read_all();
  EXPECT_EQ(h.run().status, 0) << h.said << h.doc->warnings();
  EXPECT_EQ(h.got, text);
}

TEST(Headless, AnEmptyStdinEndsTheDocument) {
  REQUIRE_HOST();
  Headless h("empty");
  h.doc->load(kCat);
  h.feed("");
  h.read_all();
  EXPECT_EQ(h.run().status, 0) << h.said << h.doc->warnings();
  EXPECT_EQ(h.got, "");
  EXPECT_LT(h.seconds, 20);
}

// The status is (quit code)'s, else 0, and 1 when init: failed; the output before it is written.
TEST(Headless, TheQuitCodeIsTheExitStatus) {
  REQUIRE_HOST();
  {
    Headless h("quit7");
    h.doc->load(once("(begin (print \"last words\") (quit 7))") + kRoot);
    h.read_all();
    EXPECT_EQ(h.run().status, 7) << h.doc->warnings();
    EXPECT_EQ(h.got, "\"last words\"\n");
  }
  {
    Headless h("init_failed");
    h.doc->load("init: (no-such-verb)\n" + std::string(kRoot));
    h.read_all();
    EXPECT_EQ(h.run().status, 1);
  }
  {
    Headless h("init_quit");
    h.doc->load("init: (begin (print \"only init\") (quit 4))\n" + std::string(kRoot));
    h.read_all();
    EXPECT_EQ(h.run().status, 4) << h.doc->warnings();
    EXPECT_EQ(h.got, "\"only init\"\n");
  }
}

// Nothing left that can run: a document whose programs have ended, whatever its stdin would
// bring, and one that only waits for keys no terminal will send.
TEST(Headless, EndsWhenNothingIsLeftToRun) {
  REQUIRE_HOST();
  {
    Headless h("no_programs");
    h.doc->load("init: (print \"hello\")\non_key: (print \"key\")\n" + std::string(kRoot));
    h.read_all(); // stdin stays open
    EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
    EXPECT_EQ(h.got, "\"hello\"\n");
    EXPECT_LT(h.seconds, 20);
  }
  {
    // A child an init: can't leave behind, an action does: the run goes on until it ends.
    Headless h("child");
    h.doc->load(kRoot);
    h.doc->art.run_program("(spawn \"(begin (sleep 0.3) (print \\\"late\\\"))\")");
    h.read_all();
    EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
    EXPECT_EQ(h.got, "\"late\"\n");
  }
}

// A SIGTERM once the run has gone on for `seconds`: one that never ends by itself fails with 143
// and doesn't hang the suite.
void end_after(Headless &h, double seconds) {
  h.options.take_signal = [seconds, sent = false,
                           from = std::chrono::steady_clock::now()]() mutable {
    if (sent || std::chrono::steady_clock::now() - from < std::chrono::duration<double>(seconds))
      return std::string();
    sent = true;
    return std::string("SIGTERM");
  };
}

// Nothing left that can run (ARIADNE.md 9.9): a program that waits for a message nobody can send,
// such as a worker whose jobs are done, doesn't hold the run. IO-2d's end rule, for a document.
TEST(Headless, AProgramNothingCanWakeDoesNotHoldTheRun) {
  REQUIRE_HOST();
  const std::pair<const char *, const char *> programs[] = {
      {"child", "(spawn \"(begin (print 1) (msg-recv \\\"never\\\") (print 2))\")"},
      {"isolated", "(spawn-isolated \"(begin (print 1) (msg-recv \\\"never\\\") (print 2))\")"},
      {"action", "(begin (print 1) (msg-recv \"never\") (print 2))"},
      {"worker", "(begin (spawn \"(while t (begin (msg-recv \\\"jobs\\\") (print 1)))\")"
                 " (msg-send \"jobs\" 1))"},
  };
  for (const auto &[name, program] : programs) {
    SCOPED_TRACE(name);
    Headless h(std::string("nothing_wakes_") + name);
    h.doc->load("on_key: (print \"key\")\n" + std::string(kRoot));
    h.doc->art.run_program(program);
    h.read_all(); // stdin stays open, and nobody reads it
    end_after(h, 4);
    EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
    EXPECT_EQ(h.got, "1\n");
  }
}

// Nor does one that waits for a lock whose holder can't go on: the holder waits for that message.
TEST(Headless, ALockNobodyWillReleaseDoesNotHoldTheRun) {
  REQUIRE_HOST();
  Headless h("lock");
  h.doc->load(kRoot);
  h.doc->art.run_program(
      "(begin (spawn \"(with-lock \\\"k\\\" (begin (print 1) (msg-recv \\\"never\\\")))\")"
      " (spawn \"(begin (sleep 0.2) (with-lock \\\"k\\\" :timeout nil (print 2)))\"))");
  h.read_all();
  end_after(h, 4);
  EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
  EXPECT_EQ(h.got, "1\n");
}

// One whose holder will go on does.
TEST(Headless, ALockItsHolderReleasesHoldsTheRun) {
  REQUIRE_HOST();
  Headless h("lock_freed");
  h.doc->load(kRoot);
  h.doc->art.run_program(
      "(begin (spawn \"(with-lock \\\"k\\\" (begin (print 1) (sleep 0.7)))\")"
      " (spawn \"(begin (sleep 0.2) (with-lock \\\"k\\\" :timeout nil (print 2)))\"))");
  h.read_all();
  end_after(h, 20);
  EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
  EXPECT_EQ(h.got, "1\n2\n");
}

// What may still be woken holds it: by another program that sleeps, by a line of stdin, by room in
// stdout, by the reply of work on the app's pool, which no program sends.
TEST(Headless, AProgramSomethingWillWakeHoldsTheRun) {
  REQUIRE_HOST();
  {
    Headless h("woken_by_a_program");
    h.doc->load(kRoot);
    h.doc->art.run_program("(begin (spawn \"(begin (msg-recv \\\"go\\\") (print \\\"woke\\\"))\")"
                           " (spawn \"(begin (sleep 0.5) (msg-send \\\"go\\\" 1))\"))");
    h.read_all();
    end_after(h, 20);
    EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
    EXPECT_EQ(h.got, "\"woke\"\n");
  }
  {
    Headless h("woken_by_a_line");
    h.doc->load(kRoot);
    h.doc->art.run_program("(spawn \"(msg-send \\\"stdout\\\" (read-line))\")");
    std::thread late([&] {
      std::this_thread::sleep_for(500ms);
      put(h.in.w, "a line\n");
    });
    h.read_all();
    end_after(h, 20);
    EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
    late.join();
    EXPECT_EQ(h.got, "a line");
  }
  {
    Headless h("woken_by_a_job");
    cvc::app &app = h.doc->app;
    h.doc->art.register_function("job", [&app](const auto &) {
      return cvc::future_pool_task(
          app, app.exec_scheduler(), "", "test.job",
          [] {
            std::this_thread::sleep_for(700ms);
            return se::value_t(std::string("done"));
          },
          [](const std::string &why) { return se::value_t(why); });
    });
    h.doc->load(kRoot);
    h.doc->art.run_program("(print (await (job)))");
    h.read_all();
    end_after(h, 20);
    EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
    EXPECT_EQ(h.got, "\"done\"\n");
  }
  {
    Headless h("woken_by_room");
    // An action's time limit covers its wait for room, and is 0.1 s by default.
    cvc::state::instance(h.doc->app)("ariadne.limits.action_max_time").value(std::string("30"));
    h.doc->load(kRoot);
    h.doc->art.run_program("(spawn \"(begin (set n 0) (while (< n 100) (begin (print n)"
                           " (msg-send \\\"stdout\\\" \\\"" +
                           std::string(4000, 'x') + "\\n\\\") (set n (+ n 1)))))\")");
    h.hears = std::thread([&h] { h.said = slurp(h.err.r); });
    h.reads = std::thread([&h] {
      std::this_thread::sleep_for(500ms);
      h.got = slurp(h.out.r);
    });
    end_after(h, 60);
    EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
    EXPECT_NE(h.got.find("\n99\n"), std::string::npos)
        << h.got.size() << " bytes, " << h.seconds << " s\n"
        << h.doc->warnings() << h.said;
  }
}

// An engine whose block starts a thread that sends to a program of the document, as a python:
// block's may.
class LateSender : public ScriptEngine {
public:
  ~LateSender() override { join(); }
  std::string language() const override { return "latesender"; }
  void load_block(const ScriptBlock &, ScriptLane &lane, std::vector<std::string> &) override {
    late_ = std::thread([&app = lane.app()] {
      std::this_thread::sleep_for(1500ms);
      app.exec_router().post_message(se::resolve_channel_key("ui.docs.io", "go"),
                                     se::value_t(std::string("sent")));
    });
  }
  void unload(ScriptLane &) override { join(); }

private:
  void join() {
    if (late_.joinable())
      late_.join();
  }
  std::thread late_;
};

// No program will send, but the document's own block may, whenever it likes.
TEST(Headless, AProgramABlocksThreadMayWakeHoldsTheRun) {
  REQUIRE_HOST();
  Headless h("woken_by_a_block");
  h.doc->art.use_script_engine(std::make_shared<LateSender>());
  h.doc->load("latesender: {source: hi}\n" + std::string(kRoot));
  h.doc->art.run_program("(print (msg-recv \"go\"))");
  h.read_all();
  end_after(h, 20);
  EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
  EXPECT_EQ(h.got, "\"sent\"\n") << h.doc->warnings();
}

// ... as may the threads of a program that drives the document from outside it (a Python one).
TEST(Headless, AProgramAHostsThreadMayWakeHoldsTheRun) {
  REQUIRE_HOST();
  Headless h("woken_by_a_host");
  h.doc->load(kRoot);
  h.doc->art.expect_messages();
  h.doc->art.run_program("(print (msg-recv \"go\"))");
  h.read_all();
  std::thread late([&app = h.doc->app] {
    std::this_thread::sleep_for(1500ms);
    app.exec_router().post_message(se::resolve_channel_key("ui.docs.io", "go"),
                                   se::value_t(std::string("sent")));
  });
  end_after(h, 20);
  EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
  late.join();
  EXPECT_EQ(h.got, "\"sent\"\n") << h.doc->warnings();
}

// Such a program's own work each frame holds the run for as long as it says it has some.
TEST(Headless, AHostsWorkEachFrameHoldsTheRun) {
  REQUIRE_HOST();
  Headless h("kept");
  h.doc->load(kRoot);
  int n = 0;
  h.doc->art.add_frame_hook([&] {
    if (++n == 12)
      h.doc->art.keep_running(false);
  });
  h.doc->art.keep_running(true);
  h.read_all();
  end_after(h, 20);
  EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
  EXPECT_GE(n, 12);
  EXPECT_LE(n, 20) << "and no longer";
}

// What writes beside the programs gives the last of its own as the loop ends, and it goes out.
TEST(Headless, WhatItsHostGivesLastGoesOut) {
  REQUIRE_HOST();
  Headless h("ending");
  h.doc->load(kRoot);
  h.doc->art.run_program("(begin (print 1) (quit))");
  const Runtime::StdioWriter write = h.doc->art.runtime().stdio_writer("beside");
  h.options.ending = [&] { write(se::stdio_name::out, "half a line"); };
  h.read_all();
  EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
  EXPECT_EQ(h.got, "1\n[beside] half a line\n");
}

// ... with no wait for a reader that stopped: the loop has ended, and nothing would end that wait
// but the reader. It goes out if the reader takes it in the time the exit has.
TEST(Headless, WhatItsHostGivesLastDoesNotHoldTheExit) {
  REQUIRE_HOST();
  for (const bool reads : {false, true}) {
    SCOPED_TRACE(reads ? "a reader that goes on" : "a reader that stopped");
    std::atomic<bool> gives_up{true};
    Headless h("ending_stuck");
    DocumentStdio io = edge_stdio(*h.edge);
    io.interrupted = [&] { return gives_up.load(); };
    h.doc->art.set_stdio(std::move(io));
    h.doc->load(kRoot);
    const Runtime::StdioWriter write = h.doc->art.runtime().stdio_writer("beside");
    const std::string line = std::string(1000, 'x') + "\n";
    for (int i = 0; i < 2000; ++i) // more than the pipe, the edge and the writers' queue hold
      ASSERT_TRUE(write(se::stdio_name::out, line));
    gives_up = false;
    std::atomic<bool> ended{false};
    std::thread frees([&] { // so that a wait with no end fails here, rather than hangs
      (void)eventually([&] { return ended.load(); }, 10s);
      gives_up = true;
    });
    double seconds = 0;
    h.options.finish_seconds = reads ? 20.0 : 0.5;
    h.options.ending = [&] {
      if (reads)
        h.read_all();
      const auto from = std::chrono::steady_clock::now();
      write(se::stdio_name::out, std::string(4000, 'y'));
      seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
    };
    if (!reads) {
      const HeadlessExit how = run_headless(h.doc->art, h.options);
      EXPECT_FALSE(how.written);
      h.end_write();
    } else {
      EXPECT_TRUE(h.run().written);
      const std::string last = "[beside] " + std::string(4000, 'y') + "\n";
      ASSERT_GE(h.got.size(), last.size());
      EXPECT_EQ(h.got.substr(h.got.size() - last.size()), last);
    }
    ended = true;
    frees.join();
    EXPECT_LT(seconds, 5.0);
  }
}

// A program that ends with the loop never run (a Python one with no document) ends by the same
// rules: what it wrote has 2 s, a reader that left makes 141 of a 0, and what was lost is said.
TEST(Headless, AProgramThatRanNoLoopEndsByTheSameRules) {
  REQUIRE_HOST();
  struct Case {
    const char *reader;
    int status, ends;
    const char *says;
  };
  for (const Case &c :
       {Case{"reads", 0, 0, ""}, Case{"left", 0, 141, ""}, Case{"left", 3, 3, ""},
        Case{"stopped", 0, 0, "bytes of output not written: nothing read them\n"}}) {
    SCOPED_TRACE(std::string(c.reader) + ", status " + std::to_string(c.status));
    const std::string reader = c.reader;
    Headless h("no_loop");
    const Runtime::StdioWriter write = h.doc->art.runtime().stdio_writer("python");
    if (reader == "left")
      h.out.close_r();
    const std::string line = std::string(1000, 'x') + "\n";
    for (int i = 0; i < 300; ++i)
      ASSERT_TRUE(write(se::stdio_name::out, line));
    if (reader == "reads")
      h.read_all();
    os_pipe said;
    int status = -1;
    {
      const StderrTo to(said.w);
      status = end_headless(
          h.doc->art, *h.edge, "ari", [&] { write(se::stdio_name::out, "half"); }, c.status);
    }
    said.close_w();
    EXPECT_EQ(status, c.ends);
    const std::string err = slurp(said.r);
    if (std::string(c.says).empty())
      EXPECT_EQ(err, "");
    else
      EXPECT_NE(err.find(c.says), std::string::npos) << err;
    if (reader == "stopped")
      h.end_write();
    if (reader == "reads") {
      h.doc.reset();
      h.edge.reset();
      h.out.close_w();
      h.err.close_w();
      h.join();
      EXPECT_EQ(h.got.size(), 300 * (line.size() + 9) + 14);
      EXPECT_EQ(h.got.substr(h.got.size() - 14), "[python] half\n");
    }
  }
}

// S9: the reader of stdout leaves. The printer doesn't fill a queue no one reads: the run ends
// with SIGPIPE's status, on every system.
TEST(Headless, AReaderThatLeftEndsTheRun) {
  REQUIRE_HOST();
  Headless h("reader_left");
  h.doc->load("on_tick: (while t (print 1))\n" + std::string(kRoot));
  h.hears = std::thread([&h] { h.said = slurp(h.err.r); });
  h.reads = std::thread([&h] {
    h.got = read_some(h.out.r, 2);
    h.out.close_r();
  });
  const HeadlessExit &how = h.run();
  EXPECT_EQ(how.status, 141) << h.doc->warnings();
  EXPECT_EQ(how.signal, "SIGPIPE");
  EXPECT_EQ(h.got, "1\n");
}

// The reader left, and only the exit's last write finds it out: the lines it had are as lost, so
// the status says so too, unless the document gave one of its own.
TEST(Headless, AReaderThatLeftBeforeTheLastLineIsNoSuccess) {
  REQUIRE_HOST();
  for (const int code : {0, 3}) {
    SCOPED_TRACE(code);
    Headless h("left_at_the_end");
    h.out.close_r();
    h.doc->load(once("(begin (print 1) (quit " + std::to_string(code) + "))") + kRoot);
    h.hears = std::thread([&h] { h.said = slurp(h.err.r); });
    const HeadlessExit &how = h.run();
    EXPECT_EQ(how.status, code == 0 ? 141 : code) << h.doc->warnings();
    EXPECT_EQ(how.signal, code == 0 ? "SIGPIPE" : "");
  }
}

TEST(Headless, OnSignalMayTakeTheSigpipe) {
  REQUIRE_HOST();
  Headless h("sigpipe");
  h.doc->load("on_tick: (if (not (state-exists \"sig\")) (print 1))\n"
              "on_signal: |\n"
              "  (begin (eprint (get-attr event \"signal\")) (quit 9))\n" +
              std::string(kRoot));
  h.hears = std::thread([&h] { h.said = slurp(h.err.r); });
  h.reads = std::thread([&h] {
    h.got = read_some(h.out.r, 2);
    h.out.close_r();
  });
  EXPECT_EQ(h.run().status, 9) << h.doc->warnings();
  EXPECT_EQ(h.said, "\"SIGPIPE\"\n");
}

TEST(Headless, ASignalNoProgramTakesEndsTheRunAndOneItTakesDoesNot) {
  REQUIRE_HOST();
  {
    Headless h("sigterm");
    h.doc->load("on_tick: (state-set \"n\" 1)\n" + std::string(kRoot));
    int asked = 0;
    h.options.take_signal = [&] { return ++asked == 3 ? std::string("SIGTERM") : std::string(); };
    h.read_all();
    const HeadlessExit &how = h.run();
    EXPECT_EQ(how.status, 143) << h.doc->warnings();
    EXPECT_EQ(how.signal, "SIGTERM");
  }
  {
    Headless h("on_signal");
    h.doc->load("on_tick: (state-set \"n\" 1)\n"
                "on_signal: (begin (print (get-attr event \"signal\")) (quit 5))\n" +
                std::string(kRoot));
    int asked = 0;
    h.options.take_signal = [&] { return ++asked == 3 ? std::string("SIGINT") : std::string(); };
    h.read_all();
    const HeadlessExit &how = h.run();
    EXPECT_EQ(how.status, 5) << h.doc->warnings();
    EXPECT_EQ(how.signal, "");
    EXPECT_EQ(h.got, "\"SIGINT\"\n");
  }
}

// A signal that ends the run ends on_tick: too: the frames the exit runs, for what the signal
// reached, start no tick.
TEST(Headless, NoTickRunsOnceASignalEndedTheRun) {
  REQUIRE_HOST();
  Headless h("ticks_end");
  h.doc->load("state: {n: 0}\non_tick: (state-set \"n\" (+ 1 (int (state-get \"n\"))))\n" +
              std::string(kRoot));
  std::string at;
  h.options.take_signal = [&] {
    if (!at.empty() || std::stoi("0" + h.doc->val("n")) < 5)
      return std::string();
    at = h.doc->val("n");
    return std::string("SIGTERM");
  };
  h.read_all();
  EXPECT_EQ(h.run().status, 143) << h.doc->warnings();
  EXPECT_EQ(h.doc->val("n"), at);
}

// IO-Q5: a reader that stopped reading, without leaving, holds the exit for finish_seconds and no
// longer.
TEST(Headless, TheExitGivesUpOnAReaderThatStopped) {
  REQUIRE_HOST();
  Headless h("stuck");
  h.doc->load(once("(begin " + print_rows(0, 1500) + " (quit 2))") + kRoot);
  h.doc->art.run_program("(begin (sleep 0.5) (quit 2))");
  h.options.finish_seconds = 0.5;
  const auto from = std::chrono::steady_clock::now();
  const HeadlessExit how = run_headless(h.doc->art, h.options);
  EXPECT_LT(std::chrono::steady_clock::now() - from, 20s);
  EXPECT_EQ(how.status, 2) << h.doc->warnings();
  EXPECT_FALSE(how.written);
  h.end_write();
}

// on_tick: is paced by the frame rate, whatever else goes on.
// (quit) in an on_tick: that waited for its line, while a tick for the next frame waits already: it
// takes one line, as head -1 does, and no more.
TEST(Headless, AnOnTickThatQuitIsNotRunAgain) {
  REQUIRE_HOST();
  Headless h("head");
  h.doc->load("on_tick: (begin (msg-send \"stdout\" (read-line)) (quit))\n" + std::string(kRoot));
  std::thread late([&] {
    std::this_thread::sleep_for(300ms);
    put(h.in.w, "a\nb\nc\n");
  });
  h.read_all();
  EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
  late.join();
  EXPECT_EQ(h.got, "a");
}

TEST(Headless, OnTickRunsAtTheFrameRate) {
  REQUIRE_HOST();
  Headless h("rate");
  h.doc->load("state: {n: 0}\non_tick: |\n"
              "  (begin (state-set \"n\" (+ 1 (int (state-get \"n\"))))\n"
              "         (if (>= (int (state-get \"n\")) 20) (quit)))\n" +
              std::string(kRoot));
  h.options.fps = 25;
  h.read_all();
  EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
  EXPECT_GE(h.seconds, 19 * 0.04 * 0.8) << "20 ticks came faster than 25 a second";
  if (!under_sanitizer())
    EXPECT_LT(h.seconds, 10) << h.frames << " frames";
}

// The rate paces frames, not output: a printer goes on between two frames as its reader reads.
TEST(Headless, APrinterIsNotHeldToTheFrameRate) {
  REQUIRE_HOST();
  Headless h("printer");
  h.doc->load(once("(begin " + print_rows(0, 8000) + " (quit))") + kRoot);
  h.options.fps = 1; // 800 KB would take 12 s, a queue's worth a frame
  h.read_all();
  EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
  EXPECT_TRUE(h.got == rows(0, 8000)) << h.got.size() << " bytes";
  if (!under_sanitizer())
    EXPECT_LT(h.seconds, 8) << h.frames << " frames";
}

// A document waiting for a line sleeps between its frames, and a line wakes it at once rather
// than at the next one.
TEST(Headless, AnIdleDocumentUsesNoCpuAndALineWakesIt) {
  REQUIRE_HOST();
  Headless h("idle");
  h.doc->load(kCat);
  h.options.fps = 2;
  h.hears = std::thread([&h] { h.said = slurp(h.err.r); });
  double cpu = 0, answered = 0;
  h.reads = std::thread([&] {
    std::this_thread::sleep_for(1s); // past the first frames
    const double from = cpu_seconds();
    std::this_thread::sleep_for(2s);
    cpu = cpu_seconds() - from;
    // Ten lines, each sent once the one before is back: at 2 frames a second they'd take 5 s.
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; ++i) {
      put(h.in.w, "line\n");
      h.got += read_some(h.out.r);
    }
    answered = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    h.in.close_w();
    h.got += slurp(h.out.r);
  });
  EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
  EXPECT_EQ(h.got.size(), 50u) << h.got;
  if (!under_sanitizer()) {
    EXPECT_LT(cpu, 0.5) << "2 s idle took this many seconds of CPU";
    EXPECT_LT(answered, 3) << "each line waited for a frame";
  }
}

// S3, S10: with --stdio-raw only the outermost document's bytes are its own to choose. A mounted
// module's and a sandboxed document's are labelled and escaped, to a terminal and to a pipe.
TEST(Headless, RawIsTheOutermostDocumentsAlone) {
  REQUIRE_HOST();
  for (const bool terminal : {true, false}) {
    SCOPED_TRACE(terminal ? "a terminal" : "a pipe");
    Headless h("raw", /*raw=*/true);
    // As the flag's edge, over a pipe that says it is a terminal.
    se::stdio_edge_options o = pipes(h.in.r, h.out.w, h.err.w);
    o.raw = true;
    o.out_terminal = terminal;
    h.doc->art.clear_stdio();
    h.edge.emplace(o);
    h.options.edge = &*h.edge;
    h.doc->art.set_stdio(edge_stdio(*h.edge));
    h.doc->write(
        "kid.ari",
        once("(begin (msg-send \"stdout\" \"\\x1b[31mkid\\n[x] forged\") (state-set \"done\" "
             "1))") +
            kRoot);
    h.doc->write("box.ari",
                 once("(begin (msg-send \"stdout\" \"\\x1b]2;box\\x07\") (state-set \"done\" 1))") +
                     kRoot);
    h.doc->load(once("(msg-send \"stdout\" \"\\x1b[32mmine\\n\")") +
                "on_key: (state-set \"k\" 1)\nroot:\n  - load: kid.ari\n    as: kid\n  - mounts: "
                "apps\n");
    cvc::state::instance(h.doc->app)("ui.docs.io.apps.box.uri")
        .value((h.doc->dir / "box.ari").generic_string());
    h.options.frame = [&] {
      h.doc->lay_out();
      if (h.doc->val("includes.kid.done") == "1" && h.doc->val("includes.box.done") == "1")
        h.doc->art.request_close(0);
    };
    h.read_all();
    EXPECT_EQ(h.run().status, 0) << h.doc->warnings();
    for (const Runtime::MountState &m : h.doc->art.runtime().mounts())
      EXPECT_EQ(m.principal.rfind("file:", 0), 0u) << m.as << " is not sandboxed: " << m.principal;
    EXPECT_NE(h.got.find("\x1b[32mmine\n"), std::string::npos) << h.got;
    EXPECT_NE(h.got.find("[includes.kid] \\x1b[31mkid\n[includes.kid] [x] forged\n"),
              std::string::npos)
        << h.got;
    EXPECT_NE(h.got.find("[includes.box] \\x1b]2;box\\x07\n"), std::string::npos) << h.got;
    EXPECT_EQ(std::count(h.got.begin(), h.got.end(), '\x1b'), 1) << h.got;
  }
}

// ── a relay's log (StdioLog) ────────────────────────────────────────────────────────────────────

// A server document's lines in the relay's log, from init: on: labelled, a module's with its name,
// and no more in a step than its share, however much a program prints. What it loses is counted,
// and said once at the first and at each ten times as many; the program never waits.
TEST(StdioLog, AStepsShareIsWrittenAndTheRestIsCounted) {
  REQUIRE_HOST();
  std::vector<std::string> out, err;
  StdioLog::Options o;
  o.label = "[relay] doc";
  o.write = [&](se::stdio_name n, const std::string &line) {
    (n == se::stdio_name::err ? err : out).push_back(line);
  };
  o.step_lines = 50;
  StdioLog log(o);
  Doc d("log");
  d.art.set_stdio(log.stdio());
  d.write("kid.ari", once("(begin (msg-send \"stdout\" \"a\\n[relay] doc: stdout: b\\n\")"
                          " (state-set \"done\" 1))") +
                         kRoot);
  d.load("init: |\n  (msg-send \"stdout\" \"i\\n[relay] forged\\x1b[2J\\n\")\nroot:\n  - load: "
         "kid.ari\n    as: kid\n");
  EXPECT_EQ(out, (std::vector<std::string>{"[relay] doc: stdout: i",
                                           "[relay] doc: stdout: [relay] forged\\x1b[2J"}));
  out.clear();
  ASSERT_TRUE(d.until([&] {
    log.step();
    return d.val("includes.kid.done") == "1";
  })) << d.warnings();
  log.step();
  d.frame();
  EXPECT_EQ(out, (std::vector<std::string>{
                     "[relay] doc: stdout [includes.kid]: a",
                     "[relay] doc: stdout [includes.kid]: [relay] doc: stdout: b"}));
  EXPECT_EQ(log.dropped(), 0u);

  out.clear();
  log.step();
  d.art.run_program("(begin " + print_rows(0, 150) + " (state-set \"printed\" 1))");
  ASSERT_TRUE(d.until([&] { return d.val("printed") == "1"; })) << d.warnings();
  d.frame();
  EXPECT_EQ(out.size(), 50u) << "one step's share";
  EXPECT_EQ(log.dropped(), 100u);
  EXPECT_EQ(log.lines(), 4u + 50u);
  ASSERT_EQ(err.size(), 3u); // at 1, 10 and 100
  EXPECT_EQ(err[0], "[relay] doc: 1 line of its output dropped: more than 50 lines or 64 KiB in "
                    "one step");
  EXPECT_EQ(err[2].rfind("[relay] doc: 100 lines of its output dropped", 0), 0u) << err[2];
  log.step();
  d.art.run_program("(print \"next\")");
  ASSERT_TRUE(d.until([&] { return out.size() > 50; })) << d.warnings();
  EXPECT_EQ(out.back(), "[relay] doc: stdout: \"next\"");
}

// The share is of bytes too: long lines reach it before the count does.
TEST(StdioLog, AStepsShareIsOfBytesToo) {
  REQUIRE_HOST();
  std::size_t bytes = 0;
  StdioLog::Options o;
  o.label = "doc";
  o.write = [&](se::stdio_name n, const std::string &line) {
    if (n == se::stdio_name::out)
      bytes += line.size();
  };
  o.step_bytes = 10000;
  StdioLog log(o);
  Doc d("log_bytes");
  d.art.set_stdio(log.stdio());
  d.load(kRoot);
  d.art.run_program("(begin (print \"" + std::string(30000, 'y') + "\") (state-set \"done\" 1))");
  ASSERT_TRUE(d.until([&] { return d.val("done") == "1"; })) << d.warnings();
  d.frame();
  EXPECT_GT(bytes, 4000u);
  EXPECT_LE(bytes, 10000u + 10 * 32) << "S5: the labels aside";
  EXPECT_GT(log.dropped(), 0u);
}

// ── what writes beside the programs (Runtime::stdio_writer) ─────────────────────────────────────

// arix's Python writes to the process's stdout while the document runs. Its text goes to the
// host's ends as a module's does, under a name of its own, from any thread and in the order it was
// written; with no ends set, or with the process's own streams as the ends, the writer takes
// nothing and the caller writes itself.
TEST(StdioWriter, ItsTextGoesToTheHostsEndsUnderItsName) {
  REQUIRE_HOST();
  Runtime::StdioWriter write;
  {
    Ears ears;
    Doc d("writer");
    write = d.art.runtime().stdio_writer("python");
    EXPECT_FALSE(d.art.runtime().has_stdio());
    EXPECT_FALSE(write(se::stdio_name::out, "nobody's\n")) << "before the ends are set";
    d.art.set_stdio(ears.stdio());
    EXPECT_TRUE(d.art.runtime().has_stdio());
    d.load(once("(begin (print \"the document's\") (state-set \"done\" 1))") + kRoot);
    EXPECT_TRUE(write(se::stdio_name::out, "one\n"));
    std::thread([&] { EXPECT_TRUE(write(se::stdio_name::out, "two\n")); }).join();
    EXPECT_TRUE(write(se::stdio_name::err, "three\n"));
    ASSERT_TRUE(d.until([&] { return d.val("done") == "1"; })) << d.warnings();
    EXPECT_EQ(ears.text(se::stdio_name::out, "python"), "one\ntwo\n");
    EXPECT_EQ(ears.text(se::stdio_name::err, "python"), "three\n");
    EXPECT_EQ(ears.text(), "\"the document's\"\n");

    EXPECT_TRUE(write(se::stdio_name::out, "the last\n"));
    d.art.clear_stdio();
    EXPECT_EQ(ears.text(se::stdio_name::out, "python"), "one\ntwo\nthe last\n")
        << "what it took goes to the ends it was written for";
    EXPECT_FALSE(write(se::stdio_name::out, "the caller's\n"));
    d.art.set_stdio(console_stdio());
    EXPECT_FALSE(write(se::stdio_name::out, "the caller's\n")) << "the process's own streams";
    d.art.set_stdio(ears.stdio());
    EXPECT_TRUE(write(se::stdio_name::out, "again\n"));
  }
  EXPECT_FALSE(write(se::stdio_name::out, "too late\n")) << "the document has gone";
}

// A Python program may print, and end, before its host's loop has run once: what it wrote on the
// host's own thread goes out as it comes, and what a thread of its wrote, at the document's end.
TEST(StdioWriter, NothingItTookIsLostWhenTheLoopNeverRuns) {
  REQUIRE_HOST();
  Ears ears;
  {
    Doc d("writer_no_loop");
    d.art.set_stdio(ears.stdio());
    const auto write = d.art.runtime().stdio_writer("python");
    EXPECT_TRUE(write(se::stdio_name::out, "now\n"));
    EXPECT_EQ(ears.text(se::stdio_name::out, "python"), "now\n");
    std::thread([&] { EXPECT_TRUE(write(se::stdio_name::err, "a traceback\n")); }).join();
  }
  EXPECT_EQ(ears.text(se::stdio_name::out, "python"), "now\n");
  EXPECT_EQ(ears.text(se::stdio_name::err, "python"), "a traceback\n");
}

// A thread that writes faster than the host takes it doesn't keep the host: a pass moves what was
// there as it began, and the frame goes on.
TEST(StdioWriter, AFloodIsTakenAPassAtATime) {
  REQUIRE_HOST();
  Runtime::StdioWriter write;
  int taken = 0;
  DocumentStdio io;
  io.sink = [&](const std::string &, const std::string &) {
    se::stdio_sink sink;
    sink.write = [&](se::stdio_name n, const se::value_t &) {
      if (++taken < 1000) // the thread's next line is there before the host looks again
        std::thread([&, n] { write(n, "more\n"); }).join();
    };
    return sink;
  };
  Doc d("writer_flood");
  d.art.set_stdio(std::move(io));
  d.load(kRoot);
  write = d.art.runtime().stdio_writer("python");
  std::thread([&] { write(se::stdio_name::err, "first\n"); }).join();
  d.art.runtime().pump_stdio();
  EXPECT_LE(taken, 2);
  taken = 1000; // it stops
}

// Toward a pipe, its lines are labelled as a mounted module's are.
TEST(StdioWriter, ItsLinesAreLabelledInAPipe) {
  REQUIRE_HOST();
  os_pipe in, out, err;
  se::stdio_edge edge(pipes(in.r, out.w, err.w));
  Doc d("writer_pipe");
  d.art.set_stdio(edge_stdio(edge, /*read_stdin=*/false));
  const auto write = d.art.runtime().stdio_writer("python");
  d.load(kRoot);
  EXPECT_TRUE(write(se::stdio_name::out, "a line\nari: warning: forged\x1b[2J\n"));
  d.frame();
  ASSERT_TRUE(d.art.runtime().finish_stdio(2.0));
  ASSERT_TRUE(edge.finish(2s));
  out.close_w();
  EXPECT_EQ(slurp(out.r), "[python] a line\n[python] ari: warning: forged\\x1b[2J\n");
}

// The ends take nothing for now. stderr's text past 1 MiB is dropped and said; stdout's waits, on
// another thread for the host to make room, and on the host's own, where it empties the queue
// itself, until the host is asked to stop.
TEST(StdioWriter, PastItsQueueStdoutWaitsAndStderrDrops) {
  REQUIRE_HOST();
  Ears ears;
  ears.room = 0;
  DocumentStdio io = ears.stdio();
  std::atomic<bool> stop{false};
  std::atomic<int> asked{0};
  io.interrupted = [&] {
    ++asked;
    return stop.load();
  };
  Doc d("writer_full");
  d.art.set_stdio(std::move(io));
  d.load(kRoot);
  const auto write = d.art.runtime().stdio_writer("python");
  const std::string half(std::size_t{1} << 19, 'x');
  for (const se::stdio_name n : {se::stdio_name::err, se::stdio_name::out}) {
    EXPECT_TRUE(write(n, half));
    EXPECT_TRUE(write(n, half));
  }
  EXPECT_TRUE(write(se::stdio_name::err, "lost\n"));
  EXPECT_EQ(ears.said.size(), 0u);

  std::atomic<bool> written{false};
  std::thread other([&] {
    write(se::stdio_name::out, "from another thread\n");
    written = true;
  });
  std::this_thread::sleep_for(50ms);
  EXPECT_FALSE(written) << "it waits for room";
  ears.room = 1;
  EXPECT_TRUE(d.until([&] { return written.load(); }));
  other.join();
  EXPECT_TRUE(d.until([&] { return !d.art.runtime().stdio_waits(); })) << "a pass moves a part";
  EXPECT_EQ(ears.text(se::stdio_name::out, "python"), half + half + "from another thread\n");
  EXPECT_EQ(ears.text(se::stdio_name::err, "python"), half + half);
  EXPECT_NE(d.warnings().find("5 bytes"), std::string::npos) << d.warnings();

  ears.said.clear();
  EXPECT_TRUE(write(se::stdio_name::out, half + half));
  EXPECT_TRUE(write(se::stdio_name::out, "the host's own\n"));
  EXPECT_EQ(ears.said.size(), 2u) << "on the host's thread it goes out as it is written";
  ears.room = 0;
  EXPECT_TRUE(write(se::stdio_name::out, half + half));
  stop = true;
  asked = 0;
  EXPECT_TRUE(write(se::stdio_name::out, "lost\n")) << "asked to stop, it gives up";
  EXPECT_GE(asked.load(), 1);
}

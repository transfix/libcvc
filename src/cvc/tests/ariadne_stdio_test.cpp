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

// A document in a folder of its own, laid out by a real backend as `ari run --headless` does.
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
  Doc d("one_path");
  Ears ears;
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
  EXPECT_TRUE(d.until([&] { return d.val("got") == "first\n"; })) << d.val("got") << d.warnings();
  in.close_w();
  d.art.clear_stdio();
}

// An init: may print more than its channel holds: its host takes it as it runs.
TEST(DocumentStdio, AnInitThatPrintsMoreThanItsChannelHoldsLosesNothing) {
  REQUIRE_HOST();
  Doc d("init_flood");
  Ears ears;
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
    Doc d("init_waits");
    Ears ears;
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
  Doc d("mount");
  Ears ears;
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
  Doc d("move_child");
  Ears ears;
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
  Doc d("one_pump");
  Ears ears;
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
  EXPECT_TRUE(d.until([&] { return d.val("got") == "for the document\n"; })) << d.warnings();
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

// ---- IO-4: what a document gives a module it loads for its stdin, stdout and stderr ----

namespace {

// A module, and the document that loads it with `given` as its `stdio:` (flow form) and whatever
// else its load: has (`more`, lines at the entry's indent). `top` is the document's own.
void load_kid(Doc &d, const std::string &kid, const std::string &given,
              const std::string &more = {}, const std::string &top = {}) {
  d.write("kid.ari", kid + kRoot);
  d.load(top + "root:\n  - load: kid.ari\n    as: kid\n    stdio: " + given + "\n" + more);
}

// `call` as a program tries it: "allowed", or "refused" when it may not.
std::string tried(const std::string &call) {
  return " (try (begin " + call + " \"allowed\") (catch (PermissionError e) \"refused\"))";
}

// A resident of the document's that keeps what its channel `ch` brings: a line for each message,
// "<the sender's scope>: <payload>", at `heard`. `others`: more that the document declares.
std::string hears(const std::string &ch, const std::string &others = {}) {
  return "channels: [" + ch + others + "]\n" +
         once("(while #t (begin (set m (msg-recv \"" + ch +
              "\")) (state-set \"heard\" (str-concat (if (state-exists \"heard\") "
              "(state-get \"heard\") \"\") (get-attr m \"scope\") \": \" "
              "(str (get-attr m \"payload\"))))))");
}

// fd 0 of a document that is given one, and what it loads.
struct Typed {
  os_pipe in, out, err;
  se::stdio_edge edge;
  Typed() : edge(pipes(in.r, out.w, err.w)) {}
};

const char *const kAsks = "requires: [delegate.stdin]\n";
const char *const kGrant = "    grants: [delegate.stdin]\n";

} // namespace

// `inherit`: the document's own stream, where the line keeps the module's name; the name that isn't
// given stays the module's own. What it was handed it may only send on.
TEST(ModuleStdio, AnInheritedStdoutIsTheDocuments) {
  REQUIRE_HOST();
  Doc d("inherit");
  Ears ears;
  d.art.set_stdio(ears.stdio());
  load_kid(d,
           "init: (print \"init\")\n" +
               once("(begin (print \"line\") (eprint \"own\") (state-set \"got\" (json-encode "
                    "(list" +
                    tried("(msg-recv \"stdout\")") + tried("(msg-close \"stdout\")") +
                    tried("(msg-pending \"/ui.docs.io.channels.stdout\")") +
                    tried("(msg-recv (str-concat \"/\" (get-attr (stdio) \"stdout\")))") + "))))"),
           "{stdout: inherit}");
  ASSERT_TRUE(d.until([&] { return !d.val("includes.kid.got").empty(); })) << d.warnings();
  d.frame();
  EXPECT_EQ(ears.text(), "\"init\"\n\"line\"\n") << d.warnings();
  EXPECT_EQ(ears.text(se::stdio_name::out, "includes.kid"), "");
  EXPECT_EQ(ears.text(se::stdio_name::err, "includes.kid"), "\"own\"\n");
  EXPECT_EQ(d.val("includes.kid.got"), R"(["refused","refused","refused","refused"])");
}

TEST(ModuleStdio, AnInheritedLineIsLabelledWithWhoWroteIt) {
  REQUIRE_HOST();
  Doc d("inherit_label");
  std::vector<std::string> lines;
  d.art.set_stdio(line_stdio([&](se::stdio_name, const std::string &mount, std::string_view line) {
    lines.push_back("[" + mount + "] " + std::string(line));
  }));
  d.write("inner.ari", once("(msg-send \"stdout\" \"two in\\n\")") + kRoot);
  d.write("kid.ari", once("(msg-send \"stdout\" \"one in\\n\")") +
                         "root:\n  - load: inner.ari\n    as: inner\n    stdio: {stdout: "
                         "inherit}\n");
  d.load("init: (msg-send \"stdout\" \"the document\\n\")\nroot:\n  - load: kid.ari\n    as: kid\n"
         "    stdio: {stdout: inherit}\n");
  const auto has = [&](const std::string &line) {
    return std::find(lines.begin(), lines.end(), line) != lines.end();
  };
  EXPECT_TRUE(d.until([&] { return has("[includes.kid.includes.inner] two in"); })) << d.warnings();
  EXPECT_TRUE(has("[includes.kid] one in"));
  EXPECT_TRUE(has("[] the document"));
}

// `{to: ch}`: a channel of the document's, which its own program reads; init: too.
TEST(ModuleStdio, AChannelTakesWhatAModulePrints) {
  REQUIRE_HOST();
  for (const bool host : {true, false}) { // with no stdio of the host's too, as under ari test
    SCOPED_TRACE(host ? "a host's ends" : "none");
    Doc d(host ? "to_channel" : "to_channel_bare");
    Ears ears;
    if (host)
      d.art.set_stdio(ears.stdio());
    load_kid(d, "init: (print 1)\n" + once("(begin (print 2) (eprint 3))"),
             "{stdout: {to: log}, stderr: {to: log}}", "", hears("log"));
    const std::string from = "ui.docs.io.includes.kid: ";
    ASSERT_TRUE(d.until([&] { return d.val("heard").find("3\n") != std::string::npos; }))
        << d.val("heard") << d.warnings();
    EXPECT_EQ(d.val("heard"), from + "1\n" + from + "2\n" + from + "3\n");
    EXPECT_TRUE(ears.said.empty()) << "the host heard it too";
  }
}

// `null`: thrown away, and nothing waits for room.
TEST(ModuleStdio, NullThrowsItAway) {
  REQUIRE_HOST();
  Doc d("null");
  Ears ears;
  d.art.set_stdio(ears.stdio());
  load_kid(d,
           "init: (print 1)\n" + once("(begin " + print_rows(0, 2000) +
                                      " (eprint \"heard\") (state-set \"done\" 1))"),
           "{stdout: null}");
  ASSERT_TRUE(d.until([&] { return d.val("includes.kid.done") == "1"; })) << d.warnings();
  d.frame();
  ASSERT_EQ(ears.said.size(), 1u);
  EXPECT_EQ(ears.text(se::stdio_name::err, "includes.kid"), "\"heard\"\n");
}

// What is typed is the outermost document's: a load: passes it on only with the grant.
TEST(ModuleStdio, StdinIsPassedOnWithItsGrantOnly) {
  REQUIRE_HOST();
  const std::string reads = once("(state-set \"got\" (str (read-line)))");
  {
    Doc d("stdin_ungranted");
    std::string why;
    try {
      load_kid(d, reads, "{stdin: inherit}");
    } catch (const std::exception &e) {
      why = e.what();
    }
    EXPECT_NE(why.find("needs delegate.stdin"), std::string::npos) << why << d.warnings();
    EXPECT_NE(why.find("includes.kid"), std::string::npos) << why;
  }
  struct Case {
    const char *name, *asks, *got;
  };
  for (const Case &c : {Case{"asked", kAsks, "typed\n"}, Case{"not asked", "", "nil"}}) {
    SCOPED_TRACE(c.name);
    Typed t;
    put(t.in.w, "typed\n");
    Doc d("stdin_granted");
    d.art.set_stdio(edge_stdio(t.edge));
    load_kid(d, c.asks + reads, "{stdin: inherit}", kGrant);
    EXPECT_TRUE(eventually(
        [&] {
          d.frame();
          return !d.val("includes.kid.got").empty();
        },
        10s))
        << d.warnings();
    EXPECT_EQ(d.val("includes.kid.got"), c.got);
    EXPECT_EQ(d.warnings().find("does not ask for it") != std::string::npos, !*c.asks)
        << d.warnings();
    t.in.close_w();
    d.art.clear_stdio();
  }
}

// A module passes on what it holds, and no further: one that reads nothing has nothing to give.
TEST(ModuleStdio, StdinGoesNoDeeperThanItsGrants) {
  REQUIRE_HOST();
  Doc d("stdin_deeper");
  d.write("inner.ari", kAsks + std::string(kRoot));
  d.write("kid.ari", std::string("root:\n  - load: inner.ari\n    as: inner\n"
                                 "    stdio: {stdin: inherit}\n") +
                         kGrant);
  std::string why;
  try {
    d.load("root:\n  - load: kid.ari\n    as: kid\n");
  } catch (const std::exception &e) {
    why = e.what();
  }
  EXPECT_NE(why.find("needs delegate.stdin"), std::string::npos) << why << d.warnings();
}

// The user takes delegate.stdin back: a program that waits for a line stops, and so does one in a
// module further in that read the same stream; what starts again finds its stdin at its end.
TEST(ModuleStdio, AWithdrawnStdinIsReadNoMore) {
  REQUIRE_HOST();
  Typed t;
  Doc d("stdin_withdrawn");
  d.art.set_stdio(edge_stdio(t.edge));
  const std::string reads =
      "on_tick: |\n  (begin (state-set \"waits\" 1) (state-set \"got\" (str (read-line))))\n";
  d.write("inner.ari", kAsks + reads + kRoot);
  d.write("kid.ari", kAsks + reads + "root:\n  - load: inner.ari\n    as: inner\n" +
                         "    stdio: {stdin: inherit}\n" + kGrant);
  d.load(std::string("root:\n  - load: kid.ari\n    as: kid\n    stdio: {stdin: inherit}\n") +
         kGrant);
  const std::string inner = "includes.kid.includes.inner.";
  ASSERT_TRUE(d.until([&] {
    return d.val("includes.kid.waits") == "1" && d.val(inner + "waits") == "1";
  })) << d.warnings();
  cvc::state::instance(d.app)("ui.docs.io.ariadne.grants.kid.denied")
      .value(std::string("delegate.stdin"));
  d.frame();
  put(t.in.w, "typed after\n");
  EXPECT_TRUE(d.until([&] {
    return d.val("includes.kid.got") == "nil" && d.val(inner + "got") == "nil";
  })) << d.val("includes.kid.got")
      << "; " << d.val(inner + "got") << d.warnings();
  d.art.run_program("(state-set \"got\" (read-line))");
  EXPECT_TRUE(eventually(
      [&] {
        d.frame();
        return d.val("got") == "typed after\n";
      },
      10s))
      << "the document's own program reads it: '" << d.val("got") << "'";
  t.in.close_w();
  d.art.clear_stdio();
}

// A reload that changes a module's stdio: stops what it ran, which starts again with the new one;
// one that leaves it alone stops nothing.
TEST(ModuleStdio, AReloadThatChangesItRebindsTheModule) {
  REQUIRE_HOST();
  Doc d("rebind");
  Ears ears;
  d.art.set_stdio(ears.stdio());
  const std::string kid = "on_tick: (print \"tick\")\n";
  load_kid(d, kid, "{stdout: inherit}");
  ASSERT_TRUE(d.until([&] { return !ears.text().empty(); })) << d.warnings();
  load_kid(d, kid, "{stdout: null}");
  d.frame();
  d.frame();
  ears.said.clear();
  for (int i = 0; i < 20; ++i)
    d.frame();
  EXPECT_EQ(ears.text(), "") << "it still writes to the stream it lost";
  load_kid(d, kid, "{stdout: inherit}");
  EXPECT_TRUE(d.until([&] { return !ears.text().empty(); })) << d.warnings();
}

// The same with no stdio of the host's. What is compared is what the module had: a channel that the
// new document no longer declares isn't asked for again, so nothing is said of it.
TEST(ModuleStdio, AReloadRebindsItWithNoStdioOfTheHostsToo) {
  REQUIRE_HOST();
  Doc d("rebind_bare");
  const std::string kid = "on_tick: (print \"tick\")\n";
  load_kid(d, kid, "{stdout: {to: log}}", "", hears("log"));
  ASSERT_TRUE(d.until([&] { return !d.val("heard").empty(); })) << d.warnings();
  // The document's listener runs once: each reload starts it again, with nothing heard yet.
  const auto reload = [&](const std::string &given) {
    cvc::state::instance(d.app)("ui.docs.io").removeChild("once");
    load_kid(d, kid, given, "", hears("other"));
    d.frame();
    d.frame();
    cvc::state::instance(d.app)("ui.docs.io.heard").value(std::string());
  };
  reload("{stdout: {to: other}}");
  EXPECT_TRUE(d.until([&] { return !d.val("heard").empty(); })) << d.warnings();
  EXPECT_EQ(d.warnings().find("stdio:"), std::string::npos) << d.warnings();
  reload("{stdout: null}");
  for (int i = 0; i < 20; ++i)
    d.frame();
  EXPECT_EQ(d.val("heard"), "") << "it still writes to the channel it lost";
}

// The name is resolved as the document's own programs' is: a channel granted to it one way goes
// that way, and one it may not use leaves the stream the module's own, which is said.
TEST(ModuleStdio, AChannelIsCheckedAsTheDocumentsOwnUseOfIt) {
  REQUIRE_HOST();
  for (const bool sends : {true, false}) {
    SCOPED_TRACE(sends ? "mode: send" : "mode: recv");
    Doc d(sends ? "to_granted" : "to_refused");
    Ears ears;
    d.art.set_stdio(ears.stdio());
    d.write("inner.ari", once("(print \"deep\")") + kRoot);
    d.write("kid.ari",
            "root:\n  - load: inner.ari\n    as: inner\n    stdio: {stdout: {to: up}}\n");
    d.load(hears("log", ", up") +
           "root:\n  - load: kid.ari\n    as: kid\n    channels:\n      up: {to: "
           "log, mode: " +
           (sends ? "send" : "recv") + "}\n");
    const std::string from = "includes.kid.includes.inner";
    EXPECT_TRUE(d.until([&] {
      return !(sends ? d.val("heard") : ears.text(se::stdio_name::out, from)).empty();
    })) << d.warnings();
    EXPECT_EQ(d.val("heard"), sends ? "ui.docs.io." + from + ": \"deep\"\n" : "");
    EXPECT_EQ(d.warnings().find("it is the module's own") == std::string::npos, sends)
        << d.warnings();
  }
}

// Each instance of a repeat: has the channel its {i} names.
TEST(ModuleStdio, ARepeatedModulesChannelIsItsOwn) {
  REQUIRE_HOST();
  Doc d("repeat");
  d.write("kid.ari", "on_tick: (print 7)\n" + std::string(kRoot));
  d.load("channels: [row_0, row_1]\n" +
         once("(begin (state-set \"a\" (get-attr (msg-recv \"row_0\") \"scope\")) "
              "(state-set \"b\" (get-attr (msg-recv \"row_1\") \"scope\")))") +
         "root:\n  - load: kid.ari\n    as: kid{i}\n    repeat: 2\n"
         "    stdio: {stdout: {to: \"row_{i}\"}}\n");
  EXPECT_TRUE(d.until([&] { return !d.val("b").empty(); })) << d.warnings();
  EXPECT_NE(d.val("a"), d.val("b"));
  EXPECT_NE(d.val("a").find("kid0"), std::string::npos) << d.val("a");
}

// A mounts: entry: its slot's, each name the entry gives itself over it; a change opens it again.
TEST(ModuleStdio, AnEntrysStdioGoesOverItsSlots) {
  REQUIRE_HOST();
  Doc d("entry");
  Ears ears;
  d.art.set_stdio(ears.stdio());
  d.write("app.ari", "on_tick: (begin (print \"out\") (eprint \"err\"))\n" + std::string(kRoot));
  d.load("init: |\n  (begin (state-set \"apps.one.uri\" \"app.ari\")\n"
         "    (state-set \"apps.two.uri\" \"app.ari\")\n"
         "    (state-set \"apps.two.stdio.stdout.to\" \"log\"))\n" +
         hears("log") + "root:\n  - mounts: apps\n    stdio: {stdout: inherit, stderr: null}\n");
  ASSERT_TRUE(d.until([&] { return !d.val("heard").empty() && !ears.text().empty(); }))
      << d.warnings();
  EXPECT_EQ(d.val("heard").find("includes.one"), std::string::npos);
  EXPECT_NE(d.val("heard").find("includes.two: \"out\""), std::string::npos);
  EXPECT_EQ(ears.text(se::stdio_name::err, "includes.one"), "");
  EXPECT_EQ(ears.text(se::stdio_name::out, "includes.two"), "");
  // Its own again, for the one name.
  cvc::state::instance(d.app)("ui.docs.io.apps.one.stdio.stdout").value(std::string("own"));
  EXPECT_TRUE(d.until([&] { return !ears.text(se::stdio_name::out, "includes.one").empty(); }))
      << d.warnings();
}

// A program of a module given the document's stream still moves its child (the snapshot verb): the
// restored child has the module's ends again.
TEST(ModuleStdio, AModuleStillMovesItsChild) {
  REQUIRE_HOST();
  Doc d("given_move");
  Ears ears;
  d.art.set_stdio(ears.stdio());
  load_kid(d,
           once("(begin (set c (spawn \"(begin (print 2) (msg-send \\\"ready\\\" 1) "
                "(msg-recv \\\"go\\\") (print 3) (msg-send \\\"done\\\" 1))\"))"
                " (msg-recv \"ready\")"
                " (state-set \"how\" (try (begin (restore (snapshot c #t)) \"moved\")"
                " (catch (RuntimeError e) (get-attr e \"reason\"))))"
                " (msg-send \"go\" 1) (msg-recv \"done\") (state-set \"done\" 1))"),
           "{stdout: inherit, stderr: null}");
  const bool all = d.until([&] { return d.val("includes.kid.done") == "1"; });
  EXPECT_EQ(d.val("includes.kid.how"), "moved");
  ASSERT_TRUE(all) << d.warnings();
  d.frame();
  EXPECT_EQ(ears.text(), "2\n3\n");
}

// An application whose output waits for the document's full stdout still quits, and the document's
// own output is none the worse.
TEST(ModuleStdio, AnApplicationParkedOnTheDocumentsStdoutQuits) {
  REQUIRE_HOST();
  Doc d("parked_quit");
  Ears ears;
  ears.room = 0;
  d.art.set_stdio(ears.stdio());
  d.write("app.ari", once("(begin (state-set \"started\" 1) " + print_rows(0, 3000) + ")") + kRoot);
  d.load("init: (state-set \"apps.one.uri\" \"app.ari\")\nroot:\n  - mounts: apps\n"
         "    stdio: {stdout: inherit}\n");
  ASSERT_TRUE(d.until([&] { return d.val("includes.one.started") == "1"; })) << d.warnings();
  for (int i = 0; i < 10; ++i)
    d.frame();
  cvc::state::instance(d.app)("ui.docs.io.apps").removeChild("one");
  d.frame();
  ears.room = std::numeric_limits<std::size_t>::max();
  d.art.run_program("(begin (print \"the document\") (state-set \"done\" 1))");
  ASSERT_TRUE(d.until([&] { return d.val("done") == "1"; })) << d.warnings();
  d.frame();
  EXPECT_NE(ears.text().find("\"the document\"\n"), std::string::npos);
  EXPECT_LT(ears.text().size(), rows(0, 3000).size()) << "it ran on after it was closed";
}

// What is no value of a name is said, and the name stays the module's own.
TEST(ModuleStdio, ABadValueLeavesTheStreamTheModulesOwn) {
  REQUIRE_HOST();
  for (const char *given : {"{stdout: loud}", "{stdout: {to: stdin}}", "{stdout: {at: log}}",
                            "{stdout: {to: \"log#1\"}}", "[stdout]"}) {
    SCOPED_TRACE(given);
    Doc d("bad_value");
    Ears ears;
    d.art.set_stdio(ears.stdio());
    load_kid(d, once("(print 1)"), given);
    EXPECT_TRUE(d.until([&] { return !ears.text(se::stdio_name::out, "includes.kid").empty(); }))
        << d.warnings();
    EXPECT_NE(d.warnings().find("stdio: "), std::string::npos) << d.warnings();
  }
}

// IO-4c: what an application prints to streams of its own is kept beside what the host does with
// it, its newest 200 lines, and named by the module inside it that wrote it. What its stdio: gives
// it of the document's is not its log's.
TEST(ModuleStdio, AnApplicationsLogKeepsItsNewestLines) {
  REQUIRE_HOST();
  Doc d("app_log");
  Ears ears;
  d.art.set_stdio(ears.stdio());
  d.write("panel.ari", "init: (msg-send \"stderr\" \"from the panel\\n\")\n" + std::string(kRoot));
  d.write("app.ari", "init: (msg-send \"stdout\" \"one\\ntwo\\x1b\")\n"
                     "root:\n  - load: panel.ari\n    as: panel\n");
  d.write("loud.ari", "init: |\n  " + print_rows(0, 250) + "\n" + kRoot);
  d.load("root:\n  - mounts: apps\n  - mounts: given\n    stdio: {stdout: inherit}\n");
  const auto uri = [&](const std::string &file) { return (d.dir / file).generic_string(); };
  cvc::state::instance(d.app)("ui.docs.io.apps.notes.uri").value(uri("app.ari"));
  cvc::state::instance(d.app)("ui.docs.io.apps.loud.uri").value(uri("loud.ari"));
  cvc::state::instance(d.app)("ui.docs.io.given.told.uri").value(uri("app.ari"));
  const auto log = [&](const char *app) {
    return d.art.runtime().app_log(std::string("ui.docs.io.includes.") + app);
  };
  ASSERT_TRUE(d.until([&] {
    return log("notes").lines.size() == 3 && !log("loud").lines.empty() && log("told").lines.size();
  })) << testing::PrintToString(log("notes").lines)
      << testing::PrintToString(log("told").lines) << log("loud").lines.size() << d.warnings();
  std::vector<std::string> lines = log("notes").lines;
  std::sort(lines.begin(), lines.end());
  EXPECT_EQ(lines,
            (std::vector<std::string>{"[includes.panel] from the panel", "one", "two\\x1b"}));
  EXPECT_LE(log("loud").lines.size(), 200u);
  EXPECT_GT(log("loud").dropped, 0u) << "250 lines in less than two seconds, at 100 a second";
  EXPECT_EQ(log("told").lines, (std::vector<std::string>{"[includes.panel] from the panel"}))
      << "its stdout is the document's";
  EXPECT_TRUE(log("nobody").lines.empty());
  cvc::state::instance(d.app)("ui.docs.io.apps").removeChild("notes");
  EXPECT_TRUE(d.until([&] { return log("notes").lines.empty(); })) << "closed, its log goes";
}

// IO-4e: a tee copies what the module writes, to where its first value says and to each copy, with
// a host's stdio and without. What the document itself writes there is copied nowhere. A `tee:` on
// the document's own channels: copies what anyone sends on the channel, the document included.
struct TeeDoc : Doc {
  Ears ears;
  int reads = 0;
  TeeDoc(const std::string &name, const std::string &channels, const std::string &out,
         bool host = true)
      : Doc(name) {
    if (host)
      art.set_stdio(ears.stdio());
    write("kid.ari",
          "init: (msg-send \"stdout\" \"from init\\n\")\n" +
              once("(begin (msg-send \"stdout\" \"out\\n\") (msg-send \"stderr\" \"err\\n\"))") +
              kRoot);
    load("channels: [" + channels + "]\n" +
         once("(begin (msg-send \"stdout\" \"the document's\\n\")"
              " (msg-send \"said\" \"the document's\\n\"))") +
         "root:\n  - load: kid.ari\n    as: kid\n    stdio: {stdout: " + out + "}\n");
  }
  // What came on channel `ch` so far, every message of it taken by a program that has ended.
  std::string heard(const std::string &ch) {
    const std::string key = "heard." + ch, nth = std::to_string(++reads);
    art.run_program("(begin (while (> (msg-pending \"" + ch + "\") 0) (state-set \"" + key +
                    "\" (str-concat (if (state-exists \"" + key + "\") (state-get \"" + key +
                    "\") \"\") (get-attr (msg-recv \"" + ch +
                    "\") \"payload\")))) (state-set \"read\" \"" + nth + "\"))");
    EXPECT_TRUE(until([&] { return val("read") == nth; })) << warnings();
    return val(key);
  }
  // `now()` has every one of `parts`; and then some frames, in which a copy too many would come.
  template <class F> bool settles(F now, const std::vector<std::string> &parts) {
    const bool all = until([&] {
      const std::string got = now();
      return std::all_of(parts.begin(), parts.end(), [&](const std::string &part) {
        return got.find(part) != std::string::npos;
      });
    });
    for (int i = 0; i < 20; ++i)
      frame();
    return all;
  }
};

TEST(ModuleStdio, ATeeCopiesWhatTheModuleWritesAndNoMore) {
  REQUIRE_HOST();
  const std::vector<std::string> both{"from init\n", "out\n", "the document's\n"};
  const std::size_t both_size = std::string("from init\nout\nthe document's\n").size();
  {
    TeeDoc d("tee_inherit", "log, said", "{tee: [inherit, {to: log}]}");
    EXPECT_TRUE(d.settles([&] { return d.ears.text(); }, both)) << d.ears.text() << d.warnings();
    EXPECT_EQ(d.ears.text().size(), both_size) << d.ears.text();
    EXPECT_EQ(d.heard("log"), "from init\nout\n") << "both wrote to the same stdout";
    EXPECT_EQ(d.ears.text(se::stdio_name::out, "includes.kid"), "") << "its first value has it";
    EXPECT_EQ(d.ears.text(se::stdio_name::err, "includes.kid"), "err\n");
  }
  {
    TeeDoc d("tee_own", "log, said", "{tee: [own, {to: log}]}");
    EXPECT_TRUE(d.settles([&] { return d.ears.text() + d.heard("log"); }, both)) << d.warnings();
    EXPECT_EQ(d.heard("log"), "from init\nout\n");
    EXPECT_EQ(d.ears.text(se::stdio_name::out, "includes.kid"), "from init\nout\n");
    EXPECT_EQ(d.ears.text(), "the document's\n");
  }
  {
    TeeDoc d("tee_no_host", "log, said", "{tee: [{to: said}, {to: log}]}", /*host=*/false);
    EXPECT_TRUE(d.settles([&] { return d.heard("said"); }, both))
        << d.heard("said") << d.warnings();
    EXPECT_EQ(d.heard("said").size(), both_size) << d.heard("said");
    EXPECT_EQ(d.heard("log"), "from init\nout\n") << "both wrote to said";
  }
}

TEST(ModuleStdio, ATeeOnTheDocumentsOwnChannelCopiesWhatAnyoneSends) {
  REQUIRE_HOST();
  TeeDoc d("tee_channel", "{channel: stdout, tee: [log]}, log, said", "inherit");
  EXPECT_TRUE(
      d.settles([&] { return d.heard("log"); }, {"from init\n", "out\n", "the document's\n"}))
      << d.heard("log") << d.warnings();
  EXPECT_EQ(d.heard("log").size(), std::string("from init\nout\nthe document's\n").size())
      << d.heard("log");
}

// A copy's channel has its own say: a full `wait` one holds the module up until it is read. A
// reload that takes the tee away ends it, the program it held up included.
TEST(ModuleStdio, ATeesCopyPacesTheModuleAndAReloadEndsIt) {
  REQUIRE_HOST();
  Doc d("tee_pace");
  Ears ears;
  d.art.set_stdio(ears.stdio());
  d.write("kid.ari",
          "on_tick: |\n  (begin (set i (int (if (state-exists \"i\") (state-get \"i\") 0)))\n"
          "    (msg-send \"stdout\" \"x\") (state-set \"i\" (+ i 1)))\n" +
              std::string(kRoot));
  const auto doc = [](const std::string &stdio) {
    return "lint: {channels: warn}\nchannels: [{channel: log, capacity: 2, full: wait}]\nroot:\n"
           "  - load: kid.ari\n    as: kid\n" +
           stdio;
  };
  d.load(doc("    stdio: {stdout: {tee: [inherit, {to: log}]}}\n"));
  EXPECT_TRUE(d.until([&] { return d.val("includes.kid.i") == "2"; })) << d.warnings();
  for (int i = 0; i < 50; ++i)
    d.frame();
  EXPECT_EQ(d.val("includes.kid.i"), "2") << "the log is full, and nobody reads it";
  d.art.run_program("(msg-recv \"log\")");
  EXPECT_TRUE(d.until([&] { return d.val("includes.kid.i") == "3"; })) << d.val("includes.kid.i");
  d.load(doc("")); // no stdio: at all
  EXPECT_TRUE(d.until([&] {
    const std::string i = d.val("includes.kid.i");
    return !i.empty() && std::stoi(i) > 20;
  })) << d.val("includes.kid.i")
      << d.warnings();
}

// A repeated module's copy is its own, as a channel it is given alone is.
TEST(ModuleStdio, ARepeatedModulesTeeNamesItsOwnChannel) {
  REQUIRE_HOST();
  Doc d("tee_repeat");
  Ears ears;
  d.art.set_stdio(ears.stdio());
  d.write("kid.ari", "on_tick: (print 7)\n" + std::string(kRoot));
  d.load("channels: [row_0, row_1]\n" +
         once("(begin (state-set \"a\" (get-attr (msg-recv \"row_0\") \"scope\")) "
              "(state-set \"b\" (get-attr (msg-recv \"row_1\") \"scope\")))") +
         "root:\n  - load: kid.ari\n    as: kid{i}\n    repeat: 2\n"
         "    stdio: {stdout: {tee: [own, {to: \"row_{i}\"}]}}\n");
  EXPECT_TRUE(d.until([&] { return !d.val("b").empty(); })) << d.warnings();
  EXPECT_NE(d.val("a"), d.val("b"));
  EXPECT_NE(d.val("a").find("kid0"), std::string::npos) << d.val("a");
}

// A copy goes one hop, so a module whose stream is a tee gives a module inside it every place that
// tee reaches: nothing the inner one writes ends in a channel that has no reader.
TEST(ModuleStdio, ATeeInsideATeeReachesAllOfBoth) {
  REQUIRE_HOST();
  for (const char *inner : {"inherit", "{tee: [inherit, {to: near}]}"}) {
    SCOPED_TRACE(inner);
    Doc d("tee_nested");
    Ears ears;
    d.art.set_stdio(ears.stdio());
    d.write("leaf.ari", once("(msg-send \"stdout\" \"leaf\\n\")") + kRoot);
    d.write("kid.ari", "channels: [near]\nlint: {channels: warn}\nroot:\n  - load: leaf.ari\n"
                       "    as: leaf\n    stdio: {stdout: " +
                           std::string(inner) + "}\n");
    d.load("channels: [log]\nlint: {channels: warn}\nroot:\n  - load: kid.ari\n    as: kid\n"
           "    stdio: {stdout: {tee: [inherit, {to: log}]}}\n");
    d.art.run_program("(state-set \"got\" (get-attr (msg-recv \"log\") \"payload\"))");
    EXPECT_TRUE(d.until([&] { return d.val("got") == "leaf\n"; })) << d.warnings();
    EXPECT_TRUE(d.until([&] { return ears.text() == "leaf\n"; })) << ears.text();
    EXPECT_EQ(ears.text(se::stdio_name::out, "includes.kid"), "");
  }
}

// ── the consoles (components/dev, IO-4d) ─────────────────────────────────────────────────────────

// A document that imports the library's `file`, from the source tree.
struct ConsoleDoc : Doc {
  Ears ears;
  ConsoleDoc(const std::string &name, const std::string &text) : Doc(name) {
    art.add_component_path((fs::path(__FILE__).parent_path().parent_path() / "ariadne").string());
    art.set_stdio(ears.stdio());
    load(text);
  }
  std::string log() { return val("con.log"); }
  bool logs(const std::string &part) {
    return until([&] { return log().find(part) != std::string::npos; });
  }
};

// console.ari: what a module prints is its scrollback, and its input line the module's stdin.
TEST(Consoles, AConsoleIsAModulesTerminal) {
  REQUIRE_HOST();
  Doc files("console_kid");
  files.write("kid.ari", "init: (msg-send \"stdout\" \"ready\")\non_tick: |\n"
                         "  (begin\n    (set m (read-line))\n    (while (not (is-null m))\n"
                         "      (begin (msg-send \"stderr\" (string.upper m))\n"
                         "        (set m (read-line)))))\n" +
                             std::string(kRoot));
  ConsoleDoc d("console",
               "import: cvc://components/dev/console.ari\nchannels: [says, hears]\n"
               "on_tick: (console-step \"con\" \"says\")\nroot:\n  - load: " +
                   (files.dir / "kid.ari").generic_string() +
                   "\n    as: kid\n    stdio: {stdout: {to: says}, stderr: {to: says}, stdin: {to: "
                   "hears}}\n  - include: console\n    args: {id: con, title: Kid, to: hears}\n");
  EXPECT_TRUE(d.logs("ready")) << d.warnings();
  d.art.run_program("(console-send \"con\" \"hears\" \"hello\")");
  EXPECT_TRUE(d.logs("HELLO")) << d.log() << d.warnings();
  EXPECT_EQ(d.log(), "ready\n> hello\nHELLO") << "the line not ended was ended first";
  EXPECT_TRUE(d.ears.said.empty()) << d.ears.said[0].text;
  d.art.run_program("(begin (state-set \"con.max_lines\" \"2\") (msg-send \"says\" (list 1 2)) "
                    "(msg-send \"says\" \"end\"))");
  EXPECT_TRUE(d.logs("end")) << d.log();
  EXPECT_EQ(d.log(), "(1 2)\nend");
  d.art.run_program("(console-clear \"con\")");
  EXPECT_TRUE(d.until([&] { return d.log().empty(); })) << d.log();
}

// exec_console.ari: an entry's prints come before its result, a line each, by its number; none of
// them goes where the document's do. One that prints faster than it is read is told what it lost.
TEST(Consoles, TheExecConsoleShowsWhatAnEntryPrints) {
  REQUIRE_HOST();
  ConsoleDoc d("exec", "import: cvc://components/dev/exec_console.ari\n"
                       "on_tick: (exec-console-step \"con\")\nroot:\n  - include: exec_console\n"
                       "    args: {id: con}\n");
  const std::string entry = "(begin (print 42) (eprint 43) (msg-send \\\"stdout\\\" "
                            "\\\"half\\\") 7)";
  d.art.run_program("(exec-console-run \"con\" \"" + entry + "\")");
  EXPECT_TRUE(d.logs("[1] = 7")) << d.log() << d.warnings();
  const std::string log = d.log();
  EXPECT_EQ(log.substr(std::min(log.find('\n'), log.size())),
            "\n[1] | 42\n[1] | 43\n[1] | half\n[1] = 7");
  d.art.run_program("(exec-console-run \"con\" \"(begin (for i (range 3000) (print i)) 8)\")");
  EXPECT_TRUE(d.logs("[2] = 8")) << d.log();
  if (d.log().find("[2] | 2999\n") == std::string::npos)
    EXPECT_NE(d.log().find("some of it was dropped"), std::string::npos) << d.log();
  EXPECT_TRUE(d.ears.said.empty()) << d.ears.said[0].text;
}

// A document whose channels: are strict uses none it doesn't declare. Its entries run all the same,
// print where the document does, and the scrollback says so, once.
TEST(Consoles, AStrictDocumentsEntriesPrintWhereItDoes) {
  REQUIRE_HOST();
  ConsoleDoc d("exec_strict", "import: cvc://components/dev/exec_console.ari\nchannels: [news]\n"
                              "on_tick: (exec-console-step \"con\")\nroot:\n"
                              "  - include: exec_console\n    args: {id: con}\n");
  for (const char *n : {"1", "2"}) {
    d.art.run_program(std::string("(exec-console-run \"con\" \"(begin (print 4") + n + ") 7)\")");
    EXPECT_TRUE(d.logs(std::string("[") + n + "] = 7")) << d.log() << d.warnings();
  }
  EXPECT_TRUE(d.until([&] { return d.ears.text() == "41\n42\n"; })) << d.ears.text();
  const std::string said = "(what an entry prints goes where the document's own prints do";
  const std::size_t at = d.log().find(said);
  ASSERT_NE(at, std::string::npos) << d.log();
  EXPECT_EQ(d.log().find(said, at + 1), std::string::npos) << d.log();
}

// The host's ends change under a running program: what it wrote before goes to the old ones, what
// it writes next to the new, and with none it prints to stdout again.
TEST(DocumentStdio, ARunningProgramFollowsAChangeOfItsHostsEnds) {
  REQUIRE_HOST();
  Doc d("change");
  Ears first, second;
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
  Doc d("reload");
  Ears ears;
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
    Doc d("reload_kept");
    if (isolated) {
      cvc::state::instance(d.app)("state_exec.locks.threading").value(std::string("shared"));
      cvc::pool_options o;
      o.threads = 2;
      d.app.exec_pool(o);
      cvc::state::instance(d.app)("ariadne.exec.isolate_documents").value(std::string("true"));
    }
    Ears ears;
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
        return d.val("got") == "late\n";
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
  Doc d("reload_dropped");
  Ears ears;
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
  ASSERT_TRUE(d.until([&] { return d.val("got") == "one\n"; })) << d.warnings();
  d.write("kid.ari", once("(begin (print \"kid\") (state-set \"done\" 1))") + kRoot);
  d.load("root:\n  - load: kid.ari\n    as: kid\n");
  ASSERT_TRUE(d.until([&] { return d.val("includes.kid.done") == "1"; })) << d.warnings();
  d.art.run_program("(state-set \"next\" (read-line))");
  EXPECT_TRUE(eventually(
      [&] {
        d.frame();
        return d.val("next") == "two\n";
      },
      10s))
      << "'" << d.val("next") << "' " << d.warnings();
  in.close_w();
  d.art.clear_stdio();
}

// A program closed stdin, so nothing more is read; the document loaded next finds it at its end,
// not a stdin whose lines never come.
TEST(DocumentStdio, AfterAProgramClosedStdinTheNextDocumentsIsAtItsEnd) {
  REQUIRE_HOST();
  for (const bool read : {true, false}) { // the reader had started, or not yet
    SCOPED_TRACE(read ? "a line was read" : "nothing was read");
    os_pipe in, out, err;
    put(in.w, "one\ntwo\n");
    se::stdio_edge edge(pipes(in.r, out.w, err.w));
    Doc d("closed_stdin");
    d.art.set_stdio(edge_stdio(edge));
    d.load(once(std::string("(begin ") + (read ? "(read-line) " : "") +
                "(msg-close \"stdin\") (state-set \"closed\" 1))") +
           kRoot);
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
  Doc d("between");
  Ears ears;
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
  Doc d("lines");
  std::vector<std::string> lines;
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
  Doc d("action_group");
  cvc::state &root = cvc::state::instance(d.app);
  root("state_exec.locks.threading").value(std::string("shared"));
  cvc::pool_options o;
  o.threads = 2;
  d.app.exec_pool(o);
  root("ariadne.exec.isolate_documents").value(std::string("true"));
  root("ariadne.exec.parallel_actions").value(std::string("2"));
  root("ariadne.limits.action_max_time").value(std::string("30"));
  Ears ears;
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
  Doc d("spawn_group");
  cvc::state &root = cvc::state::instance(d.app);
  root("state_exec.locks.threading").value(std::string("shared"));
  cvc::pool_options o;
  o.threads = 2;
  d.app.exec_pool(o);
  root("ariadne.exec.isolate_documents").value(std::string("true"));
  root("ariadne.exec.spawn_groups").value(std::string("2"));
  root("ariadne.limits.action_max_time").value(std::string("30"));
  Ears ears;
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
                         "    (set m (read-line))\n"
                         "    (while (not (is-null m))\n"
                         "      (begin (msg-send \"stdout\" m) (set m (read-line))))\n"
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
    EXPECT_EQ(h.got, "a line\n");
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
  h.out.close_r(); // ends the write the edge left behind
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
  EXPECT_EQ(h.got, "a\n");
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
                "on_key: (state-set \"k\" 1)\nroot:\n  - load: kid.ari\n    as: kid\n"
                "    stdio: {stdout: inherit}\n  - mounts: apps\n");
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
    EXPECT_EQ(std::count(h.got.begin(), h.got.end(), '\x1b'), 1) << h.got;
    // An application's own, as every module's is without stdio:, a log beside that output.
    EXPECT_EQ(h.got.find("box"), std::string::npos) << h.got;
    EXPECT_NE(h.said.find("[includes.box] \\x1b]2;box\\x07\n"), std::string::npos) << h.said;
    EXPECT_EQ(h.said.find('\x1b'), std::string::npos) << h.said;
  }
}

// ── a relay's log (StdioLog) ────────────────────────────────────────────────────────────────────

// A server document's lines in the relay's log, from init: on: labelled, a module's with its name,
// and no more in a step than its share, however much a program prints. What it loses is counted,
// and said once at the first and at each ten times as many; the program never waits.
TEST(StdioLog, AStepsShareIsWrittenAndTheRestIsCounted) {
  REQUIRE_HOST();
  Doc d("log");
  std::vector<std::string> out, err;
  StdioLog::Options o;
  o.label = "[relay] doc";
  o.write = [&](se::stdio_name n, const std::string &line) {
    (n == se::stdio_name::err ? err : out).push_back(line);
  };
  o.step_lines = 50;
  StdioLog log(o);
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
  Doc d("log_bytes");
  std::size_t bytes = 0;
  StdioLog::Options o;
  o.label = "doc";
  o.write = [&](se::stdio_name n, const std::string &line) {
    if (n == se::stdio_name::out)
      bytes += line.size();
  };
  o.step_bytes = 10000;
  StdioLog log(o);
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
    Doc d("writer");
    write = d.art.runtime().stdio_writer("python");
    EXPECT_FALSE(d.art.runtime().has_stdio());
    EXPECT_FALSE(write(se::stdio_name::out, "nobody's\n")) << "before the ends are set";
    Ears ears;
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
  Doc d("writer_flood");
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
  Doc d("writer_full");
  Ears ears;
  ears.room = 0;
  DocumentStdio io = ears.stdio();
  std::atomic<bool> stop{false};
  std::atomic<int> asked{0};
  io.interrupted = [&] {
    ++asked;
    return stop.load();
  };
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

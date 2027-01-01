// ari run --headless end to end (docs/roadmap/ARIADNE_STDIO.md 5.4, IO-3; docs/ARIADNE.md 9.9): the
// built ari as another program runs it, its stdin, stdout and stderr three pipes. What the document
// writes and what ari itself says stay on their own descriptors, a mounted module's lines are
// labelled, and the exit status and signals are a program's. Pipelines are
// tests/stdio_pipeline.cmake's; the loop itself is ariadne_stdio_test's.

#include "ari_run.h"

#include <chrono>
#include <cstdlib>
#include <cvc/core/process.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#include "../cvc/tests/own_console.h"
#else
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
using ari_test::ari;
using ari_test::AriRun;
using ari_test::quoted;
using ari_test::TempDir;

namespace {

bool have_headless_ari() {
  const AriRun r = ari("info");
  return r.status == 0 && r.output.find("terminal backend (FTXUI)      yes") != std::string::npos &&
         r.output.find(".ari loader (yaml-cpp)        yes") != std::string::npos;
}

#define REQUIRE_ARI()                                                                              \
  do {                                                                                             \
    if (!have_headless_ari())                                                                      \
      GTEST_SKIP() << "ari lacks FTXUI or yaml-cpp";                                               \
  } while (0)

fs::path binary() {
  const char *bin = std::getenv("ARI_BINARY");
  return fs::path(bin ? bin : "");
}

// `ari <args>` with `input` on its stdin, its stdout and stderr apart: what they hold, byte for
// byte.
cvc::process::RunResult run(std::vector<std::string> args, std::string input = {}) {
  cvc::process::RunRequest req;
  req.program = fs::absolute(binary());
  req.args = std::move(args);
  req.input = std::move(input);
  req.timeout = 240;
  req.kill_grace = 10; // the exit's own 2 s, and a sanitizer's build
  req.max_output = std::size_t{16} << 20;
  for (const char *name :
       {"PATH", "SystemRoot", "TEMP", "TMP", "HOME", "LD_LIBRARY_PATH", "DYLD_LIBRARY_PATH",
        "ASAN_OPTIONS", "TSAN_OPTIONS", "UBSAN_OPTIONS", "LSAN_OPTIONS", "LLVM_PROFILE_FILE"})
    if (const char *v = std::getenv(name))
      req.env.emplace_back(name, v);
  return cvc::process::run(req);
}

std::string doc(const std::string &body) {
  return "meta: {name: t, min_libcvc: 3.4.0}\n" + body +
         (body.find("root:") == std::string::npos ? "root:\n  - text: x\n" : "");
}

std::vector<std::string> headless(const fs::path &p, std::vector<std::string> flags = {}) {
  std::vector<std::string> args{"run", "--headless"};
  args.insert(args.end(), flags.begin(), flags.end());
  args.push_back(p.string());
  return args;
}

} // namespace

// Every byte there is, as chunks, through a document that knows nothing of them.
TEST(AriHeadless, CatPassesEveryByteUnchanged) {
  REQUIRE_ARI();
  std::string all;
  for (int i = 0; i < 300000; ++i)
    all += static_cast<char>((i * 7 + i / 256) & 0xff);
  const auto r = run(headless(fs::path(ARI_TESTS_DIR) / "stdio_cat.ari", {"--stdin-bytes"}), all);
  EXPECT_EQ(r.code, 0) << r.signal << r.err;
  EXPECT_EQ(r.out.size(), all.size());
  EXPECT_TRUE(r.out == all) << "the bytes changed";
  EXPECT_EQ(r.err, "");
}

// Line mode is for text, and changes none of it: no CR added or dropped on Windows either.
TEST(AriHeadless, LinesPassUnchanged) {
  REQUIRE_ARI();
  const std::string text = "caf\xc3\xa9 \xe6\x97\xa5\n\r\ntwo\r\n\x1b[31mred\x1b[0m\n\x1a\n\nlast";
  const auto r = run(headless(fs::path(ARI_TESTS_DIR) / "stdio_cat.ari"), text);
  EXPECT_EQ(r.code, 0) << r.signal << r.err;
  EXPECT_EQ(r.out, text);
}

TEST(AriHeadless, AnEmptyStdinEndsTheDocument) {
  REQUIRE_ARI();
  const auto r = run(headless(fs::path(ARI_TESTS_DIR) / "stdio_cat.ari"));
  EXPECT_EQ(r.code, 0) << r.signal << r.err;
  EXPECT_EQ(r.out + r.err, "");
}

// (quit code) is the exit status; a document with nothing left to run ends with 0, and with 1
// when its init: failed.
TEST(AriHeadless, TheExitStatusIsTheDocuments) {
  REQUIRE_ARI();
  TempDir dir;
  const auto quits =
      run(headless(dir.write("q.ari", doc("init: (msg-send \"stdout\" \"last words\")\n"
                                          "on_tick: (quit 7)\n"))));
  EXPECT_EQ(quits.code, 7) << quits.signal << quits.err;
  EXPECT_EQ(quits.out, "last words") << "no newline of the document's own is added";
  const auto done = run(headless(dir.write("d.ari", doc("init: (print 1)\n"))));
  EXPECT_EQ(done.code, 0) << done.signal << done.err;
  EXPECT_EQ(done.out, "1\n");
  const auto failed =
      run(headless(dir.write("f.ari", doc("init: (begin (print 1) (assert nil))\n"))));
  EXPECT_EQ(failed.code, 1) << failed.signal << failed.err;
  EXPECT_EQ(failed.out, "1\n");
  EXPECT_NE(failed.err.find("ari: warning: "), std::string::npos) << failed.err;
}

// stdout is the document's alone. Its stderr goes to stderr as it is, beside ari's warnings, the
// load's and a program's, each line of those labelled and escaped.
TEST(AriHeadless, StdoutIsTheDocumentsAndWarningsGoToStderr) {
  REQUIRE_ARI();
  TempDir dir;
  const auto r = run(headless(dir.write(
      "w.ari", doc("no_such_key: 1\n"
                   "init: (begin (msg-send \"stderr\" \"from init\\n\") (print 1))\n"
                   "on_tick: |\n"
                   "  (if (not (state-exists \"once\"))\n"
                   "      (begin (state-set \"once\" 1) (eprint 2) (print 3)\n"
                   "             (state-set \"at\" (time-now))\n"
                   "             (spawn \"(assert nil \\\"a\\n[b] \\x1b[2Jc\\\")\"))\n"
                   "      (if (> (- (time-now) (float (state-get \"at\"))) 0.5) (quit)))\n"))));
  EXPECT_EQ(r.code, 0) << r.signal << r.err;
  EXPECT_EQ(r.out, "1\n3\n");
  EXPECT_NE(r.err.find("from init\n"), std::string::npos) << r.err;
  EXPECT_NE(r.err.find("\n2\n"), std::string::npos) << r.err;
  EXPECT_NE(r.err.find("ari: warning: "), std::string::npos) << r.err;
  EXPECT_NE(r.err.find("no_such_key"), std::string::npos) << r.err;
  EXPECT_EQ(r.err.find('\x1b'), std::string::npos) << r.err;
}

// A mounted module's output is its own (`stdio: own`, the default), a log on ari's stderr: no line
// of it is in the document's. Each carries its name, from its init:'s first to the last of far more
// than its stdout holds, and nothing it writes can shed the label or claim to be the document's.
TEST(AriHeadless, AMountsOutputIsALogAndNoneOfItIsLost) {
  REQUIRE_ARI();
  TempDir dir;
  dir.write("kid.ari",
            doc("init: (msg-send \"stdout\" \"begin\\n[other] forged\\r\\x1b]2;t\\x07\")\n"
                "on_tick: |\n"
                "  (if (not (state-exists \"once\"))\n"
                "    (begin (state-set \"once\" 1) (set i 0)\n"
                "      (while (< i 3000) (begin\n"
                "        (msg-send \"stdout\" (str-concat i \"-01234567890123456789012345678901234"
                "567890123456789\\n\"))\n"
                "        (set i (+ i 1))))\n"
                "      (msg-send \"stderr\" \"done\") (state-set \"done\" 1)))\n"));
  const auto r = run(headless(
      dir.write("top.ari", doc("on_tick: (if (= (state-get \"includes.kid.done\") \"1\") (quit))\n"
                               "root:\n  - load: kid.ari\n    as: kid\n"))));
  EXPECT_EQ(r.code, 0) << r.signal << r.err;
  std::string expect = "[includes.kid] begin\n"
                       "[includes.kid] [other] forged\\x0d\\x1b]2;t\\x07\n";
  for (int i = 0; i < 3000; ++i)
    expect += "[includes.kid] " + std::to_string(i) +
              "-01234567890123456789012345678901234567890123456789\n";
  EXPECT_EQ(r.out, "");
  EXPECT_NE(r.err.find(expect), std::string::npos)
      << r.err.size() << " bytes, and not the " << expect.size() << " of: " << r.err.substr(0, 300);
  EXPECT_NE(r.err.find("[includes.kid] done\n"), std::string::npos) << r.err;
}

// The document's stdout is what it prints and what it lets a module print there, in a pipeline too.
TEST(AriHeadless, OnlyAModuleGivenItWritesTheDocumentsStdout) {
  REQUIRE_ARI();
  TempDir dir;
  dir.write("kid.ari", doc("init: |\n  (begin (msg-send \"stdout\" \"a line\\n\")\n"
                           "    (msg-send \"stderr\" \"a word\\n\") (state-set \"done\" 1))\n"));
  const auto r =
      run(headless(dir.write("top.ari", doc("init: (msg-send \"stdout\" \"mine\\n\")\n"
                                            "on_tick: (if (state-exists \"includes.quiet.done\") "
                                            "(quit) nil)\n"
                                            "root:\n  - load: kid.ari\n    as: own\n"
                                            "  - load: kid.ari\n    as: given\n"
                                            "    stdio: { stdout: inherit }\n"
                                            "  - load: kid.ari\n    as: quiet\n"
                                            "    stdio: { stdout: null, stderr: null }\n"))));
  EXPECT_EQ(r.code, 0) << r.signal << r.err;
  EXPECT_EQ(r.out.find("mine\n") == 0 ? r.out.substr(5) : r.out.substr(0, r.out.size() - 5),
            "[includes.given] a line\n")
      << r.out;
  for (const char *line :
       {"[includes.own] a line\n", "[includes.own] a word\n", "[includes.given] a word\n"})
    EXPECT_NE(r.err.find(line), std::string::npos) << line << "not in\n" << r.err;
  EXPECT_EQ((r.out + r.err).find("includes.quiet"), std::string::npos) << r.out << r.err;
}

// S3: --stdio-raw lets the outermost document's own control characters reach a terminal, and no
// other's anywhere: a sandboxed application's come escaped and labelled with the flag as without.
TEST(AriHeadless, StdioRawNeverCoversASandboxedDocument) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path box = dir.write(
      "box.ari", doc("on_tick: (if (not (state-exists \"done\")) (begin (msg-send \"stdout\" "
                     "\"\\x1b[2J\\x1b]52;c;aGk=\\x07\\n\") (state-set \"done\" 1)))\n"));
  const fs::path top = dir.write(
      "top.ari",
      doc("on_tick: |\n"
          "  (begin\n"
          "    (if (not (state-exists \"once\"))\n"
          "      (begin (state-set \"once\" 1) (msg-send \"stdout\" \"\\x1b[1mmine\\n\")))\n"
          "    (if (= (state-get \"includes.box.done\") \"1\") (quit)))\n"
          "root:\n  - mounts: apps\n"));
  for (const bool raw : {true, false}) {
    std::vector<std::string> flags{"--set", "apps.box.uri=" + box.generic_string()};
    if (raw)
      flags.push_back("--stdio-raw");
    const auto r = run(headless(top, flags));
    EXPECT_EQ(r.code, 0) << r.signal << r.err;
    EXPECT_EQ(r.out, "\x1b[1mmine\n");
    EXPECT_NE(r.err.find("[includes.box] \\x1b[2J\\x1b]52;c;aGk=\\x07\n"), std::string::npos)
        << r.err;
  }
}

// The flags for a document's stdio are --headless's alone, and --headless is run's.
TEST(AriHeadless, ItsFlagsAreRefusedElsewhere) {
  REQUIRE_ARI();
  TempDir dir;
  const fs::path p = dir.write("p.ari", doc("init: (print 1)\n"));
  const auto refused = [&](std::vector<std::string> args, const std::string &why) {
    args.push_back(p.string());
    const auto r = run(args);
    EXPECT_EQ(r.code, 2) << r.err;
    EXPECT_NE(r.err.find(why), std::string::npos) << r.err;
    EXPECT_EQ(r.out, "");
  };
  refused({"snapshot", "--headless"}, "ari: --headless is for ari run");
  refused({"check", "--stdio-raw"}, "ari: --stdio-raw is for ari run --headless");
  refused({"run", "--stdio-raw"}, "ari: --stdio-raw is for ari run --headless");
  refused({"run", "--stdin-bytes"}, "ari: --stdin-bytes is for ari run --headless");
}

// ── signals: a run started here, spoken to while it runs ────────────────────────────────────────

namespace {

// ari with pipes for its stdin and stdout, so a test can wait for its first line before it sends
// a signal. On Windows it is in a process group of its own, of this process's console.
struct Child {
  // Its stderr: this process's, a pipe of its own that nobody reads, or its stdout's (2>&1).
  enum class Stderr { ours, unread, stdouts };
#if defined(_WIN32)
  HANDLE process = nullptr, to = nullptr, from = nullptr, err = nullptr;
  DWORD pid = 0;
#else
  pid_t pid = -1;
  int to = -1, from = -1, err = -1;
#endif
  std::string got;

  explicit Child(const std::vector<std::string> &args, Stderr where = Stderr::ours) {
#if defined(_WIN32)
    SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
    HANDLE in_r = nullptr, out_w = nullptr, err_w = nullptr;
    CreatePipe(&in_r, &to, &inherit, 0);
    CreatePipe(&from, &out_w, &inherit, 0);
    SetHandleInformation(to, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(from, HANDLE_FLAG_INHERIT, 0);
    if (where == Stderr::unread) {
      CreatePipe(&err, &err_w, &inherit, 0);
      SetHandleInformation(err, HANDLE_FLAG_INHERIT, 0);
    }
    std::string line = "\"" + binary().string() + "\"";
    for (const std::string &a : args)
      line += " \"" + a + "\"";
    std::vector<char> text(line.begin(), line.end());
    text.push_back('\0');
    STARTUPINFOA start{};
    start.cb = sizeof start;
    start.dwFlags = STARTF_USESTDHANDLES;
    start.hStdInput = in_r;
    start.hStdOutput = out_w;
    start.hStdError = where == Stderr::ours     ? GetStdHandle(STD_ERROR_HANDLE)
                      : where == Stderr::unread ? err_w
                                                : out_w;
    PROCESS_INFORMATION made{};
    if (CreateProcessA(nullptr, text.data(), nullptr, nullptr, TRUE, CREATE_NEW_PROCESS_GROUP,
                       nullptr, nullptr, &start, &made)) {
      process = made.hProcess;
      pid = made.dwProcessId;
      CloseHandle(made.hThread);
    }
    CloseHandle(in_r);
    CloseHandle(out_w);
    if (err_w)
      CloseHandle(err_w);
#else
    int in[2] = {-1, -1}, out[2] = {-1, -1}, errs[2] = {-1, -1};
    if (::pipe(in) != 0 || ::pipe(out) != 0 || (where == Stderr::unread && ::pipe(errs) != 0))
      return;
    const std::string bin = binary().string();
    std::vector<char *> argv{const_cast<char *>(bin.c_str())};
    for (const std::string &a : args)
      argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    pid = ::fork();
    if (pid == 0) {
      ::dup2(in[0], 0);
      ::dup2(out[1], 1);
      if (where != Stderr::ours)
        ::dup2(where == Stderr::unread ? errs[1] : out[1], 2);
      for (const int fd : {in[0], in[1], out[0], out[1], errs[0], errs[1]})
        if (fd > 2)
          ::close(fd);
      ::execv(bin.c_str(), argv.data());
      ::_exit(127);
    }
    ::close(in[0]);
    ::close(out[1]);
    if (errs[1] >= 0)
      ::close(errs[1]);
    to = in[1];
    from = out[0];
    err = errs[0];
#endif
  }
  ~Child() {
#if defined(_WIN32)
    if (process) {
      TerminateProcess(process, 9002);
      CloseHandle(process);
    }
    CloseHandle(to);
    CloseHandle(from);
    if (err)
      CloseHandle(err);
#else
    if (pid > 0) {
      ::kill(pid, SIGKILL);
      ::waitpid(pid, nullptr, 0);
    }
    ::close(to);
    ::close(from);
    if (err >= 0)
      ::close(err);
#endif
  }
  Child(const Child &) = delete;
  Child &operator=(const Child &) = delete;

  bool started() const {
#if defined(_WIN32)
    return process != nullptr;
#else
    return pid > 0;
#endif
  }
  // Read until `what` has come, or its stdout ends.
  bool until(const std::string &what) {
    char buf[256];
    while (what.empty() || got.find(what) == std::string::npos) {
#if defined(_WIN32)
      DWORD n = 0;
      if (!ReadFile(from, buf, sizeof buf, &n, nullptr) || n == 0)
        return false;
#else
      ssize_t n = ::read(from, buf, sizeof buf);
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        return false;
#endif
      got.append(buf, static_cast<std::size_t>(n));
    }
    return true;
  }
  void read_all() { (void)until(std::string()); }
  // Its exit status: 128 + n when signal n ended it unhandled, as a shell gives it, less 1000 so
  // that no test takes one for the other. 9001 when it hasn't ended in `seconds`.
  int wait(int seconds = 120) {
#if defined(_WIN32)
    DWORD code = 9001;
    if (WaitForSingleObject(process, static_cast<DWORD>(seconds) * 1000) == WAIT_OBJECT_0)
      GetExitCodeProcess(process, &code);
    return static_cast<int>(code);
#else
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    for (;;) {
      int status = 0;
      const pid_t got = ::waitpid(pid, &status, WNOHANG);
      if (got == pid) {
        pid = -1;
        return WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status) - 1000;
      }
      if ((got < 0 && errno != EINTR) || std::chrono::steady_clock::now() >= until)
        return 9001;
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
#endif
  }
  // A Ctrl-C's: SIGINT; on Windows Ctrl-Break, the one a process group takes.
  void interrupt() {
#if defined(_WIN32)
    ASSERT_TRUE(GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, pid));
#else
    ASSERT_EQ(::kill(pid, SIGINT), 0);
#endif
  }
};

const char *const kReady = "init: (print 1)\non_tick: (state-set \"n\" 1)\n";

} // namespace

#if defined(_WIN32)
#define IN_A_CONSOLE() RUN_IN_OWN_CONSOLE()
#else
#define IN_A_CONSOLE() static_assert(true, "")
#endif

// A document with on_signal: takes a Ctrl-C and ends as it likes; what it prints then arrives.
TEST(AriHeadless, OnSignalGetsSigint) {
  REQUIRE_ARI();
  IN_A_CONSOLE();
  TempDir dir;
  Child c(headless(dir.write(
      "s.ari", doc("on_tick: (if (not (state-exists \"up\"))\n"
                   "  (begin (state-set \"up\" 1) (msg-send \"stdout\" \"up\\n\")))\n"
                   "on_signal: |\n"
                   "  (begin (msg-send \"stdout\" (get-attr event \"signal\")) (quit 6))\n"))));
  ASSERT_TRUE(c.started());
  ASSERT_TRUE(c.until("up\n")) << c.got;
  c.interrupt();
  c.read_all();
  EXPECT_EQ(c.got, "up\nSIGINT");
  EXPECT_EQ(c.wait(), 6);
}

// With none, it ends the run: 130, as a shell gives a program SIGINT ended.
TEST(AriHeadless, AnUnhandledCtrlCExits130) {
  REQUIRE_ARI();
  IN_A_CONSOLE();
  TempDir dir;
  Child c(headless(dir.write("s.ari", doc("on_tick: (if (not (state-exists \"up\"))\n"
                                          "  (begin (state-set \"up\" 1) (print 1)))\n"))));
  ASSERT_TRUE(c.started());
  ASSERT_TRUE(c.until("1\n")) << c.got;
  c.interrupt();
  c.read_all();
  EXPECT_EQ(c.wait(), 130);
}

#if !defined(_WIN32)
TEST(AriHeadless, UnhandledSigtermExits143) {
  REQUIRE_ARI();
  TempDir dir;
  Child c(headless(dir.write("s.ari", doc("on_tick: (if (not (state-exists \"up\"))\n"
                                          "  (begin (state-set \"up\" 1) (print 1)))\n"))));
  ASSERT_TRUE(c.started());
  ASSERT_TRUE(c.until("1\n")) << c.got;
  ASSERT_EQ(::kill(c.pid, SIGTERM), 0);
  c.read_all();
  EXPECT_EQ(c.wait(), 143) << "143 exited, not killed";
}
#endif

// IO-Q5, whichever output it is and whoever says the last word there: a reader that stopped
// reading, and didn't leave, holds the exit for the 2 s and no longer. Nothing ari itself says at
// the end, how much was lost or which programs ran, waits for it either.
TEST(AriHeadless, AStuckReaderDoesNotHoldTheExit) {
  REQUIRE_ARI();
  TempDir dir;
  // A small line at a time first, each a write of its own, so that Windows' 4 KiB pipe is full to
  // its last byte once the write that waits is cancelled; then a flood, for the others' larger one.
  const auto floods = [&](const std::string &name, const std::string &to) {
    const auto send = [&](std::size_t n) {
      return "(msg-send \\\"" + to + "\\\" \\\"" + std::string(n - 1, 'x') + "\\n\\\")";
    };
    return dir.write(name + ".ari",
                     doc("on_tick: |\n"
                         "  (begin\n"
                         "    (if (not (state-exists \"n\"))\n"
                         "      (begin (state-set \"n\" 0)\n"
                         "             (spawn \"(begin (set i 0) (while (< i 80) (begin " +
                         send(64) + " (sleep 0.01) (set i (+ i 1)))) (state-set \\\"full\\\" 1) " +
                         "(while t " + send(1000) +
                         "))\")))\n"
                         "    (if (state-exists \"full\")\n"
                         "      (state-set \"n\" (+ 1 (int (state-get \"n\")))))\n"
                         "    (if (> (int (state-get \"n\")) 20) (quit 5)))\n"));
  };
  const struct {
    const char *name, *to;
    Child::Stderr where;
  } cases[] = {
      {"stderr alone", "stderr", Child::Stderr::unread},
      {"stdout, and stderr with it", "stdout", Child::Stderr::stdouts},
      {"stderr, and stdout with it", "stderr", Child::Stderr::stdouts},
      {"stdout alone", "stdout", Child::Stderr::unread},
  };
  int i = 0;
  for (const auto &c : cases) {
    SCOPED_TRACE(c.name);
    Child ari(headless(floods("f" + std::to_string(++i), c.to), {"--proc-allow-any"}), c.where);
    ASSERT_TRUE(ari.started());
    EXPECT_EQ(ari.wait(40), 5);
  }
}

// A line typed while it runs is answered then, not at the input's end.
TEST(AriHeadless, ALineIsAnsweredWhileTheInputStaysOpen) {
  REQUIRE_ARI();
  Child c(headless(fs::path(ARI_TESTS_DIR) / "stdio_cat.ari"));
  ASSERT_TRUE(c.started());
  const std::string line = "hello\n";
#if defined(_WIN32)
  DWORD n = 0;
  ASSERT_TRUE(WriteFile(c.to, line.data(), static_cast<DWORD>(line.size()), &n, nullptr));
#else
  ASSERT_EQ(::write(c.to, line.data(), line.size()), static_cast<ssize_t>(line.size()));
#endif
  EXPECT_TRUE(c.until(line)) << c.got;
}

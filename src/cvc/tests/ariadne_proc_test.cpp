/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// OS programs run to completion (docs/roadmap/ARIADNE_STDIO.md 5.10, IO-9a): the spawn helper
// (cvc::process::run) and the host's lines (cvc::process::ProcPolicy). They run proc_echo, built
// beside this test, instead of cat or sh, so they run the same on every platform.

#include <chrono>
#include <cstdio>
#include <cstring>
#include <cvc/core/proc_policy.h>
#include <cvc/core/process.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// After windows.h, which they need.
#include <shellapi.h>
#include <winioctl.h>
#else
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;
namespace pr = cvc::process;

namespace {

fs::path proc_echo() {
#if defined(_WIN32)
  return pr::self_path().parent_path() / "proc_echo.exe";
#else
  return pr::self_path().parent_path() / "proc_echo";
#endif
}

pr::RunRequest request(std::vector<std::string> args) {
  pr::RunRequest r;
  r.program = proc_echo();
  r.args = std::move(args);
  r.timeout = 60;
  return r;
}

std::vector<std::string> split_nul(const std::string &s) {
  std::vector<std::string> out;
  std::size_t at = 0;
  while (at < s.size()) {
    const std::size_t z = s.find('\0', at);
    if (z == std::string::npos)
      break;
    out.push_back(s.substr(at, z - at));
    at = z + 1;
  }
  return out;
}

// Arguments that quoting gets wrong when it is careless.
const std::vector<std::string> &tricky_args() {
  static const std::vector<std::string> args = {
      "plain",
      "",
      "two words",
      "tab\there",
      "\"quoted\"",
      "a\"b",
      "back\\slash",
      "trailing\\",
      "trailing two\\\\",
      "\\\"",
      "\\\\\"x",
      "ends with space ",
      " starts with space",
      "\"",
      "\"\"",
      "\\",
      "caf\xc3\xa9 \xe2\x9c\x93",
      "%PATH%",
      "a&b|c<d>e^f",
      "--opt=\"x y\"",
  };
  return args;
}

std::string path_list(const fs::path &dir) { return pr::path_utf8(dir); }

} // namespace

// ---- Windows command lines ----------------------------------------------------------------------

TEST(ProcCmdline, QuotedArgumentsSplitBackExactly) {
  const std::string line = pr::windows_command_line("C:\\Program Files\\x.exe", tricky_args());
  const std::vector<std::string> back = pr::split_windows_command_line(line);
  ASSERT_EQ(back.size(), tricky_args().size() + 1) << line;
  EXPECT_EQ(back[0], "C:\\Program Files\\x.exe");
  for (std::size_t i = 0; i < tricky_args().size(); ++i)
    EXPECT_EQ(back[i + 1], tricky_args()[i]) << "argument " << i << " in " << line;
}

TEST(ProcCmdline, OnlyWhatNeedsQuotesIsQuoted) {
  EXPECT_EQ(pr::quote_windows_arg("plain"), "plain");
  EXPECT_EQ(pr::quote_windows_arg("back\\slash"), "back\\slash");
  EXPECT_EQ(pr::quote_windows_arg(""), "\"\"");
  EXPECT_EQ(pr::quote_windows_arg("a b"), "\"a b\"");
  EXPECT_EQ(pr::quote_windows_arg("a\"b"), "\"a\\\"b\"");
  EXPECT_EQ(pr::quote_windows_arg("x y\\"), "\"x y\\\\\"");
}

TEST(ProcCmdline, ANulOrAQuoteInThePathIsRefused) {
  EXPECT_THROW(pr::windows_command_line("C:\\a\"b.exe", {}), std::invalid_argument);
  EXPECT_THROW(pr::windows_command_line("C:\\a.exe", {std::string("a\0b", 3)}),
               std::invalid_argument);
}

namespace {
// Raw lines, and how Windows splits them.
const std::vector<std::pair<std::string, std::vector<std::string>>> &raw_lines() {
  static const std::vector<std::pair<std::string, std::vector<std::string>>> lines = {
      {R"("C:\a b\x.exe" one "two three")", {R"(C:\a b\x.exe)", "one", "two three"}},
      {R"(prog "a""b" c)", {"prog", R"(a"b c)"}},
      {R"(prog """x""")", {"prog", R"("x")"}},
      {R"("a"b c)", {"a", "b", "c"}},
      {R"(prog a\\\"b c\\d)", {"prog", R"(a\"b)", R"(c\\d)"}},
      {R"(prog "unterminated arg)", {"prog", "unterminated arg"}},
      {"prog  \t", {"prog"}},
      {R"(prog "")", {"prog", ""}},
      {R"(a"b c" d)", {R"(a"b)", "c d"}},
      // A control character ends an unquoted argv[0], and is dropped; in the arguments it is text.
      {"plain\x01two words\x01\x01tab\there", {"plain", "two", "words\x01\x01tab", "here"}},
      {"a\001\001b", {"a", "\001b"}}, // octal: "\x01b" would be one byte
      {"a b\nc", {"a", "b\nc"}},
      {"\"x\"\x01y z", {"x", "\x01y", "z"}},
  };
  return lines;
}

#if defined(_WIN32)
std::vector<std::string> windows_split(const std::string &line) {
  const int n =
      MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), w.data(), n);
  int argc = 0;
  LPWSTR *argv = CommandLineToArgvW(w.c_str(), &argc);
  std::vector<std::string> out;
  for (int i = 0; argv && i < argc; ++i) {
    const std::wstring a = argv[i];
    const int m = WideCharToMultiByte(CP_UTF8, 0, a.data(), static_cast<int>(a.size()), nullptr, 0,
                                      nullptr, nullptr);
    std::string u(static_cast<std::size_t>(m), '\0');
    WideCharToMultiByte(CP_UTF8, 0, a.data(), static_cast<int>(a.size()), u.data(), m, nullptr,
                        nullptr);
    out.push_back(u);
  }
  if (argv)
    LocalFree(argv);
  return out;
}
#endif
} // namespace

TEST(ProcCmdline, ARawLineSplitsAsWindowsSplitsIt) {
  for (const auto &[line, want] : raw_lines()) {
    EXPECT_EQ(pr::split_windows_command_line(line), want) << line;
#if defined(_WIN32)
    EXPECT_EQ(windows_split(line), want) << line << " (CommandLineToArgvW)";
#endif
  }
}

// A host's own command line as the C runtime splits it for main(): a partly quoted argv[0], and
// '""' inside quotes, as cmd and batch files write them, read differently from
// CommandLineToArgvW. Each line here was checked against a UCRT program's argv on Windows.
TEST(ProcCmdline, AHostsLineSplitsAsTheCRuntimeSplitsIt) {
  using V = std::vector<std::string>;
  const std::string partly = "\"C:\\Users\\me\"\\bin\\ari.exe run --proc-allow \"x\" doc.ari";
  EXPECT_EQ(pr::split_crt_command_line(partly),
            (V{"C:\\Users\\me\\bin\\ari.exe", "run", "--proc-allow", "x", "doc.ari"}));
  EXPECT_EQ(pr::split_windows_command_line(partly).size(), 6u); // '\\bin\\ari.exe' on its own
  const std::string doubled = "ari --set \"msg=say \"\"hi there\"\"\" doc.ari";
  EXPECT_EQ(pr::split_crt_command_line(doubled),
            (V{"ari", "--set", "msg=say \"hi there\"", "doc.ari"}));
  EXPECT_EQ(pr::split_windows_command_line(doubled).size(), 5u);
  EXPECT_EQ(pr::split_crt_command_line("ari --proc-env \"MSG=say \"\"hi there\"\"\""),
            (V{"ari", "--proc-env", "MSG=say \"hi there\""}));
  EXPECT_EQ(pr::split_crt_command_line("\"C:\\Program Files\\x.exe\" status"),
            (V{"C:\\Program Files\\x.exe", "status"}));
  EXPECT_EQ(pr::split_crt_command_line("x \"a b\\\\\" c"), (V{"x", "a b\\", "c"}));
  EXPECT_EQ(pr::split_crt_command_line("x a\\\\\\\"b c\\\\d"), (V{"x", "a\\\"b", "c\\\\d"}));
  EXPECT_EQ(pr::split_crt_command_line("x \"\" y a\"b c\"d"), (V{"x", "", "y", "ab cd"}));
  EXPECT_EQ(pr::split_crt_command_line("x\t y  "), (V{"x", "y"}));
  EXPECT_EQ(pr::split_crt_command_line(""), V{""});
}

#if defined(_WIN32)
// The same command lines through Windows' own parser.
TEST(ProcCmdline, CommandLineToArgvWAgrees) {
  const std::string line = pr::windows_command_line("C:\\Program Files\\x.exe", tricky_args());
  const int n =
      MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, line.data(), static_cast<int>(line.size()), w.data(), n);
  int argc = 0;
  LPWSTR *argv = CommandLineToArgvW(w.c_str(), &argc);
  ASSERT_NE(argv, nullptr);
  ASSERT_EQ(static_cast<std::size_t>(argc), tricky_args().size() + 1);
  for (int i = 1; i < argc; ++i) {
    const std::wstring a = argv[i];
    const int m = WideCharToMultiByte(CP_UTF8, 0, a.data(), static_cast<int>(a.size()), nullptr, 0,
                                      nullptr, nullptr);
    std::string u(static_cast<std::size_t>(m), '\0');
    WideCharToMultiByte(CP_UTF8, 0, a.data(), static_cast<int>(a.size()), u.data(), m, nullptr,
                        nullptr);
    EXPECT_EQ(u, tricky_args()[static_cast<std::size_t>(i - 1)]) << "argument " << i;
  }
  LocalFree(argv);
}
#endif

TEST(ProcCmdline, BatchFilesAreKnownWhateverTheirCase) {
  EXPECT_TRUE(pr::is_windows_batch_file("C:\\x\\run.bat"));
  EXPECT_TRUE(pr::is_windows_batch_file("C:\\x\\RUN.CMD"));
  EXPECT_TRUE(pr::is_windows_batch_file("C:\\x\\run.bat. . "));
  EXPECT_FALSE(pr::is_windows_batch_file("C:\\x\\run.exe"));
  EXPECT_FALSE(pr::is_windows_batch_file("C:\\x\\batch"));
}

// ---- running a program --------------------------------------------------------------------------

TEST(ProcRun, ItsStdinComesBackOnStdoutAndItReadsTheEnd) {
  ASSERT_TRUE(fs::exists(proc_echo())) << proc_echo();
  pr::RunRequest req = request({"echo"});
  req.input = "hello\nworld\n";
  long long seen = 0;
  const pr::RunResult r = pr::run(req, {}, [&seen](long long pid) { seen = pid; });
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.out, "hello\nworld\n");
  EXPECT_EQ(r.err, "");
  EXPECT_EQ(r.code, 0);
  EXPECT_EQ(r.signal, "");
  EXPECT_FALSE(r.timed_out);
  EXPECT_GT(r.pid, 0);
  EXPECT_EQ(seen, r.pid);
}

TEST(ProcRun, AnEmptyStdinIsAnEndAtOnce) {
  const pr::RunResult r = pr::run(request({"count"}));
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.out, "0\n");
}

TEST(ProcRun, ItsExitCodeAndStderrAreItsOwn) {
  const pr::RunResult r = pr::run(request({"err", "10", "out", "5", "exit", "3"}));
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.code, 3);
  EXPECT_EQ(r.out, std::string(5, 'x'));
  EXPECT_EQ(r.err, std::string(10, 'x'));
}

TEST(ProcRun, EachArgumentArrivesAsGiven) {
  std::vector<std::string> args = {"argv"};
  args.insert(args.end(), tricky_args().begin(), tricky_args().end());
  const pr::RunResult r = pr::run(request(args));
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(split_nul(r.out), tricky_args());
}

TEST(ProcRun, OutputPastTheCapIsDrainedAndCut) {
  pr::RunRequest req = request({"out", "3000000", "err", "70000", "print", "done"});
  req.max_output = 1u << 20;
  const pr::RunResult r = pr::run(req);
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.code, 0); // it never blocked on a full pipe
  EXPECT_EQ(r.out.size(), 1u << 20);
  EXPECT_TRUE(r.out_truncated);
  EXPECT_EQ(r.err.size(), 70000u);
  EXPECT_FALSE(r.err_truncated);
}

TEST(ProcRun, ALargeStdinIsWrittenWhileItReads) {
  pr::RunRequest req = request({"count"});
  req.input.assign(3u << 20, 'y');
  const pr::RunResult r = pr::run(req);
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.out, std::to_string(3u << 20) + "\n");
}

TEST(ProcRun, AStdinItNeverReadsDoesNotHang) {
  pr::RunRequest req = request({"close-stdin", "print", "ok"});
  req.input.assign(4u << 20, 'y');
  req.timeout = 20;
  const pr::RunResult r = pr::run(req);
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.out, "ok\n");
  EXPECT_EQ(r.code, 0);
  EXPECT_FALSE(r.timed_out);
}

// The timeouts below leave a slow start room (a sanitizer build on a busy runner): the program
// must print, or set its handler, before its timeout. Each bound on how long a run took stays
// well under the 30 s the program would sleep.
TEST(ProcRun, ItsTimeoutStopsIt) {
  pr::RunRequest req = request({"print", "started", "sleep", "30000"});
  req.timeout = 3;
  const pr::RunResult r = pr::run(req);
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_TRUE(r.timed_out);
  EXPECT_FALSE(r.stopped);
  EXPECT_EQ(r.code, -1);
#if defined(_WIN32)
  EXPECT_EQ(r.signal, "SIGKILL");
#else
  EXPECT_EQ(r.signal, "SIGTERM");
#endif
  EXPECT_EQ(r.out, "started\n");
  EXPECT_LT(r.ms, 20000);
}

#if !defined(_WIN32)
TEST(ProcRun, OneThatIgnoresSigtermGetsSigkillAfterTheGrace) {
  pr::RunRequest req = request({"ignore-term", "sleep", "30000"});
  req.timeout = 2;
  req.kill_grace = 0.3;
  const pr::RunResult r = pr::run(req);
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_TRUE(r.timed_out);
  EXPECT_EQ(r.signal, "SIGKILL");
  EXPECT_LT(r.ms, 20000);
}

TEST(ProcRun, ASignalThatEndsItIsNamed) {
  const pr::RunResult r = pr::run(request({"crash"}));
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.code, -1);
  EXPECT_EQ(r.signal, "SIGABRT");
}

TEST(ProcRun, ItInheritsNoDescriptorButItsThree) {
  // A descriptor of ours, not close-on-exec, which it must not see.
  std::FILE *f = std::tmpfile();
  ASSERT_NE(f, nullptr);
#if !defined(_WIN32)
  // Above 3, which the child makes its report pipe before it closes anything, so only the
  // closing keeps this one from the program.
  const int held = fcntl(fileno(f), F_DUPFD, 64); // inheritable, as F_DUPFD leaves it
  ASSERT_GE(held, 64);
#endif
  const pr::RunResult r = pr::run(request({"fds"}));
#if defined(__linux__)
  // As where close_range fails (a kernel before 5.9, a seccomp filter): the child closes what
  // /proc/self/fd lists, and exits without running the program if it can't.
  pr::RunRequest by_listing = request({"fds"});
  by_listing.close_by_listing = true;
  const pr::RunResult listed = pr::run(by_listing);
#endif
#if !defined(_WIN32)
  ::close(held);
#endif
  std::fclose(f);
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.out, "0\n");
#if defined(__linux__)
  EXPECT_TRUE(listed.started) << listed.error;
  EXPECT_EQ(listed.out, "0\n") << "by /proc/self/fd, code " << listed.code;
#endif
}

// One of ours high up (past 65536 where the limit can be raised that far) is closed too: the child
// closes to the limit, not to a fixed number (S12).
TEST(ProcRun, AHighDescriptorIsClosedToo) {
#if defined(__APPLE__)
  GTEST_SKIP() << "macOS closes by a loop that stops at 65536 (ARIADNE_STDIO.md 6.5.1)";
#else
  rlimit old{};
  ASSERT_EQ(getrlimit(RLIMIT_NOFILE, &old), 0);
  rlimit raised = old;
  const rlim_t want = 65541;
  if (old.rlim_max != RLIM_INFINITY && old.rlim_max < want)
    raised.rlim_cur = old.rlim_max;
  else if (old.rlim_cur < want)
    raised.rlim_cur = want;
  if (raised.rlim_cur != old.rlim_cur && setrlimit(RLIMIT_NOFILE, &raised) != 0)
    raised = old;
  if (raised.rlim_cur != RLIM_INFINITY && raised.rlim_cur < want) {
    setrlimit(RLIMIT_NOFILE, &old);
    GTEST_SKIP() << "the descriptor limit can't be raised past 65536 here";
  }
  const int high = static_cast<int>(want - 1);
  std::FILE *f = std::tmpfile();
  ASSERT_NE(f, nullptr);
  ASSERT_EQ(dup2(fileno(f), high), high); // not close-on-exec
  const pr::RunResult r = pr::run(request({"fds"}));
#if defined(__linux__)
  // Where close_range fails (a kernel before 5.9, a seccomp filter), the child closes what
  // /proc/self/fd lists: that closes it too, and in a time that does not grow with the limit.
  pr::RunRequest by_listing = request({"fds"});
  by_listing.close_by_listing = true;
  const pr::RunResult listed = pr::run(by_listing);
#endif
  ::close(high);
  std::fclose(f);
  setrlimit(RLIMIT_NOFILE, &old);
#if defined(__linux__)
  EXPECT_TRUE(listed.started) << listed.error;
  EXPECT_EQ(listed.out, "0\n") << "fd " << high << ", by /proc/self/fd";
#endif
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.out, "0\n") << "fd " << high;
#endif
}

// A host that ignores SIGCHLD has its children reaped by the kernel: the exit status is gone, and
// a run says so instead of reading a clean 0.
TEST(ProcRun, ALostExitStatusIsNotAnExitOfZero) {
  struct sigaction ign = {};
  struct sigaction old = {};
  ign.sa_handler = SIG_IGN;
  sigemptyset(&ign.sa_mask);
  ASSERT_EQ(sigaction(SIGCHLD, &ign, &old), 0);
  const pr::RunResult r = pr::run(request({"exit", "3"}));
  sigaction(SIGCHLD, &old, nullptr);
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.code, -1);
  EXPECT_NE(r.error.find("exit status was lost"), std::string::npos) << r.error;
}
#endif

#if defined(_WIN32)
// A program under a folder whose name is not ASCII (nor in the ANSI code page) runs, and gets its
// own path as argv[0] in UTF-8; spawn_detached starts it too.
TEST(ProcRun, AProgramUnderANonAsciiFolderRunsWithItsOwnName) {
  const fs::path dir = fs::temp_directory_path() /
                       pr::utf8_path("cvc proc \xc3\xa9\xe2\x9c\x93 \xe6\x97\xa5\xe6\x9c\xac");
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir);
  const fs::path copy = dir / "proc_echo.exe";
  fs::copy_file(proc_echo(), copy, fs::copy_options::overwrite_existing);
  pr::RunRequest req = request({"arg0", "print", "caf\xc3\xa9"});
  req.program = copy;
  const pr::RunResult r = pr::run(req);
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.out, pr::path_utf8(copy) + "\ncaf\xc3\xa9\n");
  EXPECT_TRUE(pr::spawn_detached({pr::path_utf8(copy), "exit", "0"}));
  std::this_thread::sleep_for(std::chrono::milliseconds(500)); // it ends; its file can go
  fs::remove_all(dir, ec);
}

// A program with a C main() gets its arguments in the ANSI code page, by best-fit conversion: a
// character best_fit_ascii names reaches it as ASCII punctuation (U+FF0E U+FF0E U+FF0F as "../"
// in code page 1252), which is why a policy refuses it. One it does not name arrives as a letter,
// a digit, '?' or itself.
TEST(ProcRun, ANarrowProgramGetsBestFitCharacters) {
  const std::string fullwidth =
      "\xef\xbc\x8e\xef\xbc\x8e\xef\xbc\x8fsecret"; // U+FF0E U+FF0E U+FF0F
  const std::string text = "caf\xc3\xa9";
  const pr::RunResult r = pr::run(request({"argv-narrow", fullwidth, text}));
  ASSERT_TRUE(r.started) << r.error;
  const std::size_t nul = r.out.find('\0');
  ASSERT_NE(nul, std::string::npos) << r.out;
  const std::string got = r.out.substr(0, nul);
  const auto fit = [](std::string_view a) { return static_cast<unsigned>(pr::best_fit_ascii(a)); };
  if (fit(fullwidth) != 0) {
    EXPECT_EQ(fit(fullwidth), 0xFF0Eu);
    EXPECT_EQ(got, "../secret"); // what the check named is what the program read
    EXPECT_EQ(fit("\xef\xbc\x8d\xef\xbc\x8doutput=x"), 0xFF0Du); // U+FF0D: '-'
  } else {
    for (unsigned char c : got) // no best-fit: nothing of it is ASCII punctuation
      EXPECT_TRUE(c >= 0x80 || std::isalnum(c) || c == '?') << got;
  }
  EXPECT_EQ(fit("plain --text ./x"), 0u);
  EXPECT_EQ(fit("\xef\xbc\x91\xef\xbc\xa1"), 0u); // U+FF11 U+FF21: a digit and a letter
}

// Its environment is UTF-8 too: a value outside the ANSI code page arrives as given.
TEST(ProcRun, ANonAsciiEnvironmentValueArrivesAsGiven) {
  pr::RunRequest req = request({"env", "PROC_TEST_VAR"});
  req.env = {{"PROC_TEST_VAR", "caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac"}};
  const pr::RunResult r = pr::run(req);
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.out, "caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac\n");
}
#endif

TEST(ProcRun, StopEndsIt) {
  const auto t0 = std::chrono::steady_clock::now();
  const pr::RunResult r = pr::run(request({"sleep", "30000"}), [t0] {
    return std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(200);
  });
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_TRUE(r.stopped);
  EXPECT_FALSE(r.timed_out);
  EXPECT_LT(r.ms, 20000);
}

TEST(ProcRun, WhatItStartedEndsWithIt) {
  // The sleeper keeps its stdout and would sleep 20 s: the group's stop (POSIX) or the job's
  // (Windows) ends it with the program, and it is gone soon after the run returns.
  pr::RunRequest req = request({"spawn-sleeper", "20000", "print", "parent"});
  const pr::RunResult r = pr::run(req);
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.code, 0);
  EXPECT_EQ(r.out, "parent\n");
  const std::size_t at = r.err.find("sleeper ");
  ASSERT_NE(at, std::string::npos) << r.err;
  const long sleeper = std::stol(r.err.substr(at + 8));
  ASSERT_GT(sleeper, 0);
  bool gone = false;
  // Up to 10 s, still well short of its 20: it is killed at once, then reaped by its new parent.
  for (int i = 0; i < 500 && !gone; ++i) {
#if defined(_WIN32)
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(sleeper));
    gone = !h || WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
    if (h)
      CloseHandle(h);
#else
    gone = ::kill(static_cast<pid_t>(sleeper), 0) != 0 && errno == ESRCH;
#if defined(__linux__)
    if (!gone) { // killed but not yet reaped by whoever adopted it: a zombie has ended too
      std::ifstream stat("/proc/" + std::to_string(sleeper) + "/stat");
      std::string line;
      std::getline(stat, line);
      const std::size_t paren = line.rfind(')');
      gone = paren != std::string::npos && paren + 2 < line.size() && line[paren + 2] == 'Z';
    }
#endif
#endif
    if (!gone)
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  EXPECT_TRUE(gone) << "the sleeper " << sleeper << " outlived the run";
}

TEST(ProcRun, ItsEnvironmentIsOnlyWhatIsGiven) {
  pr::RunRequest req = request({"envall", "env", "PROC_TEST_VAR"});
  req.env = {{"PROC_TEST_VAR", "seen"}};
  const pr::RunResult r = pr::run(req);
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(r.out, "PROC_TEST_VAR\nseen\n");
}

TEST(ProcRun, ItRunsInTheFolderGiven) {
  const fs::path dir = fs::temp_directory_path() / "cvc_proc_test_cwd";
  fs::create_directories(dir);
  pr::RunRequest req = request({"cwd"});
  req.cwd = dir;
  const pr::RunResult r = pr::run(req);
  ASSERT_TRUE(r.started) << r.error;
  EXPECT_EQ(fs::canonical(pr::utf8_path(r.out.substr(0, r.out.find('\n')))), fs::canonical(dir));
  fs::remove_all(dir);
}

TEST(ProcRun, AProgramThatIsNotThereDoesNotStart) {
  pr::RunRequest req = request({});
  req.program = fs::temp_directory_path() / "no_such_program_cvc";
  const pr::RunResult r = pr::run(req);
  EXPECT_FALSE(r.started);
  EXPECT_FALSE(r.error.empty());
  req.program = "relative/prog";
  EXPECT_FALSE(pr::run(req).started);
}

#if defined(_WIN32)
TEST(ProcRun, ABatchFileIsRefused) {
  const fs::path bat = fs::temp_directory_path() / "cvc_proc_test.bat";
  std::ofstream(bat) << "@echo hi\r\n";
  pr::RunRequest req = request({"x"});
  req.program = bat;
  const pr::RunResult r = pr::run(req);
  EXPECT_FALSE(r.started);
  EXPECT_NE(r.error.find("batch"), std::string::npos) << r.error;
  fs::remove(bat);
}
#endif

// ---- finding a program ------------------------------------------------------------------------

TEST(ProcFind, ANameIsFoundOnThePathAndAPathAsItIs) {
  const fs::path dir = proc_echo().parent_path();
  EXPECT_EQ(fs::canonical(pr::find_program("proc_echo", path_list(dir))),
            fs::canonical(proc_echo()));
  EXPECT_EQ(fs::canonical(pr::find_program(pr::path_utf8(proc_echo()), "")),
            fs::canonical(proc_echo()));
  EXPECT_TRUE(pr::find_program("proc_echo", "").empty());
  EXPECT_TRUE(pr::find_program("no_such_program_cvc", path_list(dir)).empty());
  EXPECT_TRUE(pr::find_program("bin/proc_echo", path_list(dir)).empty()); // relative, with a folder
  EXPECT_TRUE(pr::find_program("proc_echo", "relative-dir").empty());     // a relative PATH entry
}

// ---- the matcher --------------------------------------------------------------------------------

namespace {
bool word_matches(const std::string &word, const std::string &arg) {
  pr::ArgPattern p;
  const std::string why = pr::ArgPattern::compile(word, p);
  EXPECT_EQ(why, "") << word;
  return why.empty() && p.matches(arg);
}
std::string word_error(const std::string &word) {
  pr::ArgPattern p;
  return pr::ArgPattern::compile(word, p);
}
} // namespace

TEST(ProcPattern, IntTakesDigitsAndASignOnlyAfterALiteral) {
  EXPECT_TRUE(word_matches("{int}", "42"));
  EXPECT_TRUE(word_matches("{int}", "123456789012345678"));
  EXPECT_FALSE(word_matches("{int}", "1234567890123456789")); // 19 digits
  EXPECT_FALSE(word_matches("{int}", "-5"));                  // an option, alone
  EXPECT_FALSE(word_matches("{int}", ""));
  EXPECT_FALSE(word_matches("{int}", "4a"));
  EXPECT_TRUE(word_matches("--level={int}", "--level=-3"));
  EXPECT_TRUE(word_matches("-n{int}", "-n5"));
  EXPECT_TRUE(word_matches("{int}x{int}", "640x480"));
  EXPECT_FALSE(word_matches("{int}x{int}", "640x"));
  EXPECT_FALSE(word_matches("{int}x{int}", "640x480x2"));
}

TEST(ProcPattern, WordTakesNamesNotOptionsOrSpaces) {
  EXPECT_TRUE(word_matches("{word}", "v1.2_rc-3"));
  EXPECT_FALSE(word_matches("{word}", "-rf"));
  EXPECT_FALSE(word_matches("{word}", "a b"));
  EXPECT_FALSE(word_matches("{word}", "a/b"));
  EXPECT_TRUE(word_matches("refs/heads/{word}", "refs/heads/main"));
}

TEST(ProcPattern, PathStaysRelativeAndUnder) {
  EXPECT_TRUE(word_matches("{path}", "a/b.txt"));
  EXPECT_TRUE(word_matches("{path}", "a\\b.txt"));
  EXPECT_TRUE(word_matches("{path}", "."));
  EXPECT_TRUE(word_matches("{path}", "dir/"));
  EXPECT_TRUE(word_matches("{path}", "...")); // a name, not a parent
  EXPECT_TRUE(word_matches("{path}", "a/..b"));
  EXPECT_FALSE(word_matches("{path}", ".."));
  EXPECT_FALSE(word_matches("{path}", "../x"));
  EXPECT_FALSE(word_matches("{path}", "a/../b"));
  EXPECT_FALSE(word_matches("{path}", "a\\..\\b"));
  EXPECT_FALSE(word_matches("{path}", "a/.."));
  EXPECT_FALSE(word_matches("{path}", ".. /x")); // Windows drops the space: '..'
  EXPECT_FALSE(word_matches("{path}", "a/. "));
  EXPECT_TRUE(word_matches("{path}", "a/x. y"));
  EXPECT_FALSE(word_matches("{path}", "/etc/passwd"));
  EXPECT_FALSE(word_matches("{path}", "\\\\server\\share"));
  EXPECT_FALSE(word_matches("{path}", "C:x"));
  EXPECT_FALSE(word_matches("{path}", "-rf"));
  EXPECT_TRUE(word_matches("--out={path}", "--out=build/x"));
  EXPECT_FALSE(word_matches("--out={path}", "--out=../x"));
}

TEST(ProcPattern, TextTakesAnyTextButControlsAndOptions) {
  EXPECT_TRUE(word_matches("{text}", "a commit message, with spaces"));
  EXPECT_TRUE(word_matches("{text}", "caf\xc3\xa9"));
  EXPECT_FALSE(word_matches("{text}", "-x"));
  EXPECT_FALSE(word_matches("{text}", "a\x1b]2;x\x07"));
  EXPECT_FALSE(word_matches("{text}", "line\nbreak"));
  EXPECT_FALSE(word_matches("{text}", "\xc2\x9b")); // C1 CSI
  EXPECT_FALSE(word_matches("{text}", "\xff"));     // not UTF-8
  EXPECT_TRUE(word_matches("--msg={text}", "--msg=hi"));
}

TEST(ProcPattern, LiteralsAreExact) {
  EXPECT_TRUE(word_matches("--short", "--short"));
  EXPECT_FALSE(word_matches("--short", "--shor"));
  EXPECT_FALSE(word_matches("--short", "--shortx"));
  EXPECT_TRUE(word_matches("{{x}}", "{x}"));
}

TEST(ProcPattern, ABadWordSaysWhy) {
  EXPECT_NE(word_error("{bogus}"), "");
  EXPECT_NE(word_error("{int"), "");
  EXPECT_NE(word_error("a}b"), "");
  EXPECT_NE(word_error("{int}{int}"), "");
  EXPECT_NE(word_error("{path}x"), "");
  EXPECT_NE(word_error("{int}{path}"), "");
  // Only literal text may come before a {path}: after a placeholder its offset would not be fixed,
  // and the check of where it leads (check_path_under) would read the wrong text.
  EXPECT_NE(word_error("--{word}={path}"), "");
  EXPECT_NE(word_error("{int}x{path}"), "");
  // Nor a folder: the host checks the argument from each place in that text, and a folder named
  // there (thumbs/ a link out) would be read past. An option or a prefix of the name is fine.
  EXPECT_NE(word_error("thumbs/{path}"), "");
  EXPECT_NE(word_error("--out=a\\{path}"), "");
  EXPECT_EQ(word_error("--out={path}"), "");
  EXPECT_EQ(word_error("out_{path}"), "");
  // On Windows nor ':': from each place in "png:", 'g:out.png' is a drive, and "v1:" names a
  // stream of v1, where a link v1 leads.
#if defined(_WIN32)
  EXPECT_NE(word_error("png:{path}"), "");
#else
  EXPECT_EQ(word_error("png:{path}"), "");
#endif
  EXPECT_NE(word_error(std::string(2000, 'a')), "");
  EXPECT_NE(word_error("a\tb"), "");
}

TEST(ProcPattern, ALongArgumentIsWalkedInLinearTime) {
  std::string word;
  for (int i = 0; i < 8; ++i)
    word += (i ? "x" : "") + std::string("{text}");
  pr::ArgPattern p;
  ASSERT_EQ(pr::ArgPattern::compile(word, p), "");
  const std::string arg(32 * 1024, 'x');
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_TRUE(p.matches(arg));
  EXPECT_FALSE(p.matches(arg + "\x01"));
  // Linear is milliseconds even under a sanitizer; a walk that backtracks, or is quadratic in
  // the length (8 x 32 Ki squared), takes far longer than 10 s.
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(10));
}

// ---- lines and policies -------------------------------------------------------------------------

TEST(ProcPolicy, ALineTakesItsArgumentsAndNoMore) {
  pr::ProcPolicy pol;
  const std::string path = path_list(proc_echo().parent_path());
  ASSERT_EQ(pol.allow("proc_echo log --oneline -n {int}", path), "");
  ASSERT_EQ(pol.allow("proc_echo print {text}...", path), "");
  ASSERT_EQ(pol.allow("proc_echo", path), "");
  EXPECT_NE(pol.match("proc_echo", {"log", "--oneline", "-n", "5"}), nullptr);
  EXPECT_EQ(pol.match("proc_echo", {"log", "--oneline", "-n", "-5"}), nullptr);
  EXPECT_EQ(pol.match("proc_echo", {"log", "--oneline", "-n", "5", "--all"}), nullptr);
  EXPECT_NE(pol.match("proc_echo", {"print"}), nullptr);
  EXPECT_NE(pol.match("proc_echo", {"print", "a", "b c"}), nullptr);
  EXPECT_EQ(pol.match("proc_echo", {"print", "a", "--exec"}), nullptr);
  EXPECT_NE(pol.match("proc_echo", {}), nullptr); // the bare name
  std::string why;
  EXPECT_EQ(pol.match("git", {"status"}, &why), nullptr);
  EXPECT_NE(why.find("not a program this host allows"), std::string::npos) << why;
  EXPECT_EQ(pol.match("proc_echo", {"rm", "-rf"}, &why), nullptr);
  EXPECT_NE(why.find("takes these arguments"), std::string::npos) << why;
  EXPECT_EQ(pol.unbounded(), 0u);
  EXPECT_EQ(fs::canonical(pol.lines()[0].path), fs::canonical(proc_echo()));
}

TEST(ProcPolicy, AStarTakesAnything) {
  pr::ProcPolicy pol;
  const std::string path = path_list(proc_echo().parent_path());
  ASSERT_EQ(pol.allow("proc_echo *", path), "");
  EXPECT_EQ(pol.unbounded(), 1u);
  EXPECT_NE(pol.match("proc_echo", {"-rf", "/", "\x1b"}), nullptr);
  EXPECT_NE(pol.allow("proc_echo * x", path), "");
  EXPECT_NE(pol.allow("proc_echo a *", path), "");
  EXPECT_NE(pol.allow("proc_echo {text}... x", path), "");
}

TEST(ProcPolicy, AProgramMustBeFound) {
  pr::ProcPolicy pol;
  const std::string path = path_list(proc_echo().parent_path());
  EXPECT_NE(pol.allow("no_such_program_cvc x", path).find("not found on PATH"), std::string::npos);
  EXPECT_NE(pol.allow("bin/proc_echo", path).find("absolute path"), std::string::npos);
  EXPECT_NE(pol.allow("{word}", path), "");
  EXPECT_NE(pol.allow("", path), "");
  EXPECT_EQ(pol.allow(pr::path_utf8(proc_echo()) + " x", path), "");
  EXPECT_TRUE(pol.lines().back().path.is_absolute());
}

TEST(ProcPolicy, AFileHoldsLinesEnvironmentAndLimits) {
  pr::ProcPolicy pol;
  const std::string path = path_list(proc_echo().parent_path());
  const std::string text = "# tools\n"
                           "allow proc_echo status --short\r\n"
                           "\n"
                           "env LANG\n"
                           "env TOOL_MODE=fast\n"
                           "max-live 4\n"
                           "timeout 10\n"
                           "max-output 64KiB\n"
                           "channel-capacity 1MiB\n"
                           "kill-grace 0.5\n"
                           "rate 30\n";
  ASSERT_EQ(pol.load_text(text, "tools.policy", path), "");
  ASSERT_EQ(pol.lines().size(), 1u);
  EXPECT_EQ(pol.lines()[0].text, "proc_echo status --short");
  EXPECT_EQ(pol.limit_lines().max_live, 4);
  EXPECT_EQ(pol.limit_lines().timeout, 10.0);
  EXPECT_EQ(pol.limit_lines().max_output, 64u * 1024);
  EXPECT_EQ(pol.limit_lines().channel_capacity, 1u << 20);
  EXPECT_EQ(pol.limit_lines().kill_grace, 0.5);
  EXPECT_EQ(pol.limit_lines().rate, 30);
  ASSERT_EQ(pol.env().size(), 2u);
  EXPECT_EQ(pol.env()[1].second, std::optional<std::string>("fast"));

  pr::ProcPolicy bad;
  const std::string err = bad.load_text("allow proc_echo x\nfrobnicate 3\n", "t.policy", path);
  EXPECT_NE(err.find("t.policy:2:"), std::string::npos) << err;
  EXPECT_TRUE(bad.lines().empty()); // nothing of a bad file is kept
  EXPECT_NE(bad.load_text("max-live 0\n", "t", path), "");
  EXPECT_NE(bad.load_text("max-output lots\n", "t", path), "");
  EXPECT_NE(bad.load_text("env 1BAD\n", "t", path), "");
}

TEST(ProcPolicy, SizesTakeTheirSuffixes) {
  std::uint64_t n = 0;
  EXPECT_TRUE(pr::parse_byte_size("512", n));
  EXPECT_EQ(n, 512u);
  EXPECT_TRUE(pr::parse_byte_size("64KiB", n));
  EXPECT_EQ(n, 65536u);
  EXPECT_TRUE(pr::parse_byte_size("1MiB", n));
  EXPECT_EQ(n, 1u << 20);
  EXPECT_FALSE(pr::parse_byte_size("1MB", n));
  EXPECT_FALSE(pr::parse_byte_size("", n));
  EXPECT_FALSE(pr::parse_byte_size("99999999999999999999", n));
}

TEST(ProcPolicy, ACallsShapeIsBoundedFirst) {
  EXPECT_EQ(pr::check_arg_shape({"a", "b"}), "");
  EXPECT_NE(pr::check_arg_shape(std::vector<std::string>(257, "a")), "");
  EXPECT_NE(pr::check_arg_shape({std::string(33 * 1024, 'a')}), "");
  EXPECT_NE(pr::check_arg_shape({std::string("a\0b", 3)}), "");
}

TEST(ProcPolicy, TheEnvironmentIsTheCleanListAndTheHostsNames) {
  pr::ProcPolicy pol;
  ASSERT_EQ(pol.add_env("TOOL_MODE=fast"), "");
  ASSERT_EQ(pol.add_env("FROM_HOST"), "");
  ASSERT_EQ(pol.add_env("MISSING"), "");
  // A value is UTF-8: one in another encoding (a narrow argv's on Windows) would arrive changed.
  pr::ProcPolicy other;
  EXPECT_NE(other.add_env("LATIN=caf\xe9"), "");
  EXPECT_EQ(other.add_env("TEXT=caf\xc3\xa9"), "");
  const auto host = [](const std::string &n) -> std::optional<std::string> {
    if (n == "PATH")
      return std::string("/bin");
    if (n == "FROM_HOST")
      return std::string("h");
    if (n == "SECRET_TOKEN")
      return std::string("nope");
    return std::nullopt;
  };
  const auto env = pol.environment(host);
  const std::vector<std::pair<std::string, std::string>> want = {
      {"PATH", "/bin"}, {"TOOL_MODE", "fast"}, {"FROM_HOST", "h"}};
  EXPECT_EQ(env, want);
  std::string why;
  const std::vector<std::string> only = {"TOOL_MODE"};
  EXPECT_EQ(pr::choose_env(env, &only, why),
            (std::vector<std::pair<std::string, std::string>>{{"TOOL_MODE", "fast"}}));
  EXPECT_EQ(why, "");
  const std::vector<std::string> secret = {"SECRET_TOKEN"};
  EXPECT_TRUE(pr::choose_env(env, &secret, why).empty());
  EXPECT_NE(why, "");
  EXPECT_EQ(pr::choose_env(env, nullptr, why), env);
}

#if defined(_WIN32)
namespace {
// A junction `link` to `target`, made with FSCTL_SET_REPARSE_POINT: mklink /J writes an empty
// substitute name for a target past MAX_PATH, so the junction leads nowhere.
bool long_junction(const fs::path &link, const fs::path &target) {
  const std::wstring at = L"\\\\?\\" + link.native();
  if (!CreateDirectoryW(at.c_str(), nullptr)) {
    ADD_FAILURE() << "could not make " << link.string() << ": " << GetLastError();
    return false;
  }
  const std::wstring sub = L"\\??\\" + target.native(), print = target.native();
  const auto sub_bytes = static_cast<WORD>(sub.size() * sizeof(wchar_t));
  const auto print_bytes = static_cast<WORD>(print.size() * sizeof(wchar_t));
  // REPARSE_DATA_BUFFER's mount point form (ntifs.h): tag, data length, reserved, then the
  // substitute name's offset and length, the print name's, and both names, each ending in L'\0'.
  const WORD data =
      static_cast<WORD>(4 * sizeof(WORD) + sub_bytes + print_bytes + 2 * sizeof(wchar_t));
  std::vector<char> buf(sizeof(DWORD) + 2 * sizeof(WORD) + data, 0);
  char *q = buf.data();
  const auto put = [&q](const void *v, std::size_t n) {
    std::memcpy(q, v, n);
    q += n;
  };
  const DWORD tag = IO_REPARSE_TAG_MOUNT_POINT;
  const auto print_at = static_cast<WORD>(sub_bytes + sizeof(wchar_t));
  const WORD head[] = {data, 0, 0, sub_bytes, print_at, print_bytes};
  put(&tag, sizeof tag);
  put(head, sizeof head);
  put(sub.c_str(), sub_bytes + sizeof(wchar_t));
  put(print.c_str(), print_bytes + sizeof(wchar_t));
  HANDLE h = CreateFileW(at.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  DWORD got = 0;
  const bool made = h != INVALID_HANDLE_VALUE &&
                    DeviceIoControl(h, FSCTL_SET_REPARSE_POINT, buf.data(),
                                    static_cast<DWORD>(buf.size()), nullptr, 0, &got, nullptr);
  const DWORD why = GetLastError();
  if (h != INVALID_HANDLE_VALUE)
    CloseHandle(h);
  if (!made) {
    RemoveDirectoryW(at.c_str());
    ADD_FAILURE() << "could not make the junction " << link.string() << ": " << why;
  }
  return made;
}
} // namespace
#endif

TEST(ProcPolicy, APathIsCheckedAgainOnceResolved) {
  const fs::path root = fs::temp_directory_path() / "cvc_proc_test_root";
#if defined(_WIN32)
  std::error_code gone;
  fs::remove_all(fs::path(L"\\\\?\\" + root.native()), gone); // a deep folder a run left
#endif
  fs::remove_all(root);
  fs::create_directories(root / "sub");
  EXPECT_EQ(pr::check_path_under(root, "sub/file.txt"), "");
  EXPECT_EQ(pr::check_path_under(root, "."), "");
  EXPECT_NE(pr::check_path_under(root, "../x"), "");
  EXPECT_NE(pr::check_path_under(root, pr::path_utf8(root / "sub")), "");
  EXPECT_EQ(pr::check_path_under(root, "new/dir/file"), ""); // not there yet: under the root
  // No '..' at all: after a link the system climbs from where it led, and Windows drops `x\..` as
  // text before it opens anything, so a check that follows links can't agree with both.
  EXPECT_NE(pr::check_path_under(root, "new/dir/../file"), "");
  EXPECT_NE(pr::check_path_under(root, "sub/../sub"), "");
  EXPECT_NE(pr::check_path_under(root, "new/../../x"), "");
  EXPECT_NE(pr::check_path_under(root, std::string("caf\xe9")), ""); // not UTF-8
  // Nor overlong, a surrogate, or past U+10FFFF.
  for (const char *bad : {"a\xc0\xaf", "\xe0\x80\xaf", "\xed\xa0\x80", "\xf4\x90\x80\x80"})
    EXPECT_NE(pr::check_path_under(root, bad), "") << "not UTF-8";
  // A root as a host joins it from a call's cwd, as written: '/', '.', doubled and trailing
  // separators. Windows reads these the same with and without '\\?\' only once rewritten.
  fs::create_directories(root / "sub" / "dir");
  for (const char *cwd : {"sub/dir", "./sub", "sub/.", "sub//dir", ".", "sub/"})
    EXPECT_EQ(pr::check_path_under(root / pr::utf8_path(cwd), "x.png"), "") << cwd;
#if defined(_WIN32)
  // Windows drops a trailing space from the last component only and a trailing dot from each one,
  // so such a name reads differently one component at a time and as a whole path.
  EXPECT_NE(pr::check_path_under(root, "x /y"), "");
  EXPECT_NE(pr::check_path_under(root, "x./y"), "");
  EXPECT_NE(pr::check_path_under(root, "x "), "");
  EXPECT_NE(pr::check_path_under(root, "..."), "");
  // Nor ':' in any component: a drive, or a stream ("x::$INDEX_ALLOCATION" opens x itself).
  EXPECT_NE(pr::check_path_under(root, "sub/a:b"), "");
  EXPECT_NE(pr::check_path_under(root, "./sub::$INDEX_ALLOCATION/file.txt"), "");
  // Nor a device: the program would open "COM3" as the serial port, not a file in the folder.
  for (const char *device :
       {"COM3", "sub/lpt1.png", "con", "CONIN$", "aux.c", "Nul", "prn .txt", "com\xc2\xb9"})
    EXPECT_NE(pr::check_path_under(root, device), "") << device;
  for (const char *name : {"com10", "console", "lpt", "commands/x", "auxiliary"})
    EXPECT_EQ(pr::check_path_under(root, name), "") << name;
  // Nor one a program with a C main() reads as a device: 'ＣＯＭ３' is 'COM3' in code page 1252
  // (in 932 it stays fullwidth, a name of its own).
  const std::string com3 = "\xef\xbc\xa3\xef\xbc\xaf\xef\xbc\xad\xef\xbc\x93";
  bool reads_as_com3 = false;
  for (const std::string &read : pr::narrow_readings(com3))
    reads_as_com3 = reads_as_com3 || read == "COM3";
  if (reads_as_com3)
    EXPECT_NE(pr::check_path_under(root, "sub/" + com3 + ".txt"), "");
  else
    EXPECT_EQ(pr::check_path_under(root, "sub/" + com3 + ".txt"), "");
  // A junction (no privilege needed, unlike a symbolic link) out of the folder is followed and
  // refused; one to a deeper folder inside is fine. (Its '..' cases are refused without it.)
  const fs::path outside = fs::temp_directory_path() / "cvc_proc_test_outside";
  fs::create_directories(outside);
  fs::create_directories(root / "deep" / "inner");
  fs::create_directories(root / "a");
  const auto junction = [](const fs::path &link, const fs::path &target) {
    const std::wstring cmd =
        L"cmd /c mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\" >NUL 2>&1";
    const bool made = _wsystem(cmd.c_str()) == 0;
    if (!made)
      ADD_FAILURE() << "mklink /J could not make " << link.string();
    return made;
  };
  if (junction(root / "out", outside)) {
    EXPECT_NE(pr::check_path_under(root, "out"), "");
    EXPECT_NE(pr::check_path_under(root, "out/escaped"), "");
    fs::remove(root / "out");
  }
  // One letter and a stream: a join would read "j:" as a drive and look nothing up, while the
  // system opens the junction and goes where it leads.
  if (junction(root / "j", outside)) {
    EXPECT_NE(pr::check_path_under(root, "./j::$INDEX_ALLOCATION"), "");
    EXPECT_NE(pr::check_path_under(root, "j::$INDEX_ALLOCATION/x"), "");
    fs::remove(root / "j");
  }
  if (junction(root / "a" / "j", outside)) {
    EXPECT_NE(pr::check_path_under(root, "./a::$INDEX_ALLOCATION/j"), "");
    EXPECT_NE(pr::check_path_under(root, "a/j"), "");
    fs::remove(root / "a" / "j");
  }
  if (junction(root / "j", root / "deep" / "inner")) {
    EXPECT_EQ(pr::check_path_under(root, "j/x"), "");
    EXPECT_NE(pr::check_path_under(root, "j/../../x"), "");
    EXPECT_NE(pr::check_path_under(root, "missing/../j"), "");
    fs::remove(root / "j");
  }
  // Past MAX_PATH: a junction s to a folder inside, so deep that a path under it is longer than
  // 260 characters, holds a junction j out. The program opens the short 's/j/x' through both;
  // the walk must look s/j up too, though joined to s's target it is past MAX_PATH.
  {
    const std::wstring lp = L"\\\\?\\";
    fs::path sunk = root / "d";
    for (char c = 'a'; c < 'g'; ++c)
      sunk /= std::string(48, c);
    std::error_code made;
    fs::create_directories(fs::path(lp + sunk.native()), made);
    ASSERT_FALSE(made) << made.message();
    ASSERT_GT(sunk.native().size(), 270u);
    if (long_junction(root / "s", sunk)) {
      EXPECT_EQ(pr::check_path_under(root, "s/x"), "");
      if (junction(root / "s" / "j", outside)) {
        EXPECT_NE(pr::check_path_under(root, "s/j"), "");
        EXPECT_NE(pr::check_path_under(root, "s/j/x"), "");
        fs::remove(root / "s" / "j");
      }
      fs::remove(root / "s");
    }
    fs::remove_all(fs::path(lp + (root / "d").native()), made);
  }
  fs::remove_all(outside);
#else
  std::error_code ec;
  fs::create_directory_symlink(fs::temp_directory_path(), root / "out", ec);
  if (!ec) {
    EXPECT_NE(pr::check_path_under(root, "out/escaped"), "");
  }
  // A link to something not there yet, outside: the program would write through it.
  fs::create_symlink(fs::temp_directory_path() / "cvc_proc_test_missing" / "evil", root / "thumb",
                     ec);
  if (!ec) {
    EXPECT_NE(pr::check_path_under(root, "thumb"), "");
    EXPECT_NE(pr::check_path_under(root, "sub/../thumb"), "");
  }
  // Nor inside: where it leads can't be checked until it is there.
  fs::create_symlink(root / "sub" / "missing", root / "later", ec);
  if (!ec)
    EXPECT_NE(pr::check_path_under(root, "later"), "");
  // A link inside to something inside is fine, and '..' after it is refused like any other.
  fs::create_directory_symlink(root / "sub", root / "alias", ec);
  if (!ec) {
    EXPECT_EQ(pr::check_path_under(root, "alias/file.txt"), "");
    EXPECT_NE(pr::check_path_under(root, "alias/../x"), "");
  }
#endif
  fs::remove_all(root);
}

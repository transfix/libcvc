/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// ari-sandbox — a sandboxed application's own process (docs/roadmap/ARIADNE_SHELL_SH17.md 4.2,
// SH17a). The Ariadne shell starts it (cvc/ariadne/sandbox_process.h) with its pipe:
//
//   ari-sandbox --fd 3 --slot N --app ID                  (POSIX: a socketpair end as fd 3)
//   ari-sandbox --in H --out H --slot N --app ID          (Windows: two inherited pipe handles)
//
// It warms up (the evaluator runs once, its pid drawn from its range, slot << 24), sends Hello
// with the protocol, the build id built into it and its capabilities, then answers ping with
// pong and ends at close, or when its pipe ends (the shell is gone: how it dies with the shell on
// macOS and the BSDs). Its stdout and stderr are the shell's log pipe. Nothing of a document runs
// here yet (SH17c), and it is not confined yet (SH17e).
//
// Built with CVC_SANDBOX_TEST_HOOKS (ari-sandbox-test), it also takes the tests' hooks:
//   --test-crash-at-start          crash before Hello
//   --test-build-id ID             send ID as its build id
//   --test-no-hello                never send Hello
//   --test-print N                 write N lines to stdout and to stderr before Hello
//   --test-start-delay MS          wait MS before anything else (a slow start)
//   {k: test.crash}                crash
//   {k: test.stop_reading}         stop reading its pipe (and answering)
//   {k: test.send, body: V}        send a frame whose body is V, whatever V is
//   {k: test.exit, code: N}        exit with N

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <cvc/ariadne/sandbox_build.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <iostream>
#include <locale>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace se = cvc::state_exec;
namespace ca = cvc::ariadne;

namespace {

struct Pipe {
#if defined(_WIN32)
  HANDLE in = nullptr, out = nullptr;
  long read(char *buf, std::size_t n) {
    DWORD got = 0;
    if (!ReadFile(in, buf, static_cast<DWORD>(n), &got, nullptr))
      return -1;
    return static_cast<long>(got);
  }
  bool write(const std::string &s) {
    std::size_t at = 0;
    while (at < s.size()) {
      DWORD put = 0;
      if (!WriteFile(out, s.data() + at, static_cast<DWORD>(s.size() - at), &put, nullptr))
        return false;
      at += put;
    }
    return true;
  }
  bool ok() const { return in && out; }
#else
  int fd = -1;
  long read(char *buf, std::size_t n) {
    for (;;) {
      const ssize_t got = ::read(fd, buf, n);
      if (got < 0 && errno == EINTR)
        continue;
      return static_cast<long>(got);
    }
  }
  bool write(const std::string &s) {
    std::size_t at = 0;
    while (at < s.size()) {
#if defined(MSG_NOSIGNAL)
      const ssize_t put = ::send(fd, s.data() + at, s.size() - at, MSG_NOSIGNAL);
#else
      const ssize_t put = ::send(fd, s.data() + at, s.size() - at, 0);
#endif
      if (put < 0) {
        if (errno == EINTR)
          continue;
        return false;
      }
      at += static_cast<std::size_t>(put);
    }
    return true;
  }
  bool ok() const { return fd >= 0; }
#endif
};

#if defined(CVC_SANDBOX_TEST_HOOKS)
[[noreturn]] void crash() {
  volatile int *p = nullptr;
  *p = 1;
  std::abort();
}
#endif

// What it loads and initialises before it is confined (4.2 step 3): the evaluator, run once with
// its pids from its range; the C locale; the time zone. Returns the pid the run drew.
long long warm_up(long long pid_base) {
  std::locale::global(std::locale::classic());
#if defined(_WIN32)
  _tzset();
#else
  tzset();
#endif
  se::async_scheduler sched;
  sched.set_pid_source(std::make_shared<std::atomic<int>>(static_cast<int>(pid_base)));
  const int pid = sched.execute(std::string("(+ 1 2)"));
  sched.sync_run();
  return pid;
}

void usage() {
  std::cerr << "ari-sandbox runs a sandboxed application for the Ariadne shell, which starts it "
               "(docs/roadmap/ARIADNE_SHELL_SH17.md). It is not run by hand.\n";
}

} // namespace

int main(int argc, char **argv) {
#if defined(_WIN32)
  // No dialog for a crash, an abort or a missing file: the shell sees the exit and says why.
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#else
  std::signal(SIGPIPE, SIG_IGN);
#endif
  Pipe pipe;
  long long slot = 0;
  std::string app;
  std::string build = CVC_SANDBOX_BUILD_ID;
  [[maybe_unused]] bool crash_at_start = false, no_hello = false;
  [[maybe_unused]] long print_lines = 0, start_delay_ms = 0;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const bool has = i + 1 < argc;
    try {
#if defined(_WIN32)
      if (a == "--in" && has)
        pipe.in = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(std::stoull(argv[++i])));
      else if (a == "--out" && has)
        pipe.out = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(std::stoull(argv[++i])));
#else
      if (a == "--fd" && has)
        pipe.fd = std::stoi(argv[++i]);
#endif
      else if (a == "--slot" && has)
        slot = std::stoll(argv[++i]);
      else if (a == "--app" && has)
        app = argv[++i];
#if defined(CVC_SANDBOX_TEST_HOOKS)
      else if (a == "--test-crash-at-start")
        crash_at_start = true;
      else if (a == "--test-build-id" && has)
        build = argv[++i];
      else if (a == "--test-no-hello")
        no_hello = true;
      else if (a == "--test-print" && has)
        print_lines = std::stol(argv[++i]);
      else if (a == "--test-start-delay" && has)
        start_delay_ms = std::stol(argv[++i]);
#endif
      else {
        usage();
        return 2;
      }
    } catch (const std::exception &) {
      usage();
      return 2;
    }
  }
  if (!pipe.ok() || slot < 1 || slot > ca::kSandboxSlotsMax) {
    usage();
    return 2;
  }
#if defined(_WIN32)
  // Its pipe's handles go to no process it might start.
  SetHandleInformation(pipe.in, HANDLE_FLAG_INHERIT, 0);
  SetHandleInformation(pipe.out, HANDLE_FLAG_INHERIT, 0);
#endif
  const long long pid_base = slot << ca::kSandboxPidShift;
#if defined(CVC_SANDBOX_TEST_HOOKS)
  if (start_delay_ms > 0) // a slow start: the shell sees it starting, however fast its frames go
    std::this_thread::sleep_for(std::chrono::milliseconds(start_delay_ms));
  for (long i = 0; i < print_lines; ++i) {
    std::printf("ari-sandbox-test stdout line %ld\n", i);
    std::fprintf(stderr, "ari-sandbox-test stderr line %ld\n", i);
  }
  std::fflush(stdout);
  std::fflush(stderr);
  if (crash_at_start)
    crash();
#endif
  const long long warm_pid = warm_up(pid_base);
#if defined(CVC_SANDBOX_TEST_HOOKS)
  if (no_hello)
    for (;;)
      std::this_thread::sleep_for(std::chrono::hours(1));
#endif
  std::vector<se::value_t> caps;
  for (const std::string &c : ca::sandbox_capabilities())
    caps.emplace_back(c);
#if defined(CVC_SANDBOX_TEST_HOOKS)
  caps.emplace_back("test");
#endif
  const se::value_t hello = se::make_dict({
      {"k", se::value_t("hello")},
      {"protocol", se::value_t(static_cast<std::int64_t>(ca::kSandboxProtocol))},
      {"build", se::value_t(build)},
      {"caps", se::make_list(std::move(caps))},
      {"app", se::value_t(app)},
      {"pid_base", se::value_t(static_cast<std::int64_t>(pid_base))},
      {"warm_pid", se::value_t(static_cast<std::int64_t>(warm_pid))},
  });
  if (!pipe.write(ca::encode_sandbox_frame(hello)))
    return 1;
  std::string buf;
  std::vector<char> tmp(64 * 1024);
  for (;;) {
    const long n = pipe.read(tmp.data(), tmp.size());
    if (n <= 0)
      return 0; // the shell is gone
    buf.append(tmp.data(), static_cast<std::size_t>(n));
    std::vector<se::value_t> msgs;
    try {
      ca::take_sandbox_frames(buf, msgs);
    } catch (const std::exception &e) {
      std::cerr << "ari-sandbox: " << e.what() << "\n";
      return 1;
    }
    for (const se::value_t &m : msgs) {
      const std::string k = ca::sandbox_kind(m);
      if (k == "ping") {
        const se::value_t pong =
            se::make_dict({{"k", se::value_t("pong")}, {"seq", ca::sandbox_field(m, "seq")}});
        if (!pipe.write(ca::encode_sandbox_frame(pong)))
          return 1;
      } else if (k == "close") {
        return 0;
      }
#if defined(CVC_SANDBOX_TEST_HOOKS)
      else if (k == "test.crash") {
        crash();
      } else if (k == "test.stop_reading") {
        for (;;)
          std::this_thread::sleep_for(std::chrono::hours(1));
      } else if (k == "test.send") { // a frame of its own making, whatever its body
        if (!pipe.write(
                ca::frame_sandbox_body(ca::encode_sandbox_body(ca::sandbox_field(m, "body")))))
          return 1;
      } else if (k == "test.exit") {
        const se::value_t code = ca::sandbox_field(m, "code");
        const auto *c = std::get_if<std::int64_t>(&code.v);
        std::exit(c ? static_cast<int>(*c) : 0);
      }
#endif
    }
  }
}

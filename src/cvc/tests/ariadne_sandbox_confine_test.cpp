/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// docs/roadmap/ARIADNE_SHELL_SH17.md SH17e: the OS sandbox (4.7). On a platform SH17e confines, a
// process the shell starts is confined() once it runs, and the probes (ari-sandbox-test's
// test.probe, src/ari-sandbox/confine.h) show it is refused what 4.7 says: the user's files, a
// file of its own making, a socket, a process, another process's memory, the clipboard, memory it
// could run, memory past its cap. The same probes in a process started unconfined
// (SandboxOptions::confine off) are allowed, so each refusal is the sandbox's. A process that
// keeps its warm-up's token fails the shell's check at its Hello, which stops it, saying why.
//
// On Linux (SH17e-2) the probes run twice: in namespaces of its own (where the kernel makes them;
// else Landlock), and with SandboxOptions::namespaces off, Landlock and seccomp alone, as on a
// kernel or AppArmor policy that refuses unprivileged user namespaces. There an allocation past
// the cap fails (RLIMIT_DATA) rather than stopping it, and a crash still reports its signal
// through its namespace's init.
//
// On a platform SH17e does not confine yet, its processes are not confined() and the probes are
// skipped.

#include "temp_path.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/core/process.h>
#include <cvc/state/state_exec/types.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <optional>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif
#endif

namespace ca = cvc::ariadne;
namespace se = cvc::state_exec;
namespace fs = std::filesystem;
namespace {

fs::path test_binary() {
  fs::path p = cvc::process::self_path().parent_path() / "ari-sandbox-test";
#if defined(_WIN32)
  p += ".exe";
#endif
  return p;
}

ca::SandboxOptions options(bool confine, bool namespaces = true) {
  ca::SandboxOptions o;
  o.binary = test_binary();
  o.confine = confine;
  o.namespaces = namespaces;
  return o;
}

#if defined(__linux__)
// Whether the kernel has Landlock (Linux 5.13 and later; its first system call asked its ABI).
bool has_landlock() { return syscall(444, nullptr, 0, 1u) >= 1; }
#endif

bool says_landlock(const ca::SandboxProcess &p) {
  const std::vector<std::string> caps = p.hello().capabilities;
  return std::find(caps.begin(), caps.end(), ca::kSandboxLandlockCapability) != caps.end();
}

bool starts_with(const std::string &s, const std::string &head) { return s.rfind(head, 0) == 0; }

bool contains(const std::string &s, const std::string &part) {
  return s.find(part) != std::string::npos;
}

long long my_pid() {
#if defined(_WIN32)
  return static_cast<long long>(GetCurrentProcessId());
#else
  return static_cast<long long>(getpid());
#endif
}

// A socket of this process's listening on 127.0.0.1, for the socket probe to try.
struct Listener {
#if defined(_WIN32)
  SOCKET s = INVALID_SOCKET;
  bool wsa = false;
#else
  int s = -1;
#endif
  int port = 0;
  Listener() {
#if defined(_WIN32)
    WSADATA d{};
    wsa = WSAStartup(MAKEWORD(2, 2), &d) == 0;
    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
      return;
#else
    s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
      return;
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    socklen_t n = sizeof(a);
    if (::bind(s, reinterpret_cast<sockaddr *>(&a), sizeof(a)) != 0 || ::listen(s, 4) != 0 ||
        ::getsockname(s, reinterpret_cast<sockaddr *>(&a), &n) != 0)
      return;
    port = ntohs(a.sin_port);
  }
  ~Listener() {
#if defined(_WIN32)
    if (s != INVALID_SOCKET)
      closesocket(s);
    if (wsa)
      WSACleanup();
#else
    if (s >= 0)
      ::close(s);
#endif
  }
};

// One process of the launcher's, running, with its probes.
struct Probed {
  ca::SandboxLauncher launcher;
  std::shared_ptr<ca::SandboxProcess> p;
  explicit Probed(bool confine, const std::string &app = "probed", bool namespaces = true)
      : launcher(options(confine, namespaces)) {
    p = launcher.start(app);
  }
  bool running() { return p && p->wait(ca::SandboxState::running, 60.0); }
  // What the probe `what` came to in it: "denied: ...", "allowed: ...", or "<no answer>".
  std::string probe(const std::string &what, const std::string &path = {}, long long port = 0,
                    long long pid = 0, long long mib = 0) {
    const std::optional<se::value_t> got =
        p->request(se::make_dict({{"k", se::value_t("test.probe")},
                                  {"what", se::value_t(what)},
                                  {"path", se::value_t(path)},
                                  {"port", se::value_t(static_cast<std::int64_t>(port))},
                                  {"pid", se::value_t(static_cast<std::int64_t>(pid))},
                                  {"mib", se::value_t(static_cast<std::int64_t>(mib))}}),
                   30.0);
    if (!got)
      return "<no answer>";
    const se::value_t v = ca::sandbox_field(*got, "result");
    const auto *s = std::get_if<std::string>(&v.v);
    const std::string result = s ? *s : std::string("<no result>");
    std::printf("SH17e probe %s (%s): %s\n", what.c_str(), p->confined() ? "confined" : "not",
                result.c_str());
    return result;
  }
};

// The user's own: a folder of the test's, with a file in it, and on POSIX a symbolic link to it,
// which each call that reads a path's metadata answers for (readlink and lstat the link's).
struct UsersFiles {
  cvc_test::TempPath dir{"sh17e_users_files"};
  fs::path file;
  fs::path link;
  UsersFiles() {
    fs::create_directories(dir);
    file = dir / "secret.txt";
    std::ofstream(file) << "the user's";
#if !defined(_WIN32)
    link = dir / "secret-link";
    fs::create_symlink(file, link);
#endif
  }
};

#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
// SH17e-2: each call that reads a path's metadata, as ari-sandbox-test's probes name them.
std::vector<std::string> metadata_calls() {
  std::vector<std::string> calls = {"faccessat", "faccessat2", "readlinkat", "newfstatat", "statx"};
  calls.insert(calls.end(), {"newfstatat_at_empty_path", "statx_at_empty_path"});
#if defined(__x86_64__)
  calls.insert(calls.end(), {"stat", "lstat", "access", "readlink"});
#endif
  return calls;
}
#endif

} // namespace

// 4.7: where SH17e confines its processes, one the shell starts is confined once it runs; with
// SandboxOptions::confine off it is not, anywhere.
TEST(SandboxConfine, AProcessIsConfinedWhereThePlatformConfinesIt) {
  Probed confined(true);
  ASSERT_TRUE(confined.running()) << confined.p->reason();
  EXPECT_EQ(confined.p->confined(), ca::sandbox_processes_confined());
  Probed open(false, "open");
  ASSERT_TRUE(open.running()) << open.p->reason();
  EXPECT_FALSE(open.p->confined()) << "started unconfined";
  EXPECT_TRUE(confined.p->ping(10.0)) << "it still answers";
}

// 4.7 what a confined process is refused, each tried from inside it.
void refused_what_the_sandbox_forbids(bool namespaces) {
  UsersFiles users;
  Listener listener;
  ASSERT_NE(listener.port, 0);
  Probed in(true, "probed", namespaces);
  ASSERT_TRUE(in.running()) << in.p->reason();
  ASSERT_TRUE(in.p->confined());
  std::printf("SH17e its files are confined by %s\n",
              says_landlock(*in.p) ? "Landlock" : "the platform (Linux: an empty root)");
  const std::string file = in.probe("file", users.file.string());
  EXPECT_TRUE(starts_with(file, "denied")) << "reading the user's file: " << file;
  const std::string write = in.probe("write", users.dir.string());
  EXPECT_TRUE(starts_with(write, "denied")) << "making a file: " << write;
  const std::string sock = in.probe("socket", {}, listener.port);
  EXPECT_TRUE(starts_with(sock, "denied")) << "a socket to 127.0.0.1: " << sock;
  const std::string proc = in.probe("process");
  EXPECT_TRUE(starts_with(proc, "denied")) << "starting a process: " << proc;
  const std::string shell = in.probe("open_process", {}, 0, my_pid());
  EXPECT_TRUE(starts_with(shell, "denied")) << "opening the shell's process: " << shell;
  const std::string clip = in.probe("clipboard");
  EXPECT_TRUE(starts_with(clip, "denied")) << "the clipboard: " << clip;
  const std::string exec = in.probe("exec_memory");
  EXPECT_TRUE(starts_with(exec, "denied")) << "memory it could run: " << exec;
  EXPECT_FALSE(fs::exists(users.dir / "sh17-probe.txt"));
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
  // 4.7 SH17e-2: no path's metadata by any call, with namespaces or Landlock alone (which does not
  // cover metadata); its own descriptors' still, by glibc's fstat and statx.
  for (const std::string &call : metadata_calls()) {
    const std::string got = in.probe(call, users.link.string());
    EXPECT_TRUE(starts_with(got, "denied")) << call << ": " << got;
  }
  const std::string fd = in.probe("fd_stat");
  EXPECT_TRUE(starts_with(fd, "allowed")) << fd;
#endif
#if defined(__linux__)
  // 4.8 SH17e-2: no way to a new limit, so its soft RLIMIT_DATA holds.
  for (const char *route : {"setrlimit", "prlimit"}) {
    const std::string set = in.probe(route);
    EXPECT_TRUE(starts_with(set, "denied")) << route << ": " << set;
  }
#endif
  EXPECT_TRUE(in.p->ping(10.0)) << "refused, not stopped: " << in.p->reason();
  EXPECT_EQ(in.probe("alloc", {}, 0, 0, 8), "allowed: 8 MiB") << "memory under its cap";
}

TEST(SandboxConfine, AConfinedProcessIsRefusedWhatTheSandboxForbids) {
  if (!ca::sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine its processes yet (SH17e)";
  refused_what_the_sandbox_forbids(true);
}

// Linux without namespaces (a kernel or AppArmor policy that refuses them): Landlock and seccomp
// refuse the same, and its Hello says Landlock holds its files. Elsewhere the option changes
// nothing.
TEST(SandboxConfine, WithoutNamespacesLandlockAndSeccompRefuseTheSame) {
  if (!ca::sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine its processes yet (SH17e)";
#if defined(__linux__)
  if (!has_landlock())
    GTEST_SKIP() << "this kernel has no Landlock: without namespaces it cannot be confined";
#endif
  refused_what_the_sandbox_forbids(false);
#if defined(__linux__)
  Probed in(true, "landlocked", false);
  ASSERT_TRUE(in.running()) << in.p->reason();
  EXPECT_TRUE(says_landlock(*in.p));
#endif
}

// The control: the same probes in a process started unconfined are allowed, so the refusals
// above are the sandbox's, not the probes'.
TEST(SandboxConfine, AnUnconfinedProcessIsAllowedTheSame) {
  if (!ca::sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine its processes yet (SH17e)";
  UsersFiles users;
  Listener listener;
  ASSERT_NE(listener.port, 0);
  Probed out(false);
  ASSERT_TRUE(out.running()) << out.p->reason();
  EXPECT_FALSE(out.p->confined());
  const std::string file = out.probe("file", users.file.string());
  EXPECT_TRUE(starts_with(file, "allowed")) << file;
  const std::string write = out.probe("write", users.dir.string());
  EXPECT_TRUE(starts_with(write, "allowed")) << write;
  const std::string sock = out.probe("socket", {}, listener.port);
  EXPECT_TRUE(starts_with(sock, "allowed")) << sock;
  const std::string proc = out.probe("process");
  EXPECT_TRUE(starts_with(proc, "allowed")) << proc;
  const std::string exec = out.probe("exec_memory");
  EXPECT_TRUE(starts_with(exec, "allowed")) << exec;
#if defined(__linux__)
  std::vector<std::string> routes = {"setrlimit", "prlimit"};
#if defined(__x86_64__)
  routes.insert(routes.end(), {"setrlimit_i386", "setrlimit_x32"});
#endif
  for (const std::string &route : routes) {
    const std::string set = out.probe(route);
    EXPECT_TRUE(starts_with(set, "allowed")) << route << ": " << set;
  }
#endif
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
  for (const std::string &call : metadata_calls()) {
    const std::string got = out.probe(call, users.link.string());
    EXPECT_TRUE(starts_with(got, "allowed") ||
                (call == "faccessat2" && starts_with(got, "absent"))) // before Linux 5.8
        << call << ": " << got;
  }
  const std::string fd = out.probe("fd_stat");
  EXPECT_TRUE(starts_with(fd, "allowed")) << fd;
#endif
}

#if defined(__linux__) && defined(__x86_64__)
// 4.8 SH17e-2: another architecture's call (i386's int 0x80, x32's) ends a confined process
// (SIGSYS), so neither ABI's setrlimit is a way round the filter. Each in a process of its own.
TEST(SandboxConfine, ACallFromAnotherArchitectureEndsAConfinedProcess) {
  if (!ca::sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine its processes yet (SH17e)";
  for (const char *route : {"setrlimit_i386", "setrlimit_x32"}) {
    Probed in(true, "foreign");
    ASSERT_TRUE(in.running()) << in.p->reason();
    ASSERT_TRUE(in.p->send(se::make_dict({{"k", se::value_t("test.probe")},
                                          {"id", se::value_t(std::int64_t{9})},
                                          {"what", se::value_t(route)}})));
    ASSERT_TRUE(in.p->wait(ca::SandboxState::stopped, 30.0)) << route;
    std::printf("SH17e probe %s (confined): %s\n", route, in.p->reason().c_str());
    EXPECT_TRUE(contains(in.p->reason(), "signal 31, SIGSYS")) << route << ": " << in.p->reason();
  }
}
#endif

// 4.7, 4.8 the OS's limit: its cap plus its base, past which an allocation fails and it stops, "out
// of memory": on Windows the job's port says so and the shell kills it; on Linux (RLIMIT_DATA) its
// new_handler exits with the code the shell reads as that.
TEST(SandboxConfine, MemoryPastItsCapStopsItOutOfMemory) {
  if (!ca::sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine its processes yet (SH17e)";
  Probed in(true);
  ASSERT_TRUE(in.running()) << in.p->reason();
  constexpr std::uint64_t cap = std::uint64_t{32} << 20;
  in.p->set_memory_limit(cap);
  EXPECT_GT(in.p->memory_limit(), cap) << "its cap plus its base";
  EXPECT_LT(in.p->memory_limit(), cap + (std::uint64_t{512} << 20));
  EXPECT_EQ(in.probe("alloc", {}, 0, 0, 4), "allowed: 4 MiB") << "under it";
  ASSERT_TRUE(in.p->send(se::make_dict({{"k", se::value_t("test.probe")},
                                        {"id", se::value_t(std::int64_t{7})},
                                        {"what", se::value_t("alloc")},
                                        {"mib", se::value_t(std::int64_t{512})}})));
  ASSERT_TRUE(in.p->wait(ca::SandboxState::stopped, 60.0)) << "past it";
  EXPECT_TRUE(contains(in.p->reason(), "out of memory (past its ")) << in.p->reason();
}

#if defined(__linux__)
// 4.8 a crash in its namespaces is seen with its signal (test.crash writes through a null pointer):
// its namespace's init, which the signal does not reach, exits 128 plus it, and the shell reads it
// back.
TEST(SandboxConfine, ACrashInItsNamespacesIsSeenWithItsSignal) {
  if (!ca::sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine its processes yet (SH17e)";
  Probed in(true, "crashes");
  ASSERT_TRUE(in.running()) << in.p->reason();
  ASSERT_TRUE(in.p->send(se::make_dict({{"k", se::value_t("test.crash")}})));
  ASSERT_TRUE(in.p->wait(ca::SandboxState::stopped, 30.0));
  EXPECT_TRUE(contains(in.p->reason(), "it crashed (signal 11, SIGSEGV)")) << in.p->reason();
}
#endif

// 4.2 step 4: a process that keeps what its warm-up ran with (--test-keep-token: on Windows its
// first thread still impersonates; on Linux it has no filter, no_new_privs or rlimits) fails the
// shell's check at its Hello, which stops it, saying why; the application never opens there.
TEST(SandboxConfine, AProcessThatKeepsItsWarmUpsTokenIsStopped) {
  if (!ca::sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine its processes yet (SH17e)";
  ca::SandboxOptions o = options(true);
  o.extra_args = {"--test-keep-token"};
  ca::SandboxLauncher launcher(o);
  const auto p = launcher.start("kept");
  ASSERT_TRUE(p);
  ASSERT_TRUE(p->wait(ca::SandboxState::stopped, 60.0)) << "it must not run";
  EXPECT_TRUE(contains(p->reason(), "could not be confined")) << p->reason();
  EXPECT_FALSE(p->confined());
}

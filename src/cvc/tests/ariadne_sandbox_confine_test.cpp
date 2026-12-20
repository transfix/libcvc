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
// SH17e-3: where the user's systemd delegates the launcher a scope, each confined process runs in a
// cgroup of its own there, whose memory.max is its limit; a host without one skips those checks,
// saying why.
//
// On macOS (SH17e-4) a confined process runs under its sandbox profile, which the same probes
// show, and the launcher's footprint watch holds its memory limit. Its death with the shell rests
// on its pipe's end of file, so each launcher records its children, and the next launcher to start
// kills what a shell that is gone left running.
//
// On a platform SH17e does not confine yet, its processes are not confined() and the probes are
// skipped.

#include "temp_path.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/core/process.h>
#include <cvc/state/state_exec/types.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <optional>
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
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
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
      : Probed(options(confine, namespaces), app) {}
  Probed(const ca::SandboxOptions &o, const std::string &app) : launcher(o) {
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

#if defined(__linux__)
// SH17e-3 the cgroup v2 directory `pid` is in, under /sys/fs/cgroup; empty for none.
std::string cgroup_of(long long pid) {
  std::ifstream in("/proc/" + std::to_string(pid) + "/cgroup");
  std::string line;
  while (std::getline(in, line))
    if (starts_with(line, "0::"))
      return "/sys/fs/cgroup" + line.substr(3);
  return {};
}

// The first line of one of a cgroup's files.
std::string cgroup_file(const std::string &cgroup, const char *name) {
  std::ifstream in(cgroup + "/" + name);
  std::string line;
  std::getline(in, line);
  return line;
}
#endif

#if defined(__APPLE__)
// SH17e-4 when a process started, in microseconds since 1970, as a launcher's record has it; 0 for
// none.
std::uint64_t started_at(long long pid) {
  proc_bsdinfo bi{};
  if (proc_pidinfo(static_cast<pid_t>(pid), PROC_PIDTBSDINFO, 0, &bi, sizeof(bi)) !=
      static_cast<int>(sizeof(bi)))
    return 0;
  return static_cast<std::uint64_t>(bi.pbi_start_tvsec) * 1000000u +
         static_cast<std::uint64_t>(bi.pbi_start_tvusec);
}

// The launchers' records in `dir`.
std::vector<fs::path> records_in(const fs::path &dir) {
  std::vector<fs::path> out;
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    if (it->path().extension() == ".pids")
      out.push_back(it->path());
  return out;
}

std::string read_all(const fs::path &file) {
  std::ifstream in(file);
  return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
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
              says_landlock(*in.p)
                  ? "Landlock"
                  : "the platform (Linux: an empty root; macOS: its sandbox profile)");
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
#if defined(__APPLE__)
  // 4.7 SH17e-4: macOS's sandbox does not govern memory to run (CI's macOS legs: MAP_JIT under
  // its profile; 5.7). The hardened runtime without the JIT entitlement does, with the signing
  // left for later; until then this is said, not checked.
  std::printf("SH17e memory it could run (macOS, not signed): %s\n", exec.c_str());
#else
  EXPECT_TRUE(starts_with(exec, "denied")) << "memory it could run: " << exec;
#endif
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

#if defined(__OpenBSD__) || defined(__FreeBSD__)
// 4.7 SH17e-5: on OpenBSD and FreeBSD ari-sandbox can confine itself (pledge("stdio") with an
// empty unveil; Capsicum's capability mode), but the launcher does not ask it to until a BSD CI
// job runs this, so the test asks (--confine among its arguments). The shell checks nothing there,
// so it is not confined(). Reading the user's file is refused (FreeBSD: ECAPMODE) or ends the
// process (OpenBSD: pledge kills it, SIGABRT); one the launcher starts as it would reads it.
TEST(SandboxConfine, OnOpenBsdAndFreeBsdItConfinesItselfUnchecked) {
  UsersFiles users;
  ca::SandboxOptions asked = options(true);
  asked.extra_args = {"--confine"};
  Probed in(asked, "probed");
  ASSERT_TRUE(in.running()) << in.p->reason();
  EXPECT_FALSE(in.p->confined()) << "untested there: the shell checks nothing";
#if defined(__FreeBSD__)
  const std::string file = in.probe("file", users.file.string());
  EXPECT_TRUE(starts_with(file, "denied")) << "reading the user's file: " << file;
  EXPECT_TRUE(in.p->ping(10.0)) << "refused, not stopped: " << in.p->reason();
#else
  ASSERT_TRUE(in.p->send(se::make_dict({{"k", se::value_t("test.probe")},
                                        {"id", se::value_t(std::int64_t{9})},
                                        {"what", se::value_t("file")},
                                        {"path", se::value_t(users.file.string())}})));
  ASSERT_TRUE(in.p->wait(ca::SandboxState::stopped, 30.0));
  std::printf("SH17e probe file (pledged): %s\n", in.p->reason().c_str());
  EXPECT_TRUE(contains(in.p->reason(), "SIGABRT")) << in.p->reason();
#endif
  // The launcher's own, SandboxOptions::confine on: not asked there, so it reads the file.
  Probed out(true, "open");
  ASSERT_TRUE(out.running()) << out.p->reason();
  const std::string read = out.probe("file", users.file.string());
  EXPECT_TRUE(starts_with(read, "allowed")) << read;
}
#endif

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
// new_handler exits with the code the shell reads as that; on macOS (SH17e-4) the launcher's
// footprint watch kills it (the probe holds what it allocated a second, as a program would).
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
#if defined(__linux__)
  // SH17e-3: in its cgroup the kernel killed it at memory.max, and memory.events said so.
  if (!in.p->cgroup().empty())
    EXPECT_TRUE(starts_with(in.p->reason(), "killed: out of memory (past its ")) << in.p->reason();
#elif defined(__APPLE__)
  // SH17e-4: the footprint watch read it past its limit, and the launcher killed it.
  EXPECT_TRUE(starts_with(in.p->reason(), "killed: out of memory (past its ")) << in.p->reason();
#endif
}

// 4.7 SH17e-3: where the user's systemd delegates its launcher a scope, a confined process runs in
// a cgroup of its own there, without swap, its threads and its CPU capped, and the shell outside
// the scope. Its memory limit is that cgroup's memory.max, raised at run time, and the cgroup goes
// with it. A host whose user has no systemd makes no scope: the test says why and skips.
TEST(SandboxConfine, ItRunsInACgroupOfItsOwn) {
#if !defined(__linux__)
  GTEST_SKIP() << "the delegated cgroup is Linux's (SH17e-3)";
#else
  if (!ca::sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine its processes yet (SH17e)";
  Probed in(true);
  ASSERT_TRUE(in.running()) << in.p->reason();
  std::string why;
  const std::string cg = in.p->cgroup(&why);
  if (cg.empty())
    GTEST_SKIP() << "no delegated cgroup on this host: " << why;
  EXPECT_TRUE(why.empty()) << why;
  EXPECT_EQ(cgroup_of(in.p->os_pid()), cg) << "the process that runs is in it";
  const std::string scope = fs::path(cg).parent_path().string();
  const std::string mine = cgroup_of(my_pid());
  EXPECT_FALSE(mine == scope || starts_with(mine, scope + "/")) << "the shell is in " << mine;
  if (fs::exists(cg + "/memory.swap.max"))
    EXPECT_EQ(cgroup_file(cg, "memory.swap.max"), "0") << "no swap";
  if (fs::exists(cg + "/pids.max"))
    EXPECT_EQ(cgroup_file(cg, "pids.max"), "1024") << "its threads";
  if (fs::exists(cg + "/cpu.max"))
    EXPECT_FALSE(starts_with(cgroup_file(cg, "cpu.max"), "max")) << "its CPU";
  EXPECT_EQ(cgroup_file(cg, "memory.max"), "max") << "no cap yet, no limit";
  const auto memory_max = [&] { return std::stoull(cgroup_file(cg, "memory.max")); };
  in.p->set_memory_limit(std::uint64_t{64} << 20);
  const std::uint64_t limit = in.p->memory_limit();
  EXPECT_GT(limit, std::uint64_t{64} << 20) << "its cap plus what its cgroup was charged";
  EXPECT_LE(memory_max(), limit);
  EXPECT_GT(memory_max() + (std::uint64_t{64} << 10), limit) << "to a page";
  in.p->set_memory_limit(std::uint64_t{128} << 20); // Allow more (4.8)
  EXPECT_EQ(in.p->memory_limit(), limit + (std::uint64_t{64} << 20));
  EXPECT_GT(memory_max() + (std::uint64_t{64} << 10), in.p->memory_limit());
  EXPECT_EQ(in.probe("alloc", {}, 0, 0, 8), "allowed: 8 MiB") << "under it";
  in.p->close();
  ASSERT_TRUE(in.p->wait(ca::SandboxState::stopped, 30.0));
  for (int i = 0; i < 100 && fs::exists(cg); ++i)
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_FALSE(fs::exists(cg)) << "its cgroup goes with it";
#endif
}

// SH17e-3: a process without a cgroup says why: an unconfined one, one whose launcher has
// SandboxOptions::cgroup off (Linux: the rlimits alone hold it, as in SH17e-2), and every one on a
// platform with none.
TEST(SandboxConfine, AProcessWithoutACgroupSaysWhy) {
  if (!ca::sandbox_processes_available())
    GTEST_SKIP() << "this build starts no sandbox processes";
  Probed un(false);
  ASSERT_TRUE(un.running()) << un.p->reason();
  std::string why;
  EXPECT_EQ(un.p->cgroup(&why), "");
#if defined(__linux__)
  EXPECT_EQ(why, "it is not confined");
  if (!ca::sandbox_processes_confined())
    return;
  ca::SandboxOptions o = options(true);
  o.cgroup = false;
  ca::SandboxLauncher launcher(o);
  const auto p = launcher.start("no-cgroup");
  ASSERT_TRUE(p && p->wait(ca::SandboxState::running, 60.0)) << (p ? p->reason() : "");
  EXPECT_TRUE(p->confined());
  EXPECT_EQ(p->cgroup(&why), "");
  EXPECT_EQ(why, "SandboxOptions::cgroup is off");
#else
  EXPECT_EQ(why, "this platform has none");
#endif
}

// 4.2, 5.1 SH17e-4: on macOS a process dies with the shell only by its pipe's end of file, which a
// compromised one can ignore. Each launcher records its children's pids and start times, and the
// next launcher to start kills those a shell that is gone left running. A record named for this
// test's pid with another start time stands for a shell that is gone (its pid since given to
// another process): the process it names is killed at the next launcher's first start and the
// record removed, while the running launchers' records stay, and each goes with its launcher.
TEST(SandboxConfine, WhatAShellThatIsGoneLeftRunningIsKilledAtTheNextStart) {
#if !defined(__APPLE__)
  GTEST_SKIP() << "the record is macOS's: Windows's job and Linux's PR_SET_PDEATHSIG end the "
                  "processes with the shell";
#else
  if (!ca::sandbox_processes_confined())
    GTEST_SKIP() << "this platform does not confine its processes yet (SH17e)";
  cvc_test::TempPath dir{"sh17e_records"};
  ca::SandboxOptions o = options(true);
  o.records = dir;
  {
    ca::SandboxLauncher left(o);
    const auto orphan = left.start("orphan");
    ASSERT_TRUE(orphan && orphan->wait(ca::SandboxState::running, 60.0))
        << (orphan ? orphan->reason() : "");
    const long long pid = orphan->os_pid();
    const std::uint64_t started = started_at(pid);
    ASSERT_NE(started, 0u);
    const std::string line = std::to_string(pid) + " " + std::to_string(started);
    const std::vector<fs::path> own = records_in(dir);
    ASSERT_EQ(own.size(), 1u) << "its launcher's record";
    EXPECT_TRUE(contains(read_all(own[0]), line)) << read_all(own[0]);
    const fs::path gone = dir / (std::to_string(my_pid()) + "-1-gone.pids");
    std::ofstream(gone) << line << '\n';
    {
      ca::SandboxLauncher next(o);
      const auto p = next.start("next");
      ASSERT_TRUE(p && p->wait(ca::SandboxState::running, 60.0)) << (p ? p->reason() : "");
      ASSERT_TRUE(orphan->wait(ca::SandboxState::stopped, 30.0)) << "the next launcher kills it";
      EXPECT_TRUE(contains(orphan->reason(), "signal 9, SIGKILL")) << orphan->reason();
      EXPECT_FALSE(fs::exists(gone)) << "its record is removed";
      EXPECT_EQ(records_in(dir).size(), 2u) << "the running launchers' own stay";
    }
  }
  EXPECT_TRUE(records_in(dir).empty()) << "each launcher's record goes with it";
#endif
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

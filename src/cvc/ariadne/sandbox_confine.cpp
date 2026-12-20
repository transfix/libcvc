/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The OS sandbox around a sandbox process, the shell's side (docs/roadmap/ARIADNE_SHELL_SH17.md
// 4.7, SH17e): see sandbox_confine.h.

// The mitigation and child process policies are Windows 8 and 10 API, which the build does not
// declare (_WIN32_WINNT is 0x0601 repo-wide, CMakeLists.txt, for Boost.Asio). This file includes
// no Boost, so it declares Windows 10's, and resolves GetProcessMitigationPolicy at run time, so
// libcvc still loads where it is missing.
#if defined(_WIN32)
#undef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include "sandbox_confine.h"

#include <vector>

#if defined(_WIN32)
// clang-format off: tlhelp32.h needs windows.h before it
#include <tlhelp32.h>
// clang-format on
#elif defined(CVC_SANDBOX_CONFINE_LINUX)
#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <random>
#include <sched.h>
#include <signal.h>
#include <sstream>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#if __has_include(<linux/seccomp.h>)
#include <linux/seccomp.h>
#endif
extern char **environ; // the shell's, which systemd-run and busctl find the user's bus by
#elif defined(CVC_SANDBOX_CONFINE_MACOS)
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <libproc.h>
#include <random>
#include <sstream>
#include <sys/proc_info.h>
#include <sys/stat.h>
#include <unistd.h>
// libsandbox's (libSystem's) check of a process's sandbox, which Chromium's and WebKit's sandboxes
// call too; the SDK declares it only in a private header. An operation and a filter of the type
// given (and its argument): 1 when its sandbox denies it, 0 when it allows it, -1 when it cannot
// say. With no operation: 1 when the process is in a sandbox.
extern "C" int sandbox_check(pid_t pid, const char *operation, int type, ...);
#endif

namespace cvc::ariadne::sandbox_confine {

#if defined(_WIN32)
namespace {

using get_policy_fn = BOOL(WINAPI *)(HANDLE, PROCESS_MITIGATION_POLICY, PVOID, SIZE_T);

get_policy_fn get_policy_api() {
  return reinterpret_cast<get_policy_fn>(reinterpret_cast<void *>(
      GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetProcessMitigationPolicy")));
}

template <class Policy> bool policy_of(HANDLE process, PROCESS_MITIGATION_POLICY which, Policy &p) {
  const get_policy_fn get = get_policy_api();
  return get && get(process, which, &p, sizeof(p)) != FALSE;
}

} // namespace
#elif defined(CVC_SANDBOX_CONFINE_LINUX)
namespace {

// Landlock's first system call (Linux 5.13), numbered alike on every architecture, and its flag
// that asks for the ABI version.
constexpr long kLandlockCreateRuleset = 444;
constexpr unsigned kLandlockVersion = 1u;

long landlock_abi() { return syscall(kLandlockCreateRuleset, nullptr, 0, kLandlockVersion); }

// Whether the kernel takes the filter ari-sandbox installs (src/ari-sandbox/confine.cpp, written
// for x86-64 and aarch64) with each action it uses.
bool seccomp_filters() {
#if (defined(__x86_64__) || defined(__aarch64__)) && defined(SECCOMP_GET_ACTION_AVAIL) &&          \
    defined(SECCOMP_RET_KILL_PROCESS)
  if (prctl(PR_GET_SECCOMP, 0, 0, 0, 0) < 0)
    return false; // a kernel without seccomp
  for (std::uint32_t action : {static_cast<std::uint32_t>(SECCOMP_RET_KILL_PROCESS),
                               static_cast<std::uint32_t>(SECCOMP_RET_TRAP),
                               static_cast<std::uint32_t>(SECCOMP_RET_ERRNO)})
    if (syscall(SYS_seccomp, SECCOMP_GET_ACTION_AVAIL, 0, &action) != 0)
      return false;
  return true;
#else
  return false;
#endif
}

bool write_proc(const char *path, const char *text) {
  const int fd = open(path, O_WRONLY | O_CLOEXEC);
  if (fd < 0)
    return false;
  const std::size_t n = std::strlen(text);
  const bool ok = write(fd, text, n) == static_cast<ssize_t>(n);
  close(fd);
  return ok;
}

// In the namespaces' child: what ari-sandbox does at its warm-up's end, short of the pivot. The
// first directory of these that exists takes the tmpfs (confine.cpp tries them in this order).
bool mounts_here() {
  if (mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0)
    return false;
  for (const char *dir : {"/tmp", "/mnt", "/proc"})
    if (mount("ari-sandbox", dir, "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "size=4k") == 0)
      return true;
  return false;
}

// Whether a process in namespaces of its own may mount there ("tested by use", 4.7: Ubuntu 24.04's
// AppArmor lets the clone succeed and strips its capabilities).
bool user_namespaces_work() {
  LinuxPlan maps;
  plan(maps);
  const long pid = syscall(SYS_clone, static_cast<unsigned long>(namespace_flags()) | SIGCHLD,
                           nullptr, nullptr, nullptr, nullptr);
  if (pid < 0)
    return false;
  if (pid == 0)
    _exit(write_maps(maps.uid_map.c_str(), maps.gid_map.c_str()) && mounts_here() ? 0 : 1);
  int st = 0;
  while (waitpid(static_cast<pid_t>(pid), &st, 0) < 0 && errno == EINTR) {
  }
  return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

std::string read_text(const std::string &path) {
  std::ifstream in(path);
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

// The value of a "Name:\tvalue" line of /proc/<pid>/status, trimmed.
std::string status_field(const std::string &status, const std::string &name) {
  std::istringstream in(status);
  std::string line;
  while (std::getline(in, line))
    if (line.size() > name.size() && line.compare(0, name.size(), name) == 0 &&
        line[name.size()] == ':') {
      std::size_t a = name.size() + 1;
      while (a < line.size() && std::isspace(static_cast<unsigned char>(line[a])))
        ++a;
      std::size_t b = line.size();
      while (b > a && std::isspace(static_cast<unsigned char>(line[b - 1])))
        --b;
      return line.substr(a, b - a);
    }
  return {};
}

// The soft limit of the row `name` of /proc/<pid>/limits ("Max open files"): -1 for unlimited, -2
// when there is no such row.
long long soft_limit(const std::string &limits, const std::string &name) {
  std::istringstream in(limits);
  std::string line;
  while (std::getline(in, line))
    if (line.compare(0, name.size(), name) == 0) {
      std::istringstream rest(line.substr(name.size()));
      std::string soft;
      rest >> soft;
      return soft == "unlimited" ? -1 : std::atoll(soft.c_str());
    }
  return -2;
}

std::string link_of(const std::string &path) {
  char buf[256];
  const ssize_t n = readlink(path.c_str(), buf, sizeof(buf));
  return n > 0 ? std::string(buf, static_cast<std::size_t>(n)) : std::string();
}

bool empty_dir(const std::string &path) {
  DIR *d = opendir(path.c_str());
  if (!d)
    return false;
  int entries = 0;
  while (const dirent *e = readdir(d))
    if (std::strcmp(e->d_name, ".") != 0 && std::strcmp(e->d_name, "..") != 0)
      ++entries;
  closedir(d);
  return entries == 0;
}

std::string errno_text() { return std::strerror(errno); }

} // namespace
#endif

bool platform_confines() {
#if defined(_WIN32)
  // Windows 10's: a system that knows the child process policy.
  PROCESS_MITIGATION_CHILD_PROCESS_POLICY children{};
  return policy_of(GetCurrentProcess(), ProcessChildProcessPolicy, children);
#elif defined(CVC_SANDBOX_CONFINE_LINUX)
  // seccomp always; for files, Landlock (one system call to ask) or, without it, namespaces in
  // which a process can mount (a child to try).
  return seccomp_filters() && (landlock_abi() >= 1 || user_namespaces_work());
#elif defined(CVC_SANDBOX_CONFINE_MACOS)
  // sandbox_init is in every macOS since 10.5; a process already in a sandbox (a shell in the App
  // Sandbox, whose children inherit it) cannot apply another.
  return sandbox_check(getpid(), nullptr, 0) == 0;
#else
  return false;
#endif
}

bool platform_confines_untested() {
#if defined(__OpenBSD__) || defined(__FreeBSD__)
  return true; // ari-sandbox's confine.cpp: pledge and unveil; cap_enter
#else
  return false;
#endif
}

#if defined(CVC_SANDBOX_CONFINE_LINUX)
int namespace_flags() {
  return CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWNET | CLONE_NEWIPC | CLONE_NEWUTS;
}

void plan(LinuxPlan &out) {
  out.uid_map = "0 " + std::to_string(geteuid()) + " 1";
  out.gid_map = "0 " + std::to_string(getegid()) + " 1";
}

bool write_maps(const char *uid_map, const char *gid_map) {
  write_proc("/proc/self/setgroups", "deny"); // absent before Linux 3.19, which needs no deny
  return write_proc("/proc/self/uid_map", uid_map) && write_proc("/proc/self/gid_map", gid_map);
}

pid_t namespace_child(pid_t init) {
  const std::string id = std::to_string(init);
  {
    std::ifstream in("/proc/" + id + "/task/" + id + "/children");
    long long child = 0;
    if (in >> child && child > 0)
      return static_cast<pid_t>(child);
  }
  // A kernel without CONFIG_PROC_CHILDREN: the process whose parent is `init`.
  DIR *d = opendir("/proc");
  if (!d)
    return 0;
  pid_t found = 0;
  while (const dirent *e = readdir(d)) {
    if (!std::isdigit(static_cast<unsigned char>(e->d_name[0])))
      continue;
    std::ifstream stat(std::string("/proc/") + e->d_name + "/stat");
    std::string line;
    if (!std::getline(stat, line))
      continue;
    const std::size_t close = line.rfind(')');
    if (close == std::string::npos || close + 2 > line.size())
      continue;
    std::istringstream rest(line.substr(close + 2));
    char state = 0;
    long long ppid = 0;
    if (rest >> state >> ppid && ppid == init) {
      found = static_cast<pid_t>(std::atoll(e->d_name));
      break;
    }
  }
  closedir(d);
  return found;
}

bool check(pid_t pid, bool namespaces, bool landlock, std::string &why) {
  const std::string at = "/proc/" + std::to_string(pid) + "/";
  const std::string status = read_text(at + "status");
  if (status.empty()) {
    why = "its status could not be read";
    return false;
  }
  if (status_field(status, "NoNewPrivs") != "1") {
    why = "it may gain privileges (no_new_privs is off)";
    return false;
  }
  if (status_field(status, "Seccomp") != "2") {
    why = "its system calls are not filtered";
    return false;
  }
  const std::string limits = read_text(at + "limits");
  const long long files = soft_limit(limits, "Max open files");
  if (files < 0 || files > 16 || soft_limit(limits, "Max core file size") != 0 ||
      soft_limit(limits, "Max file size") != 0) {
    why = "its rlimits are not set";
    return false;
  }
  if (namespaces) {
    for (const char *ns : {"user", "mnt", "pid", "net", "ipc", "uts"}) {
      const std::string its = link_of(at + "ns/" + ns);
      const std::string ours = link_of(std::string("/proc/self/ns/") + ns);
      if (its.empty() || ours.empty()) {
        why = std::string("its ") + ns + " namespace could not be read";
        return false;
      }
      if (its == ours) {
        why = std::string("it shares the shell's ") + ns + " namespace";
        return false;
      }
    }
    if (!landlock && !empty_dir(at + "root/")) {
      why = "its root is not an empty file system";
      return false;
    }
    return true;
  }
  if (!landlock) {
    why = "it has no file sandbox (no namespaces and no Landlock)";
    return false;
  }
  return true;
}

std::uint64_t data_bytes(pid_t pid) {
  const std::string v =
      status_field(read_text("/proc/" + std::to_string(pid) + "/status"), "VmData");
  return v.empty() ? 0 : std::strtoull(v.c_str(), nullptr, 10) * 1024; // "1234 kB"
}

bool set_data_limit(pid_t pid, std::uint64_t bytes, std::string &why) {
  rlimit was{};
  if (prlimit(pid, RLIMIT_DATA, nullptr, &was) != 0) {
    why = "its data limit could not be read: " + errno_text();
    return false;
  }
  rlimit now = was;
  now.rlim_cur = bytes ? static_cast<rlim_t>(bytes) : was.rlim_max;
  if (was.rlim_max != RLIM_INFINITY && now.rlim_cur > was.rlim_max) {
    why = "its hard data limit is below " + std::to_string(bytes >> 20) + " MiB";
    return false;
  }
  if (prlimit(pid, RLIMIT_DATA, &now, nullptr) != 0) {
    why = "its data limit could not be set: " + errno_text();
    return false;
  }
  return true;
}

// ---- SH17e-3 the launcher's delegated cgroup -----------------------------------------------

namespace {

constexpr const char *kCgroupRoot = "/sys/fs/cgroup";

bool write_text(const std::string &path, const std::string &text, std::string &why) {
  const int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC);
  if (fd < 0) {
    why = path + ": " + errno_text();
    return false;
  }
  const ssize_t n = write(fd, text.data(), text.size());
  const int e = errno;
  close(fd);
  if (n != static_cast<ssize_t>(text.size())) {
    why = path + ": " + (n < 0 ? std::string(std::strerror(e)) : std::string("a short write"));
    return false;
  }
  return true;
}

// Its cgroup v2 path from the hierarchy's root ("/user.slice/..."); empty for none.
std::string cgroup_of(pid_t pid) {
  std::istringstream in(read_text("/proc/" + std::to_string(pid) + "/cgroup"));
  std::string line;
  while (std::getline(in, line))
    if (line.compare(0, 3, "0::") == 0)
      return line.substr(3);
  return {};
}

// Whether the space-separated list `words` (cgroup.controllers) has `word`.
bool has_word(const std::string &words, const std::string &word) {
  std::istringstream in(words);
  std::string w;
  while (in >> w)
    if (w == word)
      return true;
  return false;
}

// A program on the shell's PATH, or in /usr/bin or /bin; found before any fork.
std::string find_program(const char *name) {
  const char *path = std::getenv("PATH");
  const std::string dirs = std::string(path ? path : "") + ":/usr/bin:/bin";
  std::size_t at = 0;
  while (at < dirs.size()) {
    const std::size_t end = std::min(dirs.find(':', at), dirs.size());
    const std::string dir = dirs.substr(at, end - at);
    at = end + 1;
    if (dir.empty() || dir[0] != '/')
      continue;
    const std::string file = dir + "/" + name;
    if (access(file.c_str(), X_OK) == 0)
      return file;
  }
  return {};
}

// The shell's environment, for systemd-run and busctl, which find the user's manager through
// XDG_RUNTIME_DIR. A shell started outside a login session (cron, a CI runner) has none, though
// the user's manager runs there when the user lingers: its usual directory is named for them.
std::vector<std::string> helper_env() {
  std::vector<std::string> out;
  bool runtime = false;
  for (char **e = environ; e && *e; ++e) {
    out.emplace_back(*e);
    if (out.back().compare(0, 16, "XDG_RUNTIME_DIR=") == 0)
      runtime = true;
  }
  if (!runtime) {
    const std::string dir = "/run/user/" + std::to_string(getuid());
    struct stat st {};
    if (stat(dir.c_str(), &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == getuid())
      out.push_back("XDG_RUNTIME_DIR=" + dir);
  }
  return out;
}

// Starts `argv` (argv[0] a full path) with `env`, /dev/null its stdin and its stdout and stderr
// `out` (or /dev/null), in a session of its own, dying with the thread that starts it. Its pid, or
// -1.
pid_t start_helper(std::vector<std::string> argv, std::vector<std::string> env, int out) {
  std::vector<char *> av, ev;
  for (std::string &a : argv)
    av.push_back(a.data());
  av.push_back(nullptr);
  for (std::string &e : env)
    ev.push_back(e.data());
  ev.push_back(nullptr);
  const int nul = open("/dev/null", O_RDWR | O_CLOEXEC);
  long max_fd = sysconf(_SC_OPEN_MAX);
  if (max_fd < 0 || max_fd > 65536)
    max_fd = 65536;
  const pid_t parent = getpid();
  const pid_t pid = fork();
  if (pid == 0) { // only async-signal-safe calls from here
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    if (getppid() != parent)
      _exit(127);
    setsid();
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    const int to = out >= 0 ? out : nul;
    if (nul >= 0)
      dup2(nul, 0);
    if (to >= 0) {
      dup2(to, 1);
      dup2(to, 2);
    }
    bool closed = false;
#if defined(SYS_close_range)
    closed = syscall(SYS_close_range, 3u, ~0u, 0u) == 0;
#endif
    if (!closed)
      for (long fd = 3; fd < max_fd; ++fd)
        close(static_cast<int>(fd));
    execve(av[0], av.data(), ev.data());
    _exit(127);
  }
  if (nul >= 0)
    close(nul);
  return pid;
}

// What `fd` (non-blocking) has now, appended to `said`.
void drain(int fd, std::string &said) {
  char buf[512];
  ssize_t n = 0;
  while (fd >= 0 && (n = read(fd, buf, sizeof(buf))) > 0)
    said.append(buf, static_cast<std::size_t>(n));
}

// The last line of what a helper said, for a reason.
std::string last_line(const std::string &said) {
  const std::size_t end = said.find_last_not_of(" \n\r\t");
  if (end == std::string::npos)
    return {};
  const std::size_t nl = said.rfind('\n', end);
  const std::size_t begin = nl == std::string::npos ? 0 : nl + 1;
  return said.substr(begin, end + 1 - begin);
}

// A pipe for what a helper says: the shell's end non-blocking, both close-on-exec.
bool helper_pipe(int fds[2]) {
  if (pipe2(fds, O_CLOEXEC) != 0)
    return false;
  fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
  return true;
}

} // namespace

CgroupScope::~CgroupScope() { stop(); }

void CgroupScope::stop() {
  if (holder_ > 0) {
    ::kill(holder_, SIGKILL);
    int st = 0;
    while (waitpid(holder_, &st, 0) < 0 && errno == EINTR) {
    }
    holder_ = -1;
  }
  ok_ = false;
}

bool CgroupScope::open(std::string &why) {
  if (!tried_) {
    tried_ = true;
    ok_ = open_now(why_);
    if (!ok_)
      stop();
  }
  why = why_;
  return ok_;
}

bool CgroupScope::open_now(std::string &why) {
  if (access((std::string(kCgroupRoot) + "/cgroup.controllers").c_str(), R_OK) != 0) {
    why = std::string("no cgroup v2 hierarchy at ") + kCgroupRoot;
    return false;
  }
  const std::string run = find_program("systemd-run"), sleeper = find_program("sleep");
  if (run.empty() || sleeper.empty()) {
    why = run.empty() ? "no systemd-run" : "no sleep";
    return false;
  }
  busctl_ = find_program("busctl");
  env_ = helper_env();
  std::random_device rd;
  std::ostringstream name;
  name << "ari-sandbox-" << getpid() << "-" << std::hex << rd() << ".scope";
  unit_ = name.str();
  int fds[2] = {-1, -1};
  if (!helper_pipe(fds)) {
    why = "a pipe: " + errno_text();
    return false;
  }
  // systemd-run asks the user's systemd for the scope with itself in it, then runs sleep there.
  holder_ = start_helper({run, "--user", "--scope", "--quiet", "--collect", "-p", "Delegate=yes",
                          "--unit=" + unit_, "--description=ari-sandbox processes", "--", sleeper,
                          "infinity"},
                         env_, fds[1]);
  close(fds[1]);
  if (holder_ < 0) {
    why = "systemd-run could not be started: " + errno_text();
    close(fds[0]);
    return false;
  }
  std::string said, at;
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  for (;;) {
    drain(fds[0], said);
    at = cgroup_of(holder_);
    if (at.size() > unit_.size() && at.compare(at.size() - unit_.size(), unit_.size(), unit_) == 0)
      break;
    int st = 0;
    if (waitpid(holder_, &st, WNOHANG) == holder_) {
      holder_ = -1;
      drain(fds[0], said);
      const std::string line = last_line(said);
      why = "systemd-run made no scope" + (line.empty() ? std::string() : ": " + line);
      close(fds[0]);
      return false;
    }
    if (std::chrono::steady_clock::now() >= until) {
      why = "systemd-run made no scope in 10 s";
      close(fds[0]);
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  close(fds[0]); // sleep writes nothing
  path_ = std::string(kCgroupRoot) + at;
  // Delegate=yes gives the user the scope's cgroup.procs and cgroup.subtree_control.
  if (access((path_ + "/cgroup.subtree_control").c_str(), W_OK) != 0 ||
      access((path_ + "/cgroup.procs").c_str(), W_OK) != 0) {
    why = "its scope was not delegated (" + path_ + ")";
    return false;
  }
  const std::string controllers = read_text(path_ + "/cgroup.controllers");
  if (!has_word(controllers, "memory")) {
    why = "its scope has no memory controller (" + path_ + ": " + last_line(controllers) + ")";
    return false;
  }
  pids_ = has_word(controllers, "pids");
  cpu_ = has_word(controllers, "cpu");
  // No process may stay beside child cgroups that have controllers: the holder moves to its own.
  const std::string hold = path_ + "/hold";
  if (mkdir(hold.c_str(), 0755) != 0 && errno != EEXIST) {
    why = hold + ": " + errno_text();
    return false;
  }
  if (!write_text(hold + "/cgroup.procs", std::to_string(holder_), why) ||
      !write_text(path_ + "/cgroup.subtree_control", "+memory", why))
    return false;
  // Each of the others where the kernel enables it (cpu not, say, beside a realtime process).
  std::string ignored;
  pids_ = pids_ && write_text(path_ + "/cgroup.subtree_control", "+pids", ignored);
  cpu_ = cpu_ && write_text(path_ + "/cgroup.subtree_control", "+cpu", ignored);
  return true;
}

std::string CgroupScope::make(const std::string &prefix, const CgroupLimits &limits,
                              std::string &why) {
  if (!ok_) {
    why = why_.empty() ? std::string("no scope") : why_;
    return {};
  }
  const std::string dir = path_ + "/" + prefix + "-" + std::to_string(++made_);
  if (mkdir(dir.c_str(), 0755) != 0) {
    why = dir + ": " + errno_text();
    return {};
  }
  bool ok = true;
  // Past memory.max it is killed, not paged out (a kernel without swap accounting has no file).
  if (access((dir + "/memory.swap.max").c_str(), F_OK) == 0)
    ok = write_text(dir + "/memory.swap.max", "0", why);
  // The kernel kills all of it at its memory.max, its namespace's init with its child (Linux 4.19).
  std::string ignored;
  write_text(dir + "/memory.oom.group", "1", ignored);
  if (ok && pids_ && limits.tasks)
    ok = write_text(dir + "/pids.max", std::to_string(limits.tasks), why);
  if (ok && cpu_ && limits.cpus > 0) {
    constexpr long long period = 100000; // microseconds, the kernel's default
    const long long quota = std::max<long long>(1000, std::llround(limits.cpus * period));
    ok = write_text(dir + "/cpu.max", std::to_string(quota) + " " + std::to_string(period), why);
  }
  if (!ok) {
    rmdir(dir.c_str());
    return {};
  }
  return dir;
}

bool CgroupScope::enter(const std::string &cgroup, pid_t pid, std::string &why) {
  std::string direct;
  if (write_text(cgroup + "/cgroup.procs", std::to_string(pid), direct))
    return true;
  // The shell's cgroup and the scope share no ancestor the user may write (an ssh session's, a
  // service's): the user's systemd moves it, asking PID 1 where it must.
  if (!ok_ || busctl_.empty() || cgroup.compare(0, path_.size(), path_) != 0) {
    why = direct + (busctl_.empty() ? "; no busctl" : "");
    return false;
  }
  int fds[2] = {-1, -1};
  if (!helper_pipe(fds)) {
    why = direct + "; a pipe: " + errno_text();
    return false;
  }
  const pid_t h = start_helper({busctl_, "--user", "call", "org.freedesktop.systemd1",
                                "/org/freedesktop/systemd1", "org.freedesktop.systemd1.Manager",
                                "AttachProcessesToUnit", "ssau", unit_, cgroup.substr(path_.size()),
                                "1", std::to_string(pid)},
                               env_, fds[1]);
  close(fds[1]);
  std::string said;
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  int st = 0;
  while (h > 0) {
    drain(fds[0], said);
    const pid_t r = waitpid(h, &st, WNOHANG);
    if (r == h || (r < 0 && errno != EINTR))
      break;
    if (std::chrono::steady_clock::now() >= until) {
      ::kill(h, SIGKILL);
      while (waitpid(h, &st, 0) < 0 && errno == EINTR) {
      }
      said += "\nbusctl did not answer in 10 s";
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  drain(fds[0], said);
  close(fds[0]);
  if (in_cgroup(pid, cgroup))
    return true;
  const std::string line = last_line(said);
  why = direct + "; systemd did not move it" + (line.empty() ? std::string() : ": " + line);
  return false;
}

bool set_cgroup_memory(const std::string &cgroup, std::uint64_t bytes, std::string &why) {
  return write_text(cgroup + "/memory.max", bytes ? std::to_string(bytes) : std::string("max"),
                    why);
}

std::uint64_t cgroup_memory(const std::string &cgroup) {
  return std::strtoull(read_text(cgroup + "/memory.current").c_str(), nullptr, 10);
}

bool cgroup_oom_killed(const std::string &cgroup, bool *at_its_limit) {
  std::istringstream in(read_text(cgroup + "/memory.events"));
  std::string key;
  unsigned long long n = 0;
  bool killed = false, limit = false;
  while (in >> key >> n) {
    if ((key == "oom_kill" || key == "oom_group_kill") && n > 0)
      killed = true;
    if (key == "oom" && n > 0)
      limit = true;
  }
  if (at_its_limit)
    *at_its_limit = limit;
  return killed;
}

bool in_cgroup(pid_t pid, const std::string &cgroup) {
  const std::string at = cgroup_of(pid);
  return !at.empty() && std::string(kCgroupRoot) + at == cgroup;
}

void remove_cgroup(const std::string &cgroup) {
  if (!cgroup.empty())
    rmdir(cgroup.c_str());
}
#endif

#if defined(_WIN32)
namespace {

constexpr DWORD kUiLimits = JOB_OBJECT_UILIMIT_DESKTOP | JOB_OBJECT_UILIMIT_DISPLAYSETTINGS |
                            JOB_OBJECT_UILIMIT_EXITWINDOWS | JOB_OBJECT_UILIMIT_GLOBALATOMS |
                            JOB_OBJECT_UILIMIT_HANDLES | JOB_OBJECT_UILIMIT_READCLIPBOARD |
                            JOB_OBJECT_UILIMIT_SYSTEMPARAMETERS | JOB_OBJECT_UILIMIT_WRITECLIPBOARD;

std::string error_text(DWORD e) {
  char *msg = nullptr;
  const DWORD n = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                                     FORMAT_MESSAGE_IGNORE_INSERTS,
                                 nullptr, e, 0, reinterpret_cast<char *>(&msg), 0, nullptr);
  std::string s = n && msg ? std::string(msg, n) : "error " + std::to_string(e);
  if (msg)
    LocalFree(msg);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == '.'))
    s.pop_back();
  return s;
}

std::string last_error() { return error_text(GetLastError()); }

struct Handle {
  HANDLE h = nullptr;
  Handle() = default;
  explicit Handle(HANDLE v) : h(v) {}
  Handle(const Handle &) = delete;
  Handle &operator=(const Handle &) = delete;
  ~Handle() {
    if (h && h != INVALID_HANDLE_VALUE)
      CloseHandle(h);
  }
};

std::vector<unsigned char> token_info(HANDLE token, TOKEN_INFORMATION_CLASS c) {
  DWORD n = 0;
  GetTokenInformation(token, c, nullptr, 0, &n);
  std::vector<unsigned char> b(n);
  if (n == 0 || !GetTokenInformation(token, c, b.data(), n, &n))
    b.clear();
  return b;
}

std::vector<unsigned char> known_sid(WELL_KNOWN_SID_TYPE t) {
  std::vector<unsigned char> b(SECURITY_MAX_SID_SIZE);
  DWORD n = static_cast<DWORD>(b.size());
  if (!CreateWellKnownSid(t, nullptr, b.data(), &n))
    b.clear();
  else
    b.resize(n);
  return b;
}

bool set_integrity(HANDLE token, WELL_KNOWN_SID_TYPE level) {
  std::vector<unsigned char> sid = known_sid(level);
  if (sid.empty())
    return false;
  TOKEN_MANDATORY_LABEL tml{};
  tml.Label.Attributes = SE_GROUP_INTEGRITY;
  tml.Label.Sid = sid.data();
  return SetTokenInformation(token, TokenIntegrityLevel, &tml,
                             static_cast<DWORD>(sizeof(tml) + sid.size())) != FALSE;
}

// The last sub-authority of the integrity SID a token carries (SECURITY_MANDATORY_*_RID), or -1.
long integrity_of(HANDLE token) {
  const std::vector<unsigned char> b = token_info(token, TokenIntegrityLevel);
  if (b.empty())
    return -1;
  PSID sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL *>(b.data())->Label.Sid;
  const UCHAR n = *GetSidSubAuthorityCount(sid);
  return n == 0 ? -1 : static_cast<long>(*GetSidSubAuthority(sid, n - 1u));
}

} // namespace

WinPlan::~WinPlan() {
  for (HANDLE *h : {&lockdown, &impersonation})
    if (*h) {
      CloseHandle(*h);
      *h = nullptr;
    }
}

bool plan(const std::wstring &binary_stem, WinPlan &out, std::string &why) {
  Handle self;
  if (!OpenProcessToken(GetCurrentProcess(),
                        TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_ADJUST_DEFAULT,
                        &self.h)) {
    why = "the shell's token: " + last_error();
    return false;
  }
  const std::vector<unsigned char> user_b = token_info(self.h, TokenUser),
                                   groups_b = token_info(self.h, TokenGroups),
                                   privs_b = token_info(self.h, TokenPrivileges);
  if (user_b.empty() || groups_b.empty() || privs_b.empty()) {
    why = "the shell's token could not be read: " + last_error();
    return false;
  }
  const auto *user = reinterpret_cast<const TOKEN_USER *>(user_b.data());
  const auto *groups = reinterpret_cast<const TOKEN_GROUPS *>(groups_b.data());
  const auto *privs = reinterpret_cast<const TOKEN_PRIVILEGES *>(privs_b.data());
  // The lockdown token denies every SID it has (each deny-only) and is restricted to the NULL
  // SID, which no object grants: an access check it makes passes for nothing but what everyone
  // may do with no SID at all. The warm-up's token restricts to every SID the shell has (the same
  // access), so the process may impersonate it (a restricted process may impersonate only a
  // restricted token).
  std::vector<SID_AND_ATTRIBUTES> deny{{user->User.Sid, 0}}, same{{user->User.Sid, 0}};
  for (DWORD i = 0; i < groups->GroupCount; ++i) {
    const SID_AND_ATTRIBUTES &g = groups->Groups[i];
    if (g.Attributes & SE_GROUP_INTEGRITY)
      continue;
    deny.push_back({g.Sid, 0});
    if (!(g.Attributes & SE_GROUP_USE_FOR_DENY_ONLY))
      same.push_back({g.Sid, 0});
  }
  std::vector<LUID_AND_ATTRIBUTES> privileges(privs->Privileges,
                                              privs->Privileges + privs->PrivilegeCount);
  for (LUID_AND_ATTRIBUTES &p : privileges)
    p.Attributes = 0;
  std::vector<unsigned char> null_sid = known_sid(WinNullSid);
  SID_AND_ATTRIBUTES restricting{null_sid.data(), 0};
  if (null_sid.empty() ||
      !CreateRestrictedToken(self.h, 0, static_cast<DWORD>(deny.size()), deny.data(),
                             static_cast<DWORD>(privileges.size()), privileges.data(), 1,
                             &restricting, &out.lockdown)) {
    why = "its lockdown token: " + last_error();
    return false;
  }
  Handle initial;
  if (!CreateRestrictedToken(self.h, DISABLE_MAX_PRIVILEGE, 0, nullptr, 0, nullptr,
                             static_cast<DWORD>(same.size()), same.data(), &initial.h)) {
    why = "its warm-up's token: " + last_error();
    return false;
  }
  // Both at low integrity: its warm-up may need to make a named object, which untrusted may not,
  // and a thread may impersonate no token above its process's integrity. The shell lowers it to
  // untrusted at its Hello (seal_and_check).
  if (!set_integrity(out.lockdown, WinLowLabelSid) || !set_integrity(initial.h, WinLowLabelSid)) {
    why = "its tokens' integrity: " + last_error();
    return false;
  }
  if (!DuplicateTokenEx(initial.h, TOKEN_IMPERSONATE | TOKEN_QUERY, nullptr, SecurityImpersonation,
                        TokenImpersonation, &out.impersonation)) {
    why = "its warm-up's token: " + last_error();
    return false;
  }
  out.win32k = binary_stem != L"ari-sandbox-media";
  out.mitigations[0] = PROCESS_CREATION_MITIGATION_POLICY_STRICT_HANDLE_CHECKS_ALWAYS_ON |
                       PROCESS_CREATION_MITIGATION_POLICY_EXTENSION_POINT_DISABLE_ALWAYS_ON |
                       PROCESS_CREATION_MITIGATION_POLICY_PROHIBIT_DYNAMIC_CODE_ALWAYS_ON |
                       PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_REMOTE_ALWAYS_ON |
                       PROCESS_CREATION_MITIGATION_POLICY_IMAGE_LOAD_NO_LOW_LABEL_ALWAYS_ON;
  if (out.win32k)
    out.mitigations[0] |= PROCESS_CREATION_MITIGATION_POLICY_WIN32K_SYSTEM_CALL_DISABLE_ALWAYS_ON;
  out.child_policy = PROCESS_CREATION_CHILD_PROCESS_RESTRICTED;
  return true;
}

bool set_attributes(LPPROC_THREAD_ATTRIBUTE_LIST attrs, const WinPlan &plan, std::string &why) {
  if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_MITIGATION_POLICY,
                                 const_cast<DWORD64 *>(plan.mitigations), sizeof(plan.mitigations),
                                 nullptr, nullptr) ||
      !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_CHILD_PROCESS_POLICY,
                                 const_cast<DWORD *>(&plan.child_policy), sizeof(plan.child_policy),
                                 nullptr, nullptr)) {
    why = "its mitigations: " + last_error();
    return false;
  }
  return true;
}

bool limit_job(HANDLE job, HANDLE port, ULONG_PTR key, std::string &why) {
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
  if (!QueryInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li),
                                 nullptr)) {
    why = "its job: " + last_error();
    return false;
  }
  li.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
  li.BasicLimitInformation.ActiveProcessLimit = 1;
  JOBOBJECT_BASIC_UI_RESTRICTIONS ui{kUiLimits};
  if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li)) ||
      !SetInformationJobObject(job, JobObjectBasicUIRestrictions, &ui, sizeof(ui))) {
    why = "its job's limits: " + last_error();
    return false;
  }
  if (port) {
    JOBOBJECT_ASSOCIATE_COMPLETION_PORT acp{reinterpret_cast<PVOID>(key), port};
    if (!SetInformationJobObject(job, JobObjectAssociateCompletionPortInformation, &acp,
                                 sizeof(acp))) {
      why = "its job's port: " + last_error();
      return false;
    }
  }
  return true;
}

bool set_job_memory(HANDLE job, std::uint64_t bytes, std::string &why) {
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
  if (!QueryInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li),
                                 nullptr)) {
    why = "its job: " + last_error();
    return false;
  }
  if (bytes == 0) {
    li.BasicLimitInformation.LimitFlags &= ~static_cast<DWORD>(JOB_OBJECT_LIMIT_PROCESS_MEMORY);
    li.ProcessMemoryLimit = 0;
  } else {
    li.BasicLimitInformation.LimitFlags |= JOB_OBJECT_LIMIT_PROCESS_MEMORY;
    li.ProcessMemoryLimit = static_cast<SIZE_T>(bytes);
  }
  if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li))) {
    why = "its job's memory limit: " + last_error();
    return false;
  }
  return true;
}

bool seal_and_check(HANDLE process, DWORD pid, HANDLE job, bool win32k, std::string &why) {
  // Its integrity, lowered now that its warm-up is over (plan: low was for its loader).
  Handle token;
  if (!OpenProcessToken(process, TOKEN_QUERY | TOKEN_ADJUST_DEFAULT, &token.h)) {
    why = "its token could not be opened: " + last_error();
    return false;
  }
  if (!set_integrity(token.h, WinUntrustedLabelSid)) {
    why = "its integrity could not be lowered: " + last_error();
    return false;
  }
  // Its token: untrusted, restricted to the NULL SID alone, every SID deny-only, no privilege.
  if (integrity_of(token.h) != SECURITY_MANDATORY_UNTRUSTED_RID) {
    why = "its integrity is not untrusted";
    return false;
  }
  const std::vector<unsigned char> null_sid = known_sid(WinNullSid);
  const std::vector<unsigned char> restricted_b = token_info(token.h, TokenRestrictedSids);
  const auto *restricted = reinterpret_cast<const TOKEN_GROUPS *>(restricted_b.data());
  if (restricted_b.empty() || restricted->GroupCount != 1 || null_sid.empty() ||
      !EqualSid(restricted->Groups[0].Sid, const_cast<unsigned char *>(null_sid.data()))) {
    why = "its token is not restricted to the NULL SID";
    return false;
  }
  const std::vector<unsigned char> user_b = token_info(token.h, TokenUser);
  if (user_b.empty() || !(reinterpret_cast<const TOKEN_USER *>(user_b.data())->User.Attributes &
                          SE_GROUP_USE_FOR_DENY_ONLY)) {
    why = "its user SID is not deny-only";
    return false;
  }
  const std::vector<unsigned char> groups_b = token_info(token.h, TokenGroups);
  if (groups_b.empty()) {
    why = "its groups could not be read";
    return false;
  }
  const auto *groups = reinterpret_cast<const TOKEN_GROUPS *>(groups_b.data());
  for (DWORD i = 0; i < groups->GroupCount; ++i) {
    const DWORD a = groups->Groups[i].Attributes;
    if (!(a & SE_GROUP_INTEGRITY) && !(a & SE_GROUP_USE_FOR_DENY_ONLY)) {
      why = "a group SID of its token is not deny-only";
      return false;
    }
  }
  const std::vector<unsigned char> privs_b = token_info(token.h, TokenPrivileges);
  if (privs_b.empty() ||
      reinterpret_cast<const TOKEN_PRIVILEGES *>(privs_b.data())->PrivilegeCount) {
    why = "its token keeps a privilege";
    return false;
  }
  // No thread of it impersonates: its first one reverted before its Hello, and no other was
  // given a token.
  Handle snap(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
  if (snap.h == INVALID_HANDLE_VALUE) {
    why = "its threads could not be listed: " + last_error();
    return false;
  }
  THREADENTRY32 te{};
  te.dwSize = sizeof(te);
  int threads = 0;
  for (BOOL more = Thread32First(snap.h, &te); more; more = Thread32Next(snap.h, &te)) {
    if (te.th32OwnerProcessID != pid)
      continue;
    Handle thread(OpenThread(THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID));
    if (!thread.h) {
      if (GetLastError() == ERROR_INVALID_PARAMETER)
        continue; // it ended since the list was made
      why = "a thread of it could not be read: " + last_error();
      return false;
    }
    ++threads;
    Handle impersonated;
    if (OpenThreadToken(thread.h, TOKEN_QUERY, TRUE, &impersonated.h)) {
      why = "a thread of it still impersonates";
      return false;
    }
    if (GetLastError() != ERROR_NO_TOKEN) {
      why = "a thread of it could not be read: " + last_error();
      return false;
    }
  }
  if (threads == 0) {
    why = "its threads could not be found";
    return false;
  }
  // Its mitigations, as it was created with them.
  PROCESS_MITIGATION_DYNAMIC_CODE_POLICY dynamic{};
  PROCESS_MITIGATION_SYSTEM_CALL_DISABLE_POLICY calls{};
  PROCESS_MITIGATION_CHILD_PROCESS_POLICY children{};
  PROCESS_MITIGATION_IMAGE_LOAD_POLICY images{};
  PROCESS_MITIGATION_STRICT_HANDLE_CHECK_POLICY handles{};
  PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY extensions{};
  if (!policy_of(process, ProcessDynamicCodePolicy, dynamic) || !dynamic.ProhibitDynamicCode) {
    why = "it may make dynamic code";
    return false;
  }
  if (win32k && (!policy_of(process, ProcessSystemCallDisablePolicy, calls) ||
                 !calls.DisallowWin32kSystemCalls)) {
    why = "it may make win32k system calls";
    return false;
  }
  if (!policy_of(process, ProcessChildProcessPolicy, children) ||
      !children.NoChildProcessCreation) {
    why = "it may start a process";
    return false;
  }
  if (!policy_of(process, ProcessImageLoadPolicy, images) || !images.NoRemoteImages ||
      !images.NoLowMandatoryLabelImages) {
    why = "it may load an image from a remote or low-label file";
    return false;
  }
  if (!policy_of(process, ProcessStrictHandleCheckPolicy, handles) ||
      !handles.RaiseExceptionOnInvalidHandleReference) {
    why = "its handles are not checked strictly";
    return false;
  }
  if (!policy_of(process, ProcessExtensionPointDisablePolicy, extensions) ||
      !extensions.DisableExtensionPoints) {
    why = "its extension points are not disabled";
    return false;
  }
  // Its job: it is in it, one process at most, the UI restrictions.
  BOOL in = FALSE;
  if (!IsProcessInJob(process, job, &in) || !in) {
    why = "it is not in its job";
    return false;
  }
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION li{};
  JOBOBJECT_BASIC_UI_RESTRICTIONS ui{};
  if (!QueryInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof(li),
                                 nullptr) ||
      !QueryInformationJobObject(job, JobObjectBasicUIRestrictions, &ui, sizeof(ui), nullptr)) {
    why = "its job could not be read: " + last_error();
    return false;
  }
  const DWORD need = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_ACTIVE_PROCESS;
  if ((li.BasicLimitInformation.LimitFlags & need) != need ||
      li.BasicLimitInformation.ActiveProcessLimit != 1 ||
      (ui.UIRestrictionsClass & kUiLimits) != kUiLimits) {
    why = "its job does not hold it";
    return false;
  }
  return true;
}
#endif

#if defined(CVC_SANDBOX_CONFINE_MACOS)
namespace {

// libsandbox's sandbox_filter_type: none, a path, a global (Mach service) name.
constexpr int kFilterNone = 0;
constexpr int kFilterPath = 1;
constexpr int kFilterGlobalName = 2;

bool bsd_info(pid_t pid, proc_bsdinfo &out) {
  return pid > 0 &&
         proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &out, sizeof(out)) == static_cast<int>(sizeof(out));
}

std::uint64_t started_at(const proc_bsdinfo &bi) {
  return static_cast<std::uint64_t>(bi.pbi_start_tvsec) * 1000000u +
         static_cast<std::uint64_t>(bi.pbi_start_tvusec);
}

// ari-sandbox, ari-sandbox-test or ari-sandbox-media, by its name.
bool is_ari_sandbox(const proc_bsdinfo &bi) {
  const char *name = bi.pbi_name[0] ? bi.pbi_name : bi.pbi_comm;
  return std::strncmp(name, "ari-sandbox", 11) == 0;
}

// A record's file name, `<pid>-<start time>-<tag>.pids`: its shell's pid and start time. False for
// any other file.
bool record_owner(const std::string &name, pid_t &pid, std::uint64_t &started) {
  const std::string ext = ".pids";
  if (name.size() <= ext.size() || name.compare(name.size() - ext.size(), ext.size(), ext) != 0)
    return false;
  char *end = nullptr;
  const long long p = std::strtoll(name.c_str(), &end, 10);
  if (end == name.c_str() || *end != '-' || p <= 0)
    return false;
  const char *at = end + 1;
  const unsigned long long t = std::strtoull(at, &end, 10);
  if (end == at || *end != '-')
    return false;
  pid = static_cast<pid_t>(p);
  started = t;
  return true;
}

// Whether `dir` is a directory of this user's that no one else may write: its records name
// processes to kill.
bool users_own(const std::filesystem::path &dir, std::string &why) {
  struct stat st {};
  if (::lstat(dir.c_str(), &st) != 0) {
    why = dir.string() + ": " + std::strerror(errno);
    return false;
  }
  if (!S_ISDIR(st.st_mode)) {
    why = dir.string() + " is not a directory";
    return false;
  }
  if (st.st_uid != geteuid() || (st.st_mode & (S_IWGRP | S_IWOTH)) != 0) {
    why = dir.string() + " is not the user's alone";
    return false;
  }
  return true;
}

} // namespace

bool check(pid_t pid, std::string &why) {
  const int in = sandbox_check(pid, nullptr, kFilterNone);
  if (in != 1) {
    why = in == 0 ? "it is not in a sandbox"
                  : std::string("whether it is in a sandbox could not be read: ") +
                        std::strerror(errno);
    return false;
  }
  // What its profile must refuse, asked of its sandbox as the kernel would ask it.
  const char *home = std::getenv("HOME");
  const std::string users = home && *home ? home : "/Users";
  std::error_code ec;
  const std::string made =
      (std::filesystem::temp_directory_path(ec) / "ari-sandbox-check").string();
  struct Refused {
    const char *what, *operation;
    int type;
    const char *arg;
  };
  const Refused refused[] = {
      {"the user's files", "file-read-data", kFilterPath, users.c_str()},
      {"making a file", "file-write-create", kFilterPath, made.c_str()},
      {"the network", "network-outbound", kFilterNone, nullptr},
      {"a process of its own", "process-fork", kFilterNone, nullptr},
      {"the pasteboard", "mach-lookup", kFilterGlobalName, "com.apple.pasteboard.1"},
  };
  for (const Refused &r : refused) {
    const int got = r.arg ? sandbox_check(pid, r.operation, r.type, r.arg)
                          : sandbox_check(pid, r.operation, r.type);
    if (got != 1) {
      why = std::string(got == 0 ? "its sandbox allows " : "its sandbox did not say it refuses ") +
            r.what + " (" + r.operation + ")";
      return false;
    }
  }
  return true;
}

bool start_time(pid_t pid, std::uint64_t &usec) {
  proc_bsdinfo bi{};
  if (!bsd_info(pid, bi))
    return false;
  usec = started_at(bi);
  return true;
}

ChildRecord::~ChildRecord() {
  if (!file_.empty()) {
    std::error_code ec;
    std::filesystem::remove(file_, ec);
  }
}

bool ChildRecord::open(const std::filesystem::path &dir, std::string &why) {
  if (!tried_) {
    tried_ = true;
    std::error_code ec;
    if (std::filesystem::create_directories(dir, ec))
      ::chmod(dir.c_str(), 0700); // the user's alone
    std::uint64_t started = 0;
    if (ec) {
      why_ = dir.string() + ": " + ec.message();
    } else if (!users_own(dir, why_)) {
    } else if (!start_time(getpid(), started)) {
      why_ = "this shell's start time could not be read";
    } else {
      kill_orphans(dir);
      std::random_device rd;
      std::ostringstream name;
      name << getpid() << '-' << started << '-' << std::hex << rd() << rd() << ".pids";
      file_ = dir / name.str();
      ok_ = true;
      save();
    }
  }
  why = why_;
  return ok_;
}

void ChildRecord::add(pid_t pid) {
  std::uint64_t started = 0;
  if (!ok_ || !start_time(pid, started))
    return;
  children_.emplace_back(pid, started);
  save();
}

void ChildRecord::remove(pid_t pid) {
  if (!ok_)
    return;
  const std::size_t before = children_.size();
  children_.erase(std::remove_if(children_.begin(), children_.end(),
                                 [&](const auto &c) { return c.first == pid; }),
                  children_.end());
  if (children_.size() != before)
    save();
}

void ChildRecord::save() {
  std::ofstream out(file_, std::ios::trunc);
  for (const auto &[pid, started] : children_)
    out << pid << ' ' << started << '\n';
}

int kill_orphans(const std::filesystem::path &dir) {
  int killed = 0;
  std::error_code ec;
  std::filesystem::directory_iterator it(dir, ec), end;
  for (; !ec && it != end; it.increment(ec)) {
    pid_t owner = 0;
    std::uint64_t owner_started = 0, now = 0;
    if (!record_owner(it->path().filename().string(), owner, owner_started))
      continue;
    if (start_time(owner, now) && now == owner_started)
      continue; // its shell still runs
    {
      std::ifstream in(it->path());
      long long pid = 0;
      unsigned long long started = 0;
      while (in >> pid >> started) {
        proc_bsdinfo bi{};
        if (!bsd_info(static_cast<pid_t>(pid), bi) || started_at(bi) != started ||
            !is_ari_sandbox(bi))
          continue; // gone, or its pid is another process's now
        if (::kill(static_cast<pid_t>(pid), SIGKILL) == 0)
          ++killed;
      }
    }
    std::error_code gone;
    std::filesystem::remove(it->path(), gone);
  }
  return killed;
}

std::filesystem::path default_record_dir() {
  std::error_code ec;
  const std::filesystem::path tmp = std::filesystem::temp_directory_path(ec);
  return (ec ? std::filesystem::path("/tmp") : tmp) / "cvc-sandbox-pids";
}
#endif

} // namespace cvc::ariadne::sandbox_confine

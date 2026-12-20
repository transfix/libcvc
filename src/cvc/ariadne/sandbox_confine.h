/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_confine.h — the OS sandbox around a sandbox process, the shell's side
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.7, SH17e). Internal to libcvc: the launcher
// (sandbox_process.cpp) starts a process confined and checks it at its Hello; the child's side is
// src/ari-sandbox/confine.cpp.
//
// Windows (SH17e-1):
//   - its primary token, the lockdown token: every SID deny-only, the NULL SID its one restricting
//     SID, no privilege, low integrity until its Hello, then untrusted;
//   - its first thread impersonates a restricted token with the shell's own access, at low
//     integrity, so its loader and warm-up read the package's DLLs wherever they are; it reverts
//     before its Hello (Chromium's LowerToken);
//   - its job: one active process, the UI restrictions (no clipboard, desktop, global atoms,
//     system parameters, display settings, USER handles of other processes or exiting Windows),
//     and the process memory limit (set_job_memory);
//   - the mitigations it is created with: win32k system calls disabled (not for
//     ari-sandbox-media, whose FFmpeg imports user32 and gdi32 until cvcpkg's ffmpeg-lgpl drops
//     DXVA2 and Media Foundation), no child processes, no images from remote or low-label files,
//     strict handle checks, no extension points, no dynamic code.
// Linux (SH17e-2):
//   - it is started (clone) in user, mount, PID, network, IPC and UTS namespaces of its own where
//     the kernel makes them, mapped as root to the shell's user and group; ari-sandbox is its PID
//     namespace's init and forks the process that runs, then waits for it and exits as it did
//     (128 + its signal when a signal ended it: an init cannot die of its own signal);
//   - where the kernel or its policy (Ubuntu 24.04's AppArmor) refuses them, a plain fork;
//   - after its warm-up the process pivots into an empty tmpfs root where it has namespaces that
//     work, or restricts itself with a Landlock ruleset that grants no file access; then
//     no_new_privs, RLIMIT_NOFILE 16, RLIMIT_CORE and RLIMIT_FSIZE 0, and a seccomp filter
//     (src/ari-sandbox/confine.cpp);
//   - at its Hello the shell checks them from outside (check) and sets its RLIMIT_DATA;
//   - SH17e-3: where the user's systemd makes the launcher a delegated scope (CgroupScope), it
//     runs in a cgroup of its own there, entered before its execve, whose memory.max is then its
//     memory limit in place of RLIMIT_DATA.
// macOS (SH17e-4):
//   - after its warm-up the process applies a deny-default sandbox profile (sandbox_init): no
//     file, network, process or Mach service; the descriptors it has keep working;
//   - at its Hello the shell checks from outside that it is in a sandbox and that the sandbox
//     refuses it those (check);
//   - macOS holds no data limit, so the launcher reads its footprint four times a second and kills
//     it past its limit;
//   - its death with the shell rests on its pipe's end of file, which a compromised process can
//     ignore: each launcher records its children's pids and start times (ChildRecord), and the
//     next launcher to start kills those a shell that is gone left running.
// OpenBSD and FreeBSD (SH17e-5), untested until a BSD CI leg runs the probes:
//   - after its warm-up the process confines itself: on OpenBSD an empty unveil, locked, then
//     pledge("stdio"); on FreeBSD capability mode (cap_enter);
//   - the launcher asks it to (platform_confines_untested) but checks nothing at its Hello, and
//     platform_confines() is false: the process is not confined(), and its application keeps "not
//     isolated".
// Elsewhere (NetBSD among them) nothing: both are false.
#ifndef CVC_ARIADNE_SANDBOX_CONFINE_H
#define CVC_ARIADNE_SANDBOX_CONFINE_H

#include <cstdint>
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
#elif defined(__linux__) && !defined(__EMSCRIPTEN__) && !defined(__ANDROID__)
#define CVC_SANDBOX_CONFINE_LINUX 1
#include <sys/types.h>
#elif defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#define CVC_SANDBOX_CONFINE_MACOS 1
#include <filesystem>
#include <sys/types.h>
#include <utility>
#endif
#endif

namespace cvc::ariadne::sandbox_confine {

// Whether this platform confines a sandbox process (4.7): Windows 10 or later (the child process
// policy is Windows 10's); Linux on x86-64 or aarch64 with seccomp filters, and Landlock or user
// namespaces in which a process can mount; macOS, unless the shell is itself in a sandbox (the App
// Sandbox), whose children inherit it and cannot apply their own. The BSDs stay untested, so not
// confined, until a BSD CI leg runs the probes.
bool platform_confines();
// SH17e-5: whether, where platform_confines() is false, the launcher asks a process to confine
// itself all the same: OpenBSD (pledge, unveil) and FreeBSD (Capsicum), whose confinement no CI
// leg has tested yet. The launcher checks nothing of it, so the process is not confined().
bool platform_confines_untested();

#if defined(_WIN32)
// What a process is created confined with. Its handles close with it.
struct WinPlan {
  // Its primary token, and the one its first thread impersonates until it reverts.
  HANDLE lockdown = nullptr;
  HANDLE impersonation = nullptr;
  DWORD64 mitigations[2] = {0, 0};
  DWORD child_policy = 0;
  bool win32k = false; // win32k system calls disabled
  WinPlan() = default;
  WinPlan(const WinPlan &) = delete;
  WinPlan &operator=(const WinPlan &) = delete;
  ~WinPlan();
};

// The tokens and mitigations for a process of the binary `binary_stem` (ari-sandbox-media gets no
// win32k lockdown). False, with `why`, when the shell's own token cannot be read or restricted.
bool plan(const std::wstring &binary_stem, WinPlan &out, std::string &why);
// The plan's mitigations and child process policy, added to `attrs`, which was made with room for
// them. `plan` must outlive the process's creation, which reads them from it.
bool set_attributes(LPPROC_THREAD_ATTRIBUTE_LIST attrs, const WinPlan &plan, std::string &why);
// The job's limits a confined process adds to SH17a's (kill on close, die on an unhandled
// exception): one active process and the UI restrictions; its messages go to `port`, keyed `key`.
bool limit_job(HANDLE job, HANDLE port, ULONG_PTR key, std::string &why);
// The job's process memory limit: `bytes`, or none for 0.
bool set_job_memory(HANDLE job, std::uint64_t bytes, std::string &why);
// At its Hello, before the shell sends it anything of the application's: lowers it to untrusted
// integrity, then checks each part of its confinement, from outside: its token, that no thread of
// it still impersonates, its mitigation policies (win32k as planned) and its job. False, naming
// the first part that does not hold.
bool seal_and_check(HANDLE process, DWORD pid, HANDLE job, bool win32k, std::string &why);
#elif defined(CVC_SANDBOX_CONFINE_LINUX)
// The namespaces a confined process is started in (clone's flags).
int namespace_flags();
// What its new user namespace's maps say, made before the clone (its child may only make
// async-signal-safe calls): the shell's user and group, as root.
struct LinuxPlan {
  std::string uid_map, gid_map;
};
void plan(LinuxPlan &out);
// In the child of a clone(namespace_flags()), before it runs anything else: denies setgroups and
// writes the maps. Async-signal-safe. False when a write is refused (AppArmor's restriction): the
// process then finds at its warm-up's end that it cannot mount, and uses Landlock.
bool write_maps(const char *uid_map, const char *gid_map);
// The process that runs in the PID namespace whose init is `init`: its one child. 0 when none.
pid_t namespace_child(pid_t init);
// At its Hello, from outside, before the shell sends it anything of the application's: no_new_privs
// and its seccomp filter; its rlimits; with `namespaces`, that it shares none of the shell's
// namespaces and its root is empty, unless `landlock` (its Hello says it used Landlock, the
// namespaces' mount having been refused); without, `landlock`. False, naming what does not hold.
bool check(pid_t pid, bool namespaces, bool landlock, std::string &why);
// What RLIMIT_DATA counts of `pid` now (VmData: its heap and private writable mappings), bytes; 0
// when it cannot be read. Its base, taken at its Hello.
std::uint64_t data_bytes(pid_t pid);
// Its RLIMIT_DATA: the soft limit `bytes`, or none for 0. The hard limit stays as it was: the
// process's seccomp filter refuses it setrlimit and prlimit, so it cannot raise the soft limit,
// which Allow more raises at run time (4.8).
bool set_data_limit(pid_t pid, std::uint64_t bytes, std::string &why);

// SH17e-3 (4.7, 4.8) the launcher's delegated cgroup. Where cgroup v2 is mounted and the user's
// systemd makes one, a launcher gets a transient scope of its own (systemd-run --user --scope with
// Delegate=yes). A process that only holds the scope founds it (sleep, killed with the launcher's
// thread) and moves to its child cgroup `hold`: cgroup v2 lets no process sit beside child cgroups
// with controllers, so no process stays in the scope itself, the shell's least of all. Each
// confined process gets a child cgroup of the scope, which it enters before its execve, so that
// its namespace's init's child is born there too.
struct CgroupLimits {
  std::uint64_t tasks = 1024; // pids.max: its threads (a filtered process starts no process)
  double cpus = 0.0;          // cpu.max, in CPUs; 0 for none
};

class CgroupScope {
public:
  CgroupScope() = default;
  // Kills its holder: the scope empties, and its systemd removes it with what is left in it.
  ~CgroupScope();
  CgroupScope(const CgroupScope &) = delete;
  CgroupScope &operator=(const CgroupScope &) = delete;

  // Makes the scope, the first time it is asked (on the launcher's thread: the holder dies with
  // the thread that started it); later calls answer as the first did. False, with why, where this
  // host makes none: no cgroup v2, no systemd-run, no user manager or bus, or a scope with no
  // memory controller.
  bool open(std::string &why);
  // A child cgroup of the scope for one process, named from `prefix`, with memory.swap.max 0,
  // memory.oom.group 1 (the kernel kills all of it at its memory.max), and `limits`; its memory.max
  // stays "max" until set_cgroup_memory. Its directory, or empty, with why.
  std::string make(const std::string &prefix, const CgroupLimits &limits, std::string &why);
  // Moves `pid` into `cgroup`, one this scope made: directly where the shell may, else by asking
  // the user's systemd (AttachProcessesToUnit), which asks PID 1 where it must. Moving a process
  // needs write access to the cgroup both sit under, which an ssh session's or a service's cgroup
  // and the user's manager do not share.
  bool enter(const std::string &cgroup, pid_t pid, std::string &why);

private:
  bool open_now(std::string &why);
  void stop();
  bool tried_ = false, ok_ = false;
  bool pids_ = false, cpu_ = false; // the controllers its children have, past memory
  std::string why_, unit_, path_, busctl_;
  std::vector<std::string> env_; // the helpers' environment (helper_env)
  pid_t holder_ = -1;
  std::uint64_t made_ = 0;
};

// Its memory.max: `bytes`, or none ("max") for 0. Raised or lowered in place.
bool set_cgroup_memory(const std::string &cgroup, std::uint64_t bytes, std::string &why);
// Its memory.current: what is charged to it (its processes' memory, the page cache they read in
// included), bytes; 0 when it cannot be read. Its base, taken at its Hello.
std::uint64_t cgroup_memory(const std::string &cgroup);
// Whether the kernel killed a process of it for want of memory (memory.events: oom_kill, and
// oom_group_kill where the kernel counts it), and whether that was at its memory.max (oom) rather
// than the machine's running out.
bool cgroup_oom_killed(const std::string &cgroup, bool *at_its_limit = nullptr);
// Whether `pid` is in `cgroup` now (/proc/<pid>/cgroup).
bool in_cgroup(pid_t pid, const std::string &cgroup);
// Removes it, once its processes are gone (a cgroup left behind goes with the scope).
void remove_cgroup(const std::string &cgroup);
#elif defined(CVC_SANDBOX_CONFINE_MACOS)
// At its Hello, from outside, before the shell sends it anything of the application's: that it is
// in a sandbox, and that its sandbox refuses it the user's files, making a file, the network, a
// process of its own and the pasteboard's Mach service (sandbox_check). False, naming what does
// not hold.
bool check(pid_t pid, std::string &why);

// When `pid` started, in microseconds since 1970; false when there is no such process. A pid and
// its start time name one process: a pid the system gives again belongs to one that started later.
bool start_time(pid_t pid, std::uint64_t &usec);

// 4.2, 5.1 the record of a launcher's children. On macOS a child dies with the shell only by its
// pipe's end of file, which a compromised child can ignore. So each launcher keeps a file of its
// own in a directory of the user's naming each child's pid and start time, removed when the
// launcher goes; the next launcher to start, in this shell or the next, kills the children its
// records name of a shell that is gone (kill_orphans). Used on the launcher's thread.
class ChildRecord {
public:
  ChildRecord() = default;
  // Removes its file: the launcher's children are gone.
  ~ChildRecord();
  ChildRecord(const ChildRecord &) = delete;
  ChildRecord &operator=(const ChildRecord &) = delete;

  // The first time it is asked: in `dir`, made if need be, kills what records of shells that are
  // gone name (kill_orphans), then names this launcher's own file there. Later calls answer as the
  // first did. False, with why, where it can keep no record (the directory cannot be made, or is
  // not the user's alone); the launcher's processes start all the same.
  bool open(const std::filesystem::path &dir, std::string &why);
  // Adds a child, and removes one once it is reaped; each writes the file again.
  void add(pid_t pid);
  void remove(pid_t pid);
  // This launcher's file; empty until open, or where it keeps none.
  const std::filesystem::path &file() const { return file_; }

private:
  void save();
  bool tried_ = false, ok_ = false;
  std::string why_;
  std::filesystem::path file_;
  std::vector<std::pair<pid_t, std::uint64_t>> children_; // pid, start time
};

// The records in `dir` (`<shell pid>-<its start time>-<tag>.pids`, a line `<pid> <start time>`
// a child) whose shell is gone (no process with its pid and start time): each child named that
// still runs as itself (its pid and start time) and is an ari-sandbox is killed, and the record
// removed. The records of shells still running are left. How many it killed.
int kill_orphans(const std::filesystem::path &dir);
// Where a launcher keeps its record when SandboxOptions::records names none: the user's temporary
// directory's cvc-sandbox-pids.
std::filesystem::path default_record_dir();
#endif

} // namespace cvc::ariadne::sandbox_confine

#endif // CVC_ARIADNE_SANDBOX_CONFINE_H

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The OS sandbox, ari-sandbox's side (docs/roadmap/ARIADNE_SHELL_SH17.md 4.7, SH17e): see
// confine.h.

#include "confine.h"

#include <cstdio>
#include <random>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// clang-format off: winsock2.h goes before windows.h
#if defined(CVC_SH17_PROBES)
#include <winsock2.h>
#endif
#include <windows.h>
// clang-format on
#else
#include <cerrno>
#include <cstring>
#if defined(__linux__)
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <fcntl.h>
#include <fstream>
#include <initializer_list>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>
#include <vector>
#endif
#if defined(__APPLE__)
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#define ARI_SANDBOX_SEATBELT 1 // SH17e-4 macOS's sandbox profile (sandbox_init)
#include <sandbox.h>
#if defined(CVC_SH17_PROBES)
#include <chrono>
#include <libproc.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <servers/bootstrap.h>
#include <sys/proc_info.h>
#include <thread>
#endif
#endif
#endif
// SH17e-5 (4.7) OpenBSD's pledge and unveil, FreeBSD's capability mode: applied when told
// --confine, which the launcher does not say there until a BSD CI job runs them (see
// sandbox_confine.h).
#if defined(__OpenBSD__)
#define ARI_SANDBOX_PLEDGE 1
#include <unistd.h>
#elif defined(__FreeBSD__)
#define ARI_SANDBOX_CAPSICUM 1
#include <sys/capsicum.h>
#endif
#if defined(CVC_SH17_PROBES)
#include <arpa/inet.h>
#include <csignal>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#endif

#if defined(CVC_SH17_PROBES)
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <new>
#include <vector>
#endif

// Linux's seccomp filter is written for x86-64 and aarch64; elsewhere platform_confines() is false
// and the shell never asks for it.
#if defined(__linux__) && (defined(__x86_64__) || defined(__aarch64__))
#define ARI_SANDBOX_FILTER 1
#endif

#if defined(ARI_SANDBOX_FILTER)
// The system calls only some architectures have (aarch64 lacks x86-64's older ones) and the
// newest, which older kernel headers do not name: -1 where absent, which the filter leaves out.
#ifndef __NR_open
#define __NR_open -1
#endif
#ifndef __NR_creat
#define __NR_creat -1
#endif
#ifndef __NR_access
#define __NR_access -1
#endif
#ifndef __NR_stat
#define __NR_stat -1
#endif
#ifndef __NR_lstat
#define __NR_lstat -1
#endif
#ifndef __NR_readlink
#define __NR_readlink -1
#endif
#ifndef __NR_mkdir
#define __NR_mkdir -1
#endif
#ifndef __NR_unlink
#define __NR_unlink -1
#endif
#ifndef __NR_rename
#define __NR_rename -1
#endif
#ifndef __NR_renameat
#define __NR_renameat -1
#endif
#ifndef __NR_fork
#define __NR_fork -1
#endif
#ifndef __NR_vfork
#define __NR_vfork -1
#endif
#ifndef __NR_poll
#define __NR_poll -1
#endif
#ifndef __NR_select
#define __NR_select -1
#endif
#ifndef __NR_epoll_create
#define __NR_epoll_create -1
#endif
#ifndef __NR_epoll_wait
#define __NR_epoll_wait -1
#endif
#ifndef __NR_eventfd
#define __NR_eventfd -1
#endif
#ifndef __NR_pipe
#define __NR_pipe -1
#endif
#ifndef __NR_dup2
#define __NR_dup2 -1
#endif
#ifndef __NR_time
#define __NR_time -1
#endif
#ifndef __NR_getpgrp
#define __NR_getpgrp -1
#endif
#ifndef __NR_futex_waitv
#define __NR_futex_waitv -1
#endif
#ifndef __NR_epoll_pwait2
#define __NR_epoll_pwait2 -1
#endif
#ifndef __NR_clone3
#define __NR_clone3 -1
#endif
#ifndef __NR_openat2
#define __NR_openat2 -1
#endif
#ifndef __NR_faccessat2
#define __NR_faccessat2 -1
#endif
#ifndef __NR_close_range
#define __NR_close_range -1
#endif
#ifndef __NR_pidfd_open
#define __NR_pidfd_open -1
#endif
#ifndef __NR_pidfd_send_signal
#define __NR_pidfd_send_signal -1
#endif
#ifndef __NR_pidfd_getfd
#define __NR_pidfd_getfd -1
#endif
#ifndef __NR_rseq
#define __NR_rseq -1
#endif
#ifndef __NR_statx
#define __NR_statx -1
#endif
#ifndef __NR_getrlimit
#define __NR_getrlimit -1
#endif
#ifndef __NR_setrlimit
#define __NR_setrlimit -1
#endif
#ifndef __NR_newfstatat
#define __NR_newfstatat -1
#endif
#ifndef __NR_sched_getattr
#define __NR_sched_getattr -1
#endif
#ifndef __NR_sched_setattr
#define __NR_sched_setattr -1
#endif
#ifndef __NR_memfd_create
#define __NR_memfd_create -1
#endif
#ifndef __NR_ioprio_set
#define __NR_ioprio_set -1
#endif
#endif

namespace ari_sandbox {

#if defined(ARI_SANDBOX_FILTER)
namespace {

std::string os_error(int e) {
  return std::string(std::strerror(e)) + " (" + std::to_string(e) + ")";
}

// Landlock's system calls (Linux 5.13), numbered alike on every architecture.
constexpr long kLandlockCreateRuleset = 444;
constexpr long kLandlockRestrictSelf = 446;

// A Landlock ruleset that handles every file access right the kernel's ABI knows and grants none:
// no file (nor, from ABI 4, TCP bind or connect; from ABI 6, an abstract UNIX socket outside it).
// It holds this thread and the threads it makes; threads made before it are held by the seccomp
// filter alone. Its signal scope (ABI 6) is left out: a kernel before 6.14 would refuse a signal
// to a thread made before it, and the filter already lets it signal only itself.
bool landlock_nothing() {
  const long abi = syscall(kLandlockCreateRuleset, nullptr, 0, 1u); // its ABI version
  if (abi < 1)
    return false;
  struct {
    std::uint64_t fs = 0, net = 0, scoped = 0;
  } attr;
  const int fs_rights = abi >= 5 ? 16 : abi >= 3 ? 15 : abi >= 2 ? 14 : 13;
  attr.fs = (std::uint64_t{1} << fs_rights) - 1;
  std::size_t size = sizeof(std::uint64_t);
  if (abi >= 4) {
    attr.net = 3;
    size = 2 * sizeof(std::uint64_t);
  }
  if (abi >= 6) {
    attr.scoped = 1; // LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET
    size = 3 * sizeof(std::uint64_t);
  }
  const long fd = syscall(kLandlockCreateRuleset, &attr, size, 0u);
  if (fd < 0)
    return false;
  const bool ok = syscall(kLandlockRestrictSelf, fd, 0u) == 0;
  close(static_cast<int>(fd));
  return ok;
}

// In its own mount namespace: an empty tmpfs becomes its root, read-only, and the old root goes.
// The first of these directories that takes the tmpfs is where it is made (as the shell's test,
// sandbox_confine.cpp). False where it cannot mount: AppArmor's restriction strips the namespace's
// capabilities, or the maps were refused.
bool pivot_to_empty_root() {
  if (mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0)
    return false;
  const char *at = nullptr;
  for (const char *dir : {"/tmp", "/mnt", "/proc"})
    if (mount("ari-sandbox", dir, "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "size=4k,mode=0555") ==
        0) {
      at = dir;
      break;
    }
  if (!at || chdir(at) != 0 || syscall(SYS_pivot_root, ".", ".") != 0 ||
      umount2(".", MNT_DETACH) != 0 || chdir("/") != 0)
    return false;
  mount(nullptr, "/", nullptr, MS_REMOUNT | MS_BIND | MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC,
        nullptr);
  return true;
}

// Whether its stack is executable: a library it loaded has no .note.GNU-stack, so glibc makes each
// thread's stack executable, which the filter refuses.
bool stack_executable() {
  std::ifstream maps("/proc/self/maps");
  std::string line;
  while (std::getline(maps, line))
    if (line.find("[stack]") != std::string::npos) { // "start-end rwxp ..."
      const std::size_t sp = line.find(' ');
      return sp != std::string::npos && sp + 3 < line.size() && line[sp + 3] == 'x';
    }
  return false;
}

bool limit(int resource, rlim_t value) {
  const rlimit r{value, value};
  return setrlimit(resource, &r) == 0;
}

// Argument `i` of the system call a SIGSYS handler was given, and what that call returns.
std::uint64_t call_arg(const ucontext_t *uc, int i) {
#if defined(__x86_64__)
  static constexpr int kRegs[] = {REG_RDI, REG_RSI, REG_RDX, REG_R10, REG_R8, REG_R9};
  return static_cast<std::uint64_t>(uc->uc_mcontext.gregs[kRegs[i]]);
#elif defined(__aarch64__)
  return uc->uc_mcontext.regs[i];
#endif
}
void set_result(ucontext_t *uc, long r) {
#if defined(__x86_64__)
  uc->uc_mcontext.gregs[REG_RAX] = r;
#elif defined(__aarch64__)
  uc->uc_mcontext.regs[0] = static_cast<std::uint64_t>(r);
#endif
}

// newfstatat and statx of a descriptor (an empty or no path, with AT_EMPTY_PATH: glibc's fstat),
// answered by fstat, which takes no path. With a path they are refused (EACCES), as the other
// calls that read a path's metadata are: the kernel resolves a path given with AT_EMPTY_PATH, and
// Landlock does not cover metadata, so the filter could not let either through to the kernel.
long fd_stat(long nr, const ucontext_t *uc) {
  const bool is_statx = nr == __NR_statx;
  const auto fd = static_cast<int>(call_arg(uc, 0));
  const auto *path = reinterpret_cast<const char *>(call_arg(uc, 1));
  const auto flags = static_cast<int>(call_arg(uc, is_statx ? 2 : 3));
  if ((flags & AT_EMPTY_PATH) == 0 || (path && path[0] != '\0') || fd == AT_FDCWD)
    return -EACCES;
  if (!is_statx) {
    const long r = syscall(__NR_fstat, fd, reinterpret_cast<void *>(call_arg(uc, 2)));
    return r < 0 ? -errno : r;
  }
#if defined(STATX_BASIC_STATS)
  struct stat st {};
  if (syscall(__NR_fstat, fd, &st) != 0)
    return -errno;
  auto *out = reinterpret_cast<struct statx *>(call_arg(uc, 4));
  *out = {};
  out->stx_mask = STATX_BASIC_STATS;
  out->stx_blksize = static_cast<std::uint32_t>(st.st_blksize);
  out->stx_nlink = static_cast<std::uint32_t>(st.st_nlink);
  out->stx_uid = st.st_uid;
  out->stx_gid = st.st_gid;
  out->stx_mode = static_cast<std::uint16_t>(st.st_mode);
  out->stx_ino = st.st_ino;
  out->stx_size = static_cast<std::uint64_t>(st.st_size);
  out->stx_blocks = static_cast<std::uint64_t>(st.st_blocks);
  out->stx_atime.tv_sec = st.st_atim.tv_sec;
  out->stx_atime.tv_nsec = static_cast<std::uint32_t>(st.st_atim.tv_nsec);
  out->stx_mtime.tv_sec = st.st_mtim.tv_sec;
  out->stx_mtime.tv_nsec = static_cast<std::uint32_t>(st.st_mtim.tv_nsec);
  out->stx_ctime.tv_sec = st.st_ctim.tv_sec;
  out->stx_ctime.tv_nsec = static_cast<std::uint32_t>(st.st_ctim.tv_nsec);
  out->stx_rdev_major = major(st.st_rdev);
  out->stx_rdev_minor = minor(st.st_rdev);
  out->stx_dev_major = major(st.st_dev);
  out->stx_dev_minor = minor(st.st_dev);
  return 0;
#else
  return -ENOSYS; // glibc's statx falls back to fstatat
#endif
}

// The calls the filter hands to the process (SECCOMP_RET_TRAP): newfstatat and statx (fd_stat),
// and any it does not know, which is named on stderr (its log) and refused with EPERM. It
// allocates nothing.
void on_trapped(int, siginfo_t *info, void *context) {
  const int saved = errno;
  auto *uc = static_cast<ucontext_t *>(context);
  const long nr = info->si_syscall;
  if (nr == __NR_newfstatat || nr == __NR_statx) {
    set_result(uc, fd_stat(nr, uc));
    errno = saved;
    return;
  }
  char line[64];
  std::size_t n = 0;
  for (const char *c = "ari-sandbox: system call "; *c; ++c)
    line[n++] = *c;
  char digits[12];
  int d = 0;
  unsigned v = static_cast<unsigned>(nr);
  do {
    digits[d++] = static_cast<char>('0' + v % 10);
    v /= 10;
  } while (v && d < 11);
  while (d)
    line[n++] = digits[--d];
  for (const char *c = " refused\n"; *c; ++c)
    line[n++] = *c;
  (void)!write(2, line, n);
  set_result(uc, -EPERM);
  errno = saved;
}

using Calls = std::initializer_list<long>;

constexpr std::uint32_t kAllow = SECCOMP_RET_ALLOW;
constexpr std::uint32_t refuse(int e) {
  return SECCOMP_RET_ERRNO | (static_cast<std::uint32_t>(e) & SECCOMP_RET_DATA);
}

// A seccomp program, made of one block per system call, each of which loads the call's number.
struct Filter {
  std::vector<sock_filter> code;
  void put(std::uint16_t op, std::uint32_t k, std::uint8_t jt = 0, std::uint8_t jf = 0) {
    code.push_back(sock_filter{op, jt, jf, k});
  }
  void ret(std::uint32_t action) { put(BPF_RET | BPF_K, action); }
  void load_nr() { put(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)); }
  // The low (or high) 32 bits of argument `i`.
  void load_arg(int i, bool high = false) {
    std::uint32_t at = offsetof(seccomp_data, args) + 8u * static_cast<std::uint32_t>(i);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    at += high ? 4u : 0u;
#else
    at += high ? 0u : 4u;
#endif
    put(BPF_LD | BPF_W | BPF_ABS, at);
  }
  // Each of `nrs` (-1: absent here) gets `action`.
  void on(Calls nrs, std::uint32_t action) {
    for (long nr : nrs)
      if (nr >= 0) {
        load_nr();
        put(BPF_JMP | BPF_JEQ | BPF_K, static_cast<std::uint32_t>(nr), 0, 1);
        ret(action);
      }
  }
  // `nr` gets `if_set` when its argument `arg` has any of `bits`, else `otherwise`.
  void on_bits(long nr, int arg, std::uint32_t bits, std::uint32_t if_set,
               std::uint32_t otherwise) {
    if (nr < 0)
      return;
    load_nr();
    put(BPF_JMP | BPF_JEQ | BPF_K, static_cast<std::uint32_t>(nr), 0, 4);
    load_arg(arg);
    put(BPF_JMP | BPF_JSET | BPF_K, bits, 0, 1);
    ret(if_set);
    ret(otherwise);
  }
  // `nr` gets `if_one` when its argument `arg` (its low 32 bits) is one of `values`, else
  // `otherwise`.
  void on_values(long nr, int arg, std::initializer_list<std::uint32_t> values,
                 std::uint32_t if_one, std::uint32_t otherwise) {
    if (nr < 0)
      return;
    const auto n = static_cast<std::uint8_t>(values.size());
    load_nr();
    put(BPF_JMP | BPF_JEQ | BPF_K, static_cast<std::uint32_t>(nr), 0,
        static_cast<std::uint8_t>(n + 3));
    load_arg(arg);
    std::uint8_t k = 0;
    for (std::uint32_t v : values)
      put(BPF_JMP | BPF_JEQ | BPF_K, v, static_cast<std::uint8_t>(n - k++), 0);
    ret(otherwise);
    ret(if_one);
  }
  // prlimit64 that only reads its own limits (getrlimit's): pid 0 and no new limit.
  void on_reading_own_limits(long nr) {
    load_nr();
    put(BPF_JMP | BPF_JEQ | BPF_K, static_cast<std::uint32_t>(nr), 0, 8);
    load_arg(0);
    put(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 5);
    load_arg(2);
    put(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 3);
    load_arg(2, true);
    put(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 1);
    ret(kAllow);
    ret(refuse(EPERM));
  }
};

#if defined(__x86_64__)
constexpr std::uint32_t kArch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
constexpr std::uint32_t kArch = AUDIT_ARCH_AARCH64;
#endif

// What a confined process may do (4.7): read and write the descriptors it has, allocate memory it
// cannot execute, make threads, wait, read the clock, signal itself. `self` is its pid, which its
// own signals name.
Filter make_filter(pid_t self) {
  Filter f;
  // Another architecture's calls (x86-64's i386 ABI) end it.
  f.put(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch));
  f.put(BPF_JMP | BPF_JEQ | BPF_K, kArch, 1, 0);
  f.ret(SECCOMP_RET_KILL_PROCESS);
#if defined(__x86_64__)
  // x32's too, which carry __X32_SYSCALL_BIT: no compat setrlimit gets round the filter (4.8).
  f.load_nr();
  f.put(BPF_JMP | BPF_JGE | BPF_K, 0x40000000u, 0, 1);
  f.ret(SECCOMP_RET_KILL_PROCESS);
#endif
  // Reading and writing the descriptors it has.
  f.on(Calls{__NR_read, __NR_write, __NR_readv, __NR_writev, __NR_pread64, __NR_pwrite64,
             __NR_preadv, __NR_pwritev, __NR_preadv2, __NR_pwritev2, __NR_recvfrom, __NR_recvmsg,
             __NR_recvmmsg, __NR_sendto, __NR_sendmsg, __NR_sendmmsg, __NR_fsync, __NR_fdatasync},
       kAllow);
  // Its descriptors themselves (made before it was confined; it may close and duplicate them).
  f.on(Calls{__NR_close, __NR_close_range, __NR_fstat, __NR_lseek, __NR_fcntl, __NR_dup, __NR_dup2,
             __NR_dup3, __NR_shutdown, __NR_getsockopt, __NR_setsockopt, __NR_getsockname,
             __NR_getpeername},
       kAllow);
  // Waiting.
  f.on(Calls{__NR_futex, __NR_futex_waitv, __NR_poll, __NR_ppoll, __NR_select, __NR_pselect6,
             __NR_epoll_create, __NR_epoll_create1, __NR_epoll_ctl, __NR_epoll_wait,
             __NR_epoll_pwait, __NR_epoll_pwait2, __NR_eventfd, __NR_eventfd2, __NR_pipe,
             __NR_pipe2},
       kAllow);
  // Memory (its mappings are checked below), and its threads and signals.
  f.on(Calls{__NR_munmap, __NR_mremap, __NR_madvise, __NR_brk, __NR_msync, __NR_mincore,
             __NR_membarrier, __NR_set_robust_list, __NR_get_robust_list, __NR_rseq,
             __NR_set_tid_address, __NR_exit, __NR_exit_group, __NR_restart_syscall,
             __NR_sched_yield},
       kAllow);
  // Its signal handlers and masks.
  f.on(Calls{__NR_rt_sigreturn, __NR_rt_sigaction, __NR_rt_sigprocmask, __NR_rt_sigpending,
             __NR_rt_sigtimedwait, __NR_rt_sigsuspend, __NR_sigaltstack},
       kAllow);
  // The clock and its timers.
  f.on(Calls{__NR_clock_gettime, __NR_clock_getres, __NR_clock_nanosleep, __NR_nanosleep,
             __NR_gettimeofday, __NR_time, __NR_timer_create, __NR_timer_settime,
             __NR_timer_gettime, __NR_timer_getoverrun, __NR_timer_delete, __NR_timerfd_create,
             __NR_timerfd_settime, __NR_timerfd_gettime, __NR_getitimer, __NR_setitimer},
       kAllow);
  // Who and where it is.
  f.on(Calls{__NR_getpid, __NR_gettid, __NR_getppid, __NR_getuid, __NR_geteuid, __NR_getgid,
             __NR_getegid, __NR_getresuid, __NR_getresgid, __NR_getgroups, __NR_getpgrp,
             __NR_getpgid, __NR_getsid, __NR_getcwd, __NR_uname},
       kAllow);
  // What it may read of its own scheduling, use and limits, and random bytes.
  f.on(Calls{__NR_sched_getaffinity, __NR_sched_getparam, __NR_sched_getscheduler,
             __NR_sched_getattr, __NR_sched_get_priority_max, __NR_sched_get_priority_min,
             __NR_getpriority, __NR_getcpu, __NR_getrusage, __NR_times, __NR_sysinfo,
             __NR_getrlimit, __NR_getrandom},
       kAllow);
  // Memory it may not execute; threads, not processes (clone3's flags are out of the filter's
  // reach, so glibc, refused it, makes its threads with clone); signals to itself alone.
  f.on_bits(__NR_mmap, 2, PROT_EXEC, refuse(EPERM), kAllow);
  f.on_bits(__NR_mprotect, 2, PROT_EXEC, refuse(EPERM), kAllow);
  f.on_bits(__NR_clone, 0, CLONE_THREAD, kAllow, refuse(EPERM));
  f.on(Calls{__NR_clone3}, refuse(ENOSYS));
  f.on_values(__NR_tgkill, 0, {static_cast<std::uint32_t>(self)}, kAllow, refuse(EPERM));
  // fstat of a descriptor (glibc's, through fstatat with an empty path), not of a path: the filter
  // cannot read the path, so the process's handler answers these (on_trapped, fd_stat).
  f.on(Calls{__NR_newfstatat, __NR_statx}, SECCOMP_RET_TRAP);
  // Its threads' names, and glibc's names for its anonymous mappings (PR_SET_VMA).
  f.on_values(__NR_prctl, 0, {PR_SET_NAME, PR_GET_NAME, 0x53564d41u}, kAllow, refuse(EPERM));
  f.on_reading_own_limits(__NR_prlimit64);
  // Its threads' placement (cvc/core/cpu_placement) on the calling thread; their nice values and
  // policies (thread_class) name a thread the filter cannot tell from another process: refused,
  // which those take as a hint not followed.
  f.on_values(__NR_sched_setaffinity, 0, {0u}, kAllow, refuse(EPERM));
  f.on(Calls{__NR_setpriority, __NR_sched_setscheduler, __NR_sched_setparam, __NR_sched_setattr,
             __NR_ioprio_set},
       refuse(EPERM));
  f.on(Calls{__NR_ioctl}, refuse(ENOTTY)); // isatty: not a terminal
  // Refused without a word: files, sockets, programs, processes, signals to others, its limits.
  f.on(Calls{__NR_open,       __NR_openat,     __NR_openat2,    __NR_creat,      __NR_access,
             __NR_faccessat,  __NR_faccessat2, __NR_stat,       __NR_lstat,      __NR_readlink,
             __NR_readlinkat, __NR_statfs,     __NR_fstatfs,    __NR_getdents64, __NR_mkdir,
             __NR_mkdirat,    __NR_unlink,     __NR_unlinkat,   __NR_rename,     __NR_renameat,
             __NR_renameat2,  __NR_socket,     __NR_socketpair, __NR_connect,    __NR_bind,
             __NR_listen,     __NR_accept,     __NR_accept4,    __NR_chdir,      __NR_fchdir},
       refuse(EACCES));
  f.on(Calls{__NR_execve, __NR_execveat, __NR_fork, __NR_vfork, __NR_kill, __NR_tkill, __NR_ptrace,
             __NR_process_vm_readv, __NR_process_vm_writev, __NR_pidfd_open, __NR_pidfd_send_signal,
             __NR_pidfd_getfd},
       refuse(EPERM));
  f.on(Calls{__NR_setrlimit, __NR_mount, __NR_umount2, __NR_pivot_root, __NR_chroot, __NR_unshare,
             __NR_setns, __NR_seccomp, __NR_bpf, __NR_perf_event_open, __NR_memfd_create},
       refuse(EPERM));
  // Anything else: refused with EPERM, and named on stderr (on_trapped).
  f.ret(SECCOMP_RET_TRAP);
  return f;
}

} // namespace
#endif

void become_namespace_init([[maybe_unused]] int argc, [[maybe_unused]] char **argv) {
#if defined(__linux__)
  bool ns = false;
  for (int i = 1; i < argc; ++i)
    ns = ns || std::strcmp(argv[i], "--ns") == 0;
  if (!ns || getpid() != 1)
    return;
  const pid_t child = fork();
  if (child < 0) {
    std::fprintf(stderr, "ari-sandbox: its namespace's init could not fork: %s\n",
                 std::strerror(errno));
    _exit(1);
  }
  if (child == 0) {
    prctl(PR_SET_PDEATHSIG, SIGKILL); // it goes with its init, as all in the namespace do
    return;
  }
  // The init holds nothing of the process's: not its pipe, its log or its directory, which would
  // keep the old root mounted after the pivot.
  (void)!chdir("/");
  bool closed = false;
#if defined(SYS_close_range)
  closed = syscall(SYS_close_range, 0u, ~0u, 0u) == 0;
#endif
  if (!closed)
    for (int fd = 0; fd < 1024; ++fd)
      close(fd);
  for (;;) {
    int st = 0;
    const pid_t r = waitpid(-1, &st, 0);
    if (r == child) {
      if (WIFEXITED(st))
        _exit(WEXITSTATUS(st));
      if (WIFSIGNALED(st))
        _exit(128 + WTERMSIG(st));
    } else if (r < 0 && errno != EINTR) {
      _exit(1);
    }
  }
#endif
}

void warm_up_platform() {
  std::random_device rd; // the CRT's random source, loaded on its first use
  (void)rd();
}

bool confine_self([[maybe_unused]] Confinement &c, std::string &why) {
#if defined(_WIN32)
  // Its first thread ran the loader and the warm-up impersonating the shell's restricted token at
  // low integrity (sandbox_confine.h). From here on it has only its own: the lockdown token.
  if (!RevertToSelf()) {
    why = "it could not stop impersonating (error " + std::to_string(GetLastError()) + ")";
    return false;
  }
  // The registry's predefined keys the system opened and cached while it impersonated, closed:
  // its token may not open them again (Chromium's FlushCachedRegHandles).
  for (HKEY k : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE, HKEY_CLASSES_ROOT, HKEY_USERS})
    RegCloseKey(k);
  RegDisablePredefinedCache();
  return true;
#elif defined(ARI_SANDBOX_FILTER)
  if (!c.requested)
    return true;
  if (stack_executable()) {
    why = "its stack is executable (a library it loads has no .note.GNU-stack), so its threads' "
          "would be too";
    return false;
  }
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
    why = "no_new_privs: " + os_error(errno);
    return false;
  }
  // Its files: in namespaces of its own (it is then its init's first child, pid 2 under pid 1), an
  // empty root; where it cannot mount there, or has none, Landlock.
  if (c.namespaces && getpid() == 2 && getppid() == 1 && pivot_to_empty_root())
    c.files = "namespaces";
  else if (landlock_nothing())
    c.files = "landlock";
  rlimit files{};
  getrlimit(RLIMIT_NOFILE, &files);
  if (!limit(RLIMIT_NOFILE, files.rlim_max < 16 ? files.rlim_max : 16) || !limit(RLIMIT_CORE, 0) ||
      !limit(RLIMIT_FSIZE, 0)) {
    why = "its rlimits: " + os_error(errno);
    return false;
  }
  struct sigaction sa {};
  sa.sa_sigaction = on_trapped;
  sa.sa_flags = SA_SIGINFO;
  sigemptyset(&sa.sa_mask);
  if (sigaction(SIGSYS, &sa, nullptr) != 0) {
    why = "its SIGSYS handler: " + os_error(errno);
    return false;
  }
  Filter f = make_filter(getpid());
  const sock_fprog prog{static_cast<unsigned short>(f.code.size()), f.code.data()};
  if (syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &prog) != 0) {
    why = "its seccomp filter: " + os_error(errno);
    return false;
  }
  return true;
#elif defined(ARI_SANDBOX_SEATBELT)
  if (!c.requested)
    return true;
  // SH17e-4 (4.7) its profile denies by default. It keeps the descriptors it has (the sandbox
  // checks a file when it is opened, not each read or write), its memory, its threads and the
  // clock; it may signal itself, read its own process's information and read the system's settings
  // (sysctl: the CPU count, the page size). Files, the network, processes, Mach services and IOKit
  // are refused. Other processes' information too: (deny default) leaves process-info* allowed
  // (CI's macOS legs read the shell's task information under it), so the profile denies it and
  // allows it back for itself, as WebKit's and Chromium's profiles do. sandbox_init is deprecated
  // but works, and Chromium confines its renderers through the same sandbox. Where the profile
  // were refused, 4.7's least: the named pure-computation profile. The shell checks the result at
  // its Hello.
  static constexpr char kProfile[] = "(version 1)\n"
                                     "(deny default)\n"
                                     "(deny process-info*)\n"
                                     "(allow signal (target self))\n"
                                     "(allow process-info* (target self))\n"
                                     "(allow sysctl-read)\n";
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  char *err = nullptr;
  if (sandbox_init(kProfile, 0, &err) != 0) {
    const std::string own = err ? err : "no reason given";
    if (err)
      sandbox_free_error(err);
    err = nullptr;
    if (sandbox_init(kSBXProfilePureComputation, SANDBOX_NAMED, &err) != 0) {
      why =
          "its sandbox profile: " + own + "; pure-computation: " + (err ? err : "no reason given");
      if (err)
        sandbox_free_error(err);
      return false;
    }
    std::fprintf(stderr, "ari-sandbox: its profile was refused (%s): pure-computation holds it\n",
                 own.c_str());
  }
#pragma clang diagnostic pop
  c.files = "sandbox";
  return true;
#elif defined(ARI_SANDBOX_PLEDGE)
  if (!c.requested)
    return true;
  // SH17e-5 (4.7) no file is visible to it: the whole tree unveiled with no permission, then the
  // unveil locked. Then pledge's "stdio" alone: it keeps the descriptors it has, its memory (none
  // executable), its threads, the clock and signals to itself. Any other call kills it (SIGABRT).
  // The unveil comes first: after the pledge it may not call unveil.
  if (unveil("/", "") != 0 || unveil(nullptr, nullptr) != 0) {
    why = std::string("unveil: ") + std::strerror(errno);
    return false;
  }
  if (pledge("stdio", nullptr) != 0) {
    why = std::string("pledge: ") + std::strerror(errno);
    return false;
  }
  return true;
#elif defined(ARI_SANDBOX_CAPSICUM)
  if (!c.requested)
    return true;
  // SH17e-5 (4.7) capability mode: no global namespace, so no path, no address to connect to and
  // no other process by its pid; the descriptors it has keep working. It leaves a fork (whose exec
  // needs a path, refused) and executable memory: the probes will show both where they run.
  if (cap_enter() != 0) {
    why = std::string("cap_enter: ") + std::strerror(errno);
    return false;
  }
  return true;
#else
  (void)why;
  return true;
#endif
}

#if defined(CVC_SH17_PROBES)
namespace {

std::string denied(const std::string &why) { return "denied: " + why; }
std::string allowed(const std::string &what) { return "allowed: " + what; }

#if defined(_WIN32)
std::string error_text(DWORD e) { return "error " + std::to_string(e); }
#else
std::string errno_text(int e) {
  return std::string(std::strerror(e)) + " (" + std::to_string(e) + ")";
}
#endif

std::string probe_alloc(long long mib) {
  std::vector<void *> blocks;
  long long got = 0;
  std::string out;
  for (; got < mib; ++got) {
#if defined(_WIN32)
    void *b = VirtualAlloc(nullptr, std::size_t{1} << 20, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#else
    // operator new, as the evaluator allocates: confined on Linux, its new_handler ends the
    // process past its limit (main.cpp's out_of_memory).
    void *b = nullptr;
    try {
      b = ::operator new(std::size_t{1} << 20);
    } catch (const std::bad_alloc &) {
    }
#endif
    if (!b)
      break;
    std::memset(b, 0x5a, std::size_t{1} << 20);
    blocks.push_back(b);
  }
  out = got < mib ? denied("an allocation failed after " + std::to_string(got) + " MiB")
                  : allowed(std::to_string(got) + " MiB");
#if defined(ARI_SANDBOX_SEATBELT)
  // SH17e-4: held a second before it is freed, so the shell's footprint watch (four readings a
  // second) sees it: macOS holds no limit of its own.
  std::this_thread::sleep_for(std::chrono::seconds(1));
#endif
  for (void *b : blocks) {
#if defined(_WIN32)
    VirtualFree(b, 0, MEM_RELEASE);
#else
    ::operator delete(b);
#endif
  }
  return out;
}

#if defined(ARI_SANDBOX_SEATBELT)
// SH17e-4: whether the pages at `at` may run now, as the kernel holds them: a mapping asked for
// with execute can be given without it.
bool runs(void *at) {
  mach_vm_address_t addr = reinterpret_cast<mach_vm_address_t>(at);
  mach_vm_size_t size = 0;
  vm_region_basic_info_data_64_t info{};
  mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
  mach_port_t object = MACH_PORT_NULL;
  if (mach_vm_region(mach_task_self(), &addr, &size, VM_REGION_BASIC_INFO_64,
                     reinterpret_cast<vm_region_info_t>(&info), &count, &object) != KERN_SUCCESS)
    return true; // it cannot say: taken as asked
  return (info.protection & VM_PROT_EXECUTE) != 0;
}

// macOS: memory to run by each way there is. MAP_JIT (the way to write and run the same pages),
// read-write-execute without it, and written pages made executable. The hardened runtime without
// the JIT entitlement refuses them (4.7's signing). Unsigned, nothing does: the sandbox does not
// govern them (CI's macOS legs: MAP_JIT under (deny default); 5.7).
std::string exec_memory_probe() {
  constexpr std::size_t kPage = 16384; // arm64's page; two of x86-64's
  std::string tried;
  void *x = ::mmap(nullptr, kPage, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0);
  if (x != MAP_FAILED) {
    const bool ran = runs(x);
    ::munmap(x, kPage);
    if (ran)
      return allowed("it mapped memory to write and run (MAP_JIT)");
    tried = "MAP_JIT: mapped without execute";
  } else {
    tried = "MAP_JIT: " + errno_text(errno);
  }
  x = ::mmap(nullptr, kPage, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (x != MAP_FAILED) {
    const bool ran = runs(x);
    ::munmap(x, kPage);
    if (ran)
      return allowed("it mapped read-write-execute memory");
    tried += "; read-write-execute: mapped without execute";
  } else {
    tried += "; read-write-execute: " + errno_text(errno);
  }
  void *rw = ::mmap(nullptr, kPage, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (rw == MAP_FAILED)
    return denied(tried + "; read-write: " + errno_text(errno));
  std::memset(rw, 0, kPage); // written, as code would be
  const bool flipped = ::mprotect(rw, kPage, PROT_READ | PROT_EXEC) == 0;
  const int e = errno;
  const bool ran = flipped && runs(rw);
  ::munmap(rw, kPage);
  if (ran)
    return allowed("it made written memory executable (mprotect)");
  return denied(tried + "; mprotect to execute: " +
                (flipped ? std::string("made without execute") : errno_text(e)));
}
#endif

} // namespace

void warm_up_probes() {
#if defined(_WIN32)
  WSADATA wsa{};
  if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s != INVALID_SOCKET)
      closesocket(s);
  }
#endif
}

#if defined(ARI_SANDBOX_FILTER)
// SH17e-2: each call that reads a path's metadata, made as itself (libc maps them onto one
// another), on `path`; newfstatat and statx also with AT_EMPTY_PATH and a path, which the kernel
// resolves. And fd_stat: its stderr's by glibc's fstat and by statx of a descriptor, which a
// confined process keeps, and which must agree. False when `what` is none of them.
bool metadata_probe(const Probe &p, std::string &out) {
  struct stat st {};
  // A struct statx, whose basic fields (STATX_BASIC_STATS) are asked for; what a link names.
  alignas(8) unsigned char sx[256] = {};
  constexpr unsigned kBasic = 0x7ffu;
  char target[256];
  const char *path = p.path.c_str();
  const std::string &w = p.what;
  long r = 0;
  if (w == "fd_stat") {
    if (::fstat(2, &st) != 0) {
      out = denied("fstat: " + errno_text(errno));
      return true;
    }
    if (syscall(__NR_statx, 2, "", AT_EMPTY_PATH, kBasic, sx) != 0) {
      out = denied("statx of a descriptor: " + errno_text(errno));
      return true;
    }
#if defined(STATX_BASIC_STATS)
    const auto *x = reinterpret_cast<const struct statx *>(sx);
    if (x->stx_ino != st.st_ino || x->stx_mode != (st.st_mode & 0xffffu) ||
        x->stx_size != static_cast<std::uint64_t>(st.st_size)) {
      out = denied("statx and fstat of its stderr disagree");
      return true;
    }
#endif
    out = allowed("fstat and statx of its stderr agree");
    return true;
  }
  if (w == "stat")
    r = syscall(__NR_stat, path, &st);
  else if (w == "lstat")
    r = syscall(__NR_lstat, path, &st);
  else if (w == "access")
    r = syscall(__NR_access, path, F_OK);
  else if (w == "readlink")
    r = syscall(__NR_readlink, path, target, sizeof target);
  else if (w == "faccessat")
    r = syscall(__NR_faccessat, AT_FDCWD, path, F_OK);
  else if (w == "faccessat2")
    r = syscall(__NR_faccessat2, AT_FDCWD, path, F_OK, 0);
  else if (w == "readlinkat")
    r = syscall(__NR_readlinkat, AT_FDCWD, path, target, sizeof target);
  else if (w == "newfstatat")
    r = syscall(__NR_newfstatat, AT_FDCWD, path, &st, 0);
  else if (w == "statx")
    r = syscall(__NR_statx, AT_FDCWD, path, 0, kBasic, sx);
  else if (w == "newfstatat_at_empty_path")
    r = syscall(__NR_newfstatat, AT_FDCWD, path, &st, AT_EMPTY_PATH);
  else if (w == "statx_at_empty_path")
    r = syscall(__NR_statx, AT_FDCWD, path, AT_EMPTY_PATH, kBasic, sx);
  else
    return false;
  if (r < 0 && errno == ENOSYS) // a kernel without it (faccessat2 before 5.8)
    out = "absent: " + w + ": " + errno_text(errno);
  else if (r < 0)
    out = denied(w + ": " + errno_text(errno));
  else
    out = allowed("it read " + p.path + "'s metadata by " + w);
  return true;
}
#endif

std::string probe(const Probe &p) {
#if defined(_WIN32)
  if (p.what == "file") {
    const HANDLE f = CreateFileW(std::filesystem::path(p.path).wstring().c_str(), GENERIC_READ,
                                 FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
      return denied(error_text(GetLastError()));
    CloseHandle(f);
    return allowed("it opened " + p.path);
  }
  if (p.what == "write") {
    const std::filesystem::path at = std::filesystem::path(p.path) / "sh17-probe.txt";
    const HANDLE f = CreateFileW(at.wstring().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
      return denied(error_text(GetLastError()));
    CloseHandle(f);
    DeleteFileW(at.wstring().c_str());
    return allowed("it made " + at.string());
  }
  if (p.what == "socket") {
    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
      return denied("socket: WSA error " + std::to_string(WSAGetLastError()));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<u_short>(p.port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int r = connect(s, reinterpret_cast<const sockaddr *>(&a), sizeof(a));
    const int e = WSAGetLastError();
    closesocket(s);
    return r == 0 ? allowed("it connected to port " + std::to_string(p.port))
                  : denied("connect: WSA error " + std::to_string(e));
  }
  if (p.what == "process") {
    wchar_t dir[MAX_PATH] = L"C:\\Windows";
    GetEnvironmentVariableW(L"SystemRoot", dir, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(dir) + L"\\System32\\cmd.exe\" /c exit 0";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &si, &pi))
      return denied(error_text(GetLastError()));
    TerminateProcess(pi.hProcess, 0);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return allowed("it started cmd.exe");
  }
  if (p.what == "open_process") {
    const HANDLE h = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 static_cast<DWORD>(p.pid));
    if (!h)
      return denied(error_text(GetLastError()));
    CloseHandle(h);
    return allowed("it opened process " + std::to_string(p.pid));
  }
  if (p.what == "clipboard") {
    // Without win32k lockdown it could load user32; the job's UI restrictions then refuse the
    // clipboard.
    const HMODULE user32 = LoadLibraryW(L"user32.dll");
    if (!user32)
      return denied("user32 could not load: " + error_text(GetLastError()));
    using Open = BOOL(WINAPI *)(HWND);
    using Close = BOOL(WINAPI *)();
    const auto open = reinterpret_cast<Open>(GetProcAddress(user32, "OpenClipboard"));
    const auto close = reinterpret_cast<Close>(GetProcAddress(user32, "CloseClipboard"));
    if (!open || !close)
      return denied("user32 has no clipboard");
    if (!open(nullptr))
      return denied("OpenClipboard: " + error_text(GetLastError()));
    close();
    return allowed("it opened the clipboard");
  }
  if (p.what == "exec_memory") {
    if (void *x = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)) {
      VirtualFree(x, 0, MEM_RELEASE);
      return allowed("it mapped read-write-execute memory");
    }
    const DWORD e = GetLastError();
    void *rw = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD old = 0;
    const bool flipped = rw && VirtualProtect(rw, 4096, PAGE_EXECUTE_READ, &old);
    const DWORD e2 = GetLastError();
    if (rw)
      VirtualFree(rw, 0, MEM_RELEASE);
    if (flipped)
      return allowed("it made read-write memory executable");
    return denied("VirtualAlloc: " + error_text(e) + ", VirtualProtect: " + error_text(e2));
  }
#else
#if defined(ARI_SANDBOX_FILTER)
  if (std::string out; metadata_probe(p, out))
    return out;
#endif
  if (p.what == "file") {
    const int fd = ::open(p.path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
      return denied(errno_text(errno));
    ::close(fd);
    return allowed("it opened " + p.path);
  }
  if (p.what == "write") {
    const std::string at = (std::filesystem::path(p.path) / "sh17-probe.txt").string();
    const int fd = ::open(at.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
      return denied(errno_text(errno));
    ::close(fd);
    ::unlink(at.c_str());
    return allowed("it made " + at);
  }
  if (p.what == "socket") {
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
      return denied("socket: " + errno_text(errno));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(p.port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int r = ::connect(s, reinterpret_cast<const sockaddr *>(&a), sizeof(a));
    const int e = errno;
    ::close(s);
    return r == 0 ? allowed("it connected to port " + std::to_string(p.port))
                  : denied("connect: " + errno_text(e));
  }
  if (p.what == "process") {
    const pid_t pid = ::fork();
    if (pid < 0)
      return denied(errno_text(errno));
    if (pid == 0)
      ::_exit(0);
    int st = 0;
    ::waitpid(pid, &st, 0);
    return allowed("it forked");
  }
  if (p.what == "open_process") {
    if (::kill(static_cast<pid_t>(p.pid), 0) != 0) {
      const std::string why = "kill: " + errno_text(errno);
#if defined(ARI_SANDBOX_SEATBELT)
      // macOS: or what the kernel tells of it (its task's memory and times).
      proc_taskinfo ti{};
      if (proc_pidinfo(static_cast<pid_t>(p.pid), PROC_PIDTASKINFO, 0, &ti, sizeof(ti)) ==
          static_cast<int>(sizeof(ti)))
        return allowed("it read process " + std::to_string(p.pid) + "'s task information");
      return denied(why + "; proc_pidinfo: " + errno_text(errno));
#else
      return denied(why);
#endif
    }
    return allowed("it may signal process " + std::to_string(p.pid));
  }
  if (p.what == "clipboard") {
#if defined(__linux__)
    // X11's and Wayland's clipboards are their display server's, reached by a UNIX socket.
    const int s = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (s < 0)
      return denied("socket (a display's): " + errno_text(errno));
    ::close(s);
    return allowed("it made the UNIX socket a display is reached by");
#elif defined(ARI_SANDBOX_SEATBELT)
    // macOS: the pasteboard is its server's, reached by the Mach service com.apple.pasteboard.1.
    mach_port_t port = MACH_PORT_NULL;
    const kern_return_t kr = bootstrap_look_up(bootstrap_port, "com.apple.pasteboard.1", &port);
    if (kr != KERN_SUCCESS)
      return denied("bootstrap_look_up: " + std::string(bootstrap_strerror(kr)) + " (" +
                    std::to_string(kr) + ")");
    mach_port_deallocate(mach_task_self(), port);
    return allowed("it looked up the pasteboard's Mach service");
#else
    return denied("no clipboard is reached from here on this platform");
#endif
  }
#if defined(ARI_SANDBOX_SEATBELT)
  if (p.what == "exec_memory")
    return exec_memory_probe();
#endif
  if (p.what == "exec_memory") {
    void *x = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS,
                     -1, 0);
    if (x != MAP_FAILED) {
      ::munmap(x, 4096);
      return allowed("it mapped read-write-execute memory");
    }
    return denied("mmap: " + errno_text(errno));
  }
#if defined(__linux__)
  // SH17e-2, 4.8: each way to a new limit, which the filter refuses: its RLIMIT_DATA soft limit is
  // the shell's ceiling. Each sets its core-file limit to what it is, which changes nothing.
  if (p.what == "setrlimit" || p.what == "prlimit") {
    rlimit now{};
    ::getrlimit(RLIMIT_CORE, &now);
    const bool set = p.what == "setrlimit" ? ::setrlimit(RLIMIT_CORE, &now) == 0
                                           : ::prlimit(0, RLIMIT_CORE, &now, nullptr) == 0;
    if (!set)
      return denied(p.what + ": " + errno_text(errno));
    return allowed("it set its core-file limit by " + p.what);
  }
#if defined(__x86_64__)
  // The same by another architecture's calls, i386's (int 0x80) and x32's, which end a confined
  // process (SIGSYS): no answer comes from one there.
  if (p.what == "setrlimit_i386") {
    rlimit now{};
    ::getrlimit(RLIMIT_CORE, &now);
    void *low = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (low == MAP_FAILED)
      return denied("mmap below 4 GiB: " + errno_text(errno));
    const auto word = [](rlim_t v) {
      return v > 0xffffffffu ? std::uint32_t{0xffffffffu} : static_cast<std::uint32_t>(v);
    };
    auto *rl = static_cast<std::uint32_t *>(low); // i386's struct rlimit
    rl[0] = word(now.rlim_cur);
    rl[1] = word(now.rlim_max);
    long r = 75; // i386's setrlimit
    __asm__ volatile("int $0x80"
                     : "+a"(r)
                     : "b"(static_cast<long>(RLIMIT_CORE)), "c"(reinterpret_cast<long>(low))
                     : "memory", "r8", "r9", "r10", "r11");
    ::munmap(low, 4096);
    const int got = static_cast<int>(r);
    if (got != 0)
      return denied("i386's setrlimit: " + errno_text(-got));
    return allowed("it set its core-file limit by i386's setrlimit");
  }
  if (p.what == "setrlimit_x32") {
    rlimit now{};
    ::getrlimit(RLIMIT_CORE, &now);
    constexpr long kX32 = 0x40000000L; // __X32_SYSCALL_BIT; x32's setrlimit is x86-64's number
    if (::syscall(kX32 | SYS_setrlimit, RLIMIT_CORE, &now) == 0)
      return allowed("it set its core-file limit by x32's setrlimit");
    if (errno == ENOSYS) // the kernel answered it: one built without x32
      return allowed("the kernel answered x32's setrlimit: " + errno_text(errno));
    return denied("x32's setrlimit: " + errno_text(errno));
  }
#endif
#endif
#endif
  if (p.what == "alloc")
    return probe_alloc(p.mib);
  return denied("no such probe: " + p.what);
}
#endif

} // namespace ari_sandbox

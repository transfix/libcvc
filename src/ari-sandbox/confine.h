/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// confine.h — the OS sandbox, ari-sandbox's side (docs/roadmap/ARIADNE_SHELL_SH17.md 4.2, 4.7;
// SH17e). The shell's side is src/cvc/ariadne/sandbox_confine.h.
//
// A confined process may only read and write its pipes, allocate memory up to its cap, make
// threads and read the clock (4.7). So it loads, before it is confined, everything it would load
// on first use (warm_up_platform), and then drops what its warm-up ran with (confine_self), before
// its Hello. The shell checks the result from outside.
#ifndef ARI_SANDBOX_CONFINE_H
#define ARI_SANDBOX_CONFINE_H

#include <string>

namespace ari_sandbox {

// Linux (SH17e-2), first thing in main: started in namespaces of its own (`--ns`), ari-sandbox is
// its PID namespace's init. It forks the process that runs, which returns from here; the init
// closes every descriptor, waits for it and exits as it did, or 128 plus the signal that ended it
// (an init cannot die of a signal it raised itself), so the shell sees why it stopped. Elsewhere,
// and when it was not told `--ns`, it returns at once.
void become_namespace_init(int argc, char **argv);

// What a library loads on first use and could not load once it is confined: the CRT's random
// source (bcryptprimitives on Windows).
void warm_up_platform();

struct Confinement {
  bool requested = false;  // POSIX: the shell said --confine
  bool namespaces = false; // Linux: and --ns, so it may mount in its own mount namespace
  // Once confined, how its files are confined: on Linux "namespaces" or "landlock", "" when neither
  // could be (the shell's check then refuses it); on macOS "sandbox", its profile.
  std::string files;
};

// After its warm-up, before its Hello: what the platform's confinement asks of the process itself.
// Windows: it stops impersonating the warm-up's token (Chromium's LowerToken) and closes the
// registry keys the system cached while it did; a process the shell started unconfined has nothing
// to drop, and it does no harm there. Linux, when requested: no_new_privs; an empty tmpfs root
// (with namespaces) or a Landlock ruleset that grants no file access; RLIMIT_NOFILE 16,
// RLIMIT_CORE and RLIMIT_FSIZE 0; a seccomp filter on every thread, which lets it read and write
// the descriptors it has, allocate memory it cannot execute, make threads, wait, read the clock and
// signal itself, refuses files, sockets, processes and signals to others, and refuses with EPERM,
// naming it on stderr, any system call it does not know. macOS, when requested (SH17e-4): a
// deny-default sandbox profile (sandbox_init), which leaves it its descriptors, its memory, its
// threads, the clock, signals to itself and sysctl reads, and refuses files, the network,
// processes, Mach services and IOKit; where that profile were refused, the named pure-computation
// profile. OpenBSD, when requested (SH17e-5, untested): an empty unveil, locked, then
// pledge("stdio"); FreeBSD: Capsicum's capability mode (cap_enter). False, with `why`, when a part
// cannot be applied.
bool confine_self(Confinement &c, std::string &why);

#if defined(CVC_SH17_PROBES)
// SH17e's probes (CVC_SH17_PROBES, built into ari-sandbox-test): each tries, from inside, one
// thing a confined process must be refused (4.7, section 5's SH17e row), and says what came of
// it: "denied: <why>" or "allowed: <what>". The process may also be killed for it (a memory limit).
struct Probe {
  // file (read `path`), write (make a file in the directory `path`), socket (connect to `port` on
  // 127.0.0.1), process (start one), open_process (open `pid` to read its memory), clipboard (read
  // it), exec_memory (map memory to run), alloc (allocate `mib` MiB, a MiB at a time, touched;
  // on macOS held a second, for the shell's footprint watch). macOS: open_process also by
  // proc_pidinfo, clipboard by the pasteboard's Mach service, exec_memory by MAP_JIT,
  // read-write-execute and mprotect, each as the kernel holds the pages.
  // Linux: setrlimit, prlimit (set its core-file limit to what it is by each), and on x86-64
  // setrlimit_i386 and setrlimit_x32 (by another architecture's call, which ends it confined).
  // Linux x86-64 and aarch64: each call that reads a path's metadata, on `path` (stat, lstat,
  // access, readlink on x86-64; faccessat, faccessat2, readlinkat, newfstatat, statx, and
  // newfstatat_at_empty_path, statx_at_empty_path: with AT_EMPTY_PATH and a path); fd_stat, its
  // stderr's by fstat and by statx of a descriptor, which it keeps. "absent: ..." where the
  // kernel has no such call.
  std::string what;
  std::string path;
  long long port = 0;
  long long pid = 0;
  long long mib = 0;
};
// What the probes need loaded before it is confined, so that only the confinement refuses them:
// Winsock, with a socket made and closed.
void warm_up_probes();
std::string probe(const Probe &p);
#endif

} // namespace ari_sandbox

#endif // ARI_SANDBOX_CONFINE_H

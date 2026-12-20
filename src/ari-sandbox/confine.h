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

// What a library loads on first use and could not load once it is confined: the CRT's random
// source (bcryptprimitives on Windows).
void warm_up_platform();

// After its warm-up, before its Hello: what the platform's confinement asks of the process itself.
// Windows: it stops impersonating the warm-up's token (Chromium's LowerToken) and closes the
// registry keys the system cached while it did. False, with `why`, when it cannot. A process the
// shell started unconfined has nothing to drop, and it does no harm there.
bool confine_self(std::string &why);

#if defined(CVC_SH17_PROBES)
// SH17e's probes (CVC_SH17_PROBES, built into ari-sandbox-test): each tries, from inside, one
// thing a confined process must be refused (4.7, section 5's SH17e row), and says what came of
// it: "denied: <why>" or "allowed: <what>". The process may also be killed for it (a memory limit).
struct Probe {
  // file (read `path`), write (make a file in the directory `path`), socket (connect to `port` on
  // 127.0.0.1), process (start one), open_process (open `pid` to read its memory), clipboard (read
  // it), exec_memory (map memory to run), alloc (allocate `mib` MiB, a MiB at a time, touched).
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

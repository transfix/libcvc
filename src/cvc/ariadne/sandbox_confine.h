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
// Elsewhere nothing yet: platform_confines() is false.
#ifndef CVC_ARIADNE_SANDBOX_CONFINE_H
#define CVC_ARIADNE_SANDBOX_CONFINE_H

#include <cstdint>
#include <string>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace cvc::ariadne::sandbox_confine {

// Whether this platform confines a sandbox process (4.7): Windows 10 or later (the child process
// policy is Windows 10's). Linux and macOS come in their own SH17e PRs; the BSDs stay untested, so
// not confined, until a BSD CI leg runs the probes.
bool platform_confines();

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
#endif

} // namespace cvc::ariadne::sandbox_confine

#endif // CVC_ARIADNE_SANDBOX_CONFINE_H

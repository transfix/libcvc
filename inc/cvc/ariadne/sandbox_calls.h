/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_calls.h — the shell's call gate for a sandboxed application in its own process
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.5 part 2; SH17c).
//
// In its process, every host verb a program may name is a call to the shell (sandbox_programs.h).
// The gate checks each call before anything runs, as if it came from the network (4's rule 2):
//   - the verb, against sandbox_safe_verbs() and the top-level mount's host verbs as they are now
//     (ScopePrincipal::host_verbs): a denied verb answers PermissionError with SH12's own text, so
//     a verb withdrawn since the program started refuses at its next call;
//   - the arguments' size: at most 64 KiB of CBOR;
//   - the quantities, per application: at most 32 calls in flight, 100 calls a second and 8 open
//     WebSockets. A call past one is refused with resource_exhausted, as a RuntimeError naming it.
// The scope and the verb's being one the shell offered it are the Runtime's to check (it knows
// the mount and the names), and so are the files (SH17c-3): a picked file is a capability, a handle
// (file:N) the shell gave this process, never a path; a call naming one it was not given is
// refused, at most 1024 are held at once, and they are let go when the process stops. A name the
// application gives a file the user saves is cleaned (sandbox_clean_file_name). The gate holds no
// state but its counts; one per application's process.

#ifndef CVC_ARIADNE_SANDBOX_CALLS_H
#define CVC_ARIADNE_SANDBOX_CALLS_H

#include <chrono>
#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <string_view>

namespace cvc::ariadne {

struct ScopePrincipal;

// The most files (picked-file handles) one application's process may hold (4.5).
constexpr std::size_t kSandboxHandlesMax = 1024;

// Whether `s` is a picked file's handle, as PickedFiles makes them ("file:" and digits).
bool sandbox_file_handle(std::string_view s);

// A name an application gives a file the user saves (save-url's name, data-save's FILE), made safe
// for any file system (4.5): no separators or characters a file system reserves, no control
// characters, no reserved device name (CON, PRN, AUX, NUL, COM1-9, LPT1-9, with or without an
// extension), no leading or trailing dots and spaces, at most 255 bytes (cut at a whole UTF-8
// character). "" when nothing is left; the user's own save dialog decides where it goes.
std::string sandbox_clean_file_name(std::string_view name);

// The gate's quantities per application (4.5). At namespace scope, not nested in the gate: a
// nested struct's member initializers are not usable in the gate's own default argument until the
// gate is complete (GCC 11 refuses `Limits limits = {}` there).
struct SandboxCallLimits {
  int in_flight = 32;
  int per_second = 100;
  int websockets = 8;
};

class SandboxCallGate {
public:
  using Limits = SandboxCallLimits;
  // Why a call is refused: the exception's class and message its program gets.
  struct Refusal {
    std::string cls, message;
  };
  using clock = std::chrono::steady_clock;

  explicit SandboxCallGate(Limits limits = {}) : limits_(limits) {}

  // Admits `verb`, called with `args_bytes` of CBOR by a program of the application whose
  // top-level mount runs as `top` now (counting it in flight and in this second), or says why not.
  std::optional<Refusal> admit(const ScopePrincipal &top, const std::string &verb,
                               std::size_t args_bytes, clock::time_point now = clock::now());
  // An admitted call answered: out of flight; a ws-open that succeeded holds a WebSocket open, and
  // a ws-close that did frees one.
  void answered(const std::string &verb, bool ok);

  int in_flight() const { return in_flight_; }
  int websockets() const { return websockets_; }
  const Limits &limits() const { return limits_; }

private:
  Limits limits_;
  int in_flight_ = 0;
  int websockets_ = 0;
  std::deque<clock::time_point> second_; // the admitted calls' times in the last second
};

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_SANDBOX_CALLS_H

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
// the mount and the names). The gate holds no state but its counts; one per application's process.

#ifndef CVC_ARIADNE_SANDBOX_CALLS_H
#define CVC_ARIADNE_SANDBOX_CALLS_H

#include <chrono>
#include <cstddef>
#include <deque>
#include <optional>
#include <string>

namespace cvc::ariadne {

struct ScopePrincipal;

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

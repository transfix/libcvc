/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The shell's call gate (sandbox_calls.h; docs/roadmap/ARIADNE_SHELL_SH17.md 4.5, SH17c).

#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/sandbox.h>
#include <cvc/ariadne/sandbox_calls.h>
#include <cvc/ariadne/sandbox_programs.h> // kSandboxCallArgsMax

namespace cvc::ariadne {

namespace {
std::string exhausted(const std::string &verb, const std::string &what) {
  return verb + ": resource_exhausted: " + what + " (ARIADNE_SHELL_SH17.md 4.5)";
}
} // namespace

std::optional<SandboxCallGate::Refusal> SandboxCallGate::admit(const ScopePrincipal &top,
                                                               const std::string &verb,
                                                               std::size_t args_bytes,
                                                               clock::time_point now) {
  if (!sandbox_verb_allowed(top, verb))
    return Refusal{"PermissionError", sandbox_verb_refusal(top.principal, verb)};
  if (args_bytes > kSandboxCallArgsMax)
    return Refusal{"ValueError", verb + ": its arguments weigh more than " +
                                     std::to_string(kSandboxCallArgsMax >> 10) +
                                     " KiB (ARIADNE_SHELL_SH17.md 4.5)"};
  if (in_flight_ >= limits_.in_flight)
    return Refusal{"RuntimeError", exhausted(verb, std::to_string(limits_.in_flight) +
                                                       " calls in flight, the most an "
                                                       "application may have")};
  while (!second_.empty() && now - second_.front() >= std::chrono::seconds(1))
    second_.pop_front();
  if (static_cast<int>(second_.size()) >= limits_.per_second)
    return Refusal{"RuntimeError", exhausted(verb, std::to_string(limits_.per_second) +
                                                       " calls in a second, the most an "
                                                       "application may make")};
  if (verb == "ws-open" && websockets_ >= limits_.websockets)
    return Refusal{"RuntimeError", exhausted(verb, std::to_string(limits_.websockets) +
                                                       " WebSockets open, the most an "
                                                       "application may have")};
  ++in_flight_;
  second_.push_back(now);
  return std::nullopt;
}

void SandboxCallGate::answered(const std::string &verb, bool ok) {
  if (in_flight_ > 0)
    --in_flight_;
  if (ok && verb == "ws-open")
    ++websockets_;
  else if (ok && verb == "ws-close" && websockets_ > 0)
    --websockets_;
}

} // namespace cvc::ariadne

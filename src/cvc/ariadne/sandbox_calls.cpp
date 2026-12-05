/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The shell's call gate (sandbox_calls.h; docs/roadmap/ARIADNE_SHELL_SH17.md 4.5, SH17c).

#include <algorithm>
#include <cctype>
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

bool sandbox_file_handle(std::string_view s) {
  constexpr std::string_view kPrefix = "file:";
  if (s.size() <= kPrefix.size() || s.substr(0, kPrefix.size()) != kPrefix)
    return false;
  return std::all_of(s.begin() + kPrefix.size(), s.end(),
                     [](char c) { return c >= '0' && c <= '9'; });
}

std::string sandbox_clean_file_name(std::string_view name) {
  std::string out;
  for (const char ch : name) {
    const auto c = static_cast<unsigned char>(ch);
    if (c < 0x20 || c == 0x7f || std::string_view("/\\:*?\"<>|").find(ch) != std::string_view::npos)
      out += '_';
    else
      out += ch;
  }
  const auto trim = [&out] {
    while (!out.empty() && (out.back() == '.' || out.back() == ' '))
      out.pop_back();
    std::size_t lead = 0;
    while (lead < out.size() && (out[lead] == '.' || out[lead] == ' '))
      ++lead;
    out.erase(0, lead);
  };
  trim();
  // A reserved device name, alone or before an extension, is the device on Windows.
  std::string stem = out.substr(0, out.find('.'));
  while (!stem.empty() && stem.back() == ' ')
    stem.pop_back();
  for (char &c : stem)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  const bool numbered = stem.size() == 4 &&
                        (stem.compare(0, 3, "COM") == 0 || stem.compare(0, 3, "LPT") == 0) &&
                        stem[3] >= '1' && stem[3] <= '9';
  if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || numbered)
    out = "_" + out;
  if (out.size() > 255) { // whole UTF-8 characters
    std::size_t cut = 255;
    while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80)
      --cut;
    out.resize(cut);
    trim();
  }
  return out;
}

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

#pragma once

// How one poll of an activation ends (W-1, the state-exec-lang workstream's SCOPING.md §9.12).
//
// Three things run a slice at a time and say how the slice ended: a guest's export call
// (ariadne_wasm's Call::poll, in gas), an engine's activation (cvc::ariadne::ScriptActivation,
// in DSL steps), and a pick of a DSL process on the async scheduler (in DSL steps). Each ends a
// slice in one of the same four ways, so a lane, a scheduler or a test reads them one way:
// poll_state. A waiting end says what it waits on (poll_wait), and a poll_result carries the work
// the slice did, in DSL steps: what was charged for it.
//
// Nothing here changes how any of them runs: a DSL process in an Ariadne lane still runs a step a
// pick, and a guest still runs a slice of gas inside one of its process's steps. This is the
// shared vocabulary that W-1b's calibration and the stdio channels (IO-6) build on.

#include <cstdint>

namespace cvc::state_exec {

enum class poll_state : std::uint8_t {
  done,    // it finished: poll it no more
  sliced,  // its budget ran out with work left: poll again
  waiting, // it waits on something outside it (poll_wait says what): poll again once that happened
  trapped  // it failed, or was stopped (a cap, a kill): poll it no more
};

// What a waiting slice waits on.
enum class poll_wait : std::uint8_t {
  none,    // it isn't waiting
  frame,   // the next frame: a yield, a spent frame budget, (await #f)
  future,  // a future to settle: an engine slice's await
  call,    // a call its host makes for it (ScriptSlice::call), whose reply the next slice gets
  message, // a message (msg-recv)
  timer,   // a time to come (sleep)
  lock,    // a lock another process holds (with-lock)
  other    // anything else: a signal, an async call's settling, a pause
};

struct poll_result {
  poll_state state = poll_state::sliced;
  poll_wait wait = poll_wait::none;
  std::uint64_t steps = 0; // the work the slice did, in DSL steps: what it charged
};

// Whether nothing polls an activation again after a slice that ended in `s`.
constexpr bool is_final(poll_state s) noexcept {
  return s == poll_state::done || s == poll_state::trapped;
}

constexpr const char *to_string(poll_state s) noexcept {
  switch (s) {
  case poll_state::done:
    return "done";
  case poll_state::sliced:
    return "sliced";
  case poll_state::waiting:
    return "waiting";
  case poll_state::trapped:
    return "trapped";
  }
  return "?";
}

constexpr const char *to_string(poll_wait w) noexcept {
  switch (w) {
  case poll_wait::none:
    return "none";
  case poll_wait::frame:
    return "frame";
  case poll_wait::future:
    return "future";
  case poll_wait::call:
    return "call";
  case poll_wait::message:
    return "message";
  case poll_wait::timer:
    return "timer";
  case poll_wait::lock:
    return "lock";
  case poll_wait::other:
    return "other";
  }
  return "?";
}

} // namespace cvc::state_exec

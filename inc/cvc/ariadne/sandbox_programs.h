/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_programs.h — a sandboxed application's programs, in its own process
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.3, 4.4, 4.5, 4.8; SH17c).
//
// The shell decides and the sandbox process runs (SH17-Q3): the shell keeps the application's
// lifecycle, and where it would start a program on its own scheduler it sends a `start` to the
// application's process instead. SandboxPrograms is that process's side: it runs every program it
// is sent on a scheduler of its own, over the mount's replica (sandbox_replica.h), with contexts
// built by the program host (program_host.h) exactly as the shell builds them, SH12's sandbox
// included. Every host verb a program may name is bound to a call to the shell, which parks the
// program until the shell answers (the shell's call gate decides, sandbox_calls.h).
//
// The protocol: control messages on the pipe's own @sandbox.<kind> paths, each one CBOR map whose
// "k" names it (sandbox_process.h). The shell sends:
//   scope  {scope, owner, root, principal, verbs, files_root, names, init_names, has, init_has}
//          who a scope runs as and the host verbs a program there may name (names; init_names
//          for init:), and the names has? says true for (has, init_has). Sent before the first
//          program at the scope, and again whenever any of it changes, so has? follows a grant
//          at once;
//   define {scope, version, prelude}       a scope's functions: prelude, once per version;
//   start  {id, kind, scope, version, source, name, channel, event, max_steps, max_time,
//           max_memory, max_step_time, lock_timeout}
//          kind init (10,000,000 steps and 5 s, waiting for no lock; the programs started under
//          its scope wait for it), tick (the mount's on_tick: resident on `channel`, restarted as
//          the shell restarts one), action, or process (a host's program, Runtime::start_process);
//   tick   {frame, dt}                     a frame: the accounts start a new frame, (await)
//          crosses it, and each tick resident is woken (coalesced); then each arena plays its
//          frame, `dt` seconds (0 without one) after the last;
//   arena  {scope, block, levels}          a scope's game: its arena: block and hand-made levels
//          (arena_spec.h: arena_message), played here from now in the place of the one it had;
//          without a block it has none any more. The scope is the application's or one under it,
//          described or not. A block it cannot play is a warn, and no error;
//   kill   {scope} or {pid}                its processes under a scope, and the arenas there, or
//          one process;
//   budget {scope, steps, time, memory}    a mount's frame budget (ARIADNE_SHELL.md 4.11);
//   answer {id, value} or {id, error: {class, message}}   a call's outcome; `value` is the CBOR
//          of the result (value_cbor.h, symbols kept);
//   adopt  {id, part, parts, bytes, manifest}   a running family moved out of the shell (SH17f,
//          sandbox_move.h): its snapshot in parts, the manifest on the last; restored frozen;
//   thaw   {id}                            the moved family's go-ahead, once the shell let it go;
//   post   {key, value}                    a message the shell held for one of its receivers.
// It sends:
//   call   {id, verb, args, scope}         a host verb called; `args` is the CBOR of the argument
//          list (symbols kept); a value that does not cross (a closure, a native function, a
//          generator, a host object) fails the call here with a TypeError, as room-call does;
//   ended  {id, how}                       a started program's end: "" when it finished, else
//          "did not complete: ..." or "failed: Class: message (at ...)", as the shell reports;
//   ack    {frame, accounts}               a tick taken, with each budget scope's readings;
//   ps     {rows}                          its processes as (ps) lists them, when they change, at
//          most twice a second;
//   warn   {text}                          what the shell would warn of (a resident stopped);
//   adopted {id, refused}                  a moved family restored ("" refused) or not, and why.
//
// Pids are drawn from its own range (the slot times 2^24 and up), so a bare pid names one
// process across the shell and every sandbox process. Everything runs on the thread that calls
// on_control and run(), the process's main thread. No state is static.
//
// An arena (arena_host.h) plays in on_control, one frame a tick message: ticks that come together
// each play with the input that came before them, and nothing here reads a clock for it. What it
// writes leaves with the next run(), ahead of the tick's ack. It waits while an init: over its
// scope runs, as a start does, and what it has to say of itself is a warn.

#ifndef CVC_ARIADNE_SANDBOX_PROGRAMS_H
#define CVC_ARIADNE_SANDBOX_PROGRAMS_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <memory>
#include <string>

namespace cvc {
class app;
}
namespace cvc::state_exec {
class async_scheduler;
}

namespace cvc::ariadne {

// The control kinds a sandbox process takes from the shell for its programs (SH17c), and those the
// shell takes from it (beyond SH17b's close and reply).
bool sandbox_program_kind(const std::string &kind);
bool sandbox_shell_takes_program_kind(const std::string &kind);

// init:'s caps, in process and out (ARIADNE_SPEC.md 7.4; ARIADNE_SHELL_SH17.md 4.3).
constexpr std::uint64_t kSandboxInitMaxSteps = 10'000'000;
constexpr double kSandboxInitMaxSeconds = 5.0;
// The most a call's arguments may weigh as CBOR (4.5's call gate).
constexpr std::size_t kSandboxCallArgsMax = std::size_t{64} << 10;

class SandboxPrograms {
public:
  // Queues a control message (a map whose "k" names it) for the shell; false once it cannot.
  using Send = std::function<bool(const cvc::state_exec::value_t &msg)>;
  // Programs write `app`'s tree, the mount's replica, whose root is `mount`: no arena is played
  // outside it. Their pids are drawn from `pids`, in the process's range, which outlives it (one
  // source per process, so a pid is never drawn twice).
  SandboxPrograms(cvc::app &app, std::string mount, Send send,
                  std::shared_ptr<std::atomic<int>> pids);
  ~SandboxPrograms();
  SandboxPrograms(const SandboxPrograms &) = delete;
  SandboxPrograms &operator=(const SandboxPrograms &) = delete;

  // A control message of one of the kinds above from the shell. False, with `why`, for one it
  // cannot take (the pipe then closes): a malformed message, a start before its scope, or an arena
  // outside the mount.
  bool on_control(const std::string &kind, const cvc::state_exec::value_t &msg, std::string &why);

  // Runs what is ready, a bounded slice, then reports what ended, the ps rows and the acks it owes.
  // Returns when it next has work of its own: now while a process is ready, else its scheduler's
  // earliest timer (time_point::max(): none). Its waker is called, from any thread, when work
  // arrives for its scheduler between runs.
  std::chrono::steady_clock::time_point run();
  void set_waker(std::function<void()> wake);
  // What sends its programs' writes to the shell (the replica's shard), called before it reports a
  // program's end or a tick: a program's writes reach the shell before its end does.
  void set_flush(std::function<void()> flush);

  cvc::state_exec::async_scheduler &scheduler();

  struct Impl;

private:
  std::unique_ptr<Impl> m_;
};

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_SANDBOX_PROGRAMS_H

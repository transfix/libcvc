/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// program_host.h — the Ariadne program host (docs/roadmap/ARIADNE_SHELL_SH17.md 4.3; SH17c).
//
// The part of the Runtime that builds a program's context and environment, so that both the
// Runtime and a sandboxed application's own process (ari-sandbox) run programs the same way:
//   - a context: the scheduler and async host it runs on, its writes chrooted to its scope, the
//     channel policy and the resource scope (document_scope) it is given, its with-lock default,
//     its notify scope, its frame account and the grant tokens its mount holds;
//   - its environment: the intrinsics, then what its host binds (the hooks' fill: the Runtime's
//     providers and host verbs; in ari-sandbox, its calls to the shell), then the sandbox
//     (ARIADNE_SHELL.md 4.12, SH12) when its scope runs as a principal from a file or the network,
//     then has?;
//   - a spawned child's context, made from its parent's.
//
// It needs no loader, no widgets and no backend: only an app whose state tree the programs write
// and whose principals (principal.h) say who each scope runs as. No state is static: its owner
// keeps it (Runtime::Impl, one per Runtime; ari-sandbox, one per process).

#ifndef CVC_ARIADNE_PROGRAM_HOST_H
#define CVC_ARIADNE_PROGRAM_HOST_H

#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace cvc {
class app;
}
namespace cvc::state_exec {
class async_host;
class exec_group;
class scheduler_base;
} // namespace cvc::state_exec

namespace cvc::ariadne {

struct ProcGrant; // proc_host.h

// ARIADNE.md §5.24: what a program's notify verbs take from its host: the scope it runs in, the
// source the feed names for it and a copy of the mounts' names. The Runtime takes it on the host
// thread, where the mounts' names are written, when the program's context is made; a spawned
// child binds from its parent's.
struct NotifyScope {
  std::string scope;
  std::string source;
  std::map<std::string, std::string> mounts;
};

// A program's persistent context. The intrinsics capture &ictx by pointer, so a program that
// suspends (await, sleep, msg-recv) needs its context kept alive across frames until its process
// ends or is reaped. Field order matters for teardown: ictx, which points into tracker and proc,
// is declared after them so it is destroyed first. Shared, so one type serves its owners: the
// Runtime's live actions, its residents' slots and a spawned child's process
// (process::keep_alive, the child's own).
struct ProgramContext {
  cvc::state_exec::memory_tracker tracker;
  cvc::state_exec::process_ptr proc; // a placeholder for ictx.proc: the running process is the
                                     // scheduler's own, reached through current_process()
  cvc::state_exec::environment_ptr env;
  cvc::state_exec::intrinsics_context ictx;
  bool ended = false;        // its own process has ended and been reaped
  std::vector<int> children; // pids it forked that may still be running (they share ictx)
  std::function<void(const std::string &)> done; // how its own process ended (run_program)
  std::string script;                            // its text, to say which one failed
  std::string scope; // the prefix it runs at: a quit application's are stopped (ARIADNE.md §5.25)
  std::shared_ptr<const NotifyScope> notify; // its notify verbs', which its children bind too
  // The frame budget of the mounts: entry its scope is under (ARIADNE_SHELL.md 4.11), or null.
  std::shared_ptr<cvc::state_exec::frame_account> account;
  // The grant tokens the mount its scope is under holds (ARIADNE_SHELL.md 4.5), which its has?
  // answers from, taken when the context is made; null: the document's own scope. Its children's
  // too.
  std::shared_ptr<const std::set<std::string>> held;
  // ARIADNE_STDIO.md 5.10: it runs no program, so the hooks bind no proc-* verb and has? says false
  // for them: a guest's activation (LaneProcess::no_programs), a load whose mount was never
  // registered (a repeated load:'s instance, which holds no grant of its own), and every child
  // either starts. Worked out where the context is made, on the host thread; its children's too.
  bool no_programs = false;
  // The lines a mount's proc.run grant covers (ARIADNE_STDIO.md 5.10), which its proc-run is bound
  // with: taken where the context is made, on the host thread; null where `held` has no proc.run.
  // Its children's too.
  std::shared_ptr<const ProcGrant> proc_grant;
  // ARIADNE_SHELL.md 4.12 a sandboxed program's channel policy (ictx.channels points at it), kept
  // as long as the context; null for a local one, which uses its host's.
  std::shared_ptr<const cvc::state_exec::channel_policy> sandbox_channels;
  // ACV-5 document coverage, set only while it is on: the text its outcome is counted against
  // (its program as written, without the functions run before it), and whether it has parked.
  std::string cov_text;
  bool cov_parked = false;
};

class doc_coverage;
// ACV-5 a program's own process (not one it forked), at each sweep while coverage is on: parked
// once it waits (an await, a msg-recv), and how it ended once it has, counted in `cov` against
// pc.cov_text (nothing when that is empty). Before the sweep reaps it.
void count_program(doc_coverage &cov, const cvc::state_exec::scheduler_base &on, int pid,
                   ProgramContext &pc);

// Bind (has? NAME) into `env`, answering from `has`. A string or a quoted symbol names the thing.
// Nothing is bound when `has` is empty.
void bind_has(const cvc::state_exec::environment_ptr &env,
              const std::function<bool(const std::string &)> &has);

class ProgramHost {
public:
  using HasFn = std::function<bool(const std::string &)>;
  // What its owner binds into a program's environment.
  struct Hooks {
    // After the intrinsics and before the sandbox: what the host gives a program in `group`
    // (null: group 0, or a host with no groups). The Runtime binds its providers, the document's
    // own intrinsics and its host verbs; ari-sandbox binds its calls to the shell.
    std::function<void(ProgramContext &, cvc::state_exec::exec_group *group)> fill;
    // has? for the program `pc` (its scope, and what its mount holds) in `group`; empty: no has?.
    std::function<HasFn(const ProgramContext &pc, cvc::state_exec::exec_group *group)> has;
    // Whether `has` already answers false for every verb the sandbox refuses: finish then does not
    // narrow it by what confine refused when the context was made. ari-sandbox's table, which the
    // shell keeps current, does, so its has? follows a grant at once (ARIADNE_SHELL_SH17.md 4.3).
    bool has_knows_denied = false;
    // Whether a pid its scheduler does not have is still another's process, which a sandboxed
    // program's kill, pause, resume, set-priority and get-priority refuse as not its own (as one
    // its scheduler has is). Empty: such a pid is unknown (#f, or nil for get-priority).
    // ari-sandbox's: a pid outside its range, a process of the shell's or of another
    // application's (ARIADNE_SHELL_SH17.md 4.4).
    std::function<bool(std::int64_t pid)> foreign_pid;
  };

  // Programs write `app`'s tree. `root` is the prefix its owner's programs run at, `owner` the
  // owner tag their processes carry (a sandboxed program sees only the processes of `owner`
  // under its own scope, `root` naming the scope of a process that has none). `channels` and
  // `document` are what a local program's context is given; both are its owner's and outlive
  // every context made here.
  ProgramHost(cvc::app &app, std::string root, std::string owner,
              const cvc::state_exec::channel_policy *channels,
              cvc::state_exec::document_scope *document, Hooks hooks);
  ProgramHost(const ProgramHost &) = delete;
  ProgramHost &operator=(const ProgramHost &) = delete;

  cvc::app &app() const { return app_; }
  const std::string &root() const { return root_; }
  const std::string &owner() const { return owner_; }

  // A program's context on `sched` and `host`, its writes chrooted to `scope`, with the host's
  // channel policy and resource scope, `lock_default_timeout` for a with-lock with no :timeout
  // (nullopt: it waits as long as it takes), and its environment made (finish).
  std::shared_ptr<ProgramContext>
  make_context(const std::string &scope, cvc::state_exec::scheduler_base &sched,
               cvc::state_exec::async_host &host, std::optional<double> lock_default_timeout,
               std::shared_ptr<const NotifyScope> notify,
               std::shared_ptr<cvc::state_exec::frame_account> account,
               std::shared_ptr<const std::set<std::string>> held,
               cvc::state_exec::exec_group *group, bool no_programs = false,
               std::shared_ptr<const ProcGrant> proc_grant = nullptr);

  // A context's environment: the intrinsics, the hooks' fill for `group`, the sandbox (confine)
  // and has?, which says false for every verb the sandbox refuses.
  void finish(ProgramContext &pc, cvc::state_exec::exec_group *group);

  // ARIADNE_SHELL.md 4.12 (SH12, sandbox.h): when `scope` runs as a sandboxed principal, close
  // `env`, which the hooks have filled, around it: the intrinsics bound again over anything the
  // host bound by their names, every host verb it may not call bound to one that raises naming it,
  // the process intrinsics confined to its own processes and at most kSandboxMaxProcesses of
  // them, no spawn-isolated, and `ictx` given the sandbox's channel policy, which `keep` holds.
  // Returns the verbs it may not call (has? is false for them); nothing for a local scope, whose
  // env is left as it is.
  std::set<std::string> confine(const cvc::state_exec::environment_ptr &env,
                                cvc::state_exec::intrinsics_context &ictx, const std::string &scope,
                                std::shared_ptr<const cvc::state_exec::channel_policy> &keep);

  // The spawn_context of a program's context (docs/STATE_EXEC_THREADED.md 4.15): a child runs in
  // a context of its own, made from its parent's: its scheduler and host, its chroot as the
  // parent holds it (a child of a deleted chroot writes the parent's detached node), its lock
  // fields, its channel policy and resource scope, and its spawn context. Nothing is read by
  // path, so it is safe on the pumping thread. `group` is where the parent runs (its environment
  // is filled for it), and each child it and its forks start is pushed onto `record`, which
  // outlives them. `held`, `no_programs` and `proc_grant` are the parent context's.
  cvc::state_exec::spawn_setup spawn_child(const cvc::state_exec::intrinsics_context &parent,
                                           std::shared_ptr<const NotifyScope> notify,
                                           std::shared_ptr<const std::set<std::string>> held,
                                           bool no_programs,
                                           std::shared_ptr<const ProcGrant> proc_grant,
                                           cvc::state_exec::exec_group *group,
                                           std::vector<int> *record);

  // The names the intrinsics bind (make_default_environment's own scope and register_intrinsics),
  // which the sandbox leaves to the DSL: worked out once.
  const std::set<std::string> &core_names();
  // Every name a program's env reaches before its host binds anything: core_names and the scopes
  // under them (the stdlib's modules, string.length and the rest). What a host binds beyond these
  // is its own (ARIADNE_SHELL_SH17.md 4.5: the verbs a sandbox process calls the shell for).
  const std::set<std::string> &dsl_names();

private:
  cvc::app &app_;
  const std::string root_, owner_;
  const cvc::state_exec::channel_policy *const channels_;
  cvc::state_exec::document_scope *const document_;
  Hooks hooks_;
  std::once_flag core_names_once_, dsl_names_once_;
  std::set<std::string> core_names_, dsl_names_;
};

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_PROGRAM_HOST_H

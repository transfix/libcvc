/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The Ariadne program host (program_host.h; docs/roadmap/ARIADNE_SHELL_SH17.md 4.3, SH17c).

#include <algorithm>                  // std::max: a pid verb's arguments
#include <cvc/ariadne/doc_coverage.h> // ACV-5 count_program
#include <cvc/ariadne/principal.h> // scope_principal: who a program's scope runs as (SH11, SH12)
#include <cvc/ariadne/program_host.h>
#include <cvc/ariadne/sandbox.h> // SH12: a document from a file or the network, default deny
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/scheduler_base.h>
#include <map>
#include <string>
#include <string_view>
#include <utility>

namespace cvc::ariadne {

namespace {

// `path` is `scope` or under it.
bool path_under(const std::string &path, const std::string &scope) {
  return path == scope ||
         (path.size() > scope.size() && path.compare(0, scope.size(), scope) == 0 &&
          path[scope.size()] == cvc::state::SEPARATOR[0]);
}

} // namespace

void bind_has(const cvc::state_exec::environment_ptr &env,
              const std::function<bool(const std::string &)> &has) {
  namespace se = cvc::state_exec;
  if (!has)
    return;
  se::builtins::register_fn(env, "has?", [has](std::span<const se::value_t> args) -> se::value_t {
    if (args.size() != 1)
      throw se::dsl_error("TypeError", "has?: expected one argument, a name");
    if (const auto *s = std::get_if<std::string>(&args[0].v))
      return se::value_t(has(*s));
    if (const auto *sym = std::get_if<se::symbol>(&args[0].v))
      return se::value_t(has(sym->name));
    throw se::dsl_error("TypeError", "has?: the name must be a string or a symbol");
  });
}

ProgramHost::ProgramHost(cvc::app &app, std::string root, std::string owner,
                         const cvc::state_exec::channel_policy *channels,
                         cvc::state_exec::document_scope *document, Hooks hooks)
    : app_(app), root_(std::move(root)), owner_(std::move(owner)), channels_(channels),
      document_(document), hooks_(std::move(hooks)) {}

std::shared_ptr<ProgramContext> ProgramHost::make_context(
    const std::string &scope, cvc::state_exec::scheduler_base &sched,
    cvc::state_exec::async_host &host, std::optional<double> lock_default_timeout,
    std::shared_ptr<const NotifyScope> notify,
    std::shared_ptr<cvc::state_exec::frame_account> account,
    std::shared_ptr<const std::set<std::string>> held, cvc::state_exec::exec_group *group,
    bool no_programs, std::shared_ptr<const ProcGrant> proc_grant) {
  namespace se = cvc::state_exec;
  auto pc = std::make_shared<ProgramContext>();
  pc->proc = se::make_process();
  pc->proc->status = se::process_status::ready;
  pc->ictx.sched = &sched;
  pc->ictx.host = &host;
  pc->ictx.tracker = &pc->tracker;
  pc->ictx.proc = pc->proc;
  // Confine writes to the document's or the mount's subtree.
  se::apply_chroot(pc->ictx, cvc::state::instance(app_), scope);
  pc->ictx.channels = channels_; // §12 channel enforcement (no-op unless strict)
  pc->ictx.document = document_; // per-document owner for (stream-open) & friends
  pc->ictx.lock_default_timeout = lock_default_timeout; // with-lock with no :timeout
  pc->scope = scope;
  pc->notify = std::move(notify);
  pc->account = std::move(account); // under a mounts: entry: its frame budget
  pc->held = std::move(held);       // ... and what its mount holds (ARIADNE_SHELL.md 4.5)
  pc->no_programs = no_programs;    // ... and whether it may run programs (ARIADNE_STDIO.md 5.10)
  pc->proc_grant = std::move(proc_grant); // ... and which, in a mount
  finish(*pc, group);
  return pc;
}

void ProgramHost::finish(ProgramContext &pc, cvc::state_exec::exec_group *group) {
  namespace se = cvc::state_exec;
  pc.env = se::builtins::make_default_environment();
  se::register_intrinsics(pc.env, &pc.ictx);
  // What the host gives a program, AFTER the standard intrinsics (add or override).
  if (hooks_.fill)
    hooks_.fill(pc, group);
  // ARIADNE_SHELL.md 4.12 a document from a file or the network: default deny (SH12).
  HasFn has = hooks_.has ? hooks_.has(pc, group) : HasFn();
  if (std::set<std::string> denied = confine(pc.env, pc.ictx, pc.scope, pc.sandbox_channels);
      has && !denied.empty() && !hooks_.has_knows_denied)
    has = [has, denied = std::move(denied)](const std::string &n) {
      return !denied.count(n) && has(n);
    };
  bind_has(pc.env, std::move(has));
}

const std::set<std::string> &ProgramHost::core_names() {
  std::call_once(core_names_once_, [this] {
    namespace se = cvc::state_exec;
    se::intrinsics_context probe;
    const se::environment_ptr env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &probe);
    for (const auto &kv : env->bindings)
      core_names_.insert(kv.first);
  });
  return core_names_;
}

const std::set<std::string> &ProgramHost::dsl_names() {
  std::call_once(dsl_names_once_, [this] {
    namespace se = cvc::state_exec;
    se::intrinsics_context probe;
    const se::environment_ptr env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &probe);
    for (const se::environment *e = env.get(); e; e = e->outer.get())
      for (const auto &kv : e->bindings)
        dsl_names_.insert(kv.first);
  });
  return dsl_names_;
}

std::set<std::string>
ProgramHost::confine(const cvc::state_exec::environment_ptr &env,
                     cvc::state_exec::intrinsics_context &ictx, const std::string &scope,
                     std::shared_ptr<const cvc::state_exec::channel_policy> &keep) {
  namespace se = cvc::state_exec;
  std::set<std::string> denied;
  const ScopePrincipal who = scope_principal(app_, scope);
  if (who.local())
    return denied;
  // The intrinsics again, over any provider that bound one of their names: what a sandboxed
  // program keeps of the host is decided by name below, never by a provider's override.
  se::register_intrinsics(env, &ictx);
  const std::set<std::string> &core = core_names();
  std::map<std::string, std::uint32_t> marks; // the refused verbs' state-path arguments
  for (auto &[name, value] : env->bindings) {
    if (core.count(name) || !std::holds_alternative<se::native_fn>(value.v) ||
        sandbox_verb_allowed(who, name))
      continue;
    denied.insert(name);
    marks[name] = se::path_args_of(std::get<se::native_fn>(value.v));
  }
  // Each refusal keeps its verb's marks: @a.b written there is the path, and no node is read.
  for (const auto &[name, paths] : marks) {
    const auto refuse =
        [why = sandbox_verb_refusal(who.principal, name)](se::call_args) -> se::value_t {
      throw se::dsl_error("PermissionError", why);
    };
    se::builtins::register_fn(env, name, se::with_path_args(refuse, paths));
  }
  // Its processes: the ones under its scope, the owner's (every mount's programs share the owner,
  // so the owner rule alone would let one see and stop another's).
  const std::string owner = owner_, root = root_;
  const auto mine = [owner, root, scope](const se::process_info &p) {
    if (p.owner != owner)
      return false;
    const std::string at = p.scope.empty()          ? root
                           : p.scope.front() == '/' ? p.scope.substr(1)
                                                    : root + cvc::state::SEPARATOR + p.scope;
    return path_under(at, scope);
  };
  const auto core_fn = [&env](const char *name) {
    const se::value_t *v = env->lookup(name);
    return v && std::holds_alternative<se::native_fn>(v->v) ? std::get<se::native_fn>(v->v)
                                                            : se::native_fn();
  };
  const std::string principal = who.principal;
  const auto not_mine = [principal](const char *verb, std::int64_t pid) {
    return se::dsl_error("PermissionError", std::string(verb) + ": process " + std::to_string(pid) +
                                                " is not this sandboxed document's (" + principal +
                                                "; ARIADNE_SHELL.md 4.12)");
  };
  se::intrinsics_context *const c = &ictx;
  if (se::native_fn ps = core_fn("ps"))
    se::builtins::register_fn(env, "ps", [ps, c, mine](se::call_args args) {
      const se::value_t all = ps(args);
      const se::list_ptr *rows = std::get_if<se::list_ptr>(&all.v);
      if (!rows || !*rows || !c->sched)
        return all;
      std::vector<se::value_t> out;
      for (const se::value_t &row : **rows) {
        const se::dict_ptr *d = std::get_if<se::dict_ptr>(&row.v);
        if (!d || !*d)
          continue;
        for (const auto &[key, v] : **d) {
          const std::int64_t *n = key == "pid" ? std::get_if<std::int64_t>(&v.v) : nullptr;
          if (!n)
            continue;
          if (const std::optional<se::process_info> p =
                  c->sched->get_process_info(static_cast<int>(*n));
              p && mine(*p))
            out.push_back(row);
          break;
        }
      }
      return se::make_list(std::move(out));
    });
  if (se::native_fn inspect = core_fn("inspect"))
    se::builtins::register_fn(env, "inspect", [inspect, c, mine](se::call_args args) {
      const std::int64_t *n = args.size() == 1 ? std::get_if<std::int64_t>(&args[0].v) : nullptr;
      if (n && c->sched) {
        const std::optional<se::process_info> p = c->sched->get_process_info(static_cast<int>(*n));
        if (!p || !mine(*p))
          return se::value_t(); // unknown to it, as another owner's is
      }
      return inspect(args);
    });
  // A pid its own scheduler does not have answers #f, as an unknown pid does (S3d, S3-Q11): the
  // core verb would post it to whatever group the directory has it in for the owner, which every
  // action group shares. The priority verbs alike, in the forms that name a pid: since S2c the
  // core set-priority posts across groups and get-priority reads another group's published row
  // (R2b SF-1); get-priority's unknown pid is nil. A snapshot holds its process's values, so only
  // its own processes' (snapshot pid [end]); an unknown pid is nil.
  struct pid_verb {
    const char *name;
    std::size_t arity; // the form that names a pid, first
    bool nil;          // an unknown pid gives nil rather than #f
    std::size_t most = 0; // with more arguments after the pid, the most it takes (0: arity only)
  };
  for (const pid_verb v : {pid_verb{"kill", 1, false}, pid_verb{"pause", 1, false},
                           pid_verb{"resume", 1, false}, pid_verb{"set-priority", 2, false},
                           pid_verb{"get-priority", 1, true}, pid_verb{"snapshot", 1, true, 2}})
    if (se::native_fn fn = core_fn(v.name))
      se::builtins::register_fn(
          env, v.name,
          [fn, c, mine, not_mine, v, foreign = hooks_.foreign_pid](se::call_args args) {
            const std::int64_t *n =
                args.size() >= v.arity && args.size() <= std::max(v.arity, v.most)
                    ? std::get_if<std::int64_t>(&args[0].v)
                    : nullptr;
            if (n && c->sched) {
              const std::optional<se::process_info> p =
                  c->sched->get_process_info(static_cast<int>(*n));
              if (!p && foreign && foreign(*n))
                throw not_mine(v.name, *n);
              if (!p)
                return v.nil ? se::value_t() : se::value_t(false);
              if (!mine(*p))
                throw not_mine(v.name, *n);
            }
            return fn(args);
          });
  // ... and at most kSandboxMaxProcesses of them live at once, a restored one too (and spawn-opts',
  // IO-2: its "stdio" channels are checked as the sandbox's msg verbs check them).
  for (const std::string_view name : se::spawn_verbs()) {
    if (se::is_isolated_spawn_verb(name))
      continue; // refused below
    const std::string verb(name);
    if (se::native_fn fn = core_fn(verb.c_str()))
      se::builtins::register_fn(env, verb, [fn, c, mine, principal, verb](se::call_args args) {
        if (c->sched) {
          std::size_t live = 0;
          for (const se::process_info &p : c->sched->list_processes())
            live += mine(p) && !se::is_finished(p.status) ? 1 : 0;
          if (live >= kSandboxMaxProcesses)
            throw se::dsl_error("PermissionError",
                                verb + ": a sandboxed document (" + principal +
                                    ") may run at most " + std::to_string(kSandboxMaxProcesses) +
                                    " processes at once (ARIADNE_SHELL.md 4.12)");
        }
        return fn(args);
      });
  }
  // No spawn-isolated (threaded Stage 3, S3-Q11): its child would run in another group, outside
  // the cap above and the process verbs' own scheduler. Bound before the intrinsic exists, so a
  // core name of that name never reaches a sandboxed program.
  // spawn-isolated-opts (IO-2) alike.
  for (const std::string_view name : se::spawn_verbs()) {
    if (!se::is_isolated_spawn_verb(name))
      continue;
    const std::string verb(name);
    se::builtins::register_fn(env, verb, [principal, verb](se::call_args) -> se::value_t {
      throw se::dsl_error("PermissionError", verb + ": not allowed in a sandbox (" + principal +
                                                 "; ARIADNE_SHELL.md 4.12)");
    });
    denied.insert(verb);
  }
  // Its channels: its own tick and its own calls' replies of the owner's '#' ones, and no
  // '/'-global (state_exec channel_policy::sandbox).
  auto policy = channels_ ? std::make_shared<se::channel_policy>(*channels_)
                          : std::make_shared<se::channel_policy>();
  policy->sandbox = principal;
  policy->own_hash = [tick = owner_ + "#tick@", scope](const std::string &ch) {
    if (ch.find(".async#") != std::string::npos || ch.find(".external#") != std::string::npos)
      return true; // an async call's reply, which only the call's future names (async_host.cpp)
    return ch.compare(0, tick.size(), tick) == 0 && path_under(ch.substr(tick.size()), scope);
  };
  ictx.channels = policy.get();
  keep = std::move(policy);
  return denied;
}

cvc::state_exec::spawn_setup
ProgramHost::spawn_child(const cvc::state_exec::intrinsics_context &parent,
                         std::shared_ptr<const NotifyScope> notify,
                         std::shared_ptr<const std::set<std::string>> held, bool no_programs,
                         std::shared_ptr<const ProcGrant> proc_grant,
                         cvc::state_exec::exec_group *group, std::vector<int> *record) {
  namespace se = cvc::state_exec;
  // Everything from the parent's context (td 4.15), nothing by path: no tree walk, so it is safe on
  // the pumping thread, and a child of a deleted chroot keeps writing its parent's detached node,
  // as the library's default context does.
  auto pc = std::make_shared<ProgramContext>();
  pc->proc = se::make_process();
  pc->proc->status = se::process_status::ready;
  pc->ictx.sched = parent.sched;
  pc->ictx.host = parent.host;
  pc->ictx.tracker = &pc->tracker;
  pc->ictx.proc = pc->proc;
  pc->ictx.root = parent.root;
  pc->ictx.root_pins = parent.root_pins;
  pc->ictx.root_path = parent.root_path;
  pc->ictx.uid = parent.uid;
  pc->ictx.cluster_id = parent.cluster_id;
  pc->ictx.node_id = parent.node_id;
  pc->ictx.channels = parent.channels;
  pc->ictx.document = parent.document;
  pc->ictx.lock_default_timeout = parent.lock_default_timeout;
  pc->ictx.lock_wait_allowed = parent.lock_wait_allowed;
  pc->ictx.spawn_context = parent.spawn_context; // grandchildren get one too
  pc->scope = parent.root_path;
  pc->notify = std::move(notify); // its parent's: the mounts' names are the host thread's
  pc->held = std::move(held);     // ... and its grants, for the same reason
  pc->no_programs = no_programs;  // ... and whether it may run programs
  pc->proc_grant = std::move(proc_grant);
  finish(*pc, group);
  // Recorded where it runs, so its host reaps it once it finishes: its process keeps `pc` alive. A
  // child it forks shares `pc`, which the fork's process keeps alive too (process::keep_alive).
  pc->ictx.on_child = [record](int pid) { record->push_back(pid); };
  se::intrinsics_context *const own = &pc->ictx;
  return se::spawn_setup{pc->env, std::move(pc), [record](int pid) { record->push_back(pid); },
                         false, own};
}

void count_program(doc_coverage &cov, const cvc::state_exec::scheduler_base &on, int pid,
                   ProgramContext &pc) {
  namespace se = cvc::state_exec;
  if (pc.cov_text.empty())
    return;
  const auto info = on.get_process_info(pid);
  if (!info)
    return;
  if (!se::is_finished(info->status)) {
    if (info->status == se::process_status::waiting && !pc.cov_parked) {
      pc.cov_parked = true;
      cov.program_parked(pc.cov_text);
    }
    return;
  }
  cov.program_ended(pc.cov_text, info->status == se::process_status::terminated ? program_end::ok
                                 : info->status == se::process_status::failed
                                     ? program_end::raised
                                     : program_end::killed);
  pc.cov_text.clear(); // counted once, though a resident's record stays until it is reaped
}

} // namespace cvc::ariadne

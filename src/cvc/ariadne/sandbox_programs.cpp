/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A sandboxed application's programs, in its own process (sandbox_programs.h;
// docs/roadmap/ARIADNE_SHELL_SH17.md 4.3, 4.4, 4.5, 4.8; SH17c).

#include <algorithm>
#include <atomic>
#include <cvc/ariadne/arena_host.h>
#include <cvc/ariadne/arena_spec.h>
#include <cvc/ariadne/doc_coverage.h> // ACV-5 the replica's coverage
#include <cvc/ariadne/principal.h>
#include <cvc/ariadne/program_host.h>
#include <cvc/ariadne/sandbox_move.h>
#include <cvc/ariadne/sandbox_process.h> // kSandboxPidShift
#include <cvc/ariadne/sandbox_programs.h>
#include <cvc/ariadne/sandbox_rasters.h>   // SH17d-5 its rasters' frames, to the shell
#include <cvc/ariadne/sandbox_replica.h>   // SH17d-10 SandboxOutputHandles
#include <cvc/ariadne/stream_intrinsics.h> // bind_raster_intrinsics
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_call.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/process_snapshot.h>
#include <cvc/state/state_exec/snapshot_digest.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <vector>

namespace cvc::ariadne {

namespace se = cvc::state_exec;

namespace {

constexpr std::uint64_t kSliceSteps = 20'000; // a run's slice, then it reports and waits again
constexpr double kSliceSeconds = 0.01;
// A resident that stops is restarted as the shell restarts one (ariadne.cpp's Resident): at once
// the first time, then after 1, 2, 4 ... up to 64 ticks while it keeps stopping within 100 ticks of
// starting, and given up after 8 such stops in a row.
constexpr std::uint64_t kQuickStop = 100;
constexpr int kMaxQuickStops = 8;
constexpr std::uint64_t kRestartMaxDelay = 64;
constexpr double kPsInterval = 0.5; // 4.4 rows pushed at most twice a second

// SH17f adds adopt, thaw and post (sandbox_move.h), and the shell takes adopted.
const char *const kProgramKinds[] = {"scope",  "define", "start", "tick", "kill", "budget",
                                     "answer", "adopt",  "thaw",  "post", "arena"};
const char *const kShellKinds[] = {"call", "ended", "ack", "ps", "warn", "adopted"};
// Where a moved family's snapshot is decoded in its app's tree: outside the mount's subtree, so
// the replica never sends it to the shell, and removed once restored.
const char *const kMoveNode = "__ari_sandbox_move";

se::value_t field(const se::value_t &msg, const char *key) {
  if (const auto *d = std::get_if<se::dict_ptr>(&msg.v); d && *d)
    for (const auto &[k, v] : **d)
      if (k == key)
        return v;
  return se::value_t();
}
std::string text(const se::value_t &v) {
  const auto *s = std::get_if<std::string>(&v.v);
  return s ? *s : std::string();
}
std::int64_t integer(const se::value_t &v, std::int64_t otherwise = 0) {
  if (const auto *i = std::get_if<std::int64_t>(&v.v))
    return *i;
  if (const auto *d = std::get_if<double>(&v.v))
    return static_cast<std::int64_t>(*d);
  return otherwise;
}
double number(const se::value_t &v, double otherwise = 0.0) {
  if (const auto *d = std::get_if<double>(&v.v))
    return *d;
  if (const auto *i = std::get_if<std::int64_t>(&v.v))
    return static_cast<double>(*i);
  return otherwise;
}
std::vector<std::string> strings(const se::value_t &v) {
  std::vector<std::string> out;
  if (const auto *l = std::get_if<se::list_ptr>(&v.v); l && *l)
    for (const se::value_t &e : **l)
      if (const auto *s = std::get_if<std::string>(&e.v))
        out.push_back(*s);
  return out;
}
bool path_under(const std::string &path, const std::string &scope) {
  return path == scope ||
         (path.size() > scope.size() && path.compare(0, scope.size(), scope) == 0 &&
          path[scope.size()] == cvc::state::SEPARATOR[0]);
}
se::cbor_options symbols() {
  se::cbor_options o;
  o.symbols = true;
  return o;
}
// "Class: message (at where)", as the shell reports a failed program (ariadne.cpp).
std::string failure_report(const std::optional<se::value_t> &exc,
                           const std::optional<std::string> &exit_error) {
  if (!exc)
    return exit_error.value_or("failed");
  std::string report = se::exception_summary(*exc);
  if (const se::value_t *tb = se::field(*exc, "traceback"))
    if (const auto *lines = std::get_if<se::list_ptr>(&tb->v);
        lines && *lines && !(*lines)->empty())
      if (const auto *where = std::get_if<std::string>(&(*lines)->back().v))
        report += " (at " + *where + ")";
  return report;
}

} // namespace

bool sandbox_program_kind(const std::string &kind) {
  return std::find(std::begin(kProgramKinds), std::end(kProgramKinds), kind) !=
             std::end(kProgramKinds) ||
         kind == kSandboxRasterAck; // SH17d-5 (sandbox_rasters.h)
}
bool sandbox_shell_takes_program_kind(const std::string &kind) {
  return std::find(std::begin(kShellKinds), std::end(kShellKinds), kind) != std::end(kShellKinds) ||
         sandbox_raster_kind(kind); // SH17d-5 (sandbox_rasters.h)
}

struct SandboxPrograms::Impl {
  cvc::app &app;
  const std::string mount; // the replica's root
  Send send;
  se::async_scheduler &sched;
  se::async_host &host;
  const std::int64_t range; // its pids' range: its slot (4.4)
  std::mutex waker_m;
  std::function<void()> waker;
  std::function<void()> flush; // the replica's writes, to the shell
  // What a local program's context is given; a sandboxed one gets a copy of the policy (confine).
  se::channel_policy channels;
  se::document_scope document;
  // SH17d-5 its rasters' frames, sent to the shell (sandbox_rasters.h): made at the first scope
  // whose verbs include them. Before `document` goes, since it reads the rasters that owns.
  std::unique_ptr<SandboxRasterSender> rasters;
  std::string owner, root;               // the shell's owner tag and prefix (the first scope's)
  std::unique_ptr<ProgramHost> programs; // made at the first scope
  // Each scope the shell described: who it runs as, the host verbs a program there may name, and
  // what has? says true for, in an action and in init:; its functions: by version.
  struct Scope {
    std::vector<std::string> verbs, init_verbs;
    bool rasters = false; // SH17d-5 the raster verbs are its own here (the shell's "own")
    std::set<std::string> has, init_has;
    std::map<std::int64_t, std::string> preludes;
  };
  std::map<std::string, Scope> scopes;
  // Each mount's frame budget, by its scope (4.8); a program's is the deepest it is under.
  std::map<std::string, std::shared_ptr<se::frame_account>> accounts;
  // The programs the shell started, by pid, until they end and the shell is told.
  struct Started {
    std::int64_t id = 0;
    std::string kind, scope;
    std::shared_ptr<ProgramContext> ctx;
  };
  std::map<int, Started> started;
  std::vector<int> children; // what they spawned and forked, reaped once they end
  // The mounts' on_tick: residents, by scope.
  struct Resident {
    std::string channel, body, prelude;
    double max_step_time = 0.0;
    std::shared_ptr<ProgramContext> ctx;
    int pid = -1;
    std::uint64_t started = 0;
    int quick_stops = 0;
    std::uint64_t retry_at = 0;
    bool given_up = false;
  };
  std::map<std::string, Resident> residents;
  // The arenas played here, by scope.
  std::map<std::string, std::unique_ptr<arena_host>> arenas;
  // The calls waiting for the shell's answer, by id.
  std::map<std::int64_t, std::shared_ptr<se::async_call>> calls;
  std::int64_t next_call = 0;
  // Starts that wait for an init: over their scope, in order.
  std::set<std::string> initing;
  std::deque<se::value_t> waiting;
  std::uint64_t ticks = 0;
  std::optional<std::int64_t> ack_frame;
  std::string last_rows;
  std::chrono::steady_clock::time_point rows_at{};
  // While a context is made: whether it is init:'s (its verbs and has? are init's).
  bool filling_init = false;
  // SH17f a family moved in from the shell (sandbox_move.h): its snapshot's parts as they come, by
  // move id; the pids it restored, frozen until the shell's thaw; and the pids it kept from the
  // shell's range, which are this process's own from then on (kill, pause and resume take them).
  struct MoveIn {
    std::int64_t parts = 0, next = 0;
    std::string bytes;
  };
  std::map<std::int64_t, MoveIn> moving;
  std::map<std::int64_t, std::vector<int>> frozen;
  std::set<int> adopted;
  // ACV-5 the replica app's document coverage while it is on (CVC_ARI_COVERAGE, which ari-sandbox
  // reads for it), else null: the programs the shell starts here are counted here, where the shell
  // says they are written (its start's `cov`), and this process writes its own shard.
  doc_coverage *cov = nullptr;

  Impl(cvc::app &a, std::string m, Send s, std::shared_ptr<std::atomic<int>> pids)
      : app(a), mount(std::move(m)), send(std::move(s)), sched(a.exec_scheduler()),
        host(a.exec_async_host()),
        range(static_cast<std::int64_t>(pids->load()) >> kSandboxPidShift) {
    if (coverage_tables *t = exec_coverage(a)) [[unlikely]]
      cov = &t->doc;
    sched.set_pid_source(std::move(pids));
    sched.set_wake_notifier(&Impl::notified, this);
  }
  ~Impl() {
    sched.set_wake_notifier(nullptr, nullptr);
    arenas.clear(); // each leaves its room in the app's tree, and may still warn
    // Its processes go with it, killed and reaped: their contexts point at its policy and scope.
    for (const se::process_info &p : sched.list_processes()) {
      try {
        if (!se::is_finished(p.status))
          sched.kill(p.pid);
        sched.reap(p.pid);
      } catch (const std::exception &) {
      }
    }
  }
  static void notified(void *ctx) noexcept {
    auto *self = static_cast<Impl *>(ctx);
    try {
      std::function<void()> wake;
      {
        std::lock_guard<std::mutex> l(self->waker_m);
        wake = self->waker;
      }
      if (wake)
        wake();
    } catch (...) {
    }
  }

  // The deepest scope described that `path` is under, or null.
  const Scope *scope_of(const std::string &path) const {
    const Scope *best = nullptr;
    std::size_t len = 0;
    for (const auto &[s, sc] : scopes)
      if (path_under(path, s) && (!best || s.size() > len)) {
        best = &sc;
        len = s.size();
      }
    return best;
  }
  std::shared_ptr<se::frame_account> account_for(const std::string &path) const {
    std::shared_ptr<se::frame_account> best;
    std::size_t len = 0;
    for (const auto &[s, a] : accounts)
      if (path_under(path, s) && (!best || s.size() > len)) {
        best = a;
        len = s.size();
      }
    return best;
  }
  // A process's scope as an absolute path (process_info::scope is relative to the owner's root).
  std::string absolute(const std::string &rel) const {
    return rel.empty()          ? root
           : rel.front() == '/' ? rel.substr(1)
           : root.empty()       ? rel
                                : root + cvc::state::SEPARATOR + rel;
  }

  ProgramHost::Hooks hooks() {
    ProgramHost::Hooks h;
    h.fill = [this](ProgramContext &pc, se::exec_group *) { bind_calls(pc); };
    // has? from the shell's table, read at each ask: it follows a grant at once (4.3).
    h.has = [this](const ProgramContext &pc, se::exec_group *) {
      return ProgramHost::HasFn(
          [this, scope = pc.scope, init = filling_init](const std::string &n) {
            const Scope *s = scope_of(scope);
            return s && (init ? s->init_has : s->has).count(n) != 0;
          });
    };
    h.has_knows_denied = true;
    h.foreign_pid = [this](std::int64_t pid) {
      return pid > 0 && (pid >> kSandboxPidShift) != range &&
             adopted.count(static_cast<int>(pid)) == 0;
    };
    return h;
  }

  // Every host verb a program at its scope may name, bound to a call to the shell (4.5). The
  // sandbox (confine) then binds those it may not call to SH12's refusal, as in the shell.
  void bind_calls(ProgramContext &pc) {
    const Scope *s = scope_of(pc.scope);
    if (!s)
      return;
    const std::vector<std::string> &verbs = filling_init ? s->init_verbs : s->verbs;
    const std::set<std::string> all(verbs.begin(), verbs.end());
    se::async_host *const on = pc.ictx.host;
    for (const std::string &name : verbs) {
      // An -async form (ARIADNE_SPEC.md 11.7) is its plain form's call, returning a future.
      const bool future = name.size() > 6 && name.compare(name.size() - 6, 6, "-async") == 0 &&
                          all.count(name.substr(0, name.size() - 6)) != 0;
      const std::string verb = future ? name.substr(0, name.size() - 6) : name;
      se::builtins::register_fn(
          pc.env, name,
          [this, on, scope = pc.scope, name, verb, future](se::call_args args) -> se::value_t {
            return call(args, *on, scope, name, verb, future);
          });
    }
    // SH17d-5 the raster verbs, the process's own: as in process, init:'s have no document (its
    // raster-open refuses), and a raster keeps nothing in state here.
    if (s->rasters) {
      se::intrinsics_context ictx = pc.ictx;
      if (filling_init)
        ictx.document = nullptr;
      bind_raster_intrinsics(app, pc.env, ictx, false);
    }
  }

  se::value_t call(se::call_args args, se::async_host &on, const std::string &scope,
                   const std::string &name, const std::string &verb, bool future) {
    std::string cbor;
    try {
      // SH17d-10 an output of its data crosses by reference, for the shell to put the store's.
      SandboxOutputHandles outputs;
      se::cbor_options o = symbols();
      o.handles = &outputs;
      cbor = se::encode_cbor(se::make_list(std::vector<se::value_t>(args.begin(), args.end())), o);
    } catch (const std::invalid_argument &e) {
      throw se::dsl_error("TypeError", name + ": " + e.what() +
                                           ": only plain values cross to the shell "
                                           "(ARIADNE_SHELL_SH17.md 4.5)");
    }
    if (cbor.size() > kSandboxCallArgsMax)
      throw se::dsl_error("ValueError", name + ": its arguments weigh more than " +
                                            std::to_string(kSandboxCallArgsMax >> 10) +
                                            " KiB (ARIADNE_SHELL_SH17.md 4.5)");
    se::value_t result;
    std::shared_ptr<se::async_call> c;
    try {
      c = on.begin_external(args.context(), name, future, result);
    } catch (const std::exception &) {
      // 4.3: a program that may not park here (park_forbidden) cannot wait for the shell.
      throw se::dsl_error("RuntimeError",
                          name + ": it needs the shell, and the program cannot wait for it here "
                                 "(ARIADNE_SHELL_SH17.md 4.3)");
    }
    const std::int64_t id = ++next_call;
    calls[id] = c;
    send(se::make_dict({{"k", se::value_t("call")},
                        {"id", se::value_t(id)},
                        {"verb", se::value_t(verb)},
                        {"args", se::value_t(se::bytes_value{std::move(cbor)})},
                        {"scope", se::value_t(scope)}}));
    return result;
  }

  bool on_scope(const se::value_t &msg, std::string &why) {
    const std::string scope = text(field(msg, "scope"));
    const std::string o = text(field(msg, "owner")), r = text(field(msg, "root"));
    if (scope.empty() || o.empty()) {
      why = "a scope with no scope or owner";
      return false;
    }
    if (!programs) {
      owner = o;
      root = r;
      programs = std::make_unique<ProgramHost>(app, root, owner, &channels, &document, hooks());
    } else if (o != owner || r != root) {
      why = "a scope of another owner (" + o + ")";
      return false;
    }
    ScopePrincipal who;
    who.principal = text(field(msg, "principal"));
    who.host_verbs = strings(field(msg, "verbs"));
    who.files_root = text(field(msg, "files_root"));
    if (who.principal.empty())
      who.principal = "local";
    if (const std::string e = set_scope_principal(app, scope, who); !e.empty()) {
      why = "its principal was refused: " + e;
      return false;
    }
    Scope &s = scopes[scope];
    s.verbs = strings(field(msg, "names"));
    s.init_verbs = strings(field(msg, "init_names"));
    const std::vector<std::string> has = strings(field(msg, "has")),
                                   init_has = strings(field(msg, "init_has"));
    s.has = std::set<std::string>(has.begin(), has.end());
    s.init_has = std::set<std::string>(init_has.begin(), init_has.end());
    // SH17d-5 the verbs bound here, not as calls: the raster verbs, when the shell has them.
    s.rasters = false;
    for (const std::string &v : strings(field(msg, "own")))
      s.rasters = s.rasters || sandbox_own_verb(v);
    if (s.rasters && !rasters)
      rasters = std::make_unique<SandboxRasterSender>(document, send);
    return true;
  }

  bool on_define(const se::value_t &msg, std::string &why) {
    const std::string scope = text(field(msg, "scope"));
    const auto it = scopes.find(scope);
    if (it == scopes.end()) {
      why = "a define for a scope it was not told of (" + scope + ")";
      return false;
    }
    it->second.preludes[integer(field(msg, "version"))] = text(field(msg, "prelude"));
    return true;
  }

  bool under_init(const std::string &scope) const {
    for (const std::string &s : initing)
      if (path_under(scope, s))
        return true;
    return false;
  }

  bool on_start(const se::value_t &msg, std::string &why) {
    const std::string kind = text(field(msg, "kind")), scope = text(field(msg, "scope"));
    const Scope *s = programs ? scope_of(scope) : nullptr;
    if (!s) {
      why = "a start for a scope it was not told of (" + scope + ")";
      return false;
    }
    if (kind != "init" && kind != "tick" && kind != "action" && kind != "process") {
      why = "a start of no kind it knows (" + kind + ")";
      return false;
    }
    if (kind != "init" && under_init(scope)) { // 4.3 after its init:, as in the shell
      waiting.push_back(msg);
      return true;
    }
    const std::int64_t id = integer(field(msg, "id"));
    const auto p = s->preludes.find(integer(field(msg, "version")));
    const std::string prelude = p == s->preludes.end() ? std::string() : p->second;
    const std::string source = text(field(msg, "source"));
    if (cov) [[unlikely]]
      cov->add_origins_text(source, text(field(msg, "cov")));
    if (kind == "tick") {
      Resident &r = residents[scope];
      stop(r);
      r = Resident{};
      r.channel = text(field(msg, "channel"));
      r.body = source;
      r.prelude = prelude;
      r.max_step_time = number(field(msg, "max_step_time"));
      ensure(scope, r);
      return true;
    }
    const bool init = kind == "init";
    std::optional<double> lock_timeout;
    if (init)
      lock_timeout = 0.0;
    else if (const se::value_t t = field(msg, "lock_timeout"); !t.is_nil())
      lock_timeout = number(t);
    std::shared_ptr<ProgramContext> ctx = make(scope, lock_timeout, init);
    if (init) // the init lane never waits for a lock (docs/STATE_EXEC_LOCKS.md 5.5)
      ctx->ictx.lock_wait_allowed = false;
    if (const se::value_t event = field(msg, "event");
        std::holds_alternative<se::dict_ptr>(event.v))
      ctx->env->set("event", event);
    se::execute_options opts;
    opts.name = text(field(msg, "name"));
    opts.env = ctx->env;
    opts.owner = owner;
    opts.owner_root = root;
    opts.root_path = ctx->ictx.root_path;
    // init: runs to its own caps, as the shell's run_init does at a load: it draws on no frame
    // budget, so a document's setup is not held across frames here when it is not in the shell.
    if (!init)
      opts.account = ctx->account;
    opts.max_steps = init ? kSandboxInitMaxSteps
                          : static_cast<std::uint64_t>(
                                std::max<std::int64_t>(0, integer(field(msg, "max_steps"))));
    opts.max_time = init ? kSandboxInitMaxSeconds : number(field(msg, "max_time"));
    opts.max_memory =
        static_cast<std::uint64_t>(std::max<std::int64_t>(0, integer(field(msg, "max_memory"))));
    opts.max_step_time = number(field(msg, "max_step_time"));
    int pid = -1;
    try {
      pid = sched.execute(prelude + source, opts);
    } catch (const std::exception &e) {
      ended(id, std::string("failed: ") + e.what());
      return true;
    }
    if (cov) [[unlikely]]
      cov->program_started(ctx->cov_text = source);
    if (init)
      initing.insert(scope);
    started[pid] = Started{id, kind, scope, std::move(ctx)};
    return true;
  }

  std::shared_ptr<ProgramContext> make(const std::string &scope, std::optional<double> lock_timeout,
                                       bool init) {
    filling_init = init;
    std::shared_ptr<ProgramContext> ctx;
    try {
      ctx = programs->make_context(scope, sched, host, lock_timeout,
                                   std::make_shared<const NotifyScope>(), account_for(scope),
                                   nullptr, nullptr);
    } catch (...) {
      filling_init = false;
      throw;
    }
    filling_init = false;
    // A child it spawns or forks runs in a context of its own made from its parent's, reaped once
    // it ends; init:'s children get init:'s verbs, as in the shell's init lane, and its mark and
    // grant (ProgramContext::no_programs, proc_grant).
    ctx->ictx.spawn_context = [this, init, notify = ctx->notify, no = ctx->no_programs,
                               grant = ctx->proc_grant](const se::intrinsics_context &p) {
      filling_init = init;
      try {
        se::spawn_setup s =
            programs->spawn_child(p, notify, nullptr, no, grant, nullptr, &children);
        filling_init = false;
        return s;
      } catch (...) {
        filling_init = false;
        throw;
      }
    };
    ctx->ictx.on_child = [this](int pid) { children.push_back(pid); };
    return ctx;
  }

  void ensure(const std::string &scope, Resident &r) {
    if (r.body.empty() || r.pid >= 0 || r.given_up || ticks < r.retry_at)
      return;
    try {
      r.ctx = make(scope, std::nullopt, false);
      se::execute_options opts;
      opts.env = r.ctx->env;
      opts.owner = owner;
      opts.owner_root = root;
      opts.root_path = r.ctx->ictx.root_path;
      opts.account = r.ctx->account;
      opts.max_step_time = r.max_step_time; // a resident loops forever: no total caps
      r.pid = sched.execute(r.prelude + "(while t (let ((event (msg-recv \"" + r.channel +
                                "\"))) " + r.body + "))",
                            opts);
      if (cov) [[unlikely]]
        cov->program_started(r.ctx->cov_text = r.body);
      r.started = ticks;
    } catch (const std::exception &e) {
      r.given_up = true; // its text is what failed: starting it again would fail the same way
      warn("ari: resident failed to start [" + r.channel + "]: " + e.what());
    }
  }
  void stop(Resident &r) {
    if (r.pid >= 0) {
      sched.kill(r.pid);
      sched.reap(r.pid);
    }
    r.pid = -1;
    r.ctx.reset();
  }
  // A resident that was killed or failed: said, reaped, and restarted later (or given up).
  void retire_if_stopped(const std::string &scope, Resident &r) {
    if (r.pid < 0)
      return;
    if (cov && r.ctx) [[unlikely]]
      count_program(*cov, sched, r.pid, *r.ctx);
    const auto info = sched.get_process_info(r.pid);
    if (info && !se::is_finished(info->status))
      return;
    const std::string lane = "on_tick: of mount '" + scope + "'";
    if (info && info->status == se::process_status::killed)
      warn("ari: " + lane + " resident [" + r.channel +
           "] stopped: " + sched.get_exit_error(r.pid).value_or("killed"));
    else if (info && info->status == se::process_status::failed)
      warn("ari: " + lane + " resident [" + r.channel + "] failed: " +
           failure_report(sched.get_exit_exception(r.pid), sched.get_exit_error(r.pid)));
    sched.reap(r.pid);
    r.pid = -1;
    r.ctx.reset();
    r.quick_stops = ticks - r.started < kQuickStop ? r.quick_stops + 1 : 1;
    if (r.quick_stops > kMaxQuickStops) {
      r.given_up = true;
      warn("ari: " + lane + " resident [" + r.channel + "] stopped " +
           std::to_string(kMaxQuickStops) +
           " times in a row soon after starting: not restarted "
           "again");
      return;
    }
    const std::uint64_t delay =
        r.quick_stops <= 1 ? 0
                           : std::min(kRestartMaxDelay, std::uint64_t{1} << (r.quick_stops - 2));
    r.retry_at = ticks + delay;
  }

  // A scope's arena, in the place of the one it had: played here from the next tick on, or none any
  // more. The shell read the same block and gave its warnings; what is said here is only that it
  // cannot be played.
  bool on_arena(const se::value_t &msg, std::string &why) {
    arena_order order;
    if (!read_arena_message(msg, order, &why))
      return false;
    if (order.scope.empty() || !path_under(order.scope, mount)) {
      why = "an arena for a scope that is not its application's (" + order.scope + ")";
      return false;
    }
    arenas.erase(order.scope); // first: the new one takes the same room
    if (!order.play)
      return true;
    try {
      std::string reason;
      std::vector<std::string> warnings;
      const auto spec = std::make_shared<arena_spec>();
      if (!parse_arena_spec(order.block, *spec, warnings)) {
        arena_warn(order.scope, warnings.empty() ? "arena: no game in it" : warnings.back());
        return true;
      }
      // No room of its liking: "local" is the outermost document's, and this one is mounted.
      arena_host::options opt;
      opt.scope = order.scope;
      opt.levels = std::move(order.levels);
      opt.warn = [this, scope = order.scope](const std::string &text) { arena_warn(scope, text); };
      if (std::unique_ptr<arena_host> h = arena_host::make(app, spec, std::move(opt), &reason))
        arenas[order.scope] = std::move(h);
      else
        arena_warn(order.scope, "arena: " + reason);
    } catch (const std::exception &e) {
      arena_warn(order.scope, std::string("arena: ") + e.what());
    }
    return true;
  }
  // As the shell says it of an arena it plays itself; it shows each text once, so whose it is is in
  // it.
  void arena_warn(const std::string &scope, const std::string &text) {
    warn("ari: mount '" + scope + "': " + text);
  }
  // Every arena's frame, `dt` seconds after the last, but one whose document still sets itself up.
  // One that throws goes, and the others play on.
  void play_arenas(double dt) {
    for (auto it = arenas.begin(); it != arenas.end();) {
      try {
        if (!under_init(it->first))
          it->second->frame(dt);
        ++it;
      } catch (const std::exception &e) {
        arena_warn(it->first, std::string("arena: the game stopped: ") + e.what());
        it = arenas.erase(it);
      }
    }
  }

  void on_tick(const se::value_t &msg) {
    ack_frame = integer(field(msg, "frame"));
    ++ticks;
    // The accounts' new frame, and (await) crosses it (4.8).
    sched.wake_awaiting();
    for (auto &[scope, r] : residents) {
      ensure(scope, r);
      if (r.pid >= 0 && sched.pending_message_count(r.channel) == 0)
        sched.post_message(r.channel, se::value_t(std::string("tick")));
    }
    // Here and not in run(), which runs once for all the ticks that came together: each has its
    // own input ahead of it.
    play_arenas(number(field(msg, "dt")));
  }

  void on_kill(const se::value_t &msg) {
    if (const se::value_t pid = field(msg, "pid"); !pid.is_nil()) {
      const int n = static_cast<int>(integer(pid));
      if (const auto info = sched.get_process_info(n);
          info && info->owner == owner && !se::is_finished(info->status))
        sched.kill(n);
      return;
    }
    const std::string scope = text(field(msg, "scope"));
    if (scope.empty())
      return;
    for (auto it = residents.begin(); it != residents.end();) {
      if (path_under(it->first, scope)) {
        stop(it->second);
        it = residents.erase(it);
      } else {
        ++it;
      }
    }
    std::erase_if(arenas, [&](const auto &a) { return path_under(a.first, scope); });
    std::erase_if(waiting,
                  [&](const se::value_t &m) { return path_under(text(field(m, "scope")), scope); });
    for (const se::process_info &p : sched.list_processes())
      if (p.owner == owner && !se::is_finished(p.status) && path_under(absolute(p.scope), scope))
        sched.kill(p.pid);
  }

  void on_budget(const se::value_t &msg) {
    const std::string scope = text(field(msg, "scope"));
    if (scope.empty())
      return;
    std::shared_ptr<se::frame_account> &a = accounts[scope];
    if (!a)
      a = std::make_shared<se::frame_account>();
    a->max_steps.store(
        static_cast<std::uint64_t>(std::max<std::int64_t>(0, integer(field(msg, "steps")))));
    a->max_seconds.store(number(field(msg, "time")));
    a->max_memory.store(
        static_cast<std::uint64_t>(std::max<std::int64_t>(0, integer(field(msg, "memory")))));
  }

  bool on_answer(const se::value_t &msg, std::string &why) {
    const auto it = calls.find(integer(field(msg, "id")));
    if (it == calls.end())
      return true; // its program is gone (killed): the answer is dropped
    const std::shared_ptr<se::async_call> c = it->second;
    calls.erase(it);
    if (const se::value_t error = field(msg, "error"); !error.is_nil()) {
      std::string cls = text(field(error, "class"));
      const std::vector<std::string> &names = se::exception_class_names();
      if (std::find(names.begin(), names.end(), cls) == names.end())
        cls = "RuntimeError";
      c->settle(se::value_t(),
                std::make_exception_ptr(se::dsl_error(cls, text(field(error, "message")))));
    } else {
      se::value_t value;
      try {
        const se::value_t bytes = field(msg, "value");
        if (const auto *b = std::get_if<se::bytes_value>(&bytes.v))
          value = se::decode_cbor(b->data, symbols());
      } catch (const std::exception &e) {
        why = std::string("an answer that is not CBOR: ") + e.what();
        return false;
      }
      c->settle(std::move(value), nullptr);
    }
    host.finish(c);
    return true;
  }

  // SH17f a part of a moved family's snapshot; the last one restores it (adopt), and the shell is
  // told how that went.
  bool on_adopt(const se::value_t &msg, std::string &why) {
    const std::int64_t id = integer(field(msg, "id"));
    const std::int64_t part = integer(field(msg, "part"), -1), parts = integer(field(msg, "parts"));
    MoveIn &m = moving[id];
    const se::value_t b = field(msg, "bytes");
    const auto *bytes = std::get_if<se::bytes_value>(&b.v);
    if (parts <= 0 || part != m.next || (m.parts != 0 && parts != m.parts) || !bytes) {
      moving.erase(id);
      why = "a move's part out of order";
      return false;
    }
    if (m.bytes.size() + bytes->data.size() > kMoveBytesMax) {
      moving.erase(id);
      why = "a move's snapshot past " + std::to_string(kMoveBytesMax >> 20) + " MiB";
      return false;
    }
    m.parts = parts;
    m.bytes += bytes->data;
    if (++m.next < m.parts)
      return true;
    const std::string all = std::move(m.bytes);
    moving.erase(id);
    // 4.14 the checksum of what came, against the shell's, before anything is restored.
    const se::value_t manifest = field(msg, "manifest");
    std::string refused = se::check_snapshot_digest(
        text(field(msg, "digest")), se::snapshot_digest({all, se::encode_cbor(manifest)}));
    try {
      if (refused.empty())
        refused = adopt(id, all, manifest);
    } catch (const std::exception &e) {
      refused = e.what();
    }
    send(se::make_dict({{"k", se::value_t("adopted")},
                        {"id", se::value_t(id)},
                        {"refused", se::value_t(refused)}}));
    return true;
  }

  // The family restored frozen, each member with its pid and an environment its program host built
  // for its scope, as a program started there gets (MC.7), and taken into the bookkeeping as what
  // the shell says it was: a mount's resident, a started program whose end the shell waits for, or
  // a child. "" when it was, else why not (nothing restored).
  std::string adopt(std::int64_t id, const std::string &bytes, const se::value_t &manifest) {
    if (!programs)
      return "it was told of no scope";
    struct Member {
      std::string kind, scope, channel, body, prelude;
      std::int64_t start = 0;
      double max_step_time = 0.0;
      std::optional<double> lock_timeout;
    };
    std::map<int, Member> members;
    if (const auto *l = std::get_if<se::list_ptr>(&manifest.v); l && *l)
      for (const se::value_t &e : **l) {
        Member mm;
        mm.kind = text(field(e, "kind"));
        mm.scope = text(field(e, "scope"));
        mm.channel = text(field(e, "channel"));
        mm.body = text(field(e, "body"));
        mm.prelude = text(field(e, "prelude"));
        mm.start = integer(field(e, "id"));
        mm.max_step_time = number(field(e, "max_step_time"));
        if (const se::value_t t = field(e, "lock_timeout"); !t.is_nil())
          mm.lock_timeout = number(t);
        if (!scope_of(mm.scope))
          return "a member at a scope it was not told of (" + mm.scope + ")";
        members[static_cast<int>(integer(field(e, "pid")))] = std::move(mm);
      }
    if (bytes.empty()) { // a family of none: nothing ran in the shell, so nothing is restored
      if (!members.empty())
        return "a manifest without its snapshot";
      frozen[id] = {};
      return std::string();
    }
    cvc::state &tree = cvc::state::instance(app);
    const std::string at = std::string(kMoveNode) + cvc::state::SEPARATOR + std::to_string(id);
    struct Remove {
      cvc::state &tree;
      const char *name;
      ~Remove() {
        try {
          tree.removeChild(name);
        } catch (...) {
        }
      }
    } remove{tree, kMoveNode};
    cvc::state &node = tree(at);
    decode_move_snapshot(bytes, node);
    std::map<int, std::shared_ptr<ProgramContext>> contexts; // by each group's first member
    const se::family_restored back = sched.restore_family(
        node,
        [&](const se::process &p) {
          const auto it = members.find(p.pid);
          if (it == members.end())
            throw std::runtime_error("pid " + std::to_string(p.pid) + " is not in its manifest");
          std::shared_ptr<ProgramContext> ctx =
              make(it->second.scope, it->second.lock_timeout, false);
          contexts[p.pid] = ctx;
          return se::restore_env{ctx->env, ctx, &ctx->ictx, ctx->account};
        },
        se::family_pids::keep);
    if (!back.ok())
      return back.refused;
    for (const int pid : back.pids) {
      adopted.insert(pid);
      const auto it = members.find(pid);
      const auto c = contexts.find(pid);
      std::shared_ptr<ProgramContext> ctx = c == contexts.end() ? nullptr : c->second;
      if (it == members.end()) {
        children.push_back(pid);
        continue;
      }
      const Member &mm = it->second;
      if (mm.kind == "tick") {
        Resident &r = residents[mm.scope];
        stop(r);
        r = Resident{};
        r.channel = mm.channel;
        r.body = mm.body;
        r.prelude = mm.prelude;
        r.max_step_time = mm.max_step_time;
        r.ctx = std::move(ctx);
        r.pid = pid;
        r.started = ticks;
      } else if (mm.kind == "action" || mm.kind == "process") {
        started[pid] = Started{mm.start, mm.kind, mm.scope, std::move(ctx)};
      } else {
        children.push_back(pid);
      }
    }
    frozen[id] = back.pids;
    return std::string();
  }

  // SH17f the shell killed its copies: the family runs here from now.
  void on_thaw(const se::value_t &msg) {
    const auto it = frozen.find(integer(field(msg, "id")));
    if (it == frozen.end())
      return;
    for (const int pid : it->second)
      sched.thaw(pid);
    frozen.erase(it);
  }

  // SH17f a message sent on one of the family's keys since its snapshot, sent on here.
  bool on_post(const se::value_t &msg, std::string &why) {
    const std::string key = text(field(msg, "key"));
    const se::value_t b = field(msg, "value");
    const auto *bytes = std::get_if<se::bytes_value>(&b.v);
    if (key.empty() || !bytes) {
      why = "a post with no key or value";
      return false;
    }
    se::value_t value;
    try {
      value = se::decode_cbor(bytes->data, symbols());
    } catch (const std::exception &e) {
      why = std::string("a post whose value is not CBOR: ") + e.what();
      return false;
    }
    sched.post_message(key, std::move(value));
    return true;
  }

  void ended(std::int64_t id, const std::string &how) {
    send(se::make_dict(
        {{"k", se::value_t("ended")}, {"id", se::value_t(id)}, {"how", se::value_t(how)}}));
  }
  void warn(const std::string &text) {
    send(se::make_dict({{"k", se::value_t("warn")}, {"text", se::value_t(text)}}));
  }

  // What ended since: each started program's end told, the inits' waiting starts let go, children
  // reaped, residents restarted.
  void sweep() {
    std::vector<std::string> inited;
    for (auto it = started.begin(); it != started.end();) {
      const int pid = it->first;
      if (cov && it->second.ctx) [[unlikely]]
        count_program(*cov, sched, pid, *it->second.ctx);
      const auto info = sched.get_process_info(pid);
      if (info && !se::is_finished(info->status)) {
        ++it;
        continue;
      }
      std::string how;
      if (info && info->status == se::process_status::killed)
        how = "did not complete: " + sched.get_exit_error(pid).value_or("killed");
      else if (info && info->status == se::process_status::failed)
        how = "failed: " + failure_report(sched.get_exit_exception(pid), sched.get_exit_error(pid));
      sched.reap(pid);
      if (it->second.kind == "init")
        inited.push_back(it->second.scope);
      ended(it->second.id, how);
      it = started.erase(it);
    }
    std::erase_if(children, [&](int pid) {
      const auto info = sched.get_process_info(pid);
      if (info && !se::is_finished(info->status))
        return false;
      const std::string why = sched.get_exit_error(pid).value_or("killed");
      if (info && info->status == se::process_status::killed && why != se::kMovedExitError)
        warn("ari: on: spawned program did not complete: " + why); // a moved one goes on
      else if (info && info->status == se::process_status::failed)
        warn("ari: on: spawned program failed: " +
             failure_report(sched.get_exit_exception(pid), sched.get_exit_error(pid)));
      sched.reap(pid);
      return true;
    });
    for (auto &[scope, r] : residents)
      retire_if_stopped(scope, r);
    if (!inited.empty()) {
      for (const std::string &s : inited)
        initing.erase(s);
      std::deque<se::value_t> again;
      again.swap(waiting);
      std::string why;
      for (const se::value_t &m : again)
        on_start(m, why); // its scope was checked when it came
    }
  }

  // Each budget scope's readings, and the memory its processes hold now (which the scheduler parks
  // them for past its cap, as the shell's measure does in process).
  se::value_t readings() {
    std::map<std::string, std::uint64_t> bytes;
    for (const se::process_info &p : sched.list_processes()) {
      if (p.owner != owner || se::is_finished(p.status))
        continue;
      const std::string at = absolute(p.scope);
      std::string best;
      for (const auto &[s, a] : accounts)
        if (path_under(at, s) && s.size() > best.size())
          best = s;
      if (!best.empty())
        bytes[best] += p.current_memory + p.heap_memory;
    }
    std::vector<se::value_t> out;
    for (const auto &[s, a] : accounts) {
      a->memory.store(bytes[s]);
      out.push_back(se::make_dict({
          {"scope", se::value_t(s)},
          {"last_steps", se::value_t(static_cast<std::int64_t>(a->last_steps.load()))},
          {"last_seconds", se::value_t(a->last_seconds.load())},
          {"last_held", se::value_t(a->last_held.load())},
          {"held", se::value_t(a->held.load())},
          {"holds", se::value_t(static_cast<std::int64_t>(a->holds.load()))},
          {"steps", se::value_t(static_cast<std::int64_t>(a->steps.load()))},
          {"memory", se::value_t(static_cast<std::int64_t>(bytes[s]))},
      }));
    }
    return se::make_list(std::move(out));
  }

  // 4.4 its processes, as (ps) lists them with a few of (inspect)'s fields, when they changed and
  // at most twice a second.
  void push_rows() {
    const auto now = std::chrono::steady_clock::now();
    if (now - rows_at < std::chrono::duration<double>(kPsInterval))
      return;
    std::vector<se::value_t> rows;
    for (const se::process_info &p : sched.list_processes()) {
      if (p.owner != owner || se::is_finished(p.status))
        continue;
      rows.push_back(se::make_dict({
          {"pid", se::value_t(static_cast<std::int64_t>(p.pid))},
          {"name", se::value_t(p.name)},
          {"status", se::value_t(std::string(se::to_string(p.status)))},
          {"priority", se::value_t(static_cast<std::int64_t>(p.priority))},
          {"uid", se::value_t(p.uid)},
          {"steps", se::value_t(static_cast<std::int64_t>(p.step_count))},
          {"scope", se::value_t(p.scope)},
          {"memory", se::value_t(static_cast<std::int64_t>(p.current_memory + p.heap_memory))},
          {"elapsed_time", se::value_t(p.elapsed_time)},
      }));
    }
    se::value_t list = se::make_list(std::move(rows));
    std::string key;
    try {
      key = se::encode_cbor(list);
    } catch (const std::exception &) {
      return;
    }
    if (key == last_rows)
      return;
    last_rows = std::move(key);
    rows_at = now;
    send(se::make_dict({{"k", se::value_t("ps")}, {"rows", std::move(list)}}));
  }
};

SandboxPrograms::SandboxPrograms(cvc::app &app, std::string mount, Send send,
                                 std::shared_ptr<std::atomic<int>> pids)
    : m_(std::make_unique<Impl>(app, std::move(mount), std::move(send), std::move(pids))) {}

SandboxPrograms::~SandboxPrograms() = default;

bool SandboxPrograms::on_control(const std::string &kind, const se::value_t &msg,
                                 std::string &why) {
  try {
    if (kind == kSandboxRasterAck) { // SH17d-5 the shell took its rasters' last batch
      if (m_->rasters)
        m_->rasters->on_ack();
      return true;
    }
    if (kind == "scope")
      return m_->on_scope(msg, why);
    if (kind == "define")
      return m_->on_define(msg, why);
    if (kind == "start")
      return m_->on_start(msg, why);
    if (kind == "tick") {
      m_->on_tick(msg);
      return true;
    }
    if (kind == "arena")
      return m_->on_arena(msg, why);
    if (kind == "kill") {
      m_->on_kill(msg);
      return true;
    }
    if (kind == "budget") {
      m_->on_budget(msg);
      return true;
    }
    if (kind == "answer")
      return m_->on_answer(msg, why);
    if (kind == "adopt")
      return m_->on_adopt(msg, why);
    if (kind == "thaw") {
      m_->on_thaw(msg);
      return true;
    }
    if (kind == "post")
      return m_->on_post(msg, why);
  } catch (const std::exception &e) {
    why = kind + ": " + e.what();
    return false;
  }
  why = "a control message it does not take (" + kind + ")";
  return false;
}

std::chrono::steady_clock::time_point SandboxPrograms::run() {
  Impl &m = *m_;
  m.sched.drain_ingress();
  if (m.sched.has_runnable())
    m.sched.sync_run_steps(kSliceSteps, kSliceSeconds);
  if (m.flush) // what they wrote goes before what ended
    m.flush();
  if (m.rasters) // SH17d-5 and what their rasters published
    m.rasters->send();
  m.sweep();
  if (m.ack_frame) {
    m.send(se::make_dict({{"k", se::value_t("ack")},
                          {"frame", se::value_t(*m.ack_frame)},
                          {"accounts", m.readings()}}));
    m.ack_frame.reset();
  }
  m.push_rows();
  const auto now = std::chrono::steady_clock::now();
  if (m.sched.has_runnable())
    return now;
  // The last run's earliest timer; one already past (the report is the last run's, and nothing ran
  // since) is looked at again a millisecond on, when the next drain wakes what is due.
  const se::async_scheduler::run_report &report = m.sched.last_run_report();
  std::chrono::steady_clock::time_point next = report.next_deadline;
  // A process waiting for the next frame is the shell's tick's to wake, not a millisecond beat.
  if (report.awaiting_frame && !report.precise)
    next = std::chrono::steady_clock::time_point::max();
  else if (next <= now)
    next = now + std::chrono::milliseconds(1);
  // Rows that changed while they could not be pushed yet are pushed when they may be.
  const auto rows_due = m.rows_at + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                        std::chrono::duration<double>(kPsInterval));
  if (!m.started.empty() || !m.residents.empty() || !m.children.empty())
    next = std::min(next, rows_due);
  return next;
}

void SandboxPrograms::set_flush(std::function<void()> flush) { m_->flush = std::move(flush); }

void SandboxPrograms::set_waker(std::function<void()> wake) {
  std::lock_guard<std::mutex> l(m_->waker_m);
  m_->waker = std::move(wake);
}

se::async_scheduler &SandboxPrograms::scheduler() { return m_->sched; }

} // namespace cvc::ariadne

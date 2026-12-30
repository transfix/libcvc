// The process snapshot verbs (docs/STATE_EXEC_DEVELOPER_GUIDE.md section 9): a program moves a
// process itself.
//
//   (snapshot pid [end])  the process's sealed bytes, taken between steps; with a true `end`, the
//                         process is killed in the same between-steps action, so nothing it does
//                         after the snapshot is lost (a move).
//   (restore snap [name]) a new process from the bytes; its pid.
//
// A snapshot is sealed (process_snapshot.h): its bytes carry an HMAC under the app's key, and
// restore refuses bytes that don't carry it, before decoding anything, since the evaluator trusts a
// decoded frame. The seal says the app made the bytes; it does not say who may run them. A restored
// process gets nothing from the snapshot that its restorer doesn't have: the restorer's identity
// (uid, owner, owner root, parent), its natives (from its spawn context, as a spawned child's),
// caps no looser than its own, a priority clamped as a spawn's is, its own chroot (a snapshot
// taken at another is refused), and a channel wait only on a key it could wait on itself.

#include "snapshot_intrinsics.h"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/process_snapshot.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/state_value_codec.h>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace cvc::state_exec::detail {

namespace {

using fields_t = std::vector<std::pair<std::string, value_t>>;
using state_ptr = cvc::state::state_ptr;

// 16 random hex digits, for a name no program can guess.
std::string random_hex() {
  std::random_device rd;
  const std::uint64_t r = (static_cast<std::uint64_t>(rd()) << 32) ^ rd();
  static constexpr char kDigits[] = "0123456789abcdef";
  std::string out(16, '0');
  for (std::size_t i = 0; i < out.size(); ++i)
    out[i] = kDigits[(r >> (4 * i)) & 0xf];
  return out;
}

// A node of its own at the app's root, for the codec to write a snapshot in or read one from, and
// taken out of the tree when the call is done. Its name is random: two groups' calls at once each
// have their own.
class scratch_node {
public:
  explicit scratch_node(cvc::app &app)
      : top_(cvc::state::instance(app)), name_("__state_exec_snapshot_" + random_hex()),
        node_(top_.sharedChild(name_)) {}
  ~scratch_node() {
    try {
      top_.removeChild(name_);
    } catch (...) {
    }
  }
  scratch_node(const scratch_node &) = delete;
  scratch_node &operator=(const scratch_node &) = delete;
  cvc::state &operator*() const { return *node_; }

private:
  cvc::state &top_;
  std::string name_;
  state_ptr node_;
};

// The process an intrinsic speaks for (intrinsics.cpp's running_process): the one the scheduler is
// stepping, else the context's own.
process *running_process(const intrinsics_context *ctx) {
  if (const process_ptr &running = ctx->sched->current_process())
    return running.get();
  return ctx->proc.get();
}

// Whether `path` is `root` or under it ("" is the whole tree).
bool path_within(const std::string &path, const std::string &root) {
  return root.empty() || path == root ||
         (path.size() > root.size() && path.compare(0, root.size(), root) == 0 &&
          path[root.size()] == cvc::state::SEPARATOR[0]);
}

int pid_arg(const value_t &v, const char *who) {
  const auto *n = std::get_if<int64_t>(&v.v);
  if (!n)
    throw dsl_error("TypeError", std::string(who) + ": expected a pid, got " + v.type_name());
  if (*n < INT_MIN || *n > INT_MAX)
    throw dsl_error("ValueError",
                    std::string(who) + ": no process has the pid " + std::to_string(*n));
  return static_cast<int>(*n);
}

// ---------------------------------------------------------------------------
// snapshot
// ---------------------------------------------------------------------------

// A snapshot taken, or why not: `reason` is the refusal's name ("" when taken), as
// to_string(move_refusal) gives it, or "unwritable", "too big", "scheduler".
struct taken {
  std::string bytes;
  std::string reason;
  std::string message;
};

// Process `pid` of `s`, sealed with `app`'s key, between steps; with `end`, killed once taken.
// `limit`: the most bytes the caller may hold (its eval_alloc_limit when it asked).
taken take_snapshot(scheduler_base &s, cvc::app &app, int pid, bool end,
                    std::optional<std::size_t> limit) {
  taken out;
  const auto refuse = [&out](std::string reason, std::string message) {
    out.bytes.clear();
    out.reason = std::move(reason);
    out.message = std::move(message);
    return out;
  };
  try {
    scratch_node scratch(app);
    // by_verb: a process bound to its host's own edge keys may be taken, since restore gives it
    // its restorer's binding (admit); hosts' own snapshots and migrate refuse it.
    if (auto *as = dynamic_cast<async_scheduler *>(&s)) {
      family_options verb;
      verb.by_verb = true;
      const family_check c = as->can_snapshot(std::span<const int>(&pid, 1), verb);
      if (!c.ok())
        return refuse(to_string(c.what), c.message);
      if (!as->snapshot(pid, *scratch, true))
        return refuse("unknown", "snapshot: pid " + std::to_string(pid) + " is not here");
    } else if (auto *ss = dynamic_cast<scheduler *>(&s)) {
      std::string what;
      if (std::string why = ss->snapshot_refusal(pid, &what, true); !why.empty())
        return refuse(std::move(what), std::move(why));
      if (!ss->snapshot(pid, *scratch, true))
        return refuse("unknown", "snapshot: pid " + std::to_string(pid) + " is not here");
    } else {
      return refuse("scheduler", "snapshot: this scheduler takes no snapshots");
    }
    out.bytes = seal_snapshot(app, *scratch);
  } catch (const std::exception &e) {
    // The codec's refusal: a closure generator, a host object in a node's data.
    return refuse("unwritable", std::string("snapshot: ") + e.what());
  }
  if (limit && out.bytes.size() > *limit)
    return refuse("too big", "snapshot: pid " + std::to_string(pid) + "'s snapshot is " +
                                 std::to_string(out.bytes.size()) +
                                 " bytes, more than the caller may allocate at once (" +
                                 std::to_string(*limit) + ", limits.max_alloc_bytes)");
  if (end) { // "moved": a host reporting its children that ended killed leaves it out
    if (auto *as = dynamic_cast<async_scheduler *>(&s))
      as->kill(pid, kMovedExitError);
    else if (auto *ss = dynamic_cast<scheduler *>(&s))
      ss->kill(pid, kMovedExitError);
  }
  return out;
}

dsl_error refusal(const taken &t, int pid) {
  return dsl_error("RuntimeError", t.message, "dsl",
                   {{"reason", value_t(t.reason)}, {"pid", value_t(static_cast<int64_t>(pid))}});
}

// What a snapshot's caller waits for: settled between steps by the query the verb posts, then
// read by the caller's await_call frame when the reply wakes it. Read and settled on the
// scheduler's thread only.
class snapshot_call final : public awaitable {
public:
  explicit snapshot_call(int pid) : pid_(pid) {}
  const std::string &function_name() const override { return name_; }
  bool finished() const override { return finished_; }
  bool wait(std::optional<double>) override { return finished_; }
  value_t outcome() override {
    if (!finished_) // a message on its reply key from something else
      throw dsl_error("RuntimeError", "snapshot: woken before its snapshot was taken", "dsl",
                      {{"reason", value_t(std::string("woken"))},
                       {"pid", value_t(static_cast<int64_t>(pid_))}});
    if (!taken_.reason.empty())
      throw refusal(taken_, pid_);
    return make_bytes(taken_.bytes);
  }
  void settle(taken t) {
    taken_ = std::move(t);
    finished_ = true;
  }

private:
  std::string name_ = "snapshot";
  int pid_;
  bool finished_ = false;
  taken taken_;
};

// (snapshot pid [end]): process `pid`'s sealed bytes. A process of the caller's own: another
// owner's pid, or one this group doesn't have, is unknown (nil, as kill gives #f); another uid's,
// or one outside the caller's chroot, is a PermissionError. The snapshot is taken between steps:
// the caller waits for it at the call. A refusal is a RuntimeError with `reason` and `pid`.
value_t intrinsic_snapshot(intrinsics_context *ctx, call_args args) {
  if (args.empty() || args.size() > 2)
    throw dsl_error("TypeError",
                    "snapshot: expected 1 or 2 arguments, got " + std::to_string(args.size()));
  if (!ctx->sched)
    throw std::runtime_error("snapshot: no scheduler bound");
  if (!ctx->root)
    throw std::runtime_error("snapshot: no state root bound");
  const int target = pid_arg(args[0], "snapshot");
  const bool end = args.size() == 2 && args[1].is_truthy();
  const int caller = ctx->sched->current_pid();
  const fields_t who = {{"pid", value_t(static_cast<int64_t>(target))}};
  const auto with_reason = [&who](const char *reason) {
    fields_t f = who;
    f.emplace_back("reason", value_t(std::string(reason)));
    return f;
  };
  if (caller >= 0 && target == caller)
    throw dsl_error("RuntimeError",
                    "snapshot: a process can't snapshot itself (it is being stepped; snapshot it "
                    "from another)",
                    "dsl", with_reason("current"));
  scheduler_base &home = ctx->sched->resolved();
  // Whose it is: the caller's own owner (the owner rule: another's is unknown), uid and scope (its
  // snapshot holds its values, which the caller can read).
  const std::optional<process_info> info = home.get_process_info(target);
  const process *running = running_process(ctx);
  const std::string owner = running ? running->owner : std::string();
  if (!info || (!owner.empty() && info->owner != owner))
    return value_t();
  if (info->uid != ctx->uid)
    throw dsl_error("PermissionError",
                    "snapshot: process " + std::to_string(target) +
                        " runs as another user, and its snapshot would hold its values",
                    "dsl", with_reason("uid"));
  const std::string scope =
      process_scope(ctx->root_path, running ? running->owner_root : std::string());
  if ((info->owner != owner && !ctx->root_path.empty()) || !path_within(info->scope, scope))
    throw dsl_error("PermissionError",
                    "snapshot: process " + std::to_string(target) +
                        " runs outside the caller's scope, and its snapshot would hold its values",
                    "dsl", with_reason("scope"));
  cvc::app &app = ctx->root->context();
  const std::optional<std::size_t> limit = eval_alloc_limit(args.context());
  if (caller < 0) { // a host's call, between steps already: taken now
    const taken t = take_snapshot(home, app, target, end, limit);
    if (!t.reason.empty())
      throw refusal(t, target);
    return make_bytes(t.bytes);
  }
  if (!can_await(args.context()))
    throw dsl_error("RuntimeError",
                    "snapshot: can't wait for a snapshot here (inside a generator or a native "
                    "function's call)",
                    "dsl", with_reason("can't wait"));
  auto *as = dynamic_cast<async_scheduler *>(&home);
  auto *ss = as ? nullptr : dynamic_cast<scheduler *>(&home);
  if (!as && !ss)
    throw dsl_error("RuntimeError", "snapshot: this scheduler takes no snapshots", "dsl",
                    with_reason("scheduler"));
  // The caller waits on a key of its own, which the query wakes it on once the snapshot is
  // settled. A '#' key: never scoped, never passed to another group.
  const std::string key = "#snapshot@" + random_hex() + "." + std::to_string(caller);
  auto call = std::make_shared<snapshot_call>(target);
  control_cmd cmd;
  cmd.what = control_cmd::kind::query;
  cmd.query = [call, key, caller, target, end, limit, app = &app](scheduler_base &s) {
    try {
      // Only for a caller still waiting for it: one killed meanwhile takes nothing, ends nothing.
      const std::optional<process_info> c = s.get_process_info(caller);
      if (!c || !c->waiting_on || *c->waiting_on != "msg " + key)
        return;
      call->settle(take_snapshot(s, *app, target, end, limit));
      if (s.deliver_to_receivers(key, value_t()) == 0)
        (void)s.pop_pending_message(key);
    } catch (...) { // a query must not throw; the caller still waits, as for a closing scheduler
    }
  };
  const bool posted =
      as ? as->post_control(target, std::move(cmd)) : ss->post_control(target, std::move(cmd));
  if (!posted)
    throw dsl_error("RuntimeError", "snapshot: the scheduler is closing", "dsl",
                    with_reason("closing"));
  if (!ctx->sched->receive_message(caller, key))
    throw std::runtime_error("cannot suspend process " + std::to_string(caller));
  request_await(args.context(), {key, "snapshot", make_awaitable_handle(call)});
  return value_t();
}

// ---------------------------------------------------------------------------
// restore
// ---------------------------------------------------------------------------

// `cap` no looser than `bound` (0: no limit).
template <typename T> void cap_to(T &cap, T bound) {
  if (bound > 0 && (cap == 0 || cap > bound))
    cap = bound;
}

// Whether a planted grant link under the context's root (<root>.channels.<name>, a §12 mount's)
// resolves to `key`, as resolve_channel follows one.
bool granted_key(intrinsics_context *ctx, const std::string &key) {
  if (!ctx->root || ctx->root_path.empty())
    return false;
  cvc::state &root = pinned_root(ctx);
  const state_ptr chans = root.findDescendantShared(ctx->root_pins.back(), "channels");
  if (!chans)
    return false;
  for (const std::string &name : chans->childNames()) {
    const state_ptr n = chans->findDescendantShared(chans, name);
    if (n && n->isLink() && n->linkMode() == cvc::state::link_mode::transparent &&
        n->linkTarget() == key)
      return true;
  }
  return false;
}

// Whether the context's program could wait on the scheduler key `key` itself, under its channel
// policy (intrinsics.cpp's resolve_channel, enforce_channel_policy and enforce_sandbox_channel).
bool reaches_channel(intrinsics_context *ctx, const std::string &key) {
  const channel_policy *p = ctx->channels;
  const bool sandboxed = p && !p->sandbox.empty();
  if (key.find('#') != std::string::npos) // the runtime's: a sandbox reaches only its own
    return !sandboxed || (p->own_hash && p->own_hash(key));
  if (!sandboxed && !(p && p->enforce))
    return true; // a '/' channel is any key under the app's root
  const std::string &root = ctx->root_path;
  if (!root.empty() && key.size() > root.size() && path_within(key, root))
    return true; // its own
  if (granted_key(ctx, key))
    return true;
  if (sandboxed)
    return false;
  // A strict policy's declared channels (an unchrooted program's are their own keys), the reserved
  // stdin, stdout and stderr (IO-2: no declaration needed), and globals.
  if (root.empty() && (is_stdio_name(key) ||
                       std::find(p->declared.begin(), p->declared.end(), key) != p->declared.end()))
    return true;
  return std::find(p->global.begin(), p->global.end(), key) != p->global.end();
}

// What the restore verb gives a decoded process `p`, or a PermissionError with nothing restored:
// `opts` (restore_options: the caller's identity, a clamped priority, its account), the caller's
// chroot (which must be the one it ran at), caps no looser than the caller's, an async rate no
// lower, and a channel wait only where the caller could wait.
void admit(intrinsics_context *ctx, scheduler_base &home, const execute_options &opts, process &p) {
  const auto refuse = [](const std::string &why, const char *reason) {
    throw dsl_error("PermissionError", "restore: " + why, "dsl",
                    {{"reason", value_t(std::string(reason))}});
  };
  // Its context is a child of the restorer's, at the restorer's chroot: the process's state paths
  // and channels name what they named before only there.
  if (p.root_path != ctx->root_path)
    refuse("the snapshot's process ran chrooted at '" + p.root_path +
               "', and a restore runs it at the restoring program's chroot ('" + ctx->root_path +
               "')",
           "scope");
  if (p.recv_path && !reaches_channel(ctx, *p.recv_path))
    refuse("the snapshot's process waits on the channel '" + *p.recv_path +
               "', which the restoring program can't wait on",
           "channel");
  p.name = opts.name;
  p.uid = opts.uid;
  p.gid = opts.gid;
  p.owner = opts.owner;
  p.owner_root = opts.owner_root;
  p.parent_pid = opts.parent_pid;
  // IO-2: its restorer's, as a spawned child's. A snapshot carries no binding: the verb takes a
  // bound process only when its binding is its host's own edge keys alone.
  p.stdio = opts.stdio;
  p.priority = opts.priority;
  p.priority_floor = opts.priority_floor;
  p.priority_floor_explicit = opts.priority_floor_explicit;
  p.inherited_priority = INT_MAX;
  if (const process *running = running_process(ctx)) {
    cap_to(p.max_steps, running->max_steps);
    cap_to(p.max_time, running->max_time);
    cap_to(p.max_step_time, running->max_step_time);
    cap_to(p.max_memory, running->max_memory);
    cap_to(p.max_messages, running->max_messages);
    cap_to(p.max_message_bytes, running->max_message_bytes);
    cap_to(p.max_alloc_bytes, running->max_alloc_bytes);
    cap_to(p.heap_check_steps, running->heap_check_steps);
    // Its async calls cost it no fewer steps than its restorer's do.
    if (home.async_steps_per_cpu_ms(p) < home.async_steps_per_cpu_ms(*running))
      p.async_steps_per_cpu_ms = running->async_steps_per_cpu_ms;
  }
}

// (restore snap [name]): a process from a snapshot's bytes, as a child of the caller; its pid.
// Bytes that aren't a snapshot sealed in this app are a ValueError, before anything is decoded.
value_t intrinsic_restore(intrinsics_context *ctx, call_args args) {
  if (args.empty() || args.size() > 2)
    throw dsl_error("TypeError",
                    "restore: expected 1 or 2 arguments, got " + std::to_string(args.size()));
  if (!ctx->sched)
    throw std::runtime_error("restore: no scheduler bound");
  if (!ctx->root)
    throw std::runtime_error("restore: no state root bound");
  const auto *snap = std::get_if<bytes_value>(&args[0].v);
  if (!snap)
    throw dsl_error("TypeError",
                    "restore: expected a snapshot's bytes, got " + args[0].type_name());
  if (args.size() == 2 && !std::holds_alternative<std::string>(args[1].v))
    throw dsl_error("TypeError", "restore: expected a name, got " + args[1].type_name());
  eval_alloc_check(args.context(), snap->data.size(), "restore");
  scheduler_base &home = ctx->sched->resolved();
  auto *as = dynamic_cast<async_scheduler *>(&home);
  auto *ss = as ? nullptr : dynamic_cast<scheduler *>(&home);
  if (!as && !ss)
    throw dsl_error("RuntimeError", "restore: this scheduler restores no snapshots", "dsl",
                    {{"reason", value_t(std::string("scheduler"))}});
  cvc::app &app = ctx->root->context();
  scratch_node scratch(app);
  try { // the checksum, then the seal, before anything is decoded
    unseal_snapshot(app, snap->data, *scratch);
  } catch (const snapshot_refused &e) {
    throw dsl_error("ValueError", std::string("restore: ") + e.what() + "; nothing was restored",
                    "dsl", {{"reason", value_t(e.reason)}});
  }
  bool clamped = false;
  std::function<void(int)> spawned;
  execute_options opts;
  const restore_env_fn env_for = [&](const process &decoded) {
    // As a spawned child of the caller: its name and priority (clamped as a spawn's is) from the
    // snapshot, unless given; the rest from the caller.
    const value_t asked[] = {args[0], args.size() == 2 ? args[1] : value_t(decoded.name),
                             value_t(static_cast<int64_t>(decoded.priority))};
    opts = restore_options(ctx, asked, clamped);
    restore_env r;
    // Bound stdio needs a print that reads the binding, which the bare builtins' never does (IO-2),
    // so that child gets the plain intrinsics' context, as spawn's does.
    if (ctx->spawn_context || (opts.stdio && opts.stdio->any_bound())) {
      spawn_setup s = ctx->spawn_context ? ctx->spawn_context(*ctx) : make_spawn_context()(*ctx);
      r.env = std::move(s.env);
      r.keep_alive = std::move(s.context);
      r.context = s.intrinsics;
      spawned = std::move(s.spawned);
    } else {
      r.env = builtins::make_default_environment(); // the bare builtins, as spawn's child has
    }
    r.account = opts.account;
    r.admit = [ctx, &home, &opts](process &p) { admit(ctx, home, opts, p); };
    return r;
  };
  int pid = -1;
  try {
    pid = as ? as->restore_with(*scratch, env_for) : ss->restore_with(*scratch, env_for);
  } catch (const dsl_error &) {
    throw;
  } catch (const std::exception &e) { // a decode or a restore refused (a watch with no root)
    throw dsl_error("RuntimeError", std::string("restore: ") + e.what(), "dsl",
                    {{"reason", value_t(std::string("restore"))}});
  }
  if (clamped)
    ctx->sched->note_priority_clamped();
  if (spawned && pid >= 0)
    spawned(pid);
  return value_t(static_cast<int64_t>(pid));
}

} // namespace

void register_snapshot_intrinsics(environment_ptr env, intrinsics_context *ctx) {
  builtins::register_fn(env, "snapshot",
                        [ctx](call_args args) { return intrinsic_snapshot(ctx, args); });
  builtins::register_fn(env, "restore",
                        [ctx](call_args args) { return intrinsic_restore(ctx, args); });
}

} // namespace cvc::state_exec::detail

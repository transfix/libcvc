#ifndef CVC_CORE_SPAWN_SET_H
#define CVC_CORE_SPAWN_SET_H

// A host's spawn set (docs/STATE_EXEC_THREADED.md 4.2, 4.12, 4.15; Stage 3, S3-Q3, S3-Q4): the
// groups an owner's `spawn-isolated` children run in. The host makes one when it opts in (Ariadne:
// ariadne.exec.spawn_groups; pycvc: ExecPool(spawn_groups=); a C++ embedder constructs one), with
// all its groups at once, and owns it; the pool still owns no group. The set registers under its
// owner in the app's router (exec_router::register_spawn_targets), which is how the intrinsic finds
// it (scheduler_base::app_router, exec_router::spawn_targets_of), and implements state_exec's
// detail::spawn_targets (detail/spawn_targets.h).
//
// The rules (frozen by S3b.0):
// - Groups: `groups` exec_groups (0: the pool's threads, at least 1), each with the owner as its
//   owner tag, affinity any, no channel prefix and island = false (exec_group.h, S3d.0): a key no
//   prefix covers goes to group 0, so a child's channel keys reach its parent's home (the document
//   group, a pooled Exec's group, or group 0) and the router is on while the set lives. Each gets
//   its peers (exec_group::options::spawn_peers), immutable once the set is made, for S3c's forced
//   moves.
// - Driven as the host drives its own groups, so host-proxied bodies and deferred callbacks run on
//   the host's thread (td 4.9): `frame` registers each group as a frame group (app::
//   register_frame_group), pumped by every app::exec_pump_frame(); `listed` leaves them to the
//   host's own pump_all list (groups()); `attached` attaches them on the constructing thread
//   (exec_pool::attach), which services them (service(), or its own pump_host and wait_for_work).
//   At threads 0 and in builds without threads they are pumped on the host thread, so
//   `spawn-isolated` keeps its semantics (a copy of `args`, a fresh env, its own group) with no
//   parallelism.
// - Placement (S3-Q4; detail::spawn_targets::place): the group with the fewest live processes
//   (async_scheduler::live_processes), ties by creation order, so deterministic mode repeats; the
//   owner's gate entered (exec_router::owner_gate; S3-Q10); the child's context made on a view of
//   the parent's (below); the pid drawn from the app's pid source; the directory written; a spawn
//   entry posted (async_scheduler::post_process). The target creates the child at its next drain,
//   at that pid. A target that refuses the post (closing) is skipped: its directory entry erased,
//   the gate left, the next group tried with the same entry; with none left, RuntimeError.
//   The gate is entered before the host's spawn context runs, so a context slower than
//   pool.kill_owner's bound on its wait for the gate (10 s) makes its child after kill_owner has
//   returned. Spawn entries are not capped, and a drain applies every queued one, not bounded by
//   the pump's budget: a host that places from its own threads (spawn(), place()) while the drive
//   runs paces itself, or a busy group's pump may never end (R3a F3; backpressure for spawn
//   entries is an open item). DSL parents need nothing: each runs under its own budget.
// - The child's context: options::context when set; else the parent's spawn_context on a view of
//   the parent's context; else make_spawn_context()'s default. The view is the parent's context
//   with sched, host and tracker set to the target group's, its document null unless
//   document_scope::shared_across_threads(), and no watches. The child's account is its own (none
//   shared), its root_path the parent's, `args` (when given) bound in its env. When the
//   spawn_setup says movable (spawn_setup::movable), the child is made movable in its group
//   (make_movable, group_scheduler_ref.h): its context's sched becomes a forwarder that follows
//   it, and execute_options::rebind repoints it, its host and its tracker at an adopting group.
//   The setup's `spawned(pid)` is called on the target group's thread once the child exists (the
//   entry's placed(pid, true)), never for a refused entry: a host that records children where
//   they run (Ariadne's spawn_child) then writes that group's record from its own thread only.
// - The ended ring: each child's execute_options::on_end records its row (status, name, owner,
//   parent, steps, and its memory: its group's tracker's count at its end) in a ring of the last
//   1024 ended children, read by ended() (`inspect` of an ended child). on_end and the entry's
//   placed run on the thread that ends or refuses the child, possibly from a group's destructor
//   after the group's host is gone: they hold only the set's shared state (never a group), and
//   touch nothing of the group but on_end's read of that tracker, on that thread.
// - Reaping: the set reaps nothing. Ended children stay in their groups' tables and the directory
//   (each with its env and context) until the host reaps them, between pumps or under the group's
//   token (exec_pool::with_group for an attached group), as Ariadne's sweep does (R3a F4); the ring
//   keeps their rows for `inspect` once they are gone.
// - Teardown (~spawn_set, on the host thread, outside a pump of its groups): (1) close the set, so
//   new spawns raise RuntimeError; (2) wait for the place() calls in flight (counted under the
//   set's mutex); (3) unregister it from the router; (4) unregister the frame groups (frame) or
//   detach them (attached); (5) destroy the groups, last made first: each group's teardown kills
//   and reaps its processes and refuses the spawn entries still queued (placed(pid, false), the
//   gate left), and no new entry can reach it after (2). So every child of the set is gone when
//   ~spawn_set returns, and `~app`'s assertion that no group is alive holds as long as the host
//   destroys its set before the app. The set never kills its owner's processes outside its own
//   groups (S3b.0b, the lead's: S3-Q3's pool.kill_owner here would kill a moved Ariadne document's
//   processes in its new placement when its retired set goes at a later drain, S3-Q12): a host
//   that needs every process of its owner gone calls pool.kill_owner itself first, as Ariadne's
//   ~Impl does (S3-Q12 step 4).
// - One set per owner: a second one for the same owner throws std::logic_error (the router's
//   registration), and owner "" std::invalid_argument.

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cvc {

class app;

namespace state_exec {
class exec_group;
struct execute_options;    // scheduler_base.h
struct intrinsics_context; // intrinsics.h
struct spawn_setup;        // intrinsics.h
struct published_process;  // scheduler_base.h
struct value_tag;          // types.h
using value_t = value_tag;
} // namespace state_exec

class spawn_set {
public:
  // How the host drives the set's groups (the header's rules).
  enum class drive { frame, listed, attached };
  struct options {
    // Groups made now: 0 is the app pool's threads, at least 1.
    int groups = 0;
    drive how = drive::frame;
    // The child's context, made on the view (the target group's sched, host and tracker): used
    // when set, else the parent's spawn_context on the view, else make_spawn_context()'s default.
    // pycvc sets it; Ariadne leaves it empty. Called on the parent's thread inside place().
    std::function<state_exec::spawn_setup(const state_exec::intrinsics_context &view)> context;
    // Given to each group as exec_group::options::host_family (S3d): Ariadne passes its
    // document's token, so a host_proxied body of the document never runs beside a step of a
    // spawn group, whose children write the same subtree. Null: the groups' own rule.
    std::shared_ptr<const void> host_family;
    // Tests only: given to each group as exec_group::options::pump_hook_for_test (called inside
    // each of its pumps, holding its token; a throw fails the pump).
    std::function<void(state_exec::exec_group &)> pump_hook_for_test;
  };

  // The host thread: make the groups now and register the set under `owner` in the app's router
  // (the app's pool is built if it was not). Throws std::invalid_argument for owner "", and
  // std::logic_error when `owner` has a set already or the app has no router.
  spawn_set(cvc::app &app, std::string owner, options opts);
  // The host thread, outside a pump of its groups: the teardown above.
  ~spawn_set();
  // The host thread, outside a pump of its groups: the teardown's steps (1)-(4) now (closed, its
  // place() calls waited for, unregistered from the router, its groups no longer driven: frame
  // handles reset, attached groups detached), leaving the groups and what is left in them until
  // ~spawn_set does (5). So a host that moves its owner elsewhere (Ariadne's move_out, S3-Q12)
  // can make a new set for the owner at once and destroy this one later, once its groups' hosts
  // have no kernel in flight, without waiting for them now. Idempotent; ~spawn_set skips what it
  // did.
  void retire();
  spawn_set(const spawn_set &) = delete;
  spawn_set &operator=(const spawn_set &) = delete;

  // td 4.12's host call: place a child of the set's owner from the host (no parent: the view is a
  // fresh context over the app's root, chrooted at opts.root_path), with `args` bound (nil: none).
  // Returns its pid; throws dsl_error RuntimeError as place() does.
  int spawn(const std::string &script, state_exec::execute_options opts, state_exec::value_t args);
  // The set's groups, in creation order: for a `listed` host's pump_all.
  std::vector<state_exec::exec_group *> groups() const;
  // An `attached` host's thread: service the set's groups once (exec_pool::pump_host for this
  // thread). Nothing for the other drives.
  void service();
  // The row of an ended child (status only), from the last 1024 ended; nullopt otherwise.
  std::optional<state_exec::published_process> ended(int pid) const;
  // The owner it is registered under.
  const std::string &owner() const noexcept;
  // Whether its teardown began (new spawns raise).
  bool closed() const noexcept;

private:
  struct impl;
  std::shared_ptr<impl> impl_; // shared with the router's registration and the children's hooks
};

} // namespace cvc

#endif // CVC_CORE_SPAWN_SET_H

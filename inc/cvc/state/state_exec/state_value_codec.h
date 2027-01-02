/**
 * @file state_value_codec.h
 * @brief Bidirectional codec between state_exec value_t and cvc::state.
 *
 * Serialises DSL values (including lambdas and evaluator state) into a
 * cvc::state subtree and deserialises them back.  Used for process
 * checkpointing, migration, and persistent storage of DSL programs.
 */
#ifndef CVC_STATE_EXEC_STATE_VALUE_CODEC_H
#define CVC_STATE_EXEC_STATE_VALUE_CODEC_H

#include <cstddef>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace cvc {
class state;
} // namespace cvc

namespace cvc::state_exec {

struct intrinsics_context; // intrinsics.h

// ---------------------------------------------------------------------------
// Value codec — round-trip value_t through cvc::state subtrees
// ---------------------------------------------------------------------------

/// Encode a value_t into a state subtree.
/// native_fn values are stored as a marker ("__native__") since functions
/// cannot be serialized. The scopes the value's closures capture are written once each,
/// in an `__envs__` table under `node` that the closures refer to, so closures that share a
/// scope share it again when decoded, and a closure its own scope binds is no cycle. A list or
/// dict the value reaches twice is written once, and decodes as one object.
void encode_value(cvc::state &node, const value_t &val);

/// Decode a value_t from a state subtree previously written by encode_value.
/// native_fn markers decode to nil. A closure it decodes is tracked (heap.h) in `ctx`'s registry
/// (null: nowhere), as the evaluator running in `ctx` tracks one it makes.
value_t decode_value(cvc::state &node, exec_context *ctx = nullptr);

// ---------------------------------------------------------------------------
// Environment codec
// ---------------------------------------------------------------------------

/// Encode an environment chain into a state subtree: `node` refers to an entry of an
/// `__envs__` table under it, and each scope in the chain (and each scope a closure bound
/// in one captures) is an entry with its bindings and a reference to its enclosing scope.
/// native_fn bindings are skipped.
void encode_environment(cvc::state &node, const environment_ptr &env);

/// Decode an environment chain from a state subtree, written by encode_environment (or, in
/// an older snapshot, as an inline list of scopes).
environment_ptr decode_environment(cvc::state &node, exec_context *ctx = nullptr);

// ---------------------------------------------------------------------------
// Evaluator-state codec (stackless)
// ---------------------------------------------------------------------------

/// Encode a full evaluator_state snapshot into a state subtree, as one walk: the root
/// expression, the result, each frame's expression, scopes and values, the global scope and the
/// macros share one `__envs__` and one `__spill__` table under `node`, so a scope, list or dict
/// that two of them hold decodes as one.
void encode_evaluator_state(cvc::state &node, const evaluator_state &es);

/// Decode a full evaluator_state snapshot from a state subtree written by encode_evaluator_state.
/// A snapshot from before it was one walk (each part a walk of its own) still decodes as it did,
/// with what its parts shared as copies. A process's state is part of the process's walk: read it
/// with decode_process.
evaluator_state decode_evaluator_state(cvc::state &node, exec_context *ctx = nullptr);

// ---------------------------------------------------------------------------
// Process codec
// ---------------------------------------------------------------------------

/// Encode a process for a snapshot.
///
/// Kept: its evaluator state (as encode_evaluator_state), its name, identity, chroot, owner,
/// priority, limits and signal handlers, its exit code and error once it has finished, and what
/// it has used so far: its steps by kind, accumulated_time, cpu_time_charged, its message counts,
/// its heap measurements (heap_bytes, heap_measurements) and the steps and allocation since the
/// last one (heap_steps, heap_alloc_bytes), so the next falls due at the step it would have (a
/// measurement is data steps), and what its async calls were charged (async_calls, async_time,
/// async_cpu_time, async_steps; docs/STATE_EXEC_EXCEPTIONS.md 3.8). A call in flight keeps what
/// was charged for it so far; it can't resume after a restore.
///
/// The process is one walk (Stage M's codec part, MC.2): its evaluator state, its signal
/// handlers and its exit values share one `__envs__` and one `__spill__` table under `node`. So a
/// scope, list or dict that frames, the global scope and the handlers share stays shared: a frame
/// inside a function and the frame that called it still share the global scope after a restore,
/// and so does a handler's closure that captured it. A snapshot from before (each part a walk of
/// its own) still decodes, with what its parts shared as copies.
///
/// Kept since Stage M's codec part (MC.3):
/// - the park, when the process is waiting: the channel it waits on (recv_path) and its wait's
///   count (recv_seq), the time left of a timed wait (recv_deadline) and of a sleep (wake_time),
///   written as seconds, and a wait for the next frame (awaiting_frame). A scheduler's restore()
///   parks the process again (detail::keep_park), so a (msg-recv ...), a channel (await f), a sleep
///   or an (await v) waits again, for no longer than it had left. The channel is the key as the
///   process's own context resolved it (its chroot's), whatever context restores it. A process
///   parked inside a call that runs as deep-data work (a method send calls, apply, map) is written
///   without a park: its stack is cut back to that call, which runs again and parks again (as any
///   deep-data work in flight runs again: what the call took, a message included, and did before
///   the snapshot is taken and done again, or lost). A
///   snapshot without a park (older, or of a process that was not parked) restores ready;
/// - a signal or watch handler that is running: which kind, and the program it interrupted
///   (saved_stack, saved_result), so the restored process finishes the handler and then goes on
///   with that program;
/// - watches (MC.4): each watch's handler, path and last value seen, next_watch_id, the watch
///   events and the signals waiting to be handled. The restoring scheduler pins each watch at the
///   process's root (a chrooted one's node at its root_path, under the restore context's root or
///   else the watch root: refused with neither; else the context's root or the watch root, or the
///   one set later), and a change made since the snapshot is delivered after the restore. With a
///   restore context (restore_env, MC.7), its state-unwatch knows a restored watch;
/// - user classes (MC.5): a class's methods are closures in its dict; its constructor (Name) and
///   the init or finalize it inherits hold only class dicts, and are written as those dicts and
///   made again, so a restored instance's methods work and (Name ...) constructs. A built-in
///   exception class's constructor bound to its own name is the environment's, which
///   rebind_natives binds again; bound to another name it is written. A class dict may hold its
///   own constructor;
/// - a range generator (MC.5): where it is and where it ends, so a (for x (range n) ...) goes on
///   from where it was. A range held twice (the loop's and a binding's) stays one generator.
///
/// Refused: any other generator (it holds an evaluator and its state): a runtime_error names where
/// it is ("bound to 'g'", "frame 2"), and the node holds what was written before it.
///
/// Not kept (a restore does not bring these back):
/// - on_complete;
/// - the inbox (process::inbox, which nothing fills), and the messages waiting on the process's
///   channels, which the scheduler holds;
/// - an await on an async call: written, but not parked again, since the call can't resume after
///   a restore (the await raises RuntimeError when the process runs);
/// - other native functions: not written (a native in a list or dict decodes as nil);
/// - locks: a holder is refused (a runtime_error naming its keys); a waiter's wait is written as
///   nil, and the restored process queues afresh.
void encode_process(cvc::state &node, const process &proc);

/// Decode a process encode_process wrote, for a scheduler's restore(). Its status is what it was
/// written with; its park's times are set from now. Its closures are tracked in `ctx`'s registry
/// (decode_value): a scheduler passes its evaluation context.
process_ptr decode_process(cvc::state &node, exec_context *ctx = nullptr);

/// A scope a decode made (MC.7): every entry of the walk's __envs__ table, with the member (a
/// family's process, by its place in the snapshot; 0 for one process) whose part first reached it.
struct decoded_scope {
  environment_ptr env;
  std::size_t member = 0;
};

/// decode_process, and every scope its walk made (`scopes`, when given): what rebind_natives needs
/// to bind natives again for every closure decoded, not only the frames'.
process_ptr decode_process(cvc::state &node, exec_context *ctx, std::vector<decoded_scope> *scopes);

/// The messages waiting on one channel key, oldest first (a family's snapshot, MC.6).
struct family_messages {
  std::string key;
  std::vector<value_t> messages;
};

/// Encode several processes as one walk (Stage M's family unit, MC.6): their parts and `pending`,
/// the messages waiting on their channel keys, share one __envs__ and one __spill__ table under
/// `node`, so a scope, list or dict that members share (a fork family's, a list one sent another)
/// or that a pending message shares with a member decodes as one object. Each member is written
/// as encode_process writes one, with its pid. A holder or a generator refuses it, as for one
/// process. The caller checks that nothing outside the members holds what they hold
/// (async_scheduler::snapshot_family does). `node` must be empty (std::invalid_argument otherwise:
/// written over an earlier snapshot, the tables would mix).
/// `contexts`, when given, holds a number per member: members with the same number shared one
/// context in the source (one keep_alive, a fork family's, one global scope), and a restore builds
/// one for them together (async_scheduler::restore_family). Empty: each its own.
void encode_family(cvc::state &node, std::span<const process *const> members,
                   std::span<const family_messages> pending,
                   std::span<const std::size_t> contexts = {});

/// What decode_family read: the members in the order they were written, each with the pid it
/// was written with; the pending messages; and every scope the walk made (rebind_natives).
struct decoded_family {
  std::vector<process_ptr> members;
  std::vector<family_messages> pending;
  std::vector<decoded_scope> scopes;
  /// Each member's context group (encode_family's `contexts`; its own index when none was written).
  std::vector<std::size_t> contexts;
};

/// Decode a family encode_family wrote. Throws std::runtime_error for a node that is not one.
decoded_family decode_family(cvc::state &node, exec_context *ctx = nullptr);

/// Native functions aren't serialized: bind `natives`' own native functions again in the
/// outermost scope of a decoded state's global scope and of each frame's scope, and have those
/// scopes extend what `natives` extends (the shared stdlib scope). Pass the environment the
/// process ran with (execute_options::env), or builtins::make_default_environment().
void rebind_natives(evaluator_state &st, const environment_ptr &natives);
/// The same for a decoded process: its state, and the program a running handler interrupted
/// (saved_stack).
void rebind_natives(process &proc, const environment_ptr &natives);
/// The same for what a decode made (MC.7): member i's natives are natives[i] (the environment it
/// ran with, rebuilt by its host). Each member's global scope gets its own natives, where it binds
/// none of their names (the environment a process ran with is its global scope); then each scope
/// chain the walk made (`scopes`: the frames', the handlers', those of closures held in values) is
/// reconnected once, its outermost scope extending what the natives of the first member that
/// reached it extend. A scope several members' natives reach (a global scope they share; the
/// decoded copy of the stdlib scope every chain ends at) gets only the names all of those natives
/// bind, and none when one of those members has no natives, so one member's natives (a provider
/// another lacks) don't reach another through it. What the first's natives extend does: hosts
/// whose natives differ only in their own scope, over one shared base, keep each to its member.
/// A scope that only a pending message reaches counts as the first member's.
void rebind_natives(std::span<const process_ptr> members, std::span<const environment_ptr> natives,
                    std::span<const decoded_scope> scopes);

/// What a host builds for a process restore() brings back (MC.7): its natives, as built for the
/// process (its own intrinsics context, a host's providers); what they need kept alive
/// (process::keep_alive); and the intrinsics context they are bound to, if any, whose root each
/// restored watch is pinned at, and whose watch registry records it so that state-unwatch finds it.
/// `account`, when given, is the frame account the restored process is charged to, as
/// execute_options::account is for a new one (SH17f: a moved application's programs stay on their
/// mount's frame budget). The async scheduler applies it; the synchronous one has none.
struct restore_env {
  environment_ptr env;
  std::shared_ptr<void> keep_alive;
  intrinsics_context *context = nullptr;
  std::shared_ptr<frame_account> account;
  /// restore_with only: called with the process as decoded, its natives bound and its keep_alive
  /// and account set, just before it is restored. The restore verb sets what its restorer gives
  /// the process here (its identity, caps, priority and parent), and refuses the restore by
  /// throwing, with nothing restored. restore_family does not call it.
  std::function<void(process &)> admit;
  /// When given, the process's stdin, stdout and stderr (IO-3): its new host's, in place of the
  /// ones its snapshot left behind (family_options::host_stdio).
  stdio_ptr stdio;
};
/// Called before a decoded process is restored, with the process as decoded and the pid it gets:
/// once for restore_with, once per context group for restore_family (with the group's first
/// member). Called on the restoring scheduler's thread.
using restore_env_fn = std::function<restore_env(const process &decoded)>;

namespace detail {
/// A scheduler's restore (MC.3): whether the decoded process `p` parks again, with its park kept;
/// otherwise its park is cleared, and it is to be made ready. It parks again when it was waiting
/// on a channel (msg-recv, a channel await, with what was left of a time limit), a sleep or, with
/// `frame_waits` (a scheduler with frame boundaries: async_scheduler's wake_awaiting), the next
/// frame; not when it waits for an async call, whose call can't resume. A lock waiter has no park:
/// it queues afresh.
bool keep_park(process &p, bool frame_waits);
} // namespace detail

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_STATE_VALUE_CODEC_H

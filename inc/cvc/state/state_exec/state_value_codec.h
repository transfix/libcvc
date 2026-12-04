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

#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/types.h>
#include <string>

namespace cvc {
class state;
} // namespace cvc

namespace cvc::state_exec {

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
/// and what its async calls were charged (async_calls, async_time, async_cpu_time, async_steps;
/// docs/STATE_EXEC_EXCEPTIONS.md 3.8). A call in flight keeps what was charged for it so far;
/// it can't resume after a restore.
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
///   process's root (a chrooted one's node at its root_path, which needs a watch root: refused
///   without one; else the watch root, or the one set later), and a change made since the
///   snapshot is delivered after the restore. The restoring context's state-unwatch knows a
///   restored watch only from MC.7's restore environments on;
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

/// Native functions aren't serialized: bind `natives`' own native functions again in the
/// outermost scope of a decoded state's global scope and of each frame's scope, and have those
/// scopes extend what `natives` extends (the shared stdlib scope). Pass the environment the
/// process ran with (execute_options::env), or builtins::make_default_environment().
void rebind_natives(evaluator_state &st, const environment_ptr &natives);
/// The same for a decoded process: its state, and the program a running handler interrupted
/// (saved_stack).
void rebind_natives(process &proc, const environment_ptr &natives);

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

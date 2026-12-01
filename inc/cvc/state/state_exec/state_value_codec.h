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
/// Not kept (a restore does not bring these back):
/// - on_complete;
/// - the inbox (process::inbox, which nothing fills), and the messages waiting on the process's
///   channels, which the scheduler holds;
/// - watches (watch_handlers, next_watch_id, pending_watch_events) and pending signals;
/// - the park: recv_path, recv_seq, recv_deadline, wake_time and awaiting_frame. A scheduler's
///   restore() makes the process ready, so a (msg-recv ...), sleep or (await) it was parked in
///   does not wait again;
/// - a signal or watch handler that is running: saved_stack, saved_result and the in-handler
///   flags. The snapshot holds the handler's stack alone, so the restored process ends when the
///   handler does, without the program it interrupted;
/// - generators: a generator is written as nothing and decodes as nil;
/// - user classes: a class's constructor, its methods and its default init and finalize are
///   native functions, which are not written (a native in a list or dict decodes as nil), so a
///   restored instance has no methods and (Name ...) is unbound;
/// - locks: a holder is refused (a runtime_error naming its keys); a waiter's wait is written as
///   nil, and the restored process queues afresh.
void encode_process(cvc::state &node, const process &proc);

/// Decode a process encode_process wrote, for a scheduler's restore(). Its status is `ready`,
/// or what it ended with. Its closures are tracked in `ctx`'s registry (decode_value): a
/// scheduler passes its evaluation context.
process_ptr decode_process(cvc::state &node, exec_context *ctx = nullptr);

/// Native functions aren't serialized: bind `natives`' own native functions again in the
/// outermost scope of a decoded state's global scope and of each frame's scope, and have those
/// scopes extend what `natives` extends (the shared stdlib scope). Pass the environment the
/// process ran with (execute_options::env), or builtins::make_default_environment().
void rebind_natives(evaluator_state &st, const environment_ptr &natives);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_STATE_VALUE_CODEC_H

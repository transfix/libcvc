// function_spawn.h — a spawn verb's child started from a function (private to state_exec;
// docs/ARIADNE_SPEC.md "Processes", docs/STATE_EXEC_DEVELOPER_GUIDE.md section 9).
//
// (spawn f), (spawn-opts opts f), (spawn-isolated f ...) and (spawn-isolated-opts opts f) run
// (f a...) in the new process. The child gets copies: the function's code, every scope it captured
// (out to the program's top level, so a defun it calls by name comes too) and its arguments, taken
// in one walk of the snapshot codec when the verb is called, so nothing is shared with the parent.
// Native functions are never copied: the copied scopes are bound to the child's own verbs, as a
// restored process's are, so a name that is no verb of the child's is unbound.
#ifndef CVC_STATE_EXEC_FUNCTION_SPAWN_H
#define CVC_STATE_EXEC_FUNCTION_SPAWN_H

#include <cstddef>
#include <cvc/state/state_exec/types.h>
#include <optional>
#include <string>

namespace cvc {
class app;
} // namespace cvc

namespace cvc::state_exec::detail {

/// Whether a spawn verb runs `source` as a function: a closure (a defun's or a lambda's).
bool is_function_source(const value_t &source);

/// `fn` called with `args` (a list, or null for none) as bytes (encode_state_entries' form): the
/// closure's code, every scope it captured and the arguments, one walk, so what they share stays
/// shared. `who` names the verb in refusals, each a dsl_error RuntimeError with `reason`, made
/// before anything starts:
/// - "unwritable": a generator other than a range, a host object (a data object no snapshot holds:
///   a volume, a mesh, a node's data), or a value the codec can't write (a list that contains
///   itself), where any spawn reaches it;
/// - "authority", with `isolated` only: a native function held as a value (in a list, a dict or an
///   argument), a future, or a lock form, which would carry the parent's authority to the child;
/// - "too big": bytes past `limit` (the caller's eval_alloc_limit, limits.max_alloc_bytes).
/// Native functions bound in a captured scope are never copied, isolated or not: the child's own
/// verbs take their names (decode_function_call).
std::string encode_function_call(cvc::app &app, const value_t &fn, const value_t *args,
                                 bool isolated, std::optional<std::size_t> limit, const char *who);

/// The expression a child runs for bytes encode_function_call made: (f 'a1 'a2 ...), as
/// (let ((spawned-function f)) (spawned-function 'a1 'a2 ...)), since a form's head is a symbol.
/// Its closures are decoded in `ctx` (the child's scheduler's evaluation context, whose registry
/// tracks them), and the outermost scope they captured is bound to `natives` (the child's
/// environment), as rebind_natives binds a restored process's: a native the copy left out is the
/// child's own verb of that name. Throws std::runtime_error for bytes that are not such a call. On
/// the thread of the scheduler `ctx` belongs to.
value_t decode_function_call(cvc::app &app, const std::string &bytes,
                             const environment_ptr &natives, exec_context *ctx);

} // namespace cvc::state_exec::detail

#endif // CVC_STATE_EXEC_FUNCTION_SPAWN_H

// assign_forms.h — what (<- place value), (<<- name value) and (ref seg ...) do, read from their
// syntax alone (private to the evaluators; docs/STATE_EXEC_DEVELOPER_GUIDE.md §2 and §5).
//
// Neither evaluator holds the state tree: only the intrinsics bound in an environment do. So a
// state place, and a read, are calls of the functions named here, found in the environment as
// writing the call out would find them. An environment that doesn't bind them (a sandbox, a
// predicate's read lane) refuses the form, as it refuses the call. Each form costs the steps of
// the call it stands for: (<- (nth xs i) v) costs (set-nth xs i v).
#ifndef CVC_STATE_EXEC_ASSIGN_FORMS_H
#define CVC_STATE_EXEC_ASSIGN_FORMS_H

#include <cvc/state/state_exec/types.h>
#include <span>
#include <string>
#include <vector>

namespace cvc::state_exec {
class exec_context;
}

namespace cvc::state_exec::detail {

/// The functions the forms call.
inline constexpr const char *kStateRef = "state-ref"; // (ref seg ...): (state-ref PATH)
inline constexpr const char *kStatePut = "state-put"; // (<- (ref seg ...) v): (state-put PATH v)
inline constexpr const char *kSetNth = "set-nth";     // (<- (nth xs i) v): (set-nth xs i v)
inline constexpr const char *kSetAttr = "set-attr";   // (<- (get-attr d k) v): (set-attr d k v)
inline constexpr const char *kSetAt = "set-at";       // (<- (at x i ...) v): (set-at x i ... v)
// ++x, --x, x++ and x-- (plan_step) on a state node, then an element: the new value, the old one
inline constexpr const char *kStateIncr = "state-incr";            // (state-incr PATH delta)
inline constexpr const char *kStateFetchIncr = "state-fetch-incr"; // (state-fetch-incr PATH delta)
inline constexpr const char *kIncrAt = "incr-at";                  // (incr-at x i ... delta)
inline constexpr const char *kFetchIncrAt = "fetch-incr-at";       // (fetch-incr-at x i ... delta)

/// What a (<- place value) form does, by its place's syntax.
struct assign_plan {
  /// The place is a name: the form is (set name value).
  const symbol *name = nullptr;
  /// Otherwise the form calls `callee` (one of the constants above) with `operands`, then the
  /// value. For state-put, the operands are a path's segments, which the call gets joined into
  /// one path.
  const char *callee = nullptr;
  std::span<const value_t> operands;
  /// What `operands` is of for x[i][j], (at (at x i) j): x, i and j, as x[i, j] has them. So one
  /// call writes in x, where (at x i) may give a copy (a mesh's point, mesh_value.h).
  std::vector<value_t> chained;

  assign_plan() = default;
  assign_plan(assign_plan &&) = default; // `operands` stays good: a move keeps the elements
};

/// The plan for (<- args...). Throws a TypeError for a malformed form, and for a place it
/// refuses (a string: the state node is @path; a list or dict place whose container is a state
/// read or a quoted literal), before anything is evaluated.
assign_plan plan_assign(std::span<const value_t> args);

/// The form's name for a step by `delta` (1 or -1) that gives the old value (`post`) or the new:
/// "++", "--", "post++" or "post--".
const char *step_form_name(int64_t delta, bool post);
/// The plan for (++ place), (-- place), (post++ place) or (post-- place), `form` naming which: a
/// name is changed where it is bound (step_name); a state node is (state-incr PATH delta), or
/// (state-fetch-incr PATH delta) for the old value, atomic under the node's lock; an element,
/// x[i ...], (nth xs i) or (get-attr d k), is (incr-at x i ... delta) or (fetch-incr-at ...). The
/// plan's operands are the place's; the evaluator adds the delta. Throws a TypeError as plan_assign
/// does.
assign_plan plan_step(std::span<const value_t> args, const char *form, bool post);
/// `cur` plus `delta`, both numbers: an int plus an int stays an int (an overflow is an
/// ArithmeticError), else a float. Anything else is a TypeError naming `who`.
value_t add_number(const value_t &cur, const value_t &delta, const char *who);
/// (++ name) and the rest on a name: the value `name` is bound to plus `delta`, written back where
/// it is bound (environment::set_existing); the old value when `post`, else the new. A NameError
/// when nothing binds it. `ctx` as assign_outer takes it.
value_t step_name(environment &env, const std::string &name, int64_t delta, bool post,
                  exec_context *ctx, const char *form);
/// The name (<<- args...) assigns. Throws a TypeError for a malformed form.
const symbol &assign_outer_name(std::span<const value_t> args);

/// Checks (ref args...): one path segment or more. Throws a TypeError.
void check_ref(std::span<const value_t> args);

/// Evaluated path segments joined with '.': a string as it is, an integer as its digits. Any
/// other value is a TypeError naming `form`.
std::string join_state_path(std::span<const value_t> segments, const char *form);

/// (<<- name v): assigns `v` to `name` in the nearest scope enclosing `env` (env.outer, then
/// outward) that binds it, as R's <<- does. A NameError when none does; a RuntimeError when the
/// first that does is frozen (a built-in in the shared stdlib scope). `ctx` is the evaluator's
/// context, as environment::set takes it, or null.
void assign_outer(environment &env, const std::string &name, value_t v, exec_context *ctx);

} // namespace cvc::state_exec::detail

#endif // CVC_STATE_EXEC_ASSIGN_FORMS_H

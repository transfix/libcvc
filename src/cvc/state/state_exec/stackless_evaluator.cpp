#include "assign_forms.h"
#include "builtin_class.h"
#include "closure_body.h"
#include "closure_natives.h"
#include "scope_mark.h"
#include "special_forms.h"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/coverage.h>
#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/generator.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler_base.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <iterator>
#include <set>
#include <stdexcept>

namespace cvc::state_exec {

pending_data_work::~pending_data_work() {
  // Each link is unlinked from the next before it goes, so its own destructor has nothing to free.
  std::shared_ptr<pending_data_work> next = std::move(outer);
  while (next && next.use_count() == 1)
    next = std::move(next->outer);
}

bool waits_on_data_work(const evaluator_state &st) {
  for (const pending_data_work *w = st.data_work.get(); w; w = w->outer.get())
    if (w->what != pending_data_work::kind::heap_measure)
      return true;
  return false;
}

// ---------------------------------------------------------------------------
// ctor
// ---------------------------------------------------------------------------

stackless_evaluator::stackless_evaluator(environment_ptr global_env)
    : global_env_(std::move(global_env)) {}

namespace {
// The special forms' names (read-only data).
constexpr std::string_view kSpecialFormNames[] = {
    "if",  "begin", "while",    "for",  "set",  "quote", "lambda",   "return", "yield",  "break",
    "let", "defun", "defmacro", "eval", "root", "super", "defclass", "try",    "raise",  "and",
    "or",  "<-",    "<<-",      "ref",  "&&",   "||",    "++",       "--",     "post++", "post--"};
} // namespace

std::set<std::string> stackless_evaluator::all_special_forms() {
  return std::set<std::string>(std::begin(kSpecialFormNames), std::end(kSpecialFormNames));
}

bool stackless_evaluator::is_special_form(std::string_view name) {
  return detail::special_form_of(name) != detail::special_form::none;
}

void stackless_evaluator::restrict_special_forms(
    std::shared_ptr<const std::set<std::string>> allowed) {
  allowed_forms_ = std::move(allowed);
}

// ---------------------------------------------------------------------------
// public API
// ---------------------------------------------------------------------------

evaluator_state stackless_evaluator::create_state(const value_t &expr, environment_ptr env) {
  auto run_env = env ? env : environment::extend(global_env_);
  evaluator_state st;
  st.root_expr = expr;
  st.global_env = run_env;
  st.stack.push_back({.expr = expr, .env = run_env});
  return st;
}

evaluator_state stackless_evaluator::create_state(const std::string &script, environment_ptr env,
                                                  const parse_options &popts) {
  if (popts.step_tokens > 0) {
    // Read inside the process: step_read() parses a slice per step, then sets up evaluation.
    evaluator_state st;
    st.global_env = env ? env : environment::extend(global_env_);
    st.reading = std::make_shared<script_reader>(script, popts);
    return st;
  }
  return create_program_state(parse_all(script, popts), env);
}

evaluator_state stackless_evaluator::create_program_state(std::vector<value_t> forms,
                                                          environment_ptr env) {
  if (forms.empty()) {
    evaluator_state st;
    st.done = true;
    return st;
  }
  if (forms.size() == 1)
    return create_state(forms[0], env);
  std::vector<value_t> begin_exprs;
  begin_exprs.reserve(1 + forms.size());
  begin_exprs.push_back(value_t{symbol{"begin"}});
  begin_exprs.insert(begin_exprs.end(), std::make_move_iterator(forms.begin()),
                     std::make_move_iterator(forms.end()));
  return create_state(make_list(std::move(begin_exprs)), env);
}

// Read the next slice of the script. Once all of it is read, the state becomes exactly what
// create_state(script) would have built, keeping the step count and timing of the reading. A
// parse_error propagates like any error from step(): the sync scheduler rethrows it to its
// caller, and the async scheduler kills the process with it.
bool stackless_evaluator::step_read(evaluator_state &state) {
  state.stats.increment_step(step_kind::read);
  script_reader &reader = *state.reading;
  if (!reader.step(reader.options().step_tokens))
    return false;
  evaluator_state program = create_program_state(std::move(reader.forms()), state.global_env);
  program.stats = std::move(state.stats);
  program.data_step_nodes = state.data_step_nodes;
  program.backlog = std::move(state.backlog);
  state = std::move(program); // also releases the reader
  return state.done;
}

// The frame vectors a context keeps for the stackless evaluator (frame vectors recycled by the
// context, below).
struct detail::frame_vectors {
  static constexpr std::size_t kMaxCapacity = 8; // larger vectors are freed
  static constexpr std::size_t kPerCapacity = 16;
  std::vector<value_t> values[kMaxCapacity + 1][kPerCapacity];
  std::size_t nvalues[kMaxCapacity + 1] = {};
  std::vector<std::string> strings[kPerCapacity]; // capacity 1: a set's or a for's name
  std::size_t nstrings = 0;
};

detail::frame_vectors &exec_context::vectors() {
  if (!vectors_)
    vectors_ = std::unique_ptr<detail::frame_vectors, void (*)(detail::frame_vectors *)>(
        new detail::frame_vectors, [](detail::frame_vectors *v) { delete v; });
  return *vectors_;
}

namespace {
// -- frame vectors recycled by the context ----------------------------------------------------
//
// Nearly every list form gives its frame a vector or two: the call's arguments, the values its
// children return, a set's name. Allocated for the frame and freed when it pops, they were most
// of the allocations a step made. A popped frame gives its (emptied) vectors back to the context
// the evaluator runs in instead (exec_context::vectors), kept by capacity, and the next frame
// takes one of exactly the capacity it needs: a frame holds no more than it would have with a
// fresh vector, and the stack's memory (and its measurement, heap.h) stays what it was. Per
// context and bounded, like the scopes environment::extend(parent, ctx) keeps: at most 16 vectors
// of each capacity from 1 to 8 values (576 values of 72 bytes on 64-bit MSVC, about 41 KB) and 16
// one-string vectors, kept until the context goes.

// An empty vector with room for `n` values: a kept one of capacity n, if there is one.
std::vector<value_t> take_values(detail::frame_vectors &kept, std::size_t n) {
  if (n - 1 < detail::frame_vectors::kMaxCapacity && kept.nvalues[n] > 0)
    return std::move(kept.values[n][--kept.nvalues[n]]);
  std::vector<value_t> v;
  v.reserve(n);
  return v;
}

// Keep `v` (emptied) for a frame to take, or free it.
void give_values(detail::frame_vectors &kept, std::vector<value_t> &v) noexcept {
  const std::size_t n = v.capacity();
  if (n - 1 < detail::frame_vectors::kMaxCapacity &&
      kept.nvalues[n] < detail::frame_vectors::kPerCapacity)
    kept.values[n][kept.nvalues[n]++] = std::move(v); // v is empty: nothing is dropped
}

// Make `v` (empty) able to hold `n` values without growing: a kept vector if it has no room.
void make_room(exec_context &ctx, std::vector<value_t> &v, std::size_t n) {
  if (v.capacity() >= n)
    return;
  if (v.capacity() == 0)
    v = take_values(ctx.vectors(), n);
  else
    v.reserve(n);
}

// Fill `v` (empty) with copies of `from`.
void fill_values(exec_context &ctx, std::vector<value_t> &v, std::span<const value_t> from) {
  make_room(ctx, v, from.size());
  v.assign(from.begin(), from.end());
}

// Set `strs` (empty) to the one string `s`.
void set_one_string(exec_context &ctx, std::vector<std::string> &strs, const std::string &s) {
  if (strs.capacity() == 0) {
    detail::frame_vectors &kept = ctx.vectors();
    if (kept.nstrings > 0)
      strs = std::move(kept.strings[--kept.nstrings]);
  }
  strs.push_back(s);
}

void give_strings(detail::frame_vectors &kept, std::vector<std::string> &strs) noexcept {
  if (strs.capacity() == 1 && kept.nstrings < detail::frame_vectors::kPerCapacity)
    kept.strings[kept.nstrings++] = std::move(strs);
}

// Drop `values` (keeping the vector's capacity): what a slicing step drops goes to its release
// backlog (`backlog`), the rest is dropped here.
void drop_values(std::vector<value_t> &values, detail::release_backlog *backlog) noexcept {
  if (backlog)
    for (value_t &v : values)
      backlog->add(std::move(v));
  values.clear();
}

// Pop the top frame, keeping its vectors, and its scope when it was the scope's last owner (an
// extend() scope: detail::release_scope). Its parts are freed in the order its destructor frees
// them (the last member first); in a slicing step what they drop goes to the release backlog.
void pop_top(exec_context &ctx, std::vector<eval_frame> &stack) {
  eval_frame &f = stack.back();
  detail::frame_vectors &kept = ctx.vectors();
  detail::release_backlog *backlog = ctx.data ? ctx.data->backlog() : nullptr;
  detail::release_scope(f.extra_env, ctx);
  for (std::vector<value_t> &l : f.extra_lists)
    drop_values(l, backlog);
  f.extra_lists.clear();
  f.extra_strs.clear();
  give_strings(kept, f.extra_strs);
  drop_values(f.extra_vals, backlog);
  give_values(kept, f.extra_vals);
  drop_values(f.results, backlog);
  give_values(kept, f.results);
  detail::release_scope(f.env, ctx);
  if (backlog)
    backlog->add(std::move(f.expr));
  stack.pop_back(); // expr
}

// Push a frame evaluating `expr` in `env`, built in place.
void push_new_frame(std::vector<eval_frame> &stack, value_t &&expr, environment_ptr &&env) {
  eval_frame &f = stack.emplace_back();
  f.expr = std::move(expr);
  f.env = std::move(env);
}

// Push the frame that evaluates a DSL function's body: a `return` inside it returns from here.
void push_body_frame(std::vector<eval_frame> &stack, value_t &&body, environment_ptr &&local) {
  push_new_frame(stack, std::move(body), std::move(local));
  stack.back().function_body = true;
}

// The function a call frame applies: the binding its init found, while the scopes it walked are
// as they were and it still binds the call's head, else whatever the name finds now (as if
// looked up again: a scope may have gained a binding of the name, or the head changed).
const value_t *callee_of(const eval_frame &frame, const std::string &name) {
  if (frame.callee &&
      detail::mark_holds(frame.env.get(), {frame.callee_depth, frame.callee_stamp}) &&
      frame.callee->first == name)
    return &frame.callee->second;
  return frame.env->lookup(name);
}

// A form call's native_site (S2a.7): the callee's name, as a string that outlives the step.
const char *form_call_site(const std::string &callee) {
  for (const char *c :
       {detail::kStateRef, detail::kStatePut, detail::kSetNth, detail::kSetAttr, detail::kSetAt,
        detail::kStateIncr, detail::kStateFetchIncr, detail::kIncrAt, detail::kFetchIncrAt})
    if (callee == c)
      return c;
  return "native";
}

// A form call's first `segments` argument values, a state path's segments, become one path
// argument (assign_forms.h). Done before the call, so a frame applied again (a call that parked,
// restored) finds its path already joined, which joins to itself.
void join_path_args(std::vector<value_t> &args, std::size_t segments, const char *form) {
  if (segments == 1 && std::holds_alternative<std::string>(args[0].v))
    return;
  value_t path(detail::join_state_path(std::span<const value_t>(args.data(), segments), form));
  args.erase(args.begin() + 1, args.begin() + static_cast<std::ptrdiff_t>(segments));
  args[0] = std::move(path);
}

// A ref frame's extra_strs[0] when the form names a path rather than reads it (path_place):
// applying it gives the joined path and calls nothing. Not a name a program can bind or call.
constexpr const char *kPathPlace = "%path-place";

// Whether `form` is the argument `call` evaluates now, and `call` an ordinary call (no special
// form) whose callee declares that argument a state path (path_native).
bool path_argument(const eval_frame &call, const std::vector<value_t> *form) {
  if (call.phase != eval_phase::eval_args)
    return false;
  const auto *expr = std::get_if<list_ptr>(&call.expr.v);
  if (!expr || !*expr || (*expr)->empty())
    return false;
  const auto *head = std::get_if<symbol>(&(**expr)[0].v);
  if (!head || detail::special_form_of(head->name) != detail::special_form::none)
    return false;
  const auto i = static_cast<std::size_t>(call.index);
  if (i >= call.extra_vals.size())
    return false;
  const auto *arg = std::get_if<list_ptr>(&call.extra_vals[i].v);
  if (!arg || arg->get() != form)
    return false;
  const value_t *callee = callee_of(call, head->name);
  const auto *fn = callee ? std::get_if<native_fn>(&callee->v) : nullptr;
  return fn && is_path_arg(path_args_of(*fn), i, call.extra_vals.size());
}

// Whether the top frame's ref form, `@a.b` or `(ref seg ...)`, names a path where it stands, so
// its segments are evaluated and joined and its node isn't read (docs/STATE_EXEC_GRAMMAR.md,
// State references):
// - an argument a native declares a state path (path_native): the frame below is an ordinary
//   call evaluating that argument, and this form is it (path_argument);
// - a with-lock KEY (STATE_EXEC_LOCKS.md 4.1), or an element of a `(list ...)` KEY: the frame
//   below is the lock form evaluating KEY (lock_enter at index 0, KEY in extra_lists[0][0]) and
//   KEY is this form; or the frame below is KEY's call of `list`, evaluating its arguments, and
//   the one below that the lock form.
// A ref anywhere else (a segment of one of these, an argument a native takes as a value, an
// argument of a function of the program's) reads its node.
bool path_place(const evaluator_state &state) {
  const std::size_t n = state.stack.size();
  const auto key_of = [&](std::size_t i) -> const std::vector<value_t> * {
    const eval_frame &f = state.stack[i];
    if (f.phase != eval_phase::lock_enter || f.index != 0 || f.extra_lists.size() != 1 ||
        f.extra_lists[0].empty())
      return nullptr;
    const auto *key = std::get_if<list_ptr>(&f.extra_lists[0][0].v);
    return key && *key ? key->get() : nullptr;
  };
  const auto *form = n >= 2 ? std::get_if<list_ptr>(&state.stack[n - 1].expr.v) : nullptr;
  if (!form || !*form)
    return false;
  if (const std::vector<value_t> *key = key_of(n - 2))
    return key == form->get();
  if (path_argument(state.stack[n - 2], form->get()))
    return true;
  if (n < 3 || state.stack[n - 2].phase != eval_phase::eval_args)
    return false;
  const std::vector<value_t> *key = key_of(n - 3);
  const auto *call = std::get_if<list_ptr>(&state.stack[n - 2].expr.v);
  if (!key || key->empty() || !call || call->get() != key)
    return false;
  const auto *head = std::get_if<symbol>(&(*key)[0].v);
  if (!head || head->name != "list")
    return false;
  for (std::size_t i = 1; i < key->size(); ++i)
    if (const auto *e = std::get_if<list_ptr>(&(*key)[i].v); e && e->get() == form->get())
      return true;
  return false;
}

// The state's result becomes `result`; the old one, in a slicing step, goes to its backlog.
void set_result(exec_context &ctx, evaluator_state &state, value_t &&result) {
  value_t old = std::exchange(state.result, std::move(result));
  if (ctx.data)
    ctx.data->release(std::move(old));
}

// evaluator_state::native_site for a call site (S2a.7): the head symbol's own characters while
// something besides the call's frame holds its form (the program, a closure's body, an enclosing
// form), so they outlive the step; copied into the state when only the frame does (a macro's
// expansion, an eval'd list), since popping the frame frees them.
const char *call_site(evaluator_state &state, const list_ptr &form, const symbol &head) {
  if (form.use_count() > 1)
    return head.name.c_str();
  state.native_site_copy = head.name;
  return state.native_site_copy.c_str();
}

// A step that raised unwinds frames, which may free the form native_site points into: it is
// copied into the state first.
void keep_native_site(evaluator_state &state) noexcept {
  if (!state.native_site || state.native_site == state.native_site_copy.c_str())
    return;
  try {
    state.native_site_copy = state.native_site;
    state.native_site = state.native_site_copy.c_str();
  } catch (...) {
    state.native_site = "native"; // out of memory: no name
  }
}

// Pop the top frame with the value `v`, which goes to the frame below (or is the state's result).
// It is taken before the top frame goes, since it may be in that frame, or in a scope only that
// frame holds; the frame's parts are then freed as pop_frame frees them, and for the last frame
// before the state's old result is (what pop_frame did: a release backlog sees the same order).
void hand_up(exec_context &ctx, evaluator_state &state, const value_t &v) {
  std::vector<eval_frame> &stack = state.stack;
  if (stack.size() > 1) {
    stack[stack.size() - 2].results.push_back(v);
    pop_top(ctx, stack);
  } else {
    value_t result = v;
    pop_top(ctx, stack);
    set_result(ctx, state, std::move(result));
    state.done = true;
  }
}

void hand_up(exec_context &ctx, evaluator_state &state, value_t &&v) {
  std::vector<eval_frame> &stack = state.stack;
  if (stack.size() > 1) {
    stack[stack.size() - 2].results.push_back(std::move(v));
    pop_top(ctx, stack);
  } else {
    value_t result = std::move(v);
    pop_top(ctx, stack);
    set_result(ctx, state, std::move(result));
    state.done = true;
  }
}

// -- DSL coverage (coverage.h; transfix/workstreams ariadne-coverage, ACV-2) -------------------
//
// The step path tests exec_context::coverage where it counts (step_init's list forms, each
// decision's arm, a DSL function's entry) and, when the context names a shard, calls one of these.
// They are kept out of line, so with coverage off a step pays that one test (a well-predicted
// branch on a field of the context it already reads) and nothing else: no change to its frames,
// its step count or its allocations.
#if defined(_MSC_VER)
#define CVC_COVERAGE_HOOK __declspec(noinline)
#else
#define CVC_COVERAGE_HOOK __attribute__((noinline, cold))
#endif

// The list a frame evaluates: its form, whose element vector is the key a shard counts it under
// (and which the shard keeps until it merges, so that the key names it alone until then).
const list_ptr &form_of(const eval_frame &f) { return std::get<list_ptr>(f.expr.v); }

// A list form reached step_init. A (begin ...) or a %-named call may be the evaluator's own (a
// body of several forms, a program's forms, a finally clause; a for loop's %generator-next): it
// counts as a form only if a program registered it. A user macro's call also counts its
// template, which runs as it expands (ACV 2.3).
CVC_COVERAGE_HOOK void count_form(coverage_shard &cov, const list_ptr &list,
                                  const evaluator_state &state) {
  const std::vector<value_t> &elems = *list;
  const symbol *head = elems.empty() ? nullptr : std::get_if<symbol>(&elems[0].v);
  if (head) {
    const std::string &name = head->name;
    if (name == "begin" || (!name.empty() && name[0] == '%')) {
      cov.evaluator_form(list);
      return;
    }
    if (!state.user_macros.empty() &&
        detail::special_form_of(name) == detail::special_form::none) // a special form wins
      if (const auto it = state.user_macros.find(name); it != state.user_macros.end())
        if (const auto *body = std::get_if<list_ptr>(&it->second.second.v); body && *body) {
          cov.macro_template(*body);
          // defmacro's (begin ...) of a body of several forms: each of them is a template.
          const std::vector<value_t> &b = **body;
          const symbol *bh = b.empty() ? nullptr : std::get_if<symbol>(&b[0].v);
          if (bh && bh->name == "begin")
            for (std::size_t i = 1; i < b.size(); ++i)
              if (const auto *t = std::get_if<list_ptr>(&b[i].v); t && *t)
                cov.macro_template(*t);
        }
  }
  cov.form(list);
}

// The decision form `f` evaluates took arm `arm` (coverage.h's decision_kind, in its order).
CVC_COVERAGE_HOOK void count_arm(coverage_shard &cov, const eval_frame &f, std::uint32_t arm) {
  cov.arm(form_of(f), arm);
}

// A for loop's frame `f` pushes its body (`iterated`: arm 0, once an iteration) or ends (arm 1
// when it ends before any iteration: the collection was empty).
CVC_COVERAGE_HOOK void count_for(coverage_shard &cov, const eval_frame &f, bool iterated) {
  if (iterated)
    cov.arm(form_of(f), 0);
  else if (f.index == 0)
    cov.arm(form_of(f), 1);
}

// A with-lock frame `f` was woken from its wait with `o`: arm 0, a grant; arm 2, a TimeoutError
// (a DeadlockError is neither).
CVC_COVERAGE_HOOK void count_lock_wait(coverage_shard &cov, const eval_frame &f,
                                       const detail::frame_outcome &o) {
  if (o.hold)
    cov.arm(form_of(f), 0);
  else if (is_instance(o.error, exception_class("TimeoutError")))
    cov.arm(form_of(f), 2);
}

// With coverage on, a closure whose body starts with an atom keeps `form`, the list that defined
// it, as its body_expr (types.h): coverage_shard::call's key. A call ignores it (it is no (begin
// body...)), so such a closure of several forms builds its (begin ...) at each call, as one made
// elsewhere.
CVC_COVERAGE_HOOK void keep_defining_form(closure &cls, const list_ptr &form) {
  const auto *first = cls.body.empty() ? nullptr : std::get_if<list_ptr>(&cls.body[0].v);
  if (!first || !*first)
    cls.body_expr = form;
}

// A loop's body: the form at args[first], or, when there are several, all of them in order as a
// (begin ...). A single-form body stays as it is, so its frames are what they always were.
value_t loop_body(std::span<const value_t> args, std::size_t first) {
  if (args.size() == first + 1)
    return args[first];
  std::vector<value_t> forms;
  forms.reserve(1 + args.size() - first);
  forms.emplace_back(symbol{"begin"});
  forms.insert(forms.end(), args.begin() + static_cast<std::ptrdiff_t>(first), args.end());
  return make_list(std::move(forms));
}

// RAII: while alive, the native call a step applies may leave deep-data work behind
// (run_data_job), in the step's data scope, and sees the environment of the frame it is called
// from as exec_context::call_env (null: none), where state-data-get finds classes (DI-1).
struct native_call_scope {
  native_call_scope(exec_context &cx, detail::data_step_scope *data, const environment_ptr *env)
      : cx(cx), data(data), outer_env(cx.call_env) {
    cx.call_env = env;
    if (data)
      data->allow_defer(true);
  }
  ~native_call_scope() {
    cx.call_env = outer_env;
    if (data)
      data->allow_defer(false);
  }
  native_call_scope(const native_call_scope &) = delete;
  native_call_scope &operator=(const native_call_scope &) = delete;
  exec_context &cx;
  detail::data_step_scope *data;
  const environment_ptr *outer_env;
};

// The environment of the frame `work` waits on (stack[base - 1]), for the native calls its job
// makes, or null when it waits on none.
const environment_ptr *waiting_env(evaluator_state &state, const pending_data_work &work) {
  return work.base > 0 && work.base <= state.stack.size() ? &state.stack[work.base - 1].env
                                                          : nullptr;
}

// New innermost deep-data work, waiting on stack[base - 1].
std::shared_ptr<pending_data_work>
make_work(std::unique_ptr<data_job> job, std::function<value_t(value_t)> then,
          pending_data_work::kind what, std::size_t base, std::size_t frame_args,
          std::shared_ptr<pending_data_work> outer, bool feeds_outer) {
  auto work = std::make_shared<pending_data_work>();
  work->job = std::move(job);
  work->then = std::move(then);
  work->what = what;
  work->base = base;
  work->frame_args = frame_args;
  work->outer = std::move(outer);
  work->feeds_outer = feeds_outer;
  return work;
}

// Make the job a native call left the innermost work: waiting on stack[base - 1] or, with
// feeds_outer, for the call outer's job made. Work the job's own pending call left
// (deferred_data_job::waits_on) goes inside it, its result being that call's value.
void await_deferred(evaluator_state &state, detail::deferred_data_job &&deferred, std::size_t base,
                    std::size_t frame_args, std::shared_ptr<pending_data_work> outer,
                    bool feeds_outer) {
  for (detail::deferred_data_job *d = &deferred; d; d = d->waits_on.get()) {
    state.data_work =
        make_work(std::move(d->job), std::move(d->then), pending_data_work::kind::native_call, base,
                  frame_args, std::move(outer), feeds_outer);
    outer = state.data_work;
    feeds_outer = true;
  }
}

// Whether the innermost work waits on a DSL function it called that is still running.
bool calling_out(const evaluator_state &state) {
  const pending_data_work *work = state.data_work.get();
  return work && work->calling && state.stack.size() > work->base;
}

// How far down a `return` or `break` may unwind: to the frame waiting on a DSL function a job
// called, whose value that is (0 = no such call).
std::size_t unwind_floor(const evaluator_state &state) {
  const pending_data_work *work = state.data_work.get();
  return work && work->calling ? work->base : 0;
}

// -- exceptions (docs/STATE_EXEC_EXCEPTIONS.md) -------------------------------------------------

// A try frame (phases try_body, try_handler, try_finally) keeps
//   extra_vals  = {the body, the cleanup (nil without a finally), the exception a handler handles
//                  or what leaves through the finally},
//   extra_strs  = {what that is: "" before either, "handling", or the way out the finally holds:
//                  "value", "raise", "return" or "break"},
//   extra_lists = {the catch clauses}.
enum try_slot : std::size_t { try_body_slot, try_cleanup_slot, try_payload_slot };

bool has_finally(const eval_frame &f) {
  return std::holds_alternative<list_ptr>(f.extra_vals[try_cleanup_slot].v);
}

// `forms` as one expression: (begin forms...), or the form itself when there is one.
value_t body_of(std::span<const value_t> forms) {
  if (forms.size() == 1)
    return forms[0];
  std::vector<value_t> exprs;
  exprs.reserve(1 + forms.size());
  exprs.emplace_back(symbol{"begin"});
  exprs.insert(exprs.end(), forms.begin(), forms.end());
  return make_list(std::move(exprs));
}

// The traceback of an exception raised at the top frame: the expression of each frame, innermost
// last.
value_t traceback_of(const evaluator_state &state) {
  const std::size_t n = state.stack.size();
  std::vector<value_t> lines;
  for (std::size_t i = n > kTracebackFrames ? n - kTracebackFrames : 0; i < n; ++i)
    lines.emplace_back(traceback_line(state.stack[i].expr));
  return make_list(std::move(lines));
}

// The exception being handled where the top frame is: a catch handler's, or (in_finally) one a
// finally is running for on its way out.
const value_t *handled_exception(const evaluator_state &state, bool in_finally) {
  for (auto it = state.stack.rbegin(); it != state.stack.rend(); ++it)
    if (it->phase == eval_phase::try_handler ||
        (in_finally && it->phase == eval_phase::try_finally && it->extra_strs[0] == "raise"))
      return &it->extra_vals[try_payload_slot];
  return nullptr;
}

// Record where an exception raised at the top frame was raised: its traceback, the exception
// being handled there as its cause, and the function that failed, for one from C++. What a
// re-raised exception already has is kept. A built-in class dict, which is read-only, is raised
// as it is (S0.1).
void annotate(const evaluator_state &state, value_t &exc) {
  if (detail::is_builtin_class(exc))
    return;
  if (const value_t *tb = field(exc, "traceback"); !tb || tb->is_nil())
    set_field(exc, "traceback", traceback_of(state));
  if (const value_t *cause = field(exc, "cause"); !cause || cause->is_nil())
    if (const value_t *handled = handled_exception(state, true);
        handled && !in_cause_chain(*handled, exc))
      set_field(exc, "cause", *handled);
  const value_t *origin = field(exc, "origin");
  if (!origin) {
    set_field(exc, "origin", value_t(std::string("dsl")));
    return;
  }
  const auto *from = std::get_if<std::string>(&origin->v);
  if (!from || *from == "dsl" || field(exc, "function") || state.stack.empty())
    return;
  const eval_frame &top = state.stack.back();
  const auto *lp = std::get_if<list_ptr>(&top.expr.v);
  if (top.phase != eval_phase::apply || !lp || !*lp || (*lp)->empty())
    return;
  if (const auto *head = std::get_if<symbol>(&(**lp)[0].v))
    set_field(exc, "function", value_t(head->name));
}

// Throw the exception a state left uncaught as a dsl_exception, with the C++ exception it was
// made from, if it was one, as its original().
[[noreturn]] void rethrow_uncaught(const evaluator_state &state) {
  const value_t &exc = *state.uncaught;
  const bool converted = state.converted_original && same_exception(state.converted, exc);
  throw dsl_exception(exc, converted ? state.converted_original : nullptr);
}

// Drop the deep-data work whose waiting frame unwinding popped: its native call raised.
void drop_orphaned_work(evaluator_state &state) {
  while (state.data_work && state.data_work->base > state.stack.size()) {
    std::shared_ptr<pending_data_work> outer = state.data_work->outer;
    state.data_work = std::move(outer);
  }
}

// Leave a try frame through its finally: run the cleanup, holding the way out ("value", "raise",
// "return" or "break") and its value until the cleanup is done.
void start_finally(evaluator_state &state, eval_frame &frame, const char *way, value_t payload) {
  frame.phase = eval_phase::try_finally;
  frame.extra_strs[0] = way;
  frame.extra_vals[try_payload_slot] = std::move(payload);
  frame.results.clear();
  value_t cleanup = frame.extra_vals[try_cleanup_slot];
  environment_ptr env = frame.env;
  state.stack.push_back({.expr = std::move(cleanup), .env = std::move(env)}); // last: moves frame
}

// -- with-lock's frames (docs/STATE_EXEC_LOCKS.md 8.5; protocol 5.4) ---------------------------

constexpr std::size_t lock_slot(detail::lock_frame_slot s) { return static_cast<std::size_t>(s); }
constexpr std::size_t kLockFixed = lock_slot(detail::lock_frame_slot::body);

// The flags slot of a lock frame.
enum lock_flag : int64_t {
  lock_shared = 1,
  lock_if_available = 2,
  lock_timeout_given = 4,
  lock_as = 8,
};

bool is_lock_frame(const eval_frame &f) {
  return (f.phase == eval_phase::lock_enter || f.phase == eval_phase::lock_body) &&
         f.extra_vals.size() >= kLockFixed;
}

// A lock frame ends: its body completed, or an unwind passes it. A lock_body gives its hold
// back; a lock_enter gives back a grant it was woken with but never began, and withdraws a ticket
// still queued (the defensive path). The process is the one stepping: a frame of another
// process's (a restored copy) finds nothing of its own in the mirror. noexcept.
void release_lock_frame(eval_frame &f) noexcept {
  if (!is_lock_frame(f))
    return;
  const detail::lock_ops *ops =
      detail::lock_ops_of(f.extra_vals[lock_slot(detail::lock_frame_slot::ops)]);
  if (!ops || !ops->ctx || !ops->ctx->sched)
    return;
  scheduler_base &sched = *ops->ctx->sched;
  const process_ptr &pp = sched.current_process();
  if (!pp || !pp->locks)
    return; // no home: nothing of this process's was ever held or queued
  std::optional<std::uint64_t> hold;
  const bool enter = f.phase == eval_phase::lock_enter;
  if (enter) {
    if (const auto o =
            detail::outcome_of(f.extra_vals[lock_slot(detail::lock_frame_slot::wait_or_outcome)]);
        o && o->hold)
      hold = o->hold;
  } else if (const auto *h =
                 std::get_if<int64_t>(&f.extra_vals[lock_slot(detail::lock_frame_slot::hold)].v)) {
    hold = static_cast<std::uint64_t>(*h);
  }
  if (detail::lock_home *home = sched.locks())
    home->release_frame(*pp, hold, enter);
  // Given back: the frame holds nothing now, however often it is passed again.
  f.extra_vals[lock_slot(detail::lock_frame_slot::hold)] = nil_value();
  if (enter)
    f.extra_vals[lock_slot(detail::lock_frame_slot::wait_or_outcome)] = nil_value();
}

// Unwind `exc` from the top frame to the nearest try that handles it: a try running its body
// tries its catches, and one with a finally runs it on the way out. With none, the state is
// done, the exception uncaught. `cov`: the step's coverage shard (exec_context::coverage), where
// the catch that handles it counts as its try's arm.
void unwind_exception(evaluator_state &state, value_t exc, coverage_shard *cov) {
  for (;;) {
    drop_orphaned_work(state);
    if (state.stack.empty()) {
      state.result = nil_value();
      state.done = true;
      state.uncaught = std::move(exc);
      return;
    }
    eval_frame &top = state.stack.back();
    if (top.phase == eval_phase::try_body) {
      try {
        std::uint32_t arm = 0; // try's arm 1 + i: catch clause i ran
        for (const value_t &clause : top.extra_lists[0]) {
          ++arm;
          std::string var;
          if (!catch_matches(top.env, clause, exc, var))
            continue;
          if (cov) [[unlikely]]
            count_arm(*cov, top, arm);
          value_t handler = body_of(catch_handler(clause));
          top.phase = eval_phase::try_handler;
          top.extra_strs[0] = "handling";
          top.extra_vals[try_payload_slot] = exc;
          top.results.clear();
          environment_ptr scope = environment::extend(top.env);
          if (!var.empty())
            scope->set(var, std::move(exc));
          state.stack.push_back({.expr = std::move(handler), .env = std::move(scope)}); // last
          return;
        }
      } catch (const std::exception &e) {
        // A catch naming no class: its NameError replaces the exception.
        if (is_uncatchable(e))
          throw;
        value_t replaced = exception_from(e);
        set_field(replaced, "cause", exc);
        annotate(state, replaced);
        exc = std::move(replaced);
      }
    }
    if ((top.phase == eval_phase::try_body || top.phase == eval_phase::try_handler) &&
        has_finally(top)) {
      start_finally(state, top, "raise", std::move(exc));
      return;
    }
    release_lock_frame(top); // before the frames below see the exception: LIFO with finally
    state.stack.pop_back();
  }
}

// Unwind a `return` (to the caller of the function it is in) or a `break` (out of the innermost
// loop) with `value` from the top frame, but not out of a DSL function a deep-data job called:
// there the value is the function's. A try with a finally on the way runs it first, and the
// unwinding goes on from that try once the cleanup is done.
void unwind_jump(evaluator_state &state, bool is_return, value_t value) {
  const std::size_t floor = unwind_floor(state);
  while (state.stack.size() > floor) {
    eval_frame &top = state.stack.back();
    if ((top.phase == eval_phase::try_body || top.phase == eval_phase::try_handler) &&
        has_finally(top)) {
      start_finally(state, top, is_return ? "return" : "break", std::move(value));
      return;
    }
    const bool out = is_return ? top.function_body || top.phase == eval_phase::apply
                               : top.phase == eval_phase::while_cond ||
                                     top.phase == eval_phase::while_body ||
                                     top.phase == eval_phase::for_body;
    release_lock_frame(top);
    state.stack.pop_back();
    if (out)
      break;
  }
  if (!state.stack.empty()) {
    state.stack.back().results.push_back(std::move(value));
  } else {
    state.result = std::move(value);
    state.done = true;
  }
}

// A scope for a call of `cls` with `args`: its parameters bound, extending the closure's own, in
// a block and binding nodes of `ctx`'s scope cache.
environment_ptr bind_closure_args(exec_context &ctx, const closure_ptr &cls,
                                  std::span<const value_t> args) {
  auto local = environment::extend(cls->env_snapshot, ctx);
  if (cls->variadic) {
    if (cls->params.empty())
      throw dsl_error("TypeError", "closure: variadic but no param name");
    local->set(cls->params.back().name, make_list(std::vector<value_t>(args.begin(), args.end())),
               ctx);
  } else {
    if (args.size() != cls->params.size())
      throw dsl_error("TypeError", "closure: expected " + std::to_string(cls->params.size()) +
                                       " args, got " + std::to_string(args.size()));
    for (size_t i = 0; i < cls->params.size(); ++i)
      local->set(cls->params[i].name, args[i], ctx);
  }
  return local;
}
} // namespace

// -- parking at a call (docs/STATE_EXEC_EXCEPTIONS.md 3.9) ------------------------------------

// Armed in the context around a native call the evaluator makes at its own level: the park the
// call asks for (request_await), if any. Only the outermost evaluator step in the context can
// park (exec_context::step_depth), since a scheduler delivers to the process's own state, not to
// a generator's or a nested evaluator's.
struct detail::await_slot {
  explicit await_slot(exec_context &ctx)
      : ctx(ctx), outer(ctx.await), enabled(ctx.step_depth == 1), depth(ctx.native_depth) {
    ctx.await = this;
  }
  ~await_slot() { ctx.await = outer; }
  await_slot(const await_slot &) = delete;
  await_slot &operator=(const await_slot &) = delete;

  exec_context &ctx;
  await_slot *outer;
  bool enabled;      // the outermost evaluator step in the context
  std::size_t depth; // the native nesting of the call itself
  std::optional<detail::await_request> request;
};

namespace {
using detail::await_slot;

// One more evaluator step running in a context, for its duration (see await_slot).
struct step_depth_guard {
  explicit step_depth_guard(exec_context &ctx) : ctx(ctx) { ++ctx.step_depth; }
  ~step_depth_guard() { --ctx.step_depth; }
  step_depth_guard(const step_depth_guard &) = delete;
  step_depth_guard &operator=(const step_depth_guard &) = delete;
  exec_context &ctx;
};

// An await_call frame keeps
//   extra_strs  = {the channel its process waits on, the function's name, "retry" or "",
//                  the retried call's slot or "", and the field it projects when it has one},
//   extra_vals  = {the handle of what it waits for (nil: a channel)},
//   extra_lists = {the call's arguments},
// and index 0 while it waits, 1 once delivered to (results = {what was}), 2 once timed out.
enum await_slot_index : std::size_t {
  await_channel,
  await_function,
  await_retry,
  await_item,
  await_project,
  await_line
};

void begin_await(eval_frame &frame, detail::await_request r) {
  frame.phase = eval_phase::await_call;
  frame.index = 0;
  frame.extra_lists.assign(1, std::move(frame.results));
  frame.results.clear();
  frame.extra_vals.assign(1, std::move(r.handle));
  frame.extra_strs = {std::move(r.channel), std::move(r.function),
                      r.retry ? std::string("retry") : std::string(),
                      r.slot ? std::to_string(*r.slot) : std::string()};
  if (!r.project.empty()) { // IO-2 (read-line): only a call that projects pays for the slots
    frame.extra_strs.push_back(std::move(r.project));
    if (r.line)
      frame.extra_strs.push_back("line");
  }
  frame.extra_env = nullptr;
  if (r.ready) {
    frame.results.assign(1, std::move(*r.ready));
    frame.index = 1;
  }
}

// A native call a job made (or the value a job's work feeds to another job) parked: its
// await_call frame goes on top, as a DSL function the job called would, and its value arrives on
// the frame waiting on the job.
void push_await(evaluator_state &state, detail::await_request r, std::span<const value_t> args) {
  std::vector<value_t> call;
  call.reserve(1 + args.size());
  call.emplace_back(symbol{r.function});
  call.insert(call.end(), args.begin(), args.end());
  eval_frame frame{.expr = make_list(std::move(call)),
                   .env = state.stack.empty() ? nullptr : state.stack.back().env};
  frame.results.assign(args.begin(), args.end());
  begin_await(frame, std::move(r));
  state.stack.push_back(std::move(frame));
}

// A let binding, checked as the recursive evaluator's do_let checks it, before its value runs: a
// list of exactly (name value) whose name is a symbol. Returns its two elements.
const std::vector<value_t> &checked_let_binding(const value_t &binding) {
  const auto *bp = std::get_if<list_ptr>(&binding.v);
  if (!bp || !*bp || (*bp)->size() != 2)
    throw dsl_error("TypeError", "let: each binding must be (name value)");
  if (!std::holds_alternative<symbol>((**bp)[0].v))
    throw dsl_error("TypeError", "let: binding name must be symbol");
  return **bp;
}
} // namespace

list_ptr detail::shared_body_expr(exec_context &ctx, const void *form,
                                  const std::vector<value_t> &body) {
  if (body.size() < 2)
    return nullptr;
  body_slots::slot *slot = nullptr;
  if (body_slots *slots = body_slots_of(ctx)) {
    slot = &slots->slots[(reinterpret_cast<std::uintptr_t>(form) >> 4) % body_slots::kSlots];
    if (slot->form == form)
      if (list_ptr made = slot->expr.lock(); made && is_begin_of(*made, body))
        return made;
  }
  list_ptr made = std::get<list_ptr>(begin_of(body).v);
  if (slot) {
    slot->form = form;
    slot->expr = made;
  }
  return made;
}

bool can_await(const exec_context *ctx) {
  const await_slot *slot = ctx ? ctx->await : nullptr;
  return slot && slot->enabled && !slot->request && ctx->parkable && !ctx->park_forbidden &&
         ctx->native_depth == slot->depth;
}

void request_await(exec_context *ctx, detail::await_request r) {
  if (!can_await(ctx))
    throw std::logic_error("request_await: " + r.function + " can't park its process here");
  ctx->await->request = std::move(r);
}

bool parking_forbidden(const exec_context *ctx) { return ctx && ctx->park_forbidden; }

park_forbidden_scope::park_forbidden_scope(exec_context &ctx)
    : ctx_(ctx), outer_(ctx.park_forbidden) {
  ctx.park_forbidden = true;
}

park_forbidden_scope::~park_forbidden_scope() { ctx_.park_forbidden = outer_; }

bool deliver_await(evaluator_state &st, value_t msg) {
  if (st.stack.empty() || st.stack.back().phase != eval_phase::await_call)
    return false;
  eval_frame &frame = st.stack.back();
  frame.results.assign(1, std::move(msg));
  frame.index = 1;
  return true;
}

bool expire_await(evaluator_state &st) {
  if (st.stack.empty() || st.stack.back().phase != eval_phase::await_call)
    return false;
  st.stack.back().index = 2;
  return true;
}

bool raise_at_park(evaluator_state &st, value_t exc) {
  if (st.stack.empty())
    return false;
  eval_frame &top = st.stack.back();
  if (top.phase == eval_phase::await_call) {
    // The call raises: its frame becomes a raise of `exc`, as (raise e) once e is evaluated.
    top.phase = eval_phase::raise_value;
    top.index = 0;
    top.results.assign(1, std::move(exc));
    top.extra_vals.clear();
    top.extra_strs.clear();
    top.extra_lists.clear();
    return true;
  }
  // The placeholder stays in `top`, which the raise unwinds.
  environment_ptr env = top.env;
  push_new_frame(st.stack, value_t(), std::move(env));
  st.stack.back().phase = eval_phase::raise_value;
  st.stack.back().results.push_back(std::move(exc));
  return true;
}

value_t detail::make_awaitable_handle(std::shared_ptr<awaitable> a) {
  auto obj = std::make_shared<data_object>();
  obj->type_name = kAwaitableType;
  obj->payload = std::move(a);
  return value_t(std::move(obj));
}

value_t detail::awaited_value(value_t v) { return make_dict({{"__awaited__", std::move(v)}}); }

void detail::strip_line_end(value_t &v) {
  std::string *s = std::get_if<std::string>(&v.v);
  if (!s || s->empty() || s->back() != '\n')
    return;
  s->pop_back();
  if (!s->empty() && s->back() == '\r')
    s->pop_back();
}

const value_t *detail::awaited_of(const value_t &v) {
  const auto *d = std::get_if<dict_ptr>(&v.v);
  if (!d || !*d || (*d)->size() != 1 || (*d)->front().first != "__awaited__")
    return nullptr;
  return &(*d)->front().second;
}

std::shared_ptr<detail::awaitable> detail::awaitable_of(const value_t &handle) {
  const auto *obj = std::get_if<data_object_ptr>(&handle.v);
  if (!obj || !*obj || (*obj)->type_name != kAwaitableType)
    return nullptr;
  const auto *a = boost::any_cast<std::shared_ptr<awaitable>>(&(*obj)->payload);
  return a ? *a : nullptr;
}

// Run a slice of the deep-data work a step left, making the calls its job needs: a native
// function here, at the evaluator's own level (a native call a native function made from deeper
// than the step's own call waits for this), a DSL function as frames on the stack (the job
// resumes in the step after it returns). Once the work is done, finish the native call or macro
// expansion that started it.
bool stackless_evaluator::step_data(evaluator_state &state) {
  state.stats.increment_step(step_kind::data);
  exec_context &cx = ctx();
  detail::data_step_scope *data = cx.data;
  const bool slicing = data && data->step_nodes() > 0;
  const std::shared_ptr<pending_data_work> work = state.data_work;
  data_job &job = *work->job;
  if (work->calling) {
    // The DSL function the job called has returned: its value is the waiting frame's last.
    work->calling = false;
    std::vector<value_t> &results = state.stack.back().results;
    value_t value = std::move(results.back());
    results.pop_back();
    job.call_returned(std::move(value));
  }
  for (;;) {
    std::optional<data_job::call_request> call = job.take_call(); // one it stopped for before
    if (!call) {
      const std::size_t before = job.nodes();
      job.bind(&cx);
      bool finished;
      {
        const detail::data_job_running running(cx);
        finished = job.step(slicing ? data->remaining() : 0);
      }
      count_data_nodes(&cx, job.nodes() - before);
      if (finished)
        break;
      call = job.take_call();
      if (!call)
        return false; // the slice is spent
    }
    if (auto *cp = std::get_if<closure_ptr>(&call->fn->v)) {
      environment_ptr local = bind_closure_args(ctx(), *cp, call->args);
      work->calling = true;
      push_closure_body(state, *cp, std::move(local));
      return false;
    }
    auto *fn = std::get_if<native_fn>(&call->fn->v);
    if (!fn)
      throw dsl_error("TypeError",
                      std::string(call->who) + ": not a function: " + call->fn->type_name());
    value_t value;
    await_slot parked(cx);
    state.native_site = "native"; // a function the job called: no call site at hand (S2a.7)
    {
      const detail::data_job_running running(cx);
      native_call_scope scope(cx, data, waiting_env(state, *work));
      value = (*fn)(call_args(call->args, &cx));
    }
    if (parked.request) {
      // The function parked: its frame waits on top, and its value is the call's.
      if (data)
        data->take_deferred();
      work->calling = true;
      push_await(state, std::move(*parked.request), call->args);
      return false;
    }
    if (auto deferred = data ? data->take_deferred() : nullptr) {
      // The function left deep-data work of its own (a call of its own, say): it runs first, and
      // its result is the call's. A job that only forwards the call's value gives it its place.
      if (job.forwards_call() && !work->then) {
        state.data_work = work->outer;
        await_deferred(state, std::move(*deferred), work->base, work->frame_args, work->outer,
                       work->feeds_outer);
      } else {
        await_deferred(state, std::move(*deferred), work->base, work->frame_args, work, true);
      }
      return false;
    }
    job.call_returned(std::move(value));
    if (slicing && data->nodes() >= data->step_nodes())
      return false;
  }
  state.data_work = work->outer;
  value_t result = job.result();
  if (detail::release_backlog *backlog = data ? data->backlog() : nullptr)
    job.release_inputs(*backlog); // what letting the job go frees, a slice at a time
  if (work->what == pending_data_work::kind::heap_measure) {
    // Record the measurement for the scheduler; evaluation resumes where it was.
    if (const auto *bytes = std::get_if<int64_t>(&result.v))
      state.heap_measured = static_cast<uint64_t>(*bytes);
    return state.done;
  }
  if (work->what == pending_data_work::kind::macro_expansion) {
    begin_expansion(state, std::move(result));
    return false;
  }
  if (work->then) {
    native_call_scope call(cx, data, waiting_env(state, *work)); // may end in a job, or park
    await_slot parked(cx);
    state.native_site = "native"; // the job's native call finishing (S2a.7)
    result = work->then(std::move(result));
    if (parked.request) {
      if (data)
        data->take_deferred();
      if (work->feeds_outer) {
        // The call outer's job made parked: its frame waits on top for the job, as a DSL
        // function the job called would.
        work->outer->calling = true;
        push_await(state, std::move(*parked.request), {});
      } else {
        begin_await(state.stack.back(), std::move(*parked.request)); // the frame waiting on it
      }
      return false;
    }
    if (auto deferred = data ? data->take_deferred() : nullptr) {
      await_deferred(state, std::move(*deferred), work->base, work->frame_args, work->outer,
                     work->feeds_outer);
      return false;
    }
  }
  if (work->feeds_outer) {
    work->outer->job->call_returned(std::move(result));
    return false;
  }
  pop_frame(state, std::move(result));
  return state.done;
}

void stackless_evaluator::begin_expansion(evaluator_state &state, value_t expansion) {
  eval_frame &frame = state.stack.back();
  frame.expr = std::move(expansion);
  frame.phase = eval_phase::init;
  frame.index = 0;
  frame.results.clear();
  frame.extra_vals.clear();
  frame.extra_strs.clear();
  frame.extra_lists.clear();
  frame.extra_env = nullptr;
  frame.callee = nullptr;
}

exec_context &stackless_evaluator::context() {
  // A bare evaluator tracks what its programs capture in a registry of its own, made at the
  // first use (an owner that binds its own, a scheduler or a group, never makes it).
  if (!own_.registry) {
    own_registry_ = make_cycle_registry();
    own_.registry = own_registry_.get();
  }
  return own_;
}

void stackless_evaluator::set_cycle_registry(cycle_registry *r) noexcept {
  own_.registry = r ? r : own_registry_.get();
}

bool stackless_evaluator::step(evaluator_state &state) { return step(state, context()); }

bool stackless_evaluator::step(evaluator_state &state, exec_context &ctx) {
  state.native_site = nullptr; // this step's native, if it applies one (S2a.7)
  detail::check_not_in_async_kernel(ctx, "stackless_evaluator::step");
  check_interrupted();
  // The context of this step, for everything below (a nested step, a generator's, in the same
  // context or another, restores it).
  struct running {
    stackless_evaluator &ev;
    exec_context *outer;
    running(stackless_evaluator &e, exec_context &c) : ev(e), outer(e.run_) { e.run_ = &c; }
    ~running() { ev.run_ = outer; }
  } run(*this, ctx);
  const step_depth_guard depth(ctx);
  if (state.uncaught)
    rethrow_uncaught(state);
  if (state.data_step_nodes > 0 && !state.backlog)
    state.backlog = std::make_shared<detail::release_backlog>();
  // Held here so the backlog outlives this step's scope even if the step replaces the state.
  const std::shared_ptr<detail::release_backlog> backlog = state.backlog;
  detail::data_step_scope data(ctx, state.data_step_nodes, state.stats, backlog.get());
  bool done;
  try {
    if (state.reading) {
      done = step_read(state);
    } else if (state.data_work && !calling_out(state)) {
      done = step_data(state);
    } else if (backlog && !backlog->empty()) {
      // A step that only frees what earlier steps dropped.
      state.stats.increment_step(step_kind::data);
      data.drain_backlog();
      return false;
    } else if (state.done || state.stack.empty()) {
      state.done = true;
      return true;
    } else {
      state.stats.count_eval_step();
      step_frame(state);
      done = state.done;
    }
  } catch (const std::exception &e) {
    // The program's error, raised in it for a try to catch (docs/STATE_EXEC_EXCEPTIONS.md). Not
    // while the script is still being read, a kill, or a failed heap measurement (the
    // scheduler's own work): those leave the state as it is.
    if (state.reading || is_uncatchable(e) ||
        (state.data_work && state.data_work->what == pending_data_work::kind::heap_measure))
      throw;
    keep_native_site(state); // fail_step pops the frames that may hold its name
    data.take_deferred();    // work the failed call left goes with it
    fail_step(state, e);
    done = state.done;
  }
  data.drain_backlog();
  // An exception nothing caught, raised this step or let go by a finally that ran to its end.
  if (state.uncaught)
    rethrow_uncaught(state);
  // Done only once what it dropped is freed too: the steps that free the rest come first.
  return done && !(backlog && !backlog->empty());
}

void stackless_evaluator::step_frame(evaluator_state &state) {
  auto &frame = state.stack.back();

  switch (frame.phase) {
  case eval_phase::init:
    step_init(state, frame);
    break;
  case eval_phase::eval_args:
    step_eval_args(state, frame);
    break;
  case eval_phase::apply:
    step_apply(state, frame);
    break;
  case eval_phase::if_cond:
    step_if_cond(state, frame);
    break;
  case eval_phase::if_branch:
    step_if_branch(state, frame);
    break;
  case eval_phase::begin_next:
    step_begin_next(state, frame);
    break;
  case eval_phase::and_next:
  case eval_phase::or_next:
    step_and_or_next(state, frame);
    break;
  case eval_phase::while_cond:
    step_while_cond(state, frame);
    break;
  case eval_phase::while_body:
    step_while_body(state, frame);
    break;
  case eval_phase::for_body:
    step_for_body(state, frame);
    break;
  case eval_phase::set_value:
    step_set_value(state, frame);
    break;
  case eval_phase::set_outer_value:
    step_set_outer_value(state, frame);
    break;
  case eval_phase::let_bindings:
    step_let_bindings(state, frame);
    break;
  case eval_phase::let_body:
    step_let_body(state, frame);
    break;
  case eval_phase::return_value:
    step_return_value(state, frame);
    break;
  case eval_phase::eval_inner:
    step_eval_inner(state, frame);
    break;
  case eval_phase::super_args:
    step_super_args(state, frame);
    break;
  case eval_phase::defclass_methods: /* handled inline */
    break;
  case eval_phase::yield_value:
    step_yield_value(state, frame);
    break;
  case eval_phase::break_unwind:
    step_break_unwind(state, frame);
    break;
  case eval_phase::try_body:
  case eval_phase::try_handler:
    step_try_done(state, frame);
    break;
  case eval_phase::try_finally:
    step_try_finally(state, frame);
    break;
  case eval_phase::raise_value:
    step_raise_value(state, frame);
    break;
  case eval_phase::await_call:
    step_await_call(state, frame);
    break;
  case eval_phase::lock_enter:
    step_lock_enter(state, frame);
    break;
  case eval_phase::lock_body:
    step_lock_body(state, frame);
    break;
  }
}

void stackless_evaluator::fail_step(evaluator_state &state, const std::exception &e) {
  value_t exc = exception_from(e);
  const auto *thrown = dynamic_cast<const dsl_exception *>(&e);
  if (std::exception_ptr original = thrown ? thrown->original() : std::current_exception()) {
    state.converted = exc;
    state.converted_original = std::move(original);
  }
  annotate(state, exc);
  if (!state.stack.empty()) {
    release_lock_frame(state.stack.back());
    state.stack.pop_back(); // the frame that raised it
  }
  unwind_exception(state, std::move(exc), coverage());
}

void stackless_evaluator::raise(evaluator_state &state, value_t exc) {
  if (!is_exception(exc))
    throw std::invalid_argument("raise: not an exception: " + exc.type_name());
  annotate(state, exc);
  unwind_exception(state, std::move(exc), coverage());
}

value_t stackless_evaluator::run(evaluator_state &state, std::optional<uint64_t> max_steps,
                                 std::optional<double> timeout_sec,
                                 std::function<void(const value_t &)> on_complete) {
  std::lock_guard lk(eval_mu_);
  // Arm the evaluation deadline in the evaluator's own context (tighten-only). A nested
  // evaluation in that context (a generator's) INHERITS it, so a loop that lives inside a single
  // outer step still aborts at the time budget instead of running to completion past the caps.
  exec_context &own = context();
  eval_deadline_guard deadline_guard(own, timeout_sec);

  state.stats.start();
  try {
    while (!state.done) {
      step(state, own);
      if (max_steps && state.stats.get_step_count() >= *max_steps)
        break;
      if (eval_deadline_expired(&own)) {
        state.stats.mark_complete();
        throw evaluation_timeout("evaluation exceeded timeout");
      }
    }
    if (state.done) {
      state.stats.mark_complete();
      if (on_complete)
        on_complete(state.result);
    }
    return state.done ? state.result : nil_value();
  } catch (...) {
    state.stats.mark_complete();
    throw;
  }
}

value_t stackless_evaluator::evaluate(const value_t &expr, environment_ptr env,
                                      std::optional<double> timeout_sec,
                                      std::function<void(const value_t &)> on_complete) {
  auto st = create_state(expr, env);
  return run(st, std::nullopt, timeout_sec, std::move(on_complete));
}

value_t stackless_evaluator::evaluate_script(const std::string &script, environment_ptr env,
                                             std::optional<double> timeout_sec,
                                             std::function<void(const value_t &)> on_complete) {
  auto st = create_state(script, env);
  return run(st, std::nullopt, timeout_sec, std::move(on_complete));
}

// ---------------------------------------------------------------------------
// interrupt / pause
// ---------------------------------------------------------------------------

void stackless_evaluator::interrupt() { interrupted_.store(true, std::memory_order_release); }
void stackless_evaluator::reset_interrupt() {
  interrupted_.store(false, std::memory_order_release);
}
void stackless_evaluator::pause() { paused_.store(true, std::memory_order_release); }
void stackless_evaluator::resume() {
  paused_.store(false, std::memory_order_release);
  pause_cv_.notify_all();
}
bool stackless_evaluator::is_paused() const { return paused_.load(std::memory_order_acquire); }
void stackless_evaluator::check_interrupted() {
  if (interrupted_.load(std::memory_order_acquire))
    throw evaluation_interrupted("evaluation was interrupted");
  if (paused_.load(std::memory_order_acquire)) {
    std::unique_lock lk(pause_mu_);
    pause_cv_.wait(lk, [this] { return !paused_.load(std::memory_order_acquire); });
  }
}

// ---------------------------------------------------------------------------
// frame management
// ---------------------------------------------------------------------------

void stackless_evaluator::pop_frame(evaluator_state &state, value_t result) {
  pop_top(ctx(), state.stack);
  if (!state.stack.empty()) {
    state.stack.back().results.push_back(std::move(result));
  } else {
    state.result = std::move(result);
    state.done = true;
  }
}

void stackless_evaluator::push_frame(evaluator_state &state, const value_t &expr,
                                     const environment_ptr &env) {
  // Copied before the stack grows: `expr` and `env` may be in the top frame, which growing moves,
  // and a copy that throws (out of memory) leaves the stack as it was.
  value_t e = expr;
  environment_ptr scope = env;
  push_new_frame(state.stack, std::move(e), std::move(scope));
}

void stackless_evaluator::push_frame(evaluator_state &state, value_t &&expr,
                                     environment_ptr &&env) {
  push_new_frame(state.stack, std::move(expr), std::move(env));
}

// ---------------------------------------------------------------------------
// step_init — dispatch on expression type
// ---------------------------------------------------------------------------

void stackless_evaluator::step_init(evaluator_state &state, eval_frame &frame) {
  auto &expr = frame.expr;
  auto &env = frame.env;

  // Symbol
  if (auto *sym = std::get_if<symbol>(&expr.v)) {
    if (sym->name == "nil") {
      hand_up(ctx(), state, nil_value());
      return;
    }
    if (sym->name == "t") {
      hand_up(ctx(), state, true_value());
      return;
    }
    auto *val = env->lookup(sym->name);
    if (!val)
      throw dsl_error("NameError", "undefined symbol: " + sym->name);
    hand_up(ctx(), state, *val);
    return;
  }

  // Non-list atom: its own value (the frame's copy of it goes with the frame)
  if (!std::holds_alternative<list_ptr>(expr.v)) {
    hand_up(ctx(), state, std::move(expr));
    return;
  }

  auto *lp = std::get_if<list_ptr>(&expr.v);
  if (!lp || !*lp) {
    pop_frame(state, expr);
    return;
  }
  auto &elems = **lp;
  if (coverage_shard *cov = coverage()) [[unlikely]] // DSL coverage: a form ran
    count_form(*cov, *lp, state);
  if (elems.empty()) {
    pop_frame(state, make_list());
    return;
  }

  auto *head = std::get_if<symbol>(&elems[0].v);
  if (!head)
    throw dsl_error("TypeError", "invalid expression head: " + to_string(elems[0]));

  const auto &name = head->name;
  // The form's arguments, read in place: what a frame keeps across steps it copies (a program
  // may change its own code meanwhile, and a frame evaluates the form as it was).
  const std::span<const value_t> args(elems.data() + 1, elems.size() - 1);
  const detail::special_form form = detail::special_form_of(name);

  // --- Special-form gate (capability control) ---
  // If this evaluator is restricted, a special form NOT on the allowlist is refused. A
  // non-special-form head falls through to normal application (the environment governs it).
  if (allowed_forms_ && form != detail::special_form::none && !allowed_forms_->count(name))
    throw dsl_error("RuntimeError", "special form '" + name + "' is not permitted in this context");

  // --- Special forms ---
  switch (form) {
  case detail::special_form::none:
    break;
  case detail::special_form::if_: {
    if (args.size() < 2 || args.size() > 3)
      throw dsl_error("TypeError", "if: expected a condition, a then branch and an optional else "
                                   "branch, got " +
                                       std::to_string(args.size()) + " args");
    frame.phase = eval_phase::if_cond;
    fill_values(ctx(), frame.extra_vals, args);
    make_room(ctx(), frame.results, 2); // the condition's value, then the branch's
    push_frame(state, frame.extra_vals[0], env);
    return;
  }
  case detail::special_form::begin: {
    if (args.empty()) {
      pop_frame(state, nil_value());
      return;
    }
    frame.phase = eval_phase::begin_next;
    fill_values(ctx(), frame.extra_vals, args);
    make_room(ctx(), frame.results, args.size());
    frame.index = 0;
    push_frame(state, frame.extra_vals[0], env);
    return;
  }
  case detail::special_form::and_:
  case detail::special_form::or_: {
    // An argument a step, stopping at the first that decides (step_and_or_next).
    const bool is_and = form == detail::special_form::and_;
    if (args.empty()) {
      pop_frame(state, is_and ? true_value() : false_value());
      return;
    }
    frame.phase = is_and ? eval_phase::and_next : eval_phase::or_next;
    fill_values(ctx(), frame.extra_vals, args);
    make_room(ctx(), frame.results, 1);
    frame.index = 0;
    push_frame(state, frame.extra_vals[0], env);
    return;
  }
  case detail::special_form::while_: {
    if (args.size() < 2)
      throw dsl_error("TypeError", "while: expected a condition and a body");
    frame.phase = eval_phase::while_cond;
    make_room(ctx(), frame.extra_vals, 2);
    frame.extra_vals.push_back(args[0]);            // [0]=cond
    frame.extra_vals.push_back(loop_body(args, 1)); // [1]=body
    make_room(ctx(), frame.results, 1);
    push_frame(state, frame.extra_vals[0], env);
    return;
  }
  case detail::special_form::for_: {
    if (args.size() < 3)
      throw dsl_error("TypeError", "for: expected a variable, a collection and a body");
    auto *var_sym = std::get_if<symbol>(&args[0].v);
    if (!var_sym)
      throw dsl_error("TypeError", "for: first arg must be symbol");
    frame.phase = eval_phase::for_body;
    set_one_string(ctx(), frame.extra_strs, var_sym->name);
    make_room(ctx(), frame.extra_vals, 1);
    frame.extra_vals.push_back(loop_body(args, 2)); // body expression
    frame.extra_lists.clear();                      // will hold iterator
    make_room(ctx(), frame.results, 1);
    frame.index = -1;                // -1 = still evaluating collection
    push_frame(state, args[1], env); // evaluate collection
    return;
  }
  case detail::special_form::set: {
    if (args.size() != 2)
      throw dsl_error("TypeError", "set: expected 2 args");
    auto *var_sym = std::get_if<symbol>(&args[0].v);
    if (!var_sym)
      throw dsl_error("TypeError", "set: first arg must be symbol");
    frame.phase = eval_phase::set_value;
    set_one_string(ctx(), frame.extra_strs, var_sym->name);
    make_room(ctx(), frame.results, 1);
    push_frame(state, args[1], env);
    return;
  }
  case detail::special_form::assign: { // (<- place value), assign_forms.h
    const detail::assign_plan plan = detail::plan_assign(args);
    if (plan.name) { // (<- name value) is (set name value), step for step
      frame.phase = eval_phase::set_value;
      set_one_string(ctx(), frame.extra_strs, plan.name->name);
      make_room(ctx(), frame.results, 1);
      push_frame(state, args[1], env);
      return;
    }
    begin_form_call(state, frame, plan.callee, plan.operands, &args[1]);
    return;
  }
  case detail::special_form::assign_outer: { // (<<- name value)
    const symbol &var = detail::assign_outer_name(args);
    frame.phase = eval_phase::set_outer_value;
    set_one_string(ctx(), frame.extra_strs, var.name);
    make_room(ctx(), frame.results, 1);
    push_frame(state, args[1], env);
    return;
  }
  case detail::special_form::ref: { // (ref seg ...): (state-ref PATH)
    detail::check_ref(args);
    if (path_place(state)) [[unlikely]] {
      // A path where it stands (a path argument, a with-lock KEY): its segments are evaluated
      // and joined (step_apply), and the node isn't read.
      frame.callee = nullptr;
      set_one_string(ctx(), frame.extra_strs, kPathPlace);
      fill_values(ctx(), frame.extra_vals, args);
      make_room(ctx(), frame.results, args.size());
      frame.phase = eval_phase::eval_args;
      frame.index = 0;
      push_frame(state, frame.extra_vals[0], env); // last: the stack may move `frame`
      return;
    }
    begin_form_call(state, frame, detail::kStateRef, args, nullptr);
    return;
  }
  case detail::special_form::incr:        // ++x, assign_forms.h (plan_step)
  case detail::special_form::decr:        // --x
  case detail::special_form::post_incr:   // x++
  case detail::special_form::post_decr: { // x--
    const bool up = form == detail::special_form::incr || form == detail::special_form::post_incr;
    const bool post =
        form == detail::special_form::post_incr || form == detail::special_form::post_decr;
    const int64_t delta = up ? 1 : -1;
    const char *spelled = detail::step_form_name(delta, post);
    const detail::assign_plan plan = detail::plan_step(args, spelled, post);
    if (plan.name) { // changed where it is bound, in this step
      pop_frame(state, detail::step_name(*env, plan.name->name, delta, post, &ctx(), spelled));
      return;
    }
    const value_t by(delta); // copied into the frame
    begin_form_call(state, frame, plan.callee, plan.operands, &by);
    return;
  }
  case detail::special_form::quote: {
    if (args.size() != 1)
      throw dsl_error("TypeError", "quote: expected 1 arg");
    pop_frame(state, args[0]);
    return;
  }
  case detail::special_form::lambda: {
    if (args.size() < 2)
      throw dsl_error("TypeError", "lambda: expected at least 2 args");
    std::vector<symbol> params;
    bool variadic = false;
    if (auto *pl = std::get_if<list_ptr>(&args[0].v); pl && *pl) {
      for (auto &p : **pl) {
        auto *ps = std::get_if<symbol>(&p.v);
        if (!ps)
          throw dsl_error("TypeError", "lambda: param must be symbol");
        if (ps->name == "&rest") {
          variadic = true;
          continue;
        }
        params.push_back(*ps);
      }
    }
    auto cls = std::make_shared<closure>();
    cls->params = std::move(params);
    cls->variadic = variadic;
    cls->body = std::vector<value_t>(args.begin() + 1, args.end());
    cls->body_expr = detail::shared_body_expr(ctx(), lp->get(), cls->body);
    if (coverage()) [[unlikely]] // DSL coverage: a body that starts with an atom
      keep_defining_form(*cls, *lp);
    cls->env_snapshot = env;
    track_captured_env(&ctx(), env); // bound back into env (or anything it holds): a cycle
    pop_frame(state, value_t{std::move(cls)});
    return;
  }
  case detail::special_form::return_: {
    if (args.size() != 1)
      throw dsl_error("TypeError", "return: expected 1 arg, got " + std::to_string(args.size()));
    frame.phase = eval_phase::return_value;
    push_frame(state, args[0], env);
    return;
  }
  case detail::special_form::yield: {
    if (args.size() != 1)
      throw dsl_error("TypeError", "yield: expected 1 arg, got " + std::to_string(args.size()));
    frame.phase = eval_phase::yield_value;
    push_frame(state, args[0], env);
    return;
  }
  case detail::special_form::break_: {
    if (args.size() > 1)
      throw dsl_error("TypeError",
                      "break: expected at most 1 arg, got " + std::to_string(args.size()));
    frame.phase = eval_phase::break_unwind;
    if (args.empty()) {
      // (break) — no value, use nil
      frame.results.push_back(nil_value());
    } else {
      // (break val) — evaluate the value first
      push_frame(state, args[0], env);
      return;
    }
    // Fall through to step_break_unwind on next step
    return;
  }
  case detail::special_form::let: {
    if (args.size() < 2)
      throw dsl_error("TypeError", "let: expected at least 2 args");
    auto *bindings_lp = std::get_if<list_ptr>(&args[0].v);
    if (!bindings_lp || !*bindings_lp)
      throw dsl_error("TypeError", "let: first arg must be binding list");
    auto local = environment::extend(env, ctx());
    frame.phase = eval_phase::let_bindings;
    fill_values(ctx(), frame.extra_vals, args); // [0]=bindings, [1..]=body
    frame.extra_env = local;
    frame.index = 0;
    if (!(**bindings_lp).empty()) {
      push_frame(state, checked_let_binding((**bindings_lp)[0])[1], local);
    } else {
      // No bindings, go to body
      frame.phase = eval_phase::let_body;
      frame.index = 0;
      auto body_begin = 1;
      if (static_cast<size_t>(body_begin) < frame.extra_vals.size()) {
        push_frame(state, frame.extra_vals[body_begin], local);
      } else {
        pop_frame(state, nil_value());
      }
    }
    return;
  }
  case detail::special_form::defun: {
    if (args.size() < 3)
      throw dsl_error("TypeError", "defun: expected at least 3 args");
    auto *name_sym = std::get_if<symbol>(&args[0].v);
    if (!name_sym)
      throw dsl_error("TypeError", "defun: first arg must be symbol");
    // Build closure directly
    std::vector<symbol> params;
    bool variadic = false;
    if (auto *pl = std::get_if<list_ptr>(&args[1].v); pl && *pl) {
      for (auto &p : **pl) {
        auto *ps = std::get_if<symbol>(&p.v);
        if (!ps)
          throw dsl_error("TypeError", "defun: param must be symbol");
        if (ps->name == "&rest") {
          variadic = true;
          continue;
        }
        params.push_back(*ps);
      }
    }
    auto cls = std::make_shared<closure>();
    cls->params = std::move(params);
    cls->variadic = variadic;
    cls->body = std::vector<value_t>(args.begin() + 2, args.end());
    cls->body_expr = detail::shared_body_expr(ctx(), lp->get(), cls->body);
    if (coverage()) [[unlikely]] // DSL coverage: a body that starts with an atom
      keep_defining_form(*cls, *lp);
    cls->env_snapshot = env;
    track_captured_env(&ctx(), env); // bound in the env it captured: a cycle
    env->set(name_sym->name, value_t{cls}, ctx());
    pop_frame(state, value_t{std::move(cls)});
    return;
  }
  case detail::special_form::defmacro: {
    if (args.size() < 3)
      throw dsl_error("TypeError", "defmacro: expected at least 3 args");
    auto *name_sym = std::get_if<symbol>(&args[0].v);
    if (!name_sym)
      throw dsl_error("TypeError", "defmacro: first arg must be symbol");
    std::vector<symbol> params;
    if (auto *pl = std::get_if<list_ptr>(&args[1].v); pl && *pl) {
      for (auto &p : **pl) {
        auto *ps = std::get_if<symbol>(&p.v);
        if (!ps)
          throw dsl_error("TypeError", "defmacro: param must be symbol");
        params.push_back(*ps);
      }
    }
    value_t body = (args.size() == 3) ? args[2] : make_list([&] {
      std::vector<value_t> v{value_t{symbol{"begin"}}};
      v.insert(v.end(), args.begin() + 2, args.end());
      return v;
    }());
    state.user_macros[name_sym->name] = {std::move(params), body};
    pop_frame(state, value_t{symbol{name_sym->name}});
    return;
  }
  case detail::special_form::eval: {
    if (args.size() != 1)
      throw dsl_error("TypeError", "eval: expected 1 arg");
    frame.phase = eval_phase::eval_inner;
    push_frame(state, args[0], env);
    return;
  }
  case detail::special_form::root: {
    pop_frame(state, state.root_expr);
    return;
  }
  case detail::special_form::super: {
    if (args.size() < 2)
      throw dsl_error("TypeError", "super: expected at least 2 args");
    auto *method_sym = std::get_if<symbol>(&args[1].v);
    frame.phase = eval_phase::super_args;
    frame.extra_strs = {method_sym ? method_sym->name : ""};
    fill_values(ctx(), frame.extra_vals, args.subspan(2));
    frame.index = 0;
    push_frame(state, args[0], env); // evaluate self
    return;
  }
  case detail::special_form::defclass: {
    handle_defclass(state, frame, args);
    return;
  }
  case detail::special_form::try_: {
    // (try body... (catch (Type var) handler...)... (finally cleanup...))
    try_form form = parse_try(args);
    frame.phase = eval_phase::try_body;
    make_room(ctx(), frame.extra_vals, 3); // moved in, not copied from an initializer list
    frame.extra_vals.push_back(body_of(form.body));
    frame.extra_vals.push_back(std::move(form.cleanup));
    frame.extra_vals.push_back(nil_value());
    set_one_string(ctx(), frame.extra_strs, std::string());
    frame.extra_lists.clear();
    frame.extra_lists.push_back(std::move(form.catches));
    make_room(ctx(), frame.results, 1);
    push_frame(state, frame.extra_vals[try_body_slot], env);
    return;
  }
  case detail::special_form::raise: {
    if (args.size() > 1)
      throw dsl_error("TypeError",
                      "raise: expected at most 1 arg, got " + std::to_string(args.size()));
    if (args.empty()) {
      // (raise) in a catch handler re-raises the exception it handles.
      const value_t *handled = handled_exception(state, false);
      if (!handled)
        throw dsl_error("RuntimeError", "raise: no exception is being handled");
      throw dsl_exception(*handled);
    }
    frame.phase = eval_phase::raise_value;
    push_frame(state, args[0], env);
    return;
  }
  }

  // User macros — expand then re-evaluate
  if (auto it = state.user_macros.empty() ? state.user_macros.end() : state.user_macros.find(name);
      it != state.user_macros.end()) {
    auto &[macro_params, body] = it->second;
    std::unordered_map<std::string, value_t> subst;
    for (size_t i = 0; i < macro_params.size(); ++i)
      subst[macro_params[i].name] = (i < args.size()) ? args[i] : nil_value();
    // Re-init current frame with expanded form for evaluation. The expansion is deep-data work:
    // a step that slices does one slice of it here and leaves the rest to step_data().
    auto job = make_substitute_job(body, std::move(subst));
    exec_context &cx = ctx();
    detail::data_step_scope *data = cx.data;
    job->bind(&cx);
    const bool finished = job->step(data && data->step_nodes() > 0 ? data->remaining() : 0);
    count_data_nodes(&cx, job->nodes());
    if (!finished) {
      state.data_work = make_work(std::move(job), {}, pending_data_work::kind::macro_expansion,
                                  state.stack.size(), frame.results.size(), state.data_work, false);
      return;
    }
    begin_expansion(state, job->result());
    return;
  }

  // Built-in or user function: it must exist now; the apply step uses what is found here unless
  // the scopes changed meanwhile (callee_of).
  detail::scope_mark mark;
  const auto *callee = detail::find_marked(env.get(), name, mark);
  if (!callee)
    throw dsl_error("NameError", "unknown function or special form: " + name);
  frame.callee = callee;
  frame.callee_depth = mark.depth;
  frame.callee_stamp = mark.stamp;

  // with-lock: a soft form, recognized by what its head is bound to (design 4.2). A user macro,
  // defun or set of the name wins: those are no lock_ops object.
  if (const detail::lock_ops *lock = detail::lock_ops_of(callee->second)) {
    begin_lock_form(state, state.stack.size() - 1, callee->second, *lock);
    return;
  }

  frame.phase = eval_phase::eval_args;
  fill_values(ctx(), frame.extra_vals, args);
  make_room(ctx(), frame.results, args.size()); // the arguments' values
  frame.index = 0;
  if (!frame.extra_vals.empty()) {
    push_frame(state, frame.extra_vals[0], env);
  } else {
    frame.phase = eval_phase::apply;
  }
}

void stackless_evaluator::begin_form_call(evaluator_state &state, eval_frame &frame,
                                          const char *callee, std::span<const value_t> operands,
                                          const value_t *last) {
  const std::string name(callee);
  detail::scope_mark mark;
  const auto *found = detail::find_marked(frame.env.get(), name, mark);
  if (!found) {
    const auto &head = std::get<symbol>((*std::get<list_ptr>(frame.expr.v))[0].v).name;
    throw dsl_error("NameError", head + ": calls " + name + ", which isn't bound here");
  }
  frame.callee = found;
  frame.callee_depth = mark.depth;
  frame.callee_stamp = mark.stamp;
  set_one_string(ctx(), frame.extra_strs, name);
  const std::size_t n = operands.size() + (last ? 1 : 0);
  make_room(ctx(), frame.extra_vals, n);
  frame.extra_vals.assign(operands.begin(), operands.end());
  if (last)
    frame.extra_vals.push_back(*last);
  make_room(ctx(), frame.results, n); // the arguments' values
  frame.phase = eval_phase::eval_args;
  frame.index = 0;
  push_frame(state, frame.extra_vals[0], frame.env); // last: the stack may move `frame`
}

// ---------------------------------------------------------------------------
// step: eval_args
// ---------------------------------------------------------------------------

void stackless_evaluator::step_eval_args(evaluator_state &state, eval_frame &frame) {
  frame.index++;
  if (static_cast<size_t>(frame.index) < frame.extra_vals.size()) {
    push_frame(state, frame.extra_vals[frame.index], frame.env);
  } else {
    frame.phase = eval_phase::apply;
  }
}

// ---------------------------------------------------------------------------
// step: apply
// ---------------------------------------------------------------------------

void stackless_evaluator::step_apply(evaluator_state &state, eval_frame &frame) {
  auto &evaled = frame.results;

  // Determine the function
  const list_ptr &form = std::get<list_ptr>(frame.expr.v);
  auto *head_sym = std::get_if<symbol>(&(*form)[0].v);
  if (!head_sym)
    throw dsl_error("TypeError", "apply: no function head");

  // A special form here stands for a call (begin_form_call): it applies the callee its init
  // found, named in extra_strs[0], and a state path's segments become one path argument.
  const std::string *name = &head_sym->name;
  const char *site = nullptr;
  if (const detail::special_form sf = detail::special_form_of(*name);
      sf != detail::special_form::none) [[unlikely]] {
    name = &frame.extra_strs.at(0);
    site = form_call_site(*name);
    if (sf == detail::special_form::ref) {
      join_path_args(evaled, evaled.size(), "ref");
      if (*name == kPathPlace) { // a path where it stands (step_init): the path, not the node
        value_t path = std::move(evaled[0]);
        hand_up(ctx(), state, std::move(path));
        return;
      }
    } else if (*name == detail::kStatePut)
      join_path_args(evaled, evaled.size() - 1, "<-");
    else if (*name == detail::kStateIncr || *name == detail::kStateFetchIncr)
      join_path_args(
          evaled, evaled.size() - 1,
          detail::step_form_name(
              sf == detail::special_form::incr || sf == detail::special_form::post_incr ? 1 : -1,
              *name == detail::kStateFetchIncr));
  }

  const value_t *func_val = callee_of(frame, *name);
  if (!func_val)
    throw dsl_error("NameError", "apply: undefined function: " + *name);

  if (auto *fn = std::get_if<native_fn>(&func_val->v)) {
    apply_native(state, frame, *fn, evaled, site ? site : call_site(state, form, *head_sym));
    return;
  }
  if (auto *cp = std::get_if<closure_ptr>(&func_val->v)) {
    call_closure(state, frame, *cp, evaled);
    return;
  }
  throw dsl_error("TypeError", "apply: not callable: " + *name);
}

void stackless_evaluator::apply_native(evaluator_state &state, eval_frame &frame,
                                       const native_fn &fn, std::span<const value_t> args,
                                       const char *site) {
  state.native_site = site; // one store: the long-step monitor names it (S2a.7)
  exec_context &cx = ctx();
  detail::data_step_scope *data = cx.data;
  value_t result;
  await_slot parked(cx);
  {
    native_call_scope call(cx, data, &frame.env);
    result = fn(call_args(args, &cx));
  }
  if (parked.request) {
    // The call parked its process: this frame waits for what its scheduler delivers.
    if (data)
      data->take_deferred();
    begin_await(frame, std::move(*parked.request));
    return;
  }
  if (auto deferred = data ? data->take_deferred() : nullptr) {
    // The call left deep-data work: this frame waits while step_data() runs it.
    await_deferred(state, std::move(*deferred), state.stack.size(), frame.results.size(),
                   state.data_work, false);
    return;
  }
  hand_up(ctx(), state, std::move(result));
}

// ---------------------------------------------------------------------------
// step: if
// ---------------------------------------------------------------------------

void stackless_evaluator::step_if_cond(evaluator_state &state, eval_frame &frame) {
  bool cond = frame.results.back().is_truthy();
  if (coverage_shard *cov = coverage()) [[unlikely]] // arms: then, else
    count_arm(*cov, frame, cond ? 0 : 1);
  auto &args = frame.extra_vals;
  frame.phase = eval_phase::if_branch;
  if (cond) {
    push_frame(state, args[1], frame.env);
  } else if (args.size() > 2) {
    push_frame(state, args[2], frame.env);
  } else {
    pop_frame(state, nil_value());
  }
}

void stackless_evaluator::step_if_branch(evaluator_state &state, eval_frame &frame) {
  hand_up(ctx(), state, std::move(frame.results.back()));
}

// ---------------------------------------------------------------------------
// step: begin
// ---------------------------------------------------------------------------

void stackless_evaluator::step_begin_next(evaluator_state &state, eval_frame &frame) {
  auto &args = frame.extra_vals;
  frame.index++;
  if (static_cast<size_t>(frame.index) < args.size()) {
    push_frame(state, args[frame.index], frame.env);
  } else {
    hand_up(ctx(), state, std::move(frame.results.back()));
  }
}

// (and ...) is #f at its first falsy argument and (or ...) its first truthy value, the arguments
// after it unevaluated; past the last, `and` is that value and `or` #f (evaluator.cpp's do_and).
void stackless_evaluator::step_and_or_next(evaluator_state &state, eval_frame &frame) {
  const bool is_and = frame.phase == eval_phase::and_next;
  value_t &v = frame.results.back();
  const bool decides = v.is_truthy() != is_and;
  if (coverage_shard *cov = coverage()) [[unlikely]] // arms: the operand that decided (or last)
    if (decides || static_cast<size_t>(frame.index) + 1 >= frame.extra_vals.size())
      count_arm(*cov, frame, static_cast<std::uint32_t>(frame.index));
  if (decides) {
    hand_up(ctx(), state, is_and ? false_value() : std::move(v));
    return;
  }
  frame.index++;
  if (static_cast<size_t>(frame.index) >= frame.extra_vals.size()) {
    hand_up(ctx(), state, is_and ? std::move(v) : false_value());
    return;
  }
  frame.results.clear();
  push_frame(state, frame.extra_vals[frame.index], frame.env); // may move `frame`: last
}

// ---------------------------------------------------------------------------
// step: while
// ---------------------------------------------------------------------------

void stackless_evaluator::step_while_cond(evaluator_state &state, eval_frame &frame) {
  const bool cond = frame.results.back().is_truthy();
  if (coverage_shard *cov = coverage()) [[unlikely]] // arms: the condition true, false
    count_arm(*cov, frame, cond ? 0 : 1);
  if (cond) {
    frame.phase = eval_phase::while_body;
    frame.results.clear();
    push_frame(state, frame.extra_vals[1], frame.env);
  } else {
    pop_frame(state, nil_value());
  }
}

void stackless_evaluator::step_while_body(evaluator_state &state, eval_frame &frame) {
  frame.phase = eval_phase::while_cond;
  frame.results.clear();
  push_frame(state, frame.extra_vals[0], frame.env);
}

// ---------------------------------------------------------------------------
// step: for
// ---------------------------------------------------------------------------

// The names a for frame's generator call (advance_generator) binds in its extra_env. A user's
// script cannot reach that scope: it is the call's own.
const char *const kForGenerator = "%generator";
const char *const kForGeneratorNext = "%generator-next";

void stackless_evaluator::step_for_body(evaluator_state &state, eval_frame &frame) {
  // A DSL generator's next value came back from the call advance_generator() pushed: a list of
  // the value, or empty once the generator is exhausted. extra_strs[1] marks the wait.
  if (frame.extra_strs.size() > 1) {
    frame.extra_strs.pop_back();
    const value_t got = std::move(frame.results.back());
    frame.results.clear();
    const auto &l = *std::get<list_ptr>(got.v);
    if (coverage_shard *cov = coverage()) [[unlikely]] // arms: iterated, empty
      count_for(*cov, frame, !l.empty());
    if (l.empty()) {
      pop_frame(state, nil_value());
      return;
    }
    frame.env->set(frame.extra_strs[0], l.front(), ctx());
    push_frame(state, frame.extra_vals[0], frame.env);
    return;
  }

  if (frame.index == -1) {
    // Collection was just evaluated
    auto collection = frame.results.back();
    if (std::holds_alternative<generator_ptr>(collection.v)) {
      // Generator: store in extra_vals[1] for lazy iteration
      frame.extra_vals.push_back(collection);
      frame.extra_lists = {{}}; // placeholder
      frame.index = 0;
      frame.results.clear();
    } else {
      auto *lp = std::get_if<list_ptr>(&collection.v);
      if (!lp)
        throw dsl_error("TypeError", "for: collection must be a list or generator");
      // The list as it is now (one copy: the loop sees later changes to it no more than before).
      frame.extra_lists.clear();
      frame.extra_lists.emplace_back((*lp)->begin(), (*lp)->end());
      frame.index = 0;
      frame.results.clear();
    }
  } else {
    frame.index++;
    frame.results.clear();
  }

  // Generator path: extra_vals has size > 1 when a generator is stored
  if (frame.extra_vals.size() > 1) {
    auto *gp = std::get_if<generator_ptr>(&frame.extra_vals[1].v);
    if (gp && *gp && !(*gp)->native_step) {
      advance_generator(state, frame);
      return;
    }
    if (gp) { // range and friends: one cheap value, here
      auto next = *gp ? generator_next(ctx(), **gp) : std::nullopt;
      if (coverage_shard *cov = coverage()) [[unlikely]]
        count_for(*cov, frame, next.has_value());
      if (!next) {
        pop_frame(state, nil_value());
        return;
      }
      frame.env->set(frame.extra_strs[0], *next, ctx());
      push_frame(state, frame.extra_vals[0], frame.env);
      return;
    }
  }

  // List path
  auto &iter = frame.extra_lists[0];
  const bool iterated = static_cast<size_t>(frame.index) < iter.size();
  if (coverage_shard *cov = coverage()) [[unlikely]]
    count_for(*cov, frame, iterated);
  if (iterated) {
    frame.env->set(frame.extra_strs[0], iter[frame.index], ctx());
    push_frame(state, frame.extra_vals[0], frame.env);
  } else {
    pop_frame(state, nil_value());
  }
}

void stackless_evaluator::advance_generator(evaluator_state &state, eval_frame &frame) {
  // The call (%generator-next %generator), in a scope of the frame's own: an ordinary native
  // call, so the job it runs (make_generator_job) slices and waits like any other, and its
  // value comes back to this frame.
  if (!frame.extra_env) {
    frame.extra_env = environment::extend(frame.env, ctx());
    frame.extra_env->set(kForGenerator, frame.extra_vals[1], ctx());
    frame.extra_env->set(kForGeneratorNext, value_t{native_fn{[](call_args args) -> value_t {
                           return run_data_job(
                               args.context(),
                               make_generator_job(std::get<generator_ptr>(args[0].v)));
                         }}},
                         ctx());
  }
  frame.extra_strs.push_back(kForGeneratorNext); // waiting for the value
  environment_ptr scope = frame.extra_env;
  push_frame(state, make_list({value_t{symbol{kForGeneratorNext}}, value_t{symbol{kForGenerator}}}),
             std::move(scope)); // last: it may move `frame`
}

// ---------------------------------------------------------------------------
// step: set
// ---------------------------------------------------------------------------

void stackless_evaluator::step_set_value(evaluator_state &state, eval_frame &frame) {
  // The value is bound (a copy) and passed on (moved): its own copy goes with the frame.
  frame.env->set(frame.extra_strs[0], frame.results.back(), ctx());
  hand_up(ctx(), state, std::move(frame.results.back()));
}

void stackless_evaluator::step_set_outer_value(evaluator_state &state, eval_frame &frame) {
  // The value is assigned (a copy) and passed on (moved), as set's is.
  detail::assign_outer(*frame.env, frame.extra_strs[0], frame.results.back(), &ctx());
  hand_up(ctx(), state, std::move(frame.results.back()));
}

// ---------------------------------------------------------------------------
// step: let
// ---------------------------------------------------------------------------

void stackless_evaluator::step_let_bindings(evaluator_state &state, eval_frame &frame) {
  auto &bindings_val = frame.extra_vals[0];
  auto &bindings = *std::get<list_ptr>(bindings_val.v);
  auto &local = frame.extra_env;

  // Store binding result. The binding was checked before its value ran; it is checked again
  // because an eval'd let's bindings are a list the program can change while a value runs.
  if (static_cast<size_t>(frame.index) >= bindings.size())
    throw dsl_error("TypeError", "let: each binding must be (name value)");
  const auto &bp = checked_let_binding(bindings[frame.index]);
  local->set(std::get<symbol>(bp[0].v).name, frame.results.back(), ctx());
  frame.index++;

  if (static_cast<size_t>(frame.index) < bindings.size()) {
    push_frame(state, checked_let_binding(bindings[frame.index])[1], local);
  } else {
    // All bindings done, evaluate body
    frame.phase = eval_phase::let_body;
    frame.index = 1; // body starts at extra_vals[1]
    frame.results.clear();
    if (frame.extra_vals.size() > 1) {
      push_frame(state, frame.extra_vals[1], local);
    } else {
      pop_frame(state, nil_value());
    }
  }
}

void stackless_evaluator::step_let_body(evaluator_state &state, eval_frame &frame) {
  frame.index++;
  if (static_cast<size_t>(frame.index) < frame.extra_vals.size()) {
    push_frame(state, frame.extra_vals[frame.index], frame.extra_env);
  } else {
    hand_up(ctx(), state, std::move(frame.results.back()));
  }
}

// ---------------------------------------------------------------------------
// step: return
// ---------------------------------------------------------------------------

void stackless_evaluator::step_return_value(evaluator_state &state, eval_frame &frame) {
  // Unwind to the function's caller; a DSL function a deep-data job called returns to the job.
  unwind_jump(state, true, frame.results.back());
}

// ---------------------------------------------------------------------------
// step: yield (generator support)
// ---------------------------------------------------------------------------

void stackless_evaluator::step_yield_value(evaluator_state &state, eval_frame &frame) {
  auto val = frame.results.back();
  state.result = val; // Store value where generator_next can find it
  pop_frame(state, val);
  state.yielded = true; // Signal generator_next to stop stepping
}

// ---------------------------------------------------------------------------
// step: break (loop exit)
// ---------------------------------------------------------------------------

void stackless_evaluator::step_break_unwind(evaluator_state &state, eval_frame &frame) {
  // Unwind out of the innermost loop, but not out of a DSL function a deep-data job called:
  // there the value is the function's.
  unwind_jump(state, false, frame.results.back());
}

// ---------------------------------------------------------------------------
// step: try / raise
// ---------------------------------------------------------------------------

void stackless_evaluator::step_try_done(evaluator_state &state, eval_frame &frame) {
  // The body or a handler finished: its value is the try's, once the finally has run.
  if (coverage_shard *cov = coverage()) [[unlikely]] // arm 0: the body ended normally
    if (frame.phase == eval_phase::try_body)
      count_arm(*cov, frame, 0);
  value_t value = std::move(frame.results.back());
  if (has_finally(frame))
    start_finally(state, frame, "value", std::move(value));
  else
    pop_frame(state, std::move(value));
}

void stackless_evaluator::step_try_finally(evaluator_state &state, eval_frame &frame) {
  // The cleanup finished (its value is dropped): leave the way the try was leaving.
  const std::string way = frame.extra_strs[0];
  value_t payload = std::move(frame.extra_vals[try_payload_slot]);
  if (way == "raise")
    unwind_exception(state, std::move(payload), coverage()); // from this try, past its catches
  else if (way == "return" || way == "break")
    unwind_jump(state, way == "return", std::move(payload));
  else
    pop_frame(state, std::move(payload));
}

void stackless_evaluator::step_raise_value(evaluator_state & /*state*/, eval_frame &frame) {
  const value_t &exc = frame.results.back();
  if (!is_exception(exc))
    throw dsl_error("TypeError", "raise: expected an exception, got " + exc.type_name());
  throw dsl_exception(exc);
}

// ---------------------------------------------------------------------------
// step: eval
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// with-lock (docs/STATE_EXEC_LOCKS.md 4.1, 8.5; protocol 5.1-5.4)
// ---------------------------------------------------------------------------

namespace {

[[noreturn]] void lock_refused(const std::string &reason, const std::string &message) {
  throw dsl_error("LockError", message, "dsl", {{"reason", value_t(reason)}});
}

[[noreturn]] void lock_option_error(const std::string &what) {
  throw dsl_error("ValueError", "with-lock: " + what);
}

// Where a lock form's parts are among its arguments (0 for an option not given).
struct lock_form_parts {
  std::size_t timeout = 0, else_form = 0, as = 0;
  std::size_t body = 1; // the first body form
  int64_t flags = 0;
};

// Read the options left to right, before anything is evaluated or the manager sees anything
// (design 4.1; I13): an unknown option, an option given twice (the mode is one option), :else
// without :if-available, an option missing its form, and :as without a symbol are ValueErrors.
lock_form_parts parse_lock_form(std::span<const value_t> args) {
  if (args.empty())
    lock_option_error("expected a key");
  lock_form_parts f;
  bool mode = false, if_available = false;
  std::size_t i = 1;
  while (i < args.size()) {
    const auto *sym = std::get_if<symbol>(&args[i].v);
    if (!sym || sym->name.size() < 2 || sym->name[0] != ':')
      break;
    const std::string &o = sym->name;
    const auto form_after = [&]() {
      if (i + 1 >= args.size())
        lock_option_error(o + " needs a form after it");
      return i + 1;
    };
    const auto once = [&](bool seen) {
      if (seen)
        lock_option_error(o + " given twice");
    };
    if (o == ":exclusive" || o == ":shared") {
      if (mode)
        lock_option_error("the mode given twice");
      mode = true;
      if (o == ":shared")
        f.flags |= lock_shared;
      i += 1;
    } else if (o == ":timeout") {
      once(f.timeout != 0);
      f.timeout = form_after();
      f.flags |= lock_timeout_given;
      i += 2;
    } else if (o == ":if-available") {
      once(if_available);
      if_available = true;
      f.flags |= lock_if_available;
      i += 1;
    } else if (o == ":else") {
      once(f.else_form != 0);
      f.else_form = form_after();
      i += 2;
    } else if (o == ":as") {
      once(f.as != 0);
      f.as = form_after();
      if (!std::holds_alternative<symbol>(args[f.as].v))
        lock_option_error(":as needs a symbol");
      f.flags |= lock_as;
      i += 2;
    } else {
      lock_option_error("unknown option " + o);
    }
  }
  if (f.else_form && !if_available)
    lock_option_error(":else needs :if-available");
  f.body = i;
  return f;
}

// KEY's or :timeout's value without a step of its own: a literal is itself, a symbol its
// binding. Null when the form needs evaluating (a call).
const value_t *lock_operand(const value_t &form, const environment &env) {
  if (std::holds_alternative<list_ptr>(form.v))
    return nullptr;
  if (const auto *s = std::get_if<symbol>(&form.v)) {
    const value_t *v = env.lookup(s->name);
    if (!v)
      throw dsl_error("NameError", "undefined symbol: " + s->name);
    return v;
  }
  return &form;
}

// :timeout's value: nil is none, an infinite one none either; negative or NaN is a ValueError
// (as await's, gap G-36).
std::optional<double> lock_timeout_of(const value_t &v) {
  if (v.is_nil())
    return std::nullopt;
  double s;
  if (const auto *i = std::get_if<int64_t>(&v.v))
    s = static_cast<double>(*i);
  else if (const auto *d = std::get_if<double>(&v.v))
    s = *d;
  else
    throw dsl_error("ValueError", "with-lock: :timeout must be a number, got " + v.type_name());
  if (std::isnan(s) || s < 0)
    throw dsl_error("ValueError", "with-lock: :timeout must be non-negative");
  if (std::isinf(s))
    return std::nullopt;
  return s;
}

const char *lock_mode_name(lock_mode m) {
  return m == lock_mode::exclusive ? "exclusive" : "shared";
}

// shown(keys) of a request (protocol 5.10): a string for one key, a list for several.
value_t shown_request(const detail::home_request &req, std::string_view root) {
  if (req.keys.size() == 1)
    return value_t(detail::lock_home::show(req.keys[0].text(), root));
  std::vector<value_t> out;
  for (const auto &k : req.keys)
    out.emplace_back(detail::lock_home::show(k.text(), root));
  return make_list(std::move(out));
}

// The :as value's generation and abandoned fields, set in place (no allocation after a grant).
void fill_as(value_t &as, std::uint64_t gen, bool abandoned) {
  if (const auto *d = std::get_if<dict_ptr>(&as.v); d && *d)
    for (auto &[k, v] : **d) {
      if (k == "generation")
        v = value_t(static_cast<int64_t>(gen));
      else if (k == "abandoned")
        v = value_t(abandoned);
    }
}

process &stepping_process(const detail::lock_ops &ops) {
  return *ops.ctx->sched->current_process();
}

// The lock form a lock frame acts through: its ops slot, or, for a frame decoded from a snapshot
// (the codec writes the slot as nil), what with-lock is bound to in the frame's environment, the
// restoring context's, which the slot then keeps. A natives scope with no lock intrinsics, or a
// program's own with-lock, leaves none (gap G-44).
value_t frame_lock_ops(eval_frame &frame) {
  value_t &slot = frame.extra_vals[lock_slot(detail::lock_frame_slot::ops)];
  if (!detail::lock_ops_of(slot)) {
    const value_t *bound = frame.env ? frame.env->lookup("with-lock") : nullptr;
    if (!bound || !detail::lock_ops_of(*bound))
      lock_refused("restore", "with-lock: the restored lock form has no with-lock in its "
                              "environment");
    slot = *bound;
  }
  return slot;
}

} // namespace

void stackless_evaluator::begin_lock_form(evaluator_state &state, std::size_t fi,
                                          const value_t &ops_value, const detail::lock_ops &ops) {
  if (state.in_generator)
    lock_refused("generator", "with-lock: not inside a generator");
  if (!ops.ctx || !ops.ctx->sched || ops.ctx->sched->current_pid() < 0 ||
      !ops.ctx->sched->current_process())
    lock_refused("no process", "with-lock: no process is stepping");
  eval_frame &frame = state.stack[fi];
  const auto &elems = *std::get<list_ptr>(frame.expr.v);
  const std::span<const value_t> args(elems.data() + 1, elems.size() - 1);
  const lock_form_parts f = parse_lock_form(args);

  // The frame's layout (design 8.5), made before anything runs: the body forms are copies, so the
  // frame evaluates the form as it was. A one-form body fits a recycled vector (8 values).
  const std::size_t nbody = args.size() - f.body;
  make_room(ctx(), frame.extra_vals, kLockFixed + nbody);
  frame.extra_vals.push_back(ops_value);                                   // ops
  frame.extra_vals.push_back(nil_value());                                 // keys
  frame.extra_vals.push_back(f.else_form ? args[f.else_form] : nil_value()); // else_form
  frame.extra_vals.push_back(nil_value());                                   // wait_or_outcome
  frame.extra_vals.push_back(value_t(f.flags));                            // flags
  frame.extra_vals.push_back(f.as ? args[f.as] : nil_value());             // as_name
  frame.extra_vals.push_back(nil_value());                                 // hold
  for (std::size_t i = f.body; i < args.size(); ++i)
    frame.extra_vals.push_back(args[i]);

  // Left to right: a :timeout symbol is looked up only once KEY has its value (a call KEY may
  // bind it).
  const value_t *key = lock_operand(args[0], *frame.env);
  const value_t no_timeout;
  const value_t *timeout = !key        ? nullptr
                           : f.timeout ? lock_operand(args[f.timeout], *frame.env)
                                       : &no_timeout;
  if (key && timeout) {
    // The frame's ops slot holds `ops_value` now, so `ops` (its payload) lives as long as the
    // frame does.
    lock_acquire(state, fi, *key, lock_timeout_of(*timeout), &ops);
    return;
  }
  // KEY or :timeout is a call: evaluated first, in lock_enter steps (index 0: KEY, 1: :timeout).
  frame.phase = eval_phase::lock_enter;
  frame.extra_lists.assign(1, {args[0], f.timeout ? args[f.timeout] : nil_value()});
  make_room(ctx(), frame.results, 2);
  if (!key) {
    frame.index = 0;
    push_frame(state, frame.extra_lists[0][0], frame.env);
  } else {
    frame.results.push_back(*key);
    frame.index = 1;
    push_frame(state, frame.extra_lists[0][1], frame.env);
  }
}

void stackless_evaluator::lock_acquire(evaluator_state &state, std::size_t fi, const value_t &key,
                                       std::optional<double> timeout,
                                       const detail::lock_ops *lock) {
  eval_frame &frame = state.stack[fi];
  // The frame's lock form, read from its ops slot unless the caller has it (begin_lock_form, which
  // just filled the slot); a restored frame at index 0 or 1 reads it here too. Either way the
  // slot keeps the object, and so `ops`, alive while the frame lives.
  const detail::lock_ops &ops = lock ? *lock : *detail::lock_ops_of(frame_lock_ops(frame));
  intrinsics_context &ctx = *ops.ctx;
  process &p = stepping_process(ops);
  detail::lock_home &home = *ctx.sched->locks();
  const int64_t flags =
      std::get<int64_t>(frame.extra_vals[lock_slot(detail::lock_frame_slot::flags)].v);
  const lock_mode mode = (flags & lock_shared) ? lock_mode::shared : lock_mode::exclusive;

  home.begin_request();
  detail::home_request req;
  detail::build_request(req, home, ctx, key, mode);

  // :as: its scope and its value are made before the grant, which then only fills them in
  // (nothing after a grant may throw, protocol 5.1).
  value_t *as_value = nullptr;
  if (flags & lock_as) {
    const std::string &name =
        std::get<symbol>(frame.extra_vals[lock_slot(detail::lock_frame_slot::as_name)].v).name;
    environment_ptr scope = environment::extend(frame.env);
    scope->set(name, make_dict({{"key", shown_request(req, ctx.root_path)},
                                {"mode", value_t(std::string(lock_mode_name(mode)))},
                                {"generation", value_t(int64_t(0))},
                                {"abandoned", value_t(false)}}));
    as_value = scope->lookup(name);
    frame.extra_env = std::move(scope);
  }

  const detail::enter_result r = home.try_enter(p, req, ctx.root_path);
  if (r.what != detail::enter_result::kind::busy) {
    if (coverage_shard *cov = coverage()) [[unlikely]] // with-lock's arm 0: acquired
      count_arm(*cov, frame, 0);
    frame.phase = eval_phase::lock_body;
    frame.extra_vals[lock_slot(detail::lock_frame_slot::hold)] =
        value_t(static_cast<int64_t>(r.hold));
    if (as_value)
      fill_as(*as_value, r.gen, r.abandoned);
    // Test builds: an error injected after a fast grant (LX-8) comes once the frame records the
    // grant, so the failed step's unwind (fail_step) gives it back.
    if (r.what == detail::enter_result::kind::granted)
      if (const detail::lock_test_hooks *hooks = home.manager().test_hooks();
          hooks && hooks->after_grant)
        hooks->after_grant(p.pid);
    lock_body_begins(state, fi);
    return;
  }
  if (flags & lock_if_available) {
    // Busy, :if-available: :else is the body, holding nothing; :as is nil in it.
    if (coverage_shard *cov = coverage()) [[unlikely]] // arm 1: refused
      count_arm(*cov, frame, 1);
    if (as_value)
      *as_value = nil_value();
    value_t else_form = frame.extra_vals[lock_slot(detail::lock_frame_slot::else_form)];
    frame.extra_vals.resize(kLockFixed);
    frame.extra_vals.push_back(std::move(else_form));
    frame.phase = eval_phase::lock_body;
    lock_body_begins(state, fi);
    return;
  }
  const std::optional<double> wait_for =
      (flags & lock_timeout_given) ? timeout : ctx.lock_default_timeout;
  if (!ctx.lock_wait_allowed || (wait_for && *wait_for <= 0)) {
    if (coverage_shard *cov = coverage()) [[unlikely]] // arm 2: timed out (no wait allowed)
      count_arm(*cov, frame, 2);
    throw dsl_error("TimeoutError", "with-lock: not granted at once", "dsl",
                    {{"key", shown_request(req, ctx.root_path)},
                     {"mode", value_t(std::string(lock_mode_name(mode)))}});
  }

  // Busy, and it may wait (protocol 5.2): the frame waits in lock_enter on a %lock-wait child,
  // which keeps KEYS as written (a restore resolves them in the restoring chroot), MODE and the
  // TIMEOUT. The child is applied by index once pushed (the push may move `frame`), with the
  // lock-enter token armed, through the frame's own lock form rather than the environment.
  frame.phase = eval_phase::lock_enter;
  frame.index = 2;
  frame.extra_vals[lock_slot(detail::lock_frame_slot::keys)] = key;
  const value_t mode_value(std::string(lock_mode_name(mode)));
  const value_t timeout_value = wait_for ? value_t(*wait_for) : nil_value();
  {
    value_t call = make_list({value_t(symbol{"%lock-wait"}), key, mode_value, timeout_value});
    environment_ptr env = frame.env;
    push_new_frame(state.stack, std::move(call), std::move(env));
  }
  eval_frame &wait = state.stack.back();
  wait.phase = eval_phase::apply;
  wait.results.assign({state.stack[fi].extra_vals[lock_slot(detail::lock_frame_slot::keys)],
                       mode_value, timeout_value});
  const detail::lock_enter_token token{&state, fi, p.pid};
  const native_fn wait_native = [&ops, &token](call_args a) {
    return detail::lock_wait_call(ops, a, &token);
  };
  apply_native(state, state.stack.back(), wait_native, state.stack.back().results, "with-lock");
}

void stackless_evaluator::lock_body_begins(evaluator_state &state, std::size_t fi) {
  eval_frame &frame = state.stack[fi];
  frame.results.clear();
  frame.index = 0;
  if (frame.extra_vals.size() == kLockFixed) {
    // No body: acquire and release in the same step, value nil (as (begin)).
    release_lock_frame(frame);
    hand_up(ctx(), state, nil_value());
    return;
  }
  // Room for every body form's value, as begin makes, so an uncontended section allocates nothing.
  make_room(ctx(), frame.results, frame.extra_vals.size() - kLockFixed);
  environment_ptr env = frame.extra_env ? frame.extra_env : frame.env;
  push_frame(state, frame.extra_vals[kLockFixed], std::move(env));
}

void stackless_evaluator::step_lock_enter(evaluator_state &state, eval_frame &frame) {
  const std::size_t fi = state.stack.size() - 1;
  if (frame.index == 0 || frame.index == 1) {
    // KEY (index 0) or :timeout (index 1) has its value.
    if (frame.index == 0) {
      const value_t &tform = frame.extra_lists[0][1];
      const value_t *t = tform.is_nil() ? &tform : lock_operand(tform, *frame.env);
      if (!t) {
        frame.index = 1;
        push_frame(state, frame.extra_lists[0][1], frame.env);
        return;
      }
      const std::optional<double> timeout = lock_timeout_of(*t);
      value_t key = std::move(frame.results[0]);
      frame.results.clear();
      frame.extra_lists.clear();
      lock_acquire(state, fi, key, timeout);
      return;
    }
    const std::optional<double> timeout = lock_timeout_of(frame.results.back());
    value_t key = std::move(frame.results[0]);
    frame.results.clear();
    frame.extra_lists.clear();
    lock_acquire(state, fi, key, timeout);
    return;
  }

  // Index 2: the wait child returned (protocol 5.3); its outcome is in the frame.
  const std::optional<detail::frame_outcome> o =
      detail::outcome_of(frame.extra_vals[lock_slot(detail::lock_frame_slot::wait_or_outcome)]);
  if (!o)
    lock_refused("woken without a grant", "with-lock: woken without a grant");
  const value_t ops_value = frame_lock_ops(frame); // restored with a failed outcome too
  const detail::lock_ops &ops = *detail::lock_ops_of(ops_value);
  process &p = stepping_process(ops);
  if (const detail::lock_test_hooks *hooks = ops.ctx->sched->locks()->manager().test_hooks();
      hooks && hooks->in_step_lock_enter)
    hooks->in_step_lock_enter(p.pid, ctx());
  if (coverage_shard *cov = coverage()) [[unlikely]] // arms 0: acquired; 2: timed out
    count_lock_wait(*cov, frame, *o);
  if (!o->hold)
    throw dsl_exception(o->error); // TimeoutError or DeadlockError, raised at the form

  // :as from the mirror's hold, made before the body begins; then the body begins.
  const int64_t flags =
      std::get<int64_t>(frame.extra_vals[lock_slot(detail::lock_frame_slot::flags)].v);
  if ((flags & lock_as) && frame.extra_env && p.locks) {
    const std::string &name =
        std::get<symbol>(frame.extra_vals[lock_slot(detail::lock_frame_slot::as_name)].v).name;
    for (const detail::mhold &h : p.locks->holds)
      if (h.id == *o->hold)
        if (value_t *as_value = frame.extra_env->lookup(name))
          fill_as(*as_value, h.gen, h.abandoned);
  }
  ops.ctx->sched->locks()->start_body(p, *o->hold);
  frame.phase = eval_phase::lock_body;
  frame.extra_vals[lock_slot(detail::lock_frame_slot::hold)] =
      value_t(static_cast<int64_t>(*o->hold));
  frame.extra_vals[lock_slot(detail::lock_frame_slot::wait_or_outcome)] = nil_value();
  lock_body_begins(state, fi);
}

void stackless_evaluator::resume_lock_wait(evaluator_state &state) {
  const std::size_t fi = state.stack.size() - 2;
  const value_t ops_value = frame_lock_ops(state.stack[fi]);
  const detail::lock_ops &ops = *detail::lock_ops_of(ops_value);
  if (!ops.ctx || !ops.ctx->sched || ops.ctx->sched->current_pid() < 0 ||
      !ops.ctx->sched->current_process())
    lock_refused("no process", "with-lock: no process is stepping");
  {
    // The restoring context's rules (protocol 5.1): where it allows no wait, or no time is left,
    // the request is tried once, as a first request is: the wait child goes, and the lock form
    // enters again with the remaining TIMEOUT as its own.
    const std::vector<value_t> &args = state.stack.back().extra_lists[0]; // KEYS, MODE, TIMEOUT
    std::optional<double> left; // as lock_wait_call reads it: nil (no deadline) or the seconds
    if (args.size() == 3) {
      if (const auto *i = std::get_if<int64_t>(&args[2].v))
        left = static_cast<double>(*i);
      else if (const auto *d = std::get_if<double>(&args[2].v))
        left = *d;
    }
    if (args.size() == 3 && (!ops.ctx->lock_wait_allowed || (left && *left <= 0))) {
      value_t keys = args[0];
      state.stack.pop_back();
      eval_frame &enter = state.stack[fi];
      value_t &flags = enter.extra_vals[lock_slot(detail::lock_frame_slot::flags)];
      flags = value_t(std::get<int64_t>(flags.v) | lock_timeout_given);
      lock_acquire(state, fi, keys, left);
      return;
    }
  }
  eval_frame &wait = state.stack.back();
  wait.phase = eval_phase::apply;
  wait.index = 0;
  wait.results = std::move(wait.extra_lists[0]);
  wait.extra_lists.clear();
  wait.extra_vals.clear();
  wait.extra_strs.clear();
  const detail::lock_enter_token token{&state, fi, ops.ctx->sched->current_pid()};
  const native_fn wait_native = [&ops, &token](call_args a) {
    return detail::lock_wait_call(ops, a, &token);
  };
  apply_native(state, state.stack.back(), wait_native, state.stack.back().results, "with-lock");
}

void stackless_evaluator::step_lock_body(evaluator_state &state, eval_frame &frame) {
  frame.index++;
  if (kLockFixed + static_cast<std::size_t>(frame.index) < frame.extra_vals.size()) {
    environment_ptr env = frame.extra_env ? frame.extra_env : frame.env;
    push_frame(state, frame.extra_vals[kLockFixed + frame.index], std::move(env));
    return;
  }
  value_t v = std::move(frame.results.back());
  release_lock_frame(frame);
  hand_up(ctx(), state, std::move(v));
}

void stackless_evaluator::step_await_call(evaluator_state &state, eval_frame &frame) {
  const std::string function = frame.extra_strs[await_function];
  const std::shared_ptr<detail::awaitable> awaited = detail::awaitable_of(frame.extra_vals[0]);
  const std::vector<std::pair<std::string, value_t>> fields = {{"function", value_t(function)}};
  const bool on_channel = frame.extra_vals[0].is_nil();
  if (frame.index == 2) {
    // A parked sender's wait (IO-1) is timed only by its process's time limit: the cap's own end.
    if (on_channel && function == "msg-send")
      throw wait_time_limit_exceeded("msg-send: the time limit ran out while it waited for room");
    throw dsl_error("TimeoutError", function + ": no result within the time it was given", "async",
                    fields);
  }
  if (frame.index == 0 && !on_channel && !(awaited && awaited->finished()))
    // Stepped while it waits: a process restored from a snapshot, whose call is gone.
    throw dsl_error("RuntimeError",
                    function + ": the call can't resume (the process was restored from a snapshot "
                               "while it waited)",
                    "async", fields);
  // Stepped while it waits on a channel (restored from a snapshot): apply the call again, and it
  // waits again.
  const bool again = frame.index == 0 && on_channel;
  // A lock wait restored from a snapshot (design 5.8, 8.5): its wait child is applied again, in
  // this step, through the lock form below it (never the environment's %lock-wait: pycvc re-wraps
  // natives, gap G-41), with the lock-enter token armed. It queues afresh, at the tail.
  if (again && frame.extra_strs[await_retry] != "retry" && state.stack.size() >= 2) {
    const auto *head = std::get_if<list_ptr>(&frame.expr.v);
    const symbol *sym =
        head && *head && !(*head)->empty() ? std::get_if<symbol>(&(**head)[0].v) : nullptr;
    eval_frame &below = state.stack[state.stack.size() - 2];
    if (sym && sym->name == "%lock-wait" && below.phase == eval_phase::lock_enter &&
        below.extra_vals.size() >= kLockFixed) {
      resume_lock_wait(state);
      return;
    }
  }
  if (again || frame.extra_strs[await_retry] == "retry") {
    if (frame.index == 1 && frame.extra_strs.size() > await_item &&
        !frame.extra_strs[await_item].empty()) {
      // What was delivered takes its item's place in the call's list, as itself.
      std::vector<value_t> &args = frame.extra_lists[0];
      const std::size_t item = std::stoul(frame.extra_strs[await_item]);
      const list_ptr *lp = args.empty() ? nullptr : std::get_if<list_ptr>(&args[0].v);
      if (!lp || !*lp || item >= (*lp)->size())
        throw std::logic_error(function + ": the retried call's list has no item " +
                               frame.extra_strs[await_item]);
      std::vector<value_t> items = **lp;
      items[item] = detail::awaited_value(std::move(frame.results[0]));
      args[0] = make_list(std::move(items));
    }
    // Apply the call again, with the same arguments.
    frame.phase = eval_phase::apply;
    frame.index = 0;
    frame.results = std::move(frame.extra_lists[0]);
    frame.extra_lists.clear();
    frame.extra_vals.clear();
    frame.extra_strs.clear();
    return;
  }
  value_t value = awaited ? awaited->outcome() : std::move(frame.results[0]);
  if (frame.extra_strs.size() > await_project && !frame.extra_strs[await_project].empty())
    if (const auto *d = std::get_if<dict_ptr>(&value.v)) {
      // IO-2 (await_request::project): the field of what was delivered, nil when it has none.
      value_t field;
      if (*d)
        for (const auto &[k, v] : **d)
          if (k == frame.extra_strs[await_project]) {
            field = v;
            break;
          }
      value = std::move(field);
    }
  if (frame.extra_strs.size() > await_line && frame.extra_strs[await_line] == "line")
    detail::strip_line_end(value);
  pop_frame(state, std::move(value));
}

void stackless_evaluator::step_eval_inner(evaluator_state &state, eval_frame &frame) {
  value_t code = frame.results.back();
  environment_ptr env = frame.env;
  const bool body = frame.function_body; // an (eval ...) that is a function's body stays it
  state.stack.pop_back();
  push_frame(state, std::move(code), std::move(env));
  state.stack.back().function_body = body;
}

// ---------------------------------------------------------------------------
// step: super
// ---------------------------------------------------------------------------

void stackless_evaluator::step_super_args(evaluator_state &state, eval_frame &frame) {
  auto &remaining = frame.extra_vals;
  if (static_cast<size_t>(frame.index) < remaining.size()) {
    frame.index++;
    push_frame(state, remaining[frame.index - 1], frame.env);
  } else {
    // results[0] = self, rest are method args
    auto &self_val = frame.results[0];
    std::string method_name = frame.extra_strs[0];

    auto &obj_dict = *std::get<dict_ptr>(self_val.v);
    value_t *cls_val = nullptr;
    for (auto &[k, v] : obj_dict)
      if (k == "__class__") {
        cls_val = &v;
        break;
      }
    if (!cls_val)
      throw dsl_error("TypeError", "super: no __class__");
    auto &cls_dict = *std::get<dict_ptr>(cls_val->v);
    value_t *super_val = nullptr;
    for (auto &[k, v] : cls_dict)
      if (k == "__super__") {
        super_val = &v;
        break;
      }
    if (!super_val)
      throw dsl_error("TypeError", "super: no __super__");

    auto *search = &(*std::get<dict_ptr>(super_val->v));
    while (search) {
      for (auto &[k, v] : *search) {
        if (k == method_name) {
          if (auto *fn = std::get_if<native_fn>(&v.v)) {
            std::vector<value_t> call_args;
            call_args.push_back(self_val);
            for (size_t i = 1; i < frame.results.size(); ++i)
              call_args.push_back(frame.results[i]);
            const native_fn method = *fn; // it may change the class dict under `v`
            apply_native(state, frame, method, call_args, "super");
            return;
          }
          if (auto *cp = std::get_if<closure_ptr>(&v.v)) {
            std::vector<value_t> call_args;
            call_args.push_back(self_val);
            for (size_t i = 1; i < frame.results.size(); ++i)
              call_args.push_back(frame.results[i]);
            call_closure(state, frame, *cp, call_args);
            return;
          }
        }
      }
      value_t *sp = nullptr;
      for (auto &[k, v] : *search)
        if (k == "__super__") {
          sp = &v;
          break;
        }
      if (!sp)
        break;
      search = &(*std::get<dict_ptr>(sp->v));
    }
    throw dsl_error("KeyError", "super: method '" + method_name + "' not found");
  }
}

// ---------------------------------------------------------------------------
// closure call
// ---------------------------------------------------------------------------

void stackless_evaluator::call_closure(evaluator_state &state, eval_frame & /*frame*/,
                                       const closure_ptr &cls, const std::vector<value_t> &args) {
  // Everything the call needs is taken from `cls` and `args` before the frame goes: they may be
  // in it, or in a scope only it holds (a function passed as a parameter, called in tail
  // position: its binding is in the scope this frame evaluates in).
  environment_ptr local = bind_closure_args(ctx(), cls, args);
  value_t body = detail::body_expr_of(*cls);
  if (coverage_shard *cov = coverage()) [[unlikely]] // DSL coverage: a function was entered
    cov->call(*cls);

  // Replace current frame with body evaluation
  pop_top(ctx(), state.stack);
  push_body_frame(state.stack, std::move(body), std::move(local));
}

void stackless_evaluator::push_closure_body(evaluator_state &state, const closure_ptr &cls,
                                            environment_ptr local) {
  if (coverage_shard *cov = coverage()) [[unlikely]] // DSL coverage: a function was entered
    cov->call(*cls);
  push_body_frame(state.stack, detail::body_expr_of(*cls), std::move(local));
}

// ---------------------------------------------------------------------------
// defclass
// ---------------------------------------------------------------------------

void stackless_evaluator::handle_defclass(evaluator_state &state, eval_frame &frame,
                                          std::span<const value_t> args) {
  if (args.empty())
    throw dsl_error("TypeError", "defclass: expected at least a name");
  auto *name_sym = std::get_if<symbol>(&args[0].v);
  if (!name_sym)
    throw dsl_error("TypeError", "defclass: first arg must be symbol");
  const std::string &cls_name = name_sym->name;
  auto &env = frame.env;

  size_t methods_start = 1;
  dict_ptr super_cls_dict;

  // The parent's class dict, bound beside its name (defclass binds a class's, and the built-in
  // classes have theirs). A name no class has is a NameError, not a class with no parent.
  const auto parent_dict = [&env](const std::string &parent) -> dict_ptr {
    if (const value_t *cd = env->lookup(parent + ".__cls_dict__"))
      if (const auto *d = std::get_if<dict_ptr>(&cd->v))
        return *d;
    throw dsl_error("NameError", "defclass: no class named " + parent);
  };

  // Check for parent class
  if (args.size() > 1) {
    if (auto *parent_sym = std::get_if<symbol>(&args[1].v)) {
      super_cls_dict = parent_dict(parent_sym->name);
      methods_start = 2;
    } else if (auto *plp = std::get_if<list_ptr>(&args[1].v)) {
      auto &pl = **plp;
      if (pl.size() == 1) {
        if (auto *ps = std::get_if<symbol>(&pl[0].v)) {
          super_cls_dict = parent_dict(ps->name);
          methods_start = 2;
        }
      }
    }
  }

  auto cls_dict = std::make_shared<std::vector<std::pair<std::string, value_t>>>();
  cls_dict->emplace_back("__name__", value_t{cls_name});
  if (super_cls_dict)
    cls_dict->emplace_back("__super__", value_t{super_cls_dict});

  // Collect method names
  std::vector<std::string> method_names;
  for (size_t i = methods_start; i < args.size(); ++i) {
    auto *ml = std::get_if<list_ptr>(&args[i].v);
    if (ml && *ml && !(**ml).empty()) {
      if (auto *ms = std::get_if<symbol>(&(**ml)[0].v))
        method_names.push_back(ms->name);
    }
  }
  auto has_method = [&](const std::string &n) {
    for (auto &m : method_names)
      if (m == n)
        return true;
    return false;
  };

  // Default init and finalize: the superclass's, else init returns self and finalize nil. The
  // natives are named types (closure_natives.h) so the cycle collector sees what they hold.
  if (!has_method("init"))
    cls_dict->emplace_back(
        "init", value_t{native_fn{detail::class_inherited_method{super_cls_dict, "init"}}});
  if (!has_method("finalize"))
    cls_dict->emplace_back(
        "finalize", value_t{native_fn{detail::class_inherited_method{super_cls_dict, "finalize"}}});

  // Process methods
  for (size_t i = methods_start; i < args.size(); ++i) {
    auto *ml = std::get_if<list_ptr>(&args[i].v);
    if (!ml || !*ml || (**ml).empty())
      continue;
    auto &mlist = **ml;
    auto *msym = std::get_if<symbol>(&mlist[0].v);
    if (!msym)
      continue;

    // Build closure
    std::vector<symbol> params;
    bool variadic = false;
    if (auto *pl = std::get_if<list_ptr>(&mlist[1].v); pl && *pl) {
      for (auto &p : **pl) {
        auto *ps = std::get_if<symbol>(&p.v);
        if (!ps)
          throw dsl_error("TypeError", "defclass: param must be symbol");
        if (ps->name == "&rest") {
          variadic = true;
          continue;
        }
        params.push_back(*ps);
      }
    }
    auto mcls = std::make_shared<closure>();
    mcls->params = std::move(params);
    mcls->variadic = variadic;
    mcls->body = std::vector<value_t>(mlist.begin() + 2, mlist.end());
    mcls->body_expr = detail::shared_body_expr(ctx(), &mlist, mcls->body);
    if (coverage()) [[unlikely]] // DSL coverage: a body that starts with an atom
      keep_defining_form(*mcls, *ml);
    mcls->env_snapshot = env;
    track_captured_env(&ctx(), env); // the class is bound in env: a cycle candidate

    // A method is a closure taking self first: send and super call it like any function, its
    // body running as frames of the calling process (call_function), not on an evaluator of
    // its own.
    cls_dict->emplace_back(msym->name, value_t{std::move(mcls)});
  }

  // Constructor
  env->set(cls_name, value_t{native_fn{detail::class_constructor{cls_dict}}});
  env->set(cls_name + ".__cls_dict__", value_t{cls_dict});
  pop_frame(state, *env->lookup(cls_name));
}

namespace {
bool is_callable(const value_t &v) {
  const auto *cls = std::get_if<closure_ptr>(&v.v);
  return std::holds_alternative<native_fn>(v.v) || (cls && *cls);
}
} // namespace

value_t detail::class_constructor::operator()(call_args init_args) const {
  auto inst = std::make_shared<std::vector<std::pair<std::string, value_t>>>();
  inst->emplace_back("__class__", value_t{cls_dict});
  value_t inst_val{inst};
  for (auto &[k, v] : *cls_dict) {
    if (k == "init") {
      if (!is_callable(v))
        break;
      // An inherited init is followed up the chain here, and with no class defining one there
      // is nothing to run.
      const value_t *method = &v;
      if (const auto *fn = std::get_if<native_fn>(&v.v))
        if (const auto *inherited = fn->target<class_inherited_method>();
            inherited && inherited->name == "init")
          method = inherited->resolve();
      if (!method)
        break;
      std::vector<value_t> a;
      a.push_back(inst_val);
      a.insert(a.end(), init_args.begin(), init_args.end());
      const value_t init = *method; // init may change the class dict under `method`
      // Whatever init returns, the call's value is the instance, once init has run.
      return call_function(init_args.context(), init, a, "constructor",
                           [inst_val](value_t) { return inst_val; });
    }
  }
  return inst_val;
}

const value_t *detail::class_inherited_method::resolve() const {
  const class_inherited_method *at = this;
  for (int hop = 1;; ++hop) {
    if (!at->super_cls)
      return nullptr;
    const value_t *found = nullptr;
    for (auto &[k, v] : *at->super_cls)
      if (k == name) {
        found = &v;
        break;
      }
    if (!found || !is_callable(*found))
      return nullptr;
    const auto *fn = std::get_if<native_fn>(&found->v);
    const auto *next = fn ? fn->target<class_inherited_method>() : nullptr;
    if (!next || next->name != name || hop == kInheritedHops)
      return found;
    at = next;
  }
}

value_t detail::class_inherited_method::operator()(call_args args) const {
  if (const value_t *method = resolve()) {
    const value_t inherited = *method; // it may change the class dict under `method`
    return call_function(args.context(), inherited, args, name == "init" ? "init" : "finalize");
  }
  if (name == "init")
    return args.empty() ? nil_value() : args[0];
  return nil_value();
}

} // namespace cvc::state_exec

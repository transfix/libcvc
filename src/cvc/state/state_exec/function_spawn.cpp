// A spawn verb's child started from a function (function_spawn.h): the copy a child gets, made
// with the snapshot codec, and the call it runs.

#include "function_spawn.h"

#include "closure_natives.h"     // detail::class_constructor, class_inherited_method
#include "snapshot_intrinsics.h" // detail::scratch_node

#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/detail/lock_home.h> // lock_ops_of, kLockOpsType, kLockWaitType
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/generator.h> // detail::range_step
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/process_snapshot.h>
#include <cvc/state/state_exec/stackless_evaluator.h> // kAwaitableType
#include <cvc/state/state_exec/state_value_codec.h>
#include <span>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cvc::state_exec::detail {

namespace {

// The name a function's child's program gives the function for its call (decode_function_call).
constexpr const char *kSpawnedFunction = "spawned-function";

// Where a value the copy refuses is, for the message: the nearest binding's name, else what holds
// it ("the arguments", "the function's code").
struct place {
  const std::string *bound = nullptr;
  const char *in = nullptr;

  std::string text() const {
    if (bound)
      return "bound to '" + *bound + "'";
    return std::string("in ") + (in ? in : "the function's copy");
  }
};

// What a child's copy can't hold, found before anything is written: one walk of the values the
// codec would write (lists, dicts, closures' code and every scope they captured, class dicts), as
// the codec walks them. A native bound in a scope is skipped, as the codec skips it (the child's
// own verb takes its name), and so is a lock form there; a built-in class dict is the codec's to
// relink, never walked.
class copy_check {
public:
  copy_check(bool isolated, const char *who) : isolated_(isolated), who_(who) {}

  void run(const value_t &fn, const value_t *args) {
    push(fn, {nullptr, "the function"});
    if (args)
      push(*args, {nullptr, "the arguments"});
    while (!stack_.empty()) {
      const auto [v, at] = stack_.back();
      stack_.pop_back();
      visit(*v, at);
    }
  }

private:
  void push(const value_t &v, place at) { stack_.emplace_back(&v, at); }

  void visit(const value_t &v, const place &at) {
    if (const auto *l = std::get_if<list_ptr>(&v.v)) {
      if (*l && seen_.insert(l->get()).second)
        for (const value_t &e : **l)
          push(e, at);
      return;
    }
    if (const auto *d = std::get_if<dict_ptr>(&v.v)) {
      dict(*d, at);
      return;
    }
    if (const auto *c = std::get_if<closure_ptr>(&v.v)) {
      if (!*c || !seen_.insert(c->get()).second)
        return;
      for (const value_t &e : (*c)->body)
        push(e, at);
      for (const environment *e = (*c)->env_snapshot.get(); e && seen_.insert(e).second;
           e = e->outer.get())
        scope(*e);
      return;
    }
    if (const auto *fn = std::get_if<native_fn>(&v.v)) {
      // A user class's natives hold only class dicts, which the codec writes (MC.5).
      if (const auto *ctor = fn->target<class_constructor>()) {
        dict(ctor->cls_dict, at);
        return;
      }
      if (const auto *inherited = fn->target<class_inherited_method>()) {
        dict(inherited->super_cls, at);
        return;
      }
      if (isolated_)
        refuse("authority", "a native function", at,
               "an isolated child has its own verbs, never its parent's");
      return; // a plain spawn's copy holds nil there, as a restored process's does
    }
    if (const auto *obj = std::get_if<data_object_ptr>(&v.v)) {
      if (!*obj)
        return;
      const std::string &type = (*obj)->type_name;
      if (type == kAwaitableType) {
        if (isolated_)
          refuse("authority", "a future", at, "it is its parent's call");
        return; // a plain spawn's copy can't await it, as a restored process can't
      }
      if (type == kLockOpsType || type == kLockWaitType) {
        if (isolated_)
          refuse("authority", "a lock form", at, "its locks are its parent's");
        return;
      }
      refuse("unwritable", "a host object (" + type + ")", at, "no snapshot can hold one");
    }
    if (const auto *gen = std::get_if<generator_ptr>(&v.v); gen && *gen) {
      if (!(*gen)->native_step.target<range_step>())
        refuse("unwritable", "a generator", at,
               "only a range can be copied; a generator holds a running evaluator");
    }
  }

  void dict(const dict_ptr &d, const place &at) {
    if (!d || is_builtin_class_dict(d.get()) || !seen_.insert(d.get()).second)
      return;
    for (const auto &entry : *d)
      push(entry.second, at);
  }

  void scope(const environment &env) {
    for (const auto &[name, val] : env.bindings) {
      if (lock_ops_of(val))
        continue;
      if (const auto *fn = std::get_if<native_fn>(&val.v);
          fn && !fn->target<class_constructor>() && !fn->target<class_inherited_method>())
        continue; // never copied: the child's own verb of that name, or nothing
      push(val, {&name, nullptr});
    }
  }

  [[noreturn]] void refuse(const char *reason, const std::string &what, const place &at,
                           const char *why) const {
    throw dsl_error("RuntimeError",
                    std::string(who_) + ": the child's copy of the function can't hold " + what +
                        " (" + at.text() + "): " + why + "; nothing was spawned",
                    "dsl", {{"reason", value_t(std::string(reason))}});
  }

  bool isolated_;
  const char *who_;
  std::vector<std::pair<const value_t *, place>> stack_;
  std::unordered_set<const void *> seen_;
};

} // namespace

bool is_function_source(const value_t &source) {
  const auto *c = std::get_if<closure_ptr>(&source.v);
  return c && *c;
}

std::string encode_function_call(cvc::app &app, const value_t &fn, const value_t *args,
                                 bool isolated, std::optional<std::size_t> limit, const char *who) {
  copy_check(isolated, who).run(fn, args);
  // One walk: what the function's scopes and its arguments share stays shared in the copy.
  const value_t call = make_list({fn, args ? *args : make_list()});
  std::string bytes;
  try {
    scratch_node scratch(app);
    encode_value(*scratch, call);
    bytes = encode_state_entries(*scratch);
  } catch (const dsl_error &) {
    throw;
  } catch (const std::exception &e) {
    throw dsl_error("RuntimeError",
                    std::string(who) + ": the function can't be copied for the child: " + e.what() +
                        "; nothing was spawned",
                    "dsl", {{"reason", value_t(std::string("unwritable"))}});
  }
  if (limit && bytes.size() > *limit)
    throw dsl_error("RuntimeError",
                    std::string(who) + ": the function's copy for the child is " +
                        std::to_string(bytes.size()) +
                        " bytes, more than the caller may allocate at once (" +
                        std::to_string(*limit) + ", limits.max_alloc_bytes); nothing was spawned",
                    "dsl", {{"reason", value_t(std::string("too big"))}});
  return bytes;
}

value_t decode_function_call(cvc::app &app, const std::string &bytes,
                             const environment_ptr &natives, exec_context *ctx) {
  scratch_node scratch(app);
  decode_state_entries(bytes, *scratch, "a function spawn's copy");
  std::vector<decoded_scope> scopes;
  const value_t call = decode_value(*scratch, ctx, &scopes);
  // The copied scopes' natives are the child's, as a restored process's are its restorer's.
  if (natives)
    rebind_natives(std::span<const process_ptr>(), std::span<const environment_ptr>(&natives, 1),
                   scopes);
  const auto *parts = std::get_if<list_ptr>(&call.v);
  if (!parts || !*parts || (*parts)->size() != 2 || !is_function_source((**parts)[0]))
    throw std::runtime_error("a function spawn's copy holds no function");
  const auto *args = std::get_if<list_ptr>(&(**parts)[1].v);
  if (!args || !*args)
    throw std::runtime_error("a function spawn's copy holds no argument list");
  // (let ((spawned-function f)) (spawned-function 'a1 'a2 ...)): a form's head is a symbol, and a
  // closure is its own value, so the let names it for the call. Each argument is quoted, so the
  // call takes it as it is. The call runs on the evaluator's own frames (apply would run it as a
  // native's data work, which a snapshot refuses), and the name is the let's alone: the function's
  // body sees only the scopes it captured.
  const value_t name(symbol{kSpawnedFunction});
  std::vector<value_t> call_form;
  call_form.reserve((*args)->size() + 1);
  call_form.push_back(name);
  for (const value_t &a : **args)
    call_form.push_back(make_list({value_t(symbol{"quote"}), a}));
  return make_list({value_t(symbol{"let"}), make_list({make_list({name, (**parts)[0]})}),
                    make_list(std::move(call_form))});
}

} // namespace cvc::state_exec::detail

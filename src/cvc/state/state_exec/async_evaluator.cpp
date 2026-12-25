/*
  Copyright 2026 The University of Texas at Austin

  async_evaluator — C++20 coroutine-based recursive evaluator.

  Mirrors the synchronous evaluator word-for-word, but every recursive
  call uses co_await to enable cooperative yielding.  The (await expr)
  special form suspends the coroutine after evaluating expr.
*/

#include "closure_natives.h" // the natives defclass makes

#include <cvc/state/state_exec/async_evaluator.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/heap.h> // track_captured_env
#include <cvc/state/state_exec/parser.h>
#include <thread>

namespace cvc::state_exec {

// ---------------------------------------------------------------------------
// construction
// ---------------------------------------------------------------------------

async_evaluator::async_evaluator(environment_ptr global_env) : global_env_(std::move(global_env)) {}

exec_context &async_evaluator::context() {
  if (!ctx_.registry) {
    own_registry_ = make_cycle_registry();
    ctx_.registry = own_registry_.get();
  }
  return ctx_;
}

// ---------------------------------------------------------------------------
// public API — coroutines
// ---------------------------------------------------------------------------

task<value_t> async_evaluator::evaluate(value_t expr, environment_ptr env) {
  context(); // its registry, which what its programs capture is tracked in
  auto run_env = env ? env : environment::extend(global_env_);
  root_expr_ = expr;
  stats_.start();
  try {
    value_t result = co_await eval_internal(expr, run_env);
    stats_.mark_complete();
    co_return result;
  } catch (...) {
    stats_.mark_complete();
    throw;
  }
}

task<value_t> async_evaluator::evaluate_script(const std::string &script, environment_ptr env) {
  // Non-coroutine: parse outside any coroutine frame then delegate to
  // evaluate().  Keeping the parser/vector work out of the coroutine frame
  // avoids an MSVC coroutine-frame-corruption bug that manifests as
  // "bad variant access" on symmetric transfer.
  auto exprs = parse_all(script);
  if (exprs.empty())
    return evaluate(nil_value(), env);
  if (exprs.size() == 1)
    return evaluate(std::move(exprs[0]), env);
  std::vector<value_t> begin_exprs;
  begin_exprs.reserve(1 + exprs.size());
  begin_exprs.push_back(value_t{symbol{"begin"}});
  begin_exprs.insert(begin_exprs.end(), exprs.begin(), exprs.end());
  return evaluate(make_list(std::move(begin_exprs)), env);
}

// ---------------------------------------------------------------------------
// public API — synchronous wrappers
// ---------------------------------------------------------------------------

value_t async_evaluator::sync_evaluate(const value_t &expr, environment_ptr env,
                                       std::optional<double> timeout_sec,
                                       std::function<void(const value_t &)> on_complete) {
  std::lock_guard lk(eval_mu_);

  // Install the wall-clock deadline for this evaluation; check_interrupted_async
  // enforces it at every step (works on all platforms — see task.h / deadline_).
  // eval_mu_ is recursive, so a nested sync_evaluate must not clobber an outer
  // deadline: keep the tighter of the two and restore the outer one on exit.
  const std::optional<std::chrono::steady_clock::time_point> saved_deadline = deadline_;
  if (timeout_sec) {
    const std::chrono::steady_clock::time_point d =
        std::chrono::steady_clock::now() +
        std::chrono::duration_cast<std::chrono::steady_clock::duration>(
            std::chrono::duration<double>(*timeout_sec));
    deadline_ = (saved_deadline && *saved_deadline < d) ? saved_deadline : std::optional{d};
  }
  struct deadline_restore {
    async_evaluator *self;
    std::optional<std::chrono::steady_clock::time_point> prev;
    ~deadline_restore() { self->deadline_ = prev; }
  } restore{this, saved_deadline};
  // The evaluation deadline, in the context it runs in, cuts a loop inside one native call, which
  // never reaches check_interrupted_async (as stackless_evaluator::run arms it).
  eval_deadline_guard deadline_guard(context(), timeout_sec);

  auto t = evaluate(expr, env);
  // sync_wait drives the coroutine on both the trampoline (GCC/Clang) and the
  // symmetric-transfer (MSVC) paths, and rethrows evaluation_timeout when the
  // deadline fires mid-evaluation.
  auto result = t.sync_wait();
  if (on_complete)
    on_complete(result);
  return result;
}

value_t async_evaluator::sync_evaluate_script(const std::string &script, environment_ptr env,
                                              std::optional<double> timeout_sec,
                                              std::function<void(const value_t &)> on_complete) {
  auto exprs = parse_all(script);
  if (exprs.empty())
    return nil_value();
  if (exprs.size() == 1)
    return sync_evaluate(exprs[0], env, timeout_sec, std::move(on_complete));
  std::vector<value_t> begin_exprs;
  begin_exprs.reserve(1 + exprs.size());
  begin_exprs.push_back(value_t{symbol{"begin"}});
  begin_exprs.insert(begin_exprs.end(), exprs.begin(), exprs.end());
  return sync_evaluate(make_list(std::move(begin_exprs)), env, timeout_sec, std::move(on_complete));
}

// ---------------------------------------------------------------------------
// interrupt / pause
// ---------------------------------------------------------------------------

void async_evaluator::interrupt() { interrupted_.store(true, std::memory_order_release); }
void async_evaluator::reset_interrupt() { interrupted_.store(false, std::memory_order_release); }

void async_evaluator::pause() { paused_.store(true, std::memory_order_release); }

void async_evaluator::resume() {
  paused_.store(false, std::memory_order_release);
  pause_cv_.notify_all();
}

bool async_evaluator::is_paused() const { return paused_.load(std::memory_order_acquire); }

task<void> async_evaluator::check_interrupted_async() {
  if (interrupted_.load(std::memory_order_acquire))
    throw evaluation_interrupted("evaluation was interrupted");
  // Enforce the wall-clock deadline here — every eval step co_awaits this — so
  // a runaway script is cut off on every platform. (sync_evaluate used to check
  // the deadline in its driving loop, but on MSVC the coroutine runs to
  // completion via symmetric transfer without returning there, so an infinite
  // script hung to the ctest hard timeout. See task.h and deadline_.)
  if (deadline_ && std::chrono::steady_clock::now() >= *deadline_)
    throw evaluation_timeout("evaluation exceeded timeout");
  if (paused_.load(std::memory_order_acquire)) {
    std::unique_lock lk(pause_mu_);
    pause_cv_.wait(lk, [this] { return !paused_.load(std::memory_order_acquire); });
  }
  co_return;
}

// ---------------------------------------------------------------------------
// core eval
// ---------------------------------------------------------------------------

task<value_t> async_evaluator::eval_internal(const value_t &expr, environment_ptr env) {
  co_await check_interrupted_async();
  stats_.increment_step();

  // Symbol
  if (auto *sym = std::get_if<symbol>(&expr.v)) {
    if (sym->name == "nil")
      co_return nil_value();
    if (sym->name == "t")
      co_return true_value();
    if (auto *val = env->lookup(sym->name))
      co_return *val;
    throw std::runtime_error("undefined symbol: " + sym->name);
  }

  // Non-list atom
  if (!std::holds_alternative<list_ptr>(expr.v))
    co_return expr;

  auto *lp = std::get_if<list_ptr>(&expr.v);
  if (!lp || !*lp)
    co_return expr;
  auto &elems = **lp;
  if (elems.empty())
    co_return make_list();

  auto *head = std::get_if<symbol>(&elems[0].v);
  if (!head)
    throw std::runtime_error("invalid expression head: " + to_string(elems[0]));

  const auto &name = head->name;
  std::vector<value_t> args(elems.begin() + 1, elems.end());

  // --- Special forms ---
  if (name == "if")
    co_return co_await do_if(args, env);
  if (name == "begin")
    co_return co_await do_begin(args, env);
  if (name == "and" || name == "&&")
    co_return co_await do_and(args, env);
  if (name == "or" || name == "||")
    co_return co_await do_or(args, env);
  if (name == "while")
    co_return co_await do_while(args, env);
  if (name == "for")
    co_return co_await do_for(args, env);
  if (name == "set")
    co_return co_await do_set(args, env);
  if (name == "quote")
    co_return co_await do_quote(args);
  if (name == "lambda")
    co_return co_await do_lambda(args, env);
  if (name == "return")
    co_return co_await do_return(args, env);
  if (name == "let")
    co_return co_await do_let(args, env);
  if (name == "super")
    co_return co_await do_super(args, env);
  if (name == "defun")
    co_return co_await do_defun(args, env);
  if (name == "defclass")
    co_return co_await do_defclass(args, env);
  if (name == "defmacro")
    co_return co_await do_defmacro(args, env);
  if (name == "eval")
    co_return co_await do_eval(args, env);
  if (name == "root")
    co_return co_await do_root();
  if (name == "await")
    co_return co_await do_await(args, env);

  // --- User macros ---
  if (auto it = user_macros_.find(name); it != user_macros_.end()) {
    auto &[params, body] = it->second;
    std::unordered_map<std::string, value_t> subst;
    for (size_t i = 0; i < params.size(); ++i)
      subst[params[i].name] = (i < args.size()) ? args[i] : nil_value();
    co_return co_await eval_internal(substitute(body, subst), env);
  }

  // --- Function call ---
  auto *func_val = env->lookup(name);
  if (!func_val)
    throw std::runtime_error("unknown function: " + name);
  // with-lock waits and releases through a scheduler's process (docs/STATE_EXEC_LOCKS.md 5.5).
  if (detail::lock_ops_of(*func_val))
    throw dsl_error("TypeError", "with-lock needs a scheduler");

  std::vector<value_t> evaled;
  evaled.reserve(args.size());
  for (auto &a : args)
    evaled.push_back(co_await eval_internal(a, env));

  if (auto *fn = std::get_if<native_fn>(&func_val->v))
    co_return (*fn)(call_args(evaled, &ctx_));

  if (auto *cp = std::get_if<closure_ptr>(&func_val->v))
    co_return co_await apply_closure(*cp, evaled);

  throw std::runtime_error("not callable: " + name);
}

// ---------------------------------------------------------------------------
// special forms
// ---------------------------------------------------------------------------

task<value_t> async_evaluator::do_if(const std::vector<value_t> &args, environment_ptr env) {
  if (args.size() < 2 || args.size() > 3)
    throw std::runtime_error("if: expected a condition, a then branch and an optional else "
                             "branch, got " +
                             std::to_string(args.size()) + " arguments");
  auto cond = co_await eval_internal(args[0], env);
  if (cond.is_truthy())
    co_return co_await eval_internal(args[1], env);
  if (args.size() > 2)
    co_return co_await eval_internal(args[2], env);
  co_return nil_value();
}

task<value_t> async_evaluator::do_begin(const std::vector<value_t> &args, environment_ptr env) {
  if (args.empty())
    co_return nil_value();
  value_t result = nil_value();
  for (auto &a : args) {
    co_await check_interrupted_async();
    result = co_await eval_internal(a, env);
  }
  co_return result;
}

// (and ...) and (or ...) stop at the first argument that decides them, as in evaluator.cpp.
task<value_t> async_evaluator::do_and(const std::vector<value_t> &args, environment_ptr env) {
  value_t result = true_value();
  for (auto &a : args) {
    co_await check_interrupted_async();
    result = co_await eval_internal(a, env);
    if (!result.is_truthy())
      co_return false_value();
  }
  co_return result;
}

task<value_t> async_evaluator::do_or(const std::vector<value_t> &args, environment_ptr env) {
  for (auto &a : args) {
    co_await check_interrupted_async();
    value_t v = co_await eval_internal(a, env);
    if (v.is_truthy())
      co_return v;
  }
  co_return false_value();
}

task<value_t> async_evaluator::do_while(const std::vector<value_t> &args, environment_ptr env) {
  if (args.size() < 2)
    throw std::runtime_error("while: expected a condition and a body");
  while ((co_await eval_internal(args[0], env)).is_truthy()) {
    co_await check_interrupted_async();
    for (std::size_t i = 1; i < args.size(); ++i) // several body forms run in order
      co_await eval_internal(args[i], env);
  }
  co_return nil_value();
}

task<value_t> async_evaluator::do_for(const std::vector<value_t> &args, environment_ptr env) {
  if (args.size() < 3)
    throw std::runtime_error("for: expected a variable, a collection and a body");
  auto *var_sym = std::get_if<symbol>(&args[0].v);
  if (!var_sym)
    throw std::runtime_error("for: first arg must be symbol");
  auto collection = co_await eval_internal(args[1], env);
  auto *lp = std::get_if<list_ptr>(&collection.v);
  if (!lp)
    throw std::runtime_error("for: second arg must evaluate to list");
  for (auto &item : **lp) {
    co_await check_interrupted_async();
    env->set(var_sym->name, item);
    for (std::size_t i = 2; i < args.size(); ++i) // several body forms run in order
      co_await eval_internal(args[i], env);
  }
  co_return nil_value();
}

task<value_t> async_evaluator::do_set(const std::vector<value_t> &args, environment_ptr env) {
  if (args.size() != 2)
    throw std::runtime_error("set: expected 2 arguments");
  auto *sym = std::get_if<symbol>(&args[0].v);
  if (!sym)
    throw std::runtime_error("set: first arg must be symbol");
  auto val = co_await eval_internal(args[1], env);
  env->set(sym->name, val);
  co_return val;
}

task<value_t> async_evaluator::do_quote(const std::vector<value_t> &args) {
  if (args.size() != 1)
    throw std::runtime_error("quote: expected 1 argument");
  co_return args[0];
}

task<value_t> async_evaluator::do_lambda(const std::vector<value_t> &args, environment_ptr env) {
  if (args.size() < 2)
    throw std::runtime_error("lambda: expected at least 2 arguments");
  std::vector<symbol> params;
  bool variadic = false;
  auto *params_val = std::get_if<list_ptr>(&args[0].v);
  if (params_val && *params_val) {
    for (auto &p : **params_val) {
      auto *ps = std::get_if<symbol>(&p.v);
      if (!ps)
        throw std::runtime_error("lambda: param must be symbol");
      if (ps->name == "&rest") {
        variadic = true;
        continue;
      }
      params.push_back(*ps);
    }
  } else if (auto *nil_sym = std::get_if<symbol>(&args[0].v); nil_sym && nil_sym->name == "nil") {
    // empty params
  } else if (!std::holds_alternative<list_ptr>(args[0].v)) {
    throw std::runtime_error("lambda: params must be a list");
  }

  std::vector<value_t> body(args.begin() + 1, args.end());
  auto cls = std::make_shared<closure>();
  cls->params = std::move(params);
  cls->variadic = variadic;
  cls->body = std::move(body);
  cls->env_snapshot = env;
  // Bound back into env (a defun, a method, a lambda set there), it is a cycle that only the
  // collector frees, as in the stackless evaluator.
  track_captured_env(&ctx_, env);
  co_return value_t{std::move(cls)};
}

task<value_t> async_evaluator::do_return(const std::vector<value_t> &args, environment_ptr env) {
  if (args.size() > 1)
    throw std::runtime_error("return: expected at most 1 argument, got " +
                             std::to_string(args.size()));
  if (args.empty())
    throw return_exception(nil_value());
  auto val = co_await eval_internal(args[0], env);
  throw return_exception(std::move(val));
}

task<value_t> async_evaluator::do_let(const std::vector<value_t> &args, environment_ptr env) {
  if (args.size() < 2)
    throw std::runtime_error("let: expected at least 2 arguments");
  auto local = environment::extend(env);
  auto *bindings = std::get_if<list_ptr>(&args[0].v);
  if (!bindings)
    throw std::runtime_error("let: first arg must be binding list");
  for (auto &b : **bindings) {
    auto *bp = std::get_if<list_ptr>(&b.v);
    if (!bp || (*bp)->size() != 2)
      throw std::runtime_error("let: each binding must be (name value)");
    auto *sym = std::get_if<symbol>(&(**bp)[0].v);
    if (!sym)
      throw std::runtime_error("let: binding name must be symbol");
    local->set(sym->name, co_await eval_internal((**bp)[1], local));
  }
  std::vector<value_t> body(args.begin() + 1, args.end());
  co_return co_await do_begin(body, local);
}

task<value_t> async_evaluator::do_super(const std::vector<value_t> &args, environment_ptr env) {
  if (args.size() < 2)
    throw std::runtime_error("super: expected at least 2 arguments");
  auto self_val = co_await eval_internal(args[0], env);
  auto *method_sym = std::get_if<symbol>(&args[1].v);
  std::string method_name;
  if (method_sym)
    method_name = method_sym->name;
  else
    method_name = std::get<std::string>((co_await eval_internal(args[1], env)).v);

  auto &obj_dict = *std::get<dict_ptr>(self_val.v);
  value_t *cls_val = nullptr;
  for (auto &[k, v] : obj_dict)
    if (k == "__class__") {
      cls_val = &v;
      break;
    }
  if (!cls_val)
    throw std::runtime_error("super: no __class__");
  auto &cls_dict = *std::get<dict_ptr>(cls_val->v);
  value_t *super_val = nullptr;
  for (auto &[k, v] : cls_dict)
    if (k == "__super__") {
      super_val = &v;
      break;
    }
  if (!super_val)
    throw std::runtime_error("super: no __super__");
  auto *super_dict = &(*std::get<dict_ptr>(super_val->v));

  while (super_dict) {
    for (auto &[k, v] : *super_dict) {
      if (k == method_name) {
        if (auto *fn = std::get_if<native_fn>(&v.v)) {
          std::vector<value_t> fn_args;
          fn_args.push_back(self_val);
          for (size_t i = 2; i < args.size(); ++i)
            fn_args.push_back(co_await eval_internal(args[i], env));
          co_return (*fn)(call_args(fn_args, &ctx_));
        }
        if (auto *cp = std::get_if<closure_ptr>(&v.v)) {
          std::vector<value_t> fn_args;
          fn_args.push_back(self_val);
          for (size_t i = 2; i < args.size(); ++i)
            fn_args.push_back(co_await eval_internal(args[i], env));
          co_return co_await apply_closure(*cp, fn_args);
        }
        throw std::runtime_error("super: method not callable");
      }
    }
    value_t *sp = nullptr;
    for (auto &[k, v] : *super_dict)
      if (k == "__super__") {
        sp = &v;
        break;
      }
    if (!sp)
      break;
    super_dict = &(*std::get<dict_ptr>(sp->v));
  }
  throw std::runtime_error("super: method '" + method_name + "' not found");
}

task<value_t> async_evaluator::do_defun(const std::vector<value_t> &args, environment_ptr env) {
  if (args.size() < 3)
    throw std::runtime_error("defun: expected at least 3 arguments");
  auto *name_sym = std::get_if<symbol>(&args[0].v);
  if (!name_sym)
    throw std::runtime_error("defun: first arg must be symbol");
  std::vector<value_t> lambda_args(args.begin() + 1, args.end());
  auto func = co_await do_lambda(lambda_args, env);
  env->set(name_sym->name, func);
  co_return func;
}

task<value_t> async_evaluator::do_defclass(const std::vector<value_t> &args, environment_ptr env) {
  if (args.empty())
    throw std::runtime_error("defclass: expected at least a name");
  auto *name_sym = std::get_if<symbol>(&args[0].v);
  if (!name_sym)
    throw std::runtime_error("defclass: first arg must be symbol");
  const std::string &name = name_sym->name;

  size_t methods_start = 1;
  dict_ptr super_cls_dict;

  if (args.size() > 1) {
    if (auto *parent_sym = std::get_if<symbol>(&args[1].v)) {
      auto *parent_val = env->lookup(parent_sym->name);
      if (parent_val) {
        if (auto *parent_cls = std::get_if<closure_ptr>(&parent_val->v)) {
          auto *cd = (*parent_cls)->env_snapshot->lookup("__cls_dict__");
          if (cd)
            super_cls_dict = std::get<dict_ptr>(cd->v);
        }
        if (!super_cls_dict) {
          auto *cd = env->lookup(parent_sym->name + ".__cls_dict__");
          if (cd)
            super_cls_dict = std::get<dict_ptr>(cd->v);
        }
      }
      if (!super_cls_dict) // a name no class has: not a class with no parent
        throw dsl_error("NameError", "defclass: no class named " + parent_sym->name);
      methods_start = 2;
    } else if (auto *parent_list = std::get_if<list_ptr>(&args[1].v)) {
      auto &pl = **parent_list;
      if (pl.size() == 1) {
        if (auto *ps = std::get_if<symbol>(&pl[0].v)) {
          auto *parent_val = env->lookup(ps->name);
          if (parent_val) {
            if (auto *parent_cls = std::get_if<closure_ptr>(&parent_val->v)) {
              auto *cd = (*parent_cls)->env_snapshot->lookup("__cls_dict__");
              if (cd)
                super_cls_dict = std::get<dict_ptr>(cd->v);
            }
          }
          if (!super_cls_dict)
            if (auto *cd = env->lookup(ps->name + ".__cls_dict__"))
              super_cls_dict = std::get<dict_ptr>(cd->v);
          if (!super_cls_dict)
            throw dsl_error("NameError", "defclass: no class named " + ps->name);
          methods_start = 2;
        }
      }
    }
  }

  auto cls_dict = std::make_shared<std::vector<std::pair<std::string, value_t>>>();
  if (super_cls_dict)
    cls_dict->emplace_back("__super__", value_t{super_cls_dict});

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

  // Default init and finalize: the superclass's, else init returns self and finalize nil. These
  // natives, the methods and the constructor are named types (closure_natives.h), so the cycle
  // collector sees what they hold: the methods capture the scope the class is bound in.
  if (!has_method("init"))
    cls_dict->emplace_back(
        "init", value_t{native_fn{detail::class_inherited_method{super_cls_dict, "init"}}});
  if (!has_method("finalize"))
    cls_dict->emplace_back(
        "finalize", value_t{native_fn{detail::class_inherited_method{super_cls_dict, "finalize"}}});

  for (size_t i = methods_start; i < args.size(); ++i) {
    auto *ml = std::get_if<list_ptr>(&args[i].v);
    if (!ml || !*ml || (**ml).empty())
      continue;
    auto &mlist = **ml;
    auto *method_name_sym = std::get_if<symbol>(&mlist[0].v);
    if (!method_name_sym)
      continue;

    std::vector<value_t> lambda_args(mlist.begin() + 1, mlist.end());
    auto method_val = co_await do_lambda(lambda_args, env); // tracks the scope it captures
    auto method_closure = std::get<closure_ptr>(method_val.v);

    // A native is synchronous, so the method waits on this evaluator's apply_closure.
    const detail::evaluator_method::apply_fn apply = [](void *ev, const closure_ptr &method,
                                                        std::span<const value_t> call_args) {
      return static_cast<async_evaluator *>(ev)
          ->apply_closure(method, std::vector<value_t>(call_args.begin(), call_args.end()))
          .sync_wait();
    };
    cls_dict->emplace_back(
        method_name_sym->name,
        value_t{native_fn{detail::evaluator_method{apply, this, std::move(method_closure)}}});
  }

  // The stackless evaluator's constructor: a new instance, passed to the class's init.
  auto cls_dict_val = value_t{cls_dict};
  native_fn constructor{detail::class_constructor{cls_dict}};

  auto ctor_env = environment::extend(env);
  ctor_env->set("__cls_dict__", cls_dict_val);
  env->set(name, value_t{std::move(constructor)});
  env->set(name + ".__cls_dict__", cls_dict_val);

  co_return env->lookup(name) ? *env->lookup(name) : nil_value();
}

task<value_t> async_evaluator::do_defmacro(const std::vector<value_t> &args, environment_ptr env) {
  if (args.size() < 3)
    throw std::runtime_error("defmacro: expected at least 3 arguments");
  auto *name_sym = std::get_if<symbol>(&args[0].v);
  if (!name_sym)
    throw std::runtime_error("defmacro: name must be symbol");

  std::vector<symbol> params;
  auto *params_val = std::get_if<list_ptr>(&args[1].v);
  if (params_val && *params_val) {
    for (auto &p : **params_val) {
      auto *ps = std::get_if<symbol>(&p.v);
      if (!ps)
        throw std::runtime_error("defmacro: param must be symbol");
      params.push_back(*ps);
    }
  }

  value_t body = (args.size() == 3) ? args[2] : make_list([&] {
    std::vector<value_t> v{value_t{symbol{"begin"}}};
    v.insert(v.end(), args.begin() + 2, args.end());
    return v;
  }());

  user_macros_[name_sym->name] = {std::move(params), body};
  co_return value_t{symbol{name_sym->name}};
}

task<value_t> async_evaluator::do_eval(const std::vector<value_t> &args, environment_ptr env) {
  if (args.size() != 1)
    throw std::runtime_error("eval: expected 1 argument");
  auto code = co_await eval_internal(args[0], env);
  co_return co_await eval_internal(code, env);
}

task<value_t> async_evaluator::do_root() { co_return root_expr_; }

task<value_t> async_evaluator::do_await(const std::vector<value_t> &args, environment_ptr env) {
  if (args.size() != 1)
    throw std::runtime_error("await: expected 1 argument");
  // Evaluate the expression, then yield control once.
  // Note: suspend_point yields from the innermost coroutine. When
  // driven via sync_wait(), the outermost handle_.resume() picks up
  // where the suspension happened. In a true scheduler context the
  // scheduler would resume the outermost handle on the next tick.
  co_return co_await eval_internal(args[0], env);
}

// ---------------------------------------------------------------------------
// closure application
// ---------------------------------------------------------------------------

task<value_t> async_evaluator::apply_closure(const closure_ptr &cls,
                                             const std::vector<value_t> &args) {
  auto local = environment::extend(cls->env_snapshot);
  if (cls->variadic) {
    if (cls->params.empty())
      throw std::runtime_error("closure: variadic but no param name");
    local->set(cls->params.back().name, make_list(std::vector<value_t>(args.begin(), args.end())));
  } else {
    if (args.size() != cls->params.size())
      throw std::runtime_error("closure: expected " + std::to_string(cls->params.size()) +
                               " args, got " + std::to_string(args.size()));
    for (size_t i = 0; i < cls->params.size(); ++i)
      local->set(cls->params[i].name, args[i]);
  }
  try {
    value_t result = nil_value();
    for (auto &b : cls->body) {
      co_await check_interrupted_async();
      result = co_await eval_internal(b, local);
    }
    co_return result;
  } catch (return_exception &e) {
    co_return std::move(e.value);
  }
}

// ---------------------------------------------------------------------------
// macro substitution (non-coroutine — pure transformation)
// ---------------------------------------------------------------------------

value_t async_evaluator::substitute(const value_t &tmpl,
                                    const std::unordered_map<std::string, value_t> &subst) {
  // The stackless evaluator's walk, run whole: no native recursion per template level.
  return run_to_completion(&ctx_, *make_substitute_job(tmpl, subst));
}

} // namespace cvc::state_exec

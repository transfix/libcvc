#include "../state/state_exec/closure_natives.h" // detail::class_constructor (MC.5)

#include <algorithm>
#include <chrono>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/evaluator.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/lock_manager.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/state_value_codec.h>
#include <cvc/state/state_exec/types.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <cvc/state/state_list.h>
#include <deque>
#include <gtest/gtest.h>
#include <map>
#include <optional>
#include <thread>

using namespace cvc::state_exec;

// ===========================================================================
// Value round-trip tests
// ===========================================================================

class ValueCodecTest : public ::testing::Test {
protected:
  cvc::app ctx;
  int counter_ = 0;

  // Round-trip a value_t through encode/decode using a fresh node each time
  value_t roundtrip(const value_t &val) {
    std::string name = "__codec_test_" + std::to_string(counter_++) + "__";
    auto &node = ctx.root()(name);
    encode_value(node, val);
    return decode_value(node);
  }
};

TEST_F(ValueCodecTest, Nil) {
  auto result = roundtrip(nil_value());
  EXPECT_TRUE(result.is_nil());
}

TEST_F(ValueCodecTest, BoolTrue) {
  auto result = roundtrip(true_value());
  ASSERT_TRUE(std::holds_alternative<bool>(result.v));
  EXPECT_TRUE(std::get<bool>(result.v));
}

TEST_F(ValueCodecTest, BoolFalse) {
  auto result = roundtrip(false_value());
  ASSERT_TRUE(std::holds_alternative<bool>(result.v));
  EXPECT_FALSE(std::get<bool>(result.v));
}

TEST_F(ValueCodecTest, Integer) {
  auto result = roundtrip(value_t{int64_t(42)});
  ASSERT_TRUE(std::holds_alternative<int64_t>(result.v));
  EXPECT_EQ(std::get<int64_t>(result.v), 42);
}

TEST_F(ValueCodecTest, IntegerNegative) {
  auto result = roundtrip(value_t{int64_t(-999)});
  ASSERT_TRUE(std::holds_alternative<int64_t>(result.v));
  EXPECT_EQ(std::get<int64_t>(result.v), -999);
}

TEST_F(ValueCodecTest, IntegerLarge) {
  auto result = roundtrip(value_t{int64_t(9223372036854775807LL)});
  ASSERT_TRUE(std::holds_alternative<int64_t>(result.v));
  EXPECT_EQ(std::get<int64_t>(result.v), 9223372036854775807LL);
}

TEST_F(ValueCodecTest, Double) {
  auto result = roundtrip(value_t{3.14159265358979});
  ASSERT_TRUE(std::holds_alternative<double>(result.v));
  EXPECT_DOUBLE_EQ(std::get<double>(result.v), 3.14159265358979);
}

TEST_F(ValueCodecTest, DoubleNegative) {
  auto result = roundtrip(value_t{-1.5e10});
  ASSERT_TRUE(std::holds_alternative<double>(result.v));
  EXPECT_DOUBLE_EQ(std::get<double>(result.v), -1.5e10);
}

TEST_F(ValueCodecTest, String) {
  auto result = roundtrip(value_t{std::string("hello world")});
  ASSERT_TRUE(std::holds_alternative<std::string>(result.v));
  EXPECT_EQ(std::get<std::string>(result.v), "hello world");
}

TEST_F(ValueCodecTest, StringEmpty) {
  auto result = roundtrip(value_t{std::string("")});
  ASSERT_TRUE(std::holds_alternative<std::string>(result.v));
  EXPECT_EQ(std::get<std::string>(result.v), "");
}

TEST_F(ValueCodecTest, Symbol) {
  auto result = roundtrip(value_t{symbol{"my-var"}});
  ASSERT_TRUE(std::holds_alternative<symbol>(result.v));
  EXPECT_EQ(std::get<symbol>(result.v).name, "my-var");
}

TEST_F(ValueCodecTest, ListEmpty) {
  auto result = roundtrip(make_list());
  ASSERT_TRUE(std::holds_alternative<list_ptr>(result.v));
  EXPECT_TRUE(std::get<list_ptr>(result.v)->empty());
}

TEST_F(ValueCodecTest, ListOfIntegers) {
  auto result = roundtrip(make_list({value_t{1}, value_t{2}, value_t{3}}));
  ASSERT_TRUE(std::holds_alternative<list_ptr>(result.v));
  auto &elems = *std::get<list_ptr>(result.v);
  ASSERT_EQ(elems.size(), 3u);
  EXPECT_EQ(std::get<int64_t>(elems[0].v), 1);
  EXPECT_EQ(std::get<int64_t>(elems[1].v), 2);
  EXPECT_EQ(std::get<int64_t>(elems[2].v), 3);
}

TEST_F(ValueCodecTest, ListNested) {
  auto inner = make_list({value_t{10}, value_t{20}});
  auto outer = make_list({value_t{1}, inner, value_t{3}});
  auto result = roundtrip(outer);
  ASSERT_TRUE(std::holds_alternative<list_ptr>(result.v));
  auto &elems = *std::get<list_ptr>(result.v);
  ASSERT_EQ(elems.size(), 3u);
  EXPECT_EQ(std::get<int64_t>(elems[0].v), 1);
  ASSERT_TRUE(std::holds_alternative<list_ptr>(elems[1].v));
  auto &inner_r = *std::get<list_ptr>(elems[1].v);
  ASSERT_EQ(inner_r.size(), 2u);
  EXPECT_EQ(std::get<int64_t>(inner_r[0].v), 10);
  EXPECT_EQ(std::get<int64_t>(inner_r[1].v), 20);
  EXPECT_EQ(std::get<int64_t>(elems[2].v), 3);
}

TEST_F(ValueCodecTest, Dict) {
  auto d = make_dict({{"a", value_t{1}}, {"b", value_t{std::string("two")}}});
  auto result = roundtrip(d);
  ASSERT_TRUE(std::holds_alternative<dict_ptr>(result.v));
  auto &entries = *std::get<dict_ptr>(result.v);
  ASSERT_EQ(entries.size(), 2u);
  EXPECT_EQ(entries[0].first, "a");
  EXPECT_EQ(std::get<int64_t>(entries[0].second.v), 1);
  EXPECT_EQ(entries[1].first, "b");
  EXPECT_EQ(std::get<std::string>(entries[1].second.v), "two");
}

TEST_F(ValueCodecTest, Closure) {
  auto env = std::make_shared<environment>();
  env->set("x", value_t{42});
  auto cls = std::make_shared<closure>();
  cls->params = {symbol{"a"}, symbol{"b"}};
  cls->variadic = false;
  cls->body = {make_list({value_t{symbol{"+"}}, value_t{symbol{"a"}}, value_t{symbol{"b"}}})};
  cls->env_snapshot = env;

  auto result = roundtrip(value_t{cls});
  ASSERT_TRUE(std::holds_alternative<closure_ptr>(result.v));
  auto &rc = *std::get<closure_ptr>(result.v);
  ASSERT_EQ(rc.params.size(), 2u);
  EXPECT_EQ(rc.params[0].name, "a");
  EXPECT_EQ(rc.params[1].name, "b");
  EXPECT_FALSE(rc.variadic);
  ASSERT_EQ(rc.body.size(), 1u);
  ASSERT_TRUE(rc.env_snapshot);
  auto *val = rc.env_snapshot->lookup("x");
  ASSERT_TRUE(val);
  EXPECT_EQ(std::get<int64_t>(val->v), 42);
}

TEST_F(ValueCodecTest, ClosureVariadic) {
  auto cls = std::make_shared<closure>();
  cls->params = {symbol{"args"}};
  cls->variadic = true;
  cls->body = {value_t{symbol{"args"}}};
  auto result = roundtrip(value_t{cls});
  ASSERT_TRUE(std::holds_alternative<closure_ptr>(result.v));
  EXPECT_TRUE(std::get<closure_ptr>(result.v)->variadic);
}

TEST_F(ValueCodecTest, NativeFnBecomesNil) {
  native_fn fn = [](std::span<const value_t>) -> value_t { return nil_value(); };
  auto result = roundtrip(value_t{fn});
  // Native functions can't be serialized; should decode as nil
  EXPECT_TRUE(result.is_nil());
}

TEST_F(ValueCodecTest, MixedList) {
  auto lst = make_list(
      {value_t{42}, value_t{std::string("hello")}, value_t{true}, nil_value(), value_t{3.14}});
  auto result = roundtrip(lst);
  auto &elems = *std::get<list_ptr>(result.v);
  ASSERT_EQ(elems.size(), 5u);
  EXPECT_EQ(std::get<int64_t>(elems[0].v), 42);
  EXPECT_EQ(std::get<std::string>(elems[1].v), "hello");
  EXPECT_TRUE(std::get<bool>(elems[2].v));
  EXPECT_TRUE(elems[3].is_nil());
  EXPECT_DOUBLE_EQ(std::get<double>(elems[4].v), 3.14);
}

TEST_F(ValueCodecTest, AListOrDictReachedTwiceDecodesAsOne) {
  // Written once, where it is first reached; the second place refers to it (MC.2).
  const value_t inner = make_list({value_t{int64_t(3)}});
  const value_t d = make_dict({{"k", value_t{int64_t(4)}}});
  auto &node = ctx.root()("__codec_shared__");
  encode_value(node, make_list({inner, d, inner, d}));
  EXPECT_EQ(node("__elems__.000000.__shared__").value(), "0");
  EXPECT_EQ(node("__elems__.000001.__shared__").value(), "1");
  EXPECT_EQ(node("__elems__.000002.__type__").value(), "shared_ref");
  EXPECT_EQ(node("__elems__.000002").value(), "0");
  EXPECT_EQ(node("__elems__.000003.__type__").value(), "shared_ref");
  EXPECT_EQ(node("__elems__.000003").value(), "1");
  const value_t back = decode_value(node);
  const auto &l = *std::get<list_ptr>(back.v);
  ASSERT_EQ(l.size(), 4u);
  EXPECT_EQ(std::get<list_ptr>(l[0].v), std::get<list_ptr>(l[2].v));
  EXPECT_EQ(std::get<dict_ptr>(l[1].v), std::get<dict_ptr>(l[3].v));
  EXPECT_TRUE(values_equal(back, make_list({inner, d, inner, d})));
}

TEST_F(ValueCodecTest, ASpilledListReachedTwiceDecodesAsOne) {
  // 20 lists deep, so the first place spills part of it; the second place, and a third that
  // names a list 15 levels down (inside a spill entry), refer to what was written.
  value_t deep = value_t{int64_t(1)};
  value_t level15;
  for (int i = 20; i >= 1; --i) {
    deep = make_list({deep});
    if (i == 15)
      level15 = deep;
  }
  auto &node = ctx.root()("__codec_shared_spill__");
  encode_value(node, make_list({deep, deep, level15}));
  ASSERT_NE(node.findDescendant("__spill__"), nullptr);
  const value_t back = decode_value(node);
  const auto &l = *std::get<list_ptr>(back.v);
  ASSERT_EQ(l.size(), 3u);
  EXPECT_EQ(std::get<list_ptr>(l[0].v), std::get<list_ptr>(l[1].v));
  const value_t *at15 = &l[0];
  for (int i = 1; i < 15; ++i)
    at15 = &std::get<list_ptr>(at15->v)->at(0);
  EXPECT_EQ(std::get<list_ptr>(at15->v), std::get<list_ptr>(l[2].v));
  EXPECT_TRUE(values_equal(l[0], deep));
}

TEST_F(ValueCodecTest, ABuiltinClassReachedTwiceDecodesAsTheClass) {
  // A built-in exception class is relinked to the class itself once read (S0.1), and the second
  // place, a reference to the first, is the class too.
  const environment_ptr env = builtins::make_default_environment();
  const value_t *cls = env->lookup("ValueError.__cls_dict__");
  ASSERT_NE(cls, nullptr);
  const value_t back = roundtrip(make_list({*cls, *cls}));
  const auto &l = *std::get<list_ptr>(back.v);
  ASSERT_EQ(l.size(), 2u);
  EXPECT_EQ(std::get<dict_ptr>(l[0].v), std::get<dict_ptr>(cls->v));
  EXPECT_EQ(std::get<dict_ptr>(l[1].v), std::get<dict_ptr>(cls->v));
}

TEST_F(ValueCodecTest, BadSharedReferencesThrow) {
  const value_t inner = make_list({value_t{int64_t(3)}});
  auto &node = ctx.root()("__codec_bad_shared__");
  encode_value(node, make_list({inner, inner}));
  cvc::state &ref = node("__elems__.000001");
  ASSERT_EQ(ref("__type__").value(), "shared_ref");
  ref.value(std::string("7")); // no object has that id
  EXPECT_THROW(decode_value(node), std::runtime_error);
  ref.value(std::string("x"));
  EXPECT_THROW(decode_value(node), std::runtime_error);
  ref.value(std::string("0"));
  EXPECT_NO_THROW(decode_value(node));

  // A reference before its object, and two objects with one id: refused.
  const auto set_type = [](cvc::state &n, const char *t) { n("__type__").value(std::string(t)); };
  for (const bool ref_first : {true, false}) {
    SCOPED_TRACE(ref_first ? "reference first" : "one id twice");
    auto &n = ctx.root()(ref_first ? "__codec_ref_first__" : "__codec_id_twice__");
    set_type(n, "list");
    cvc::state_list elems(n("__elems__"));
    for (int i = 0; i < 2; ++i) {
      cvc::state &e = elems.push_back();
      if (ref_first && i == 0) {
        set_type(e, "shared_ref");
        e.value(std::string("0"));
      } else {
        set_type(e, "list");
        e("__shared__").value(std::string("0"));
        (void)cvc::state_list(e("__elems__"));
      }
    }
    EXPECT_THROW(decode_value(n), std::runtime_error);
  }
}

// ===========================================================================
// Environment round-trip tests
// ===========================================================================

class EnvironmentCodecTest : public ::testing::Test {
protected:
  cvc::app ctx;
};

TEST_F(EnvironmentCodecTest, NullEnv) {
  auto &node = ctx.root()("__env_test_null__");
  encode_environment(node, nullptr);
  auto result = decode_environment(node);
  EXPECT_EQ(result, nullptr);
}

TEST_F(EnvironmentCodecTest, SingleScope) {
  auto env = std::make_shared<environment>();
  env->set("x", value_t{10});
  env->set("y", value_t{std::string("hello")});

  auto &node = ctx.root()("__env_test_single__");
  encode_environment(node, env);
  auto result = decode_environment(node);

  ASSERT_TRUE(result);
  auto *x = result->lookup("x");
  ASSERT_TRUE(x);
  EXPECT_EQ(std::get<int64_t>(x->v), 10);
  auto *y = result->lookup("y");
  ASSERT_TRUE(y);
  EXPECT_EQ(std::get<std::string>(y->v), "hello");
}

TEST_F(EnvironmentCodecTest, ScopeChain) {
  auto outer = std::make_shared<environment>();
  outer->set("a", value_t{1});
  auto inner = environment::extend(outer);
  inner->set("b", value_t{2});

  auto &node = ctx.root()("__env_test_chain__");
  encode_environment(node, inner);
  auto result = decode_environment(node);

  ASSERT_TRUE(result);
  auto *b = result->lookup("b");
  ASSERT_TRUE(b);
  EXPECT_EQ(std::get<int64_t>(b->v), 2);
  // Should find 'a' in outer scope
  auto *a = result->lookup("a");
  ASSERT_TRUE(a);
  EXPECT_EQ(std::get<int64_t>(a->v), 1);
}

TEST_F(EnvironmentCodecTest, NativeFnBindingsSkipped) {
  auto env = std::make_shared<environment>();
  env->set("x", value_t{42});
  native_fn fn = [](std::span<const value_t>) -> value_t { return nil_value(); };
  env->set("my-builtin", value_t{fn});

  auto &node = ctx.root()("__env_test_native__");
  encode_environment(node, env);
  auto result = decode_environment(node);

  ASSERT_TRUE(result);
  auto *x = result->lookup("x");
  ASSERT_TRUE(x);
  EXPECT_EQ(std::get<int64_t>(x->v), 42);
  // Native function binding should be absent
  EXPECT_EQ(result->lookup("my-builtin"), nullptr);
}

// The builtins a decoded scope chain lost (native functions are not written), put back in its
// outermost scope.
static void restore_builtins(const environment_ptr &env) {
  environment_ptr outermost = env;
  while (outermost && outermost->outer)
    outermost = outermost->outer;
  const environment_ptr defaults = builtins::make_default_environment();
  for (auto &[name, val] : defaults->bindings)
    if (!outermost->bindings.count(name))
      outermost->bindings[name] = val;
}

TEST_F(EnvironmentCodecTest, AFunctionItsOwnScopeBinds) {
  // `defun` binds the function in the scope it captures: encoding used to recurse through the
  // two forever. Each scope is now written once and referred to.
  stackless_evaluator ev(builtins::make_default_environment());
  value_t fact =
      ev.evaluate(parse("(begin (defun fact (n) (if (< n 2) 1 (* n (fact (- n 1))))) fact)"));
  auto &node = ctx.root()("__env_test_self__");
  encode_value(node, fact);
  value_t back = decode_value(node);

  ASSERT_TRUE(std::holds_alternative<closure_ptr>(back.v));
  const closure_ptr &f = std::get<closure_ptr>(back.v);
  ASSERT_TRUE(f->env_snapshot);
  value_t *bound = f->env_snapshot->lookup("fact");
  ASSERT_TRUE(bound);
  ASSERT_TRUE(std::holds_alternative<closure_ptr>(bound->v));
  EXPECT_EQ(std::get<closure_ptr>(bound->v)->env_snapshot, f->env_snapshot); // the same scope

  restore_builtins(f->env_snapshot);
  auto global = builtins::make_default_environment();
  stackless_evaluator run(global);
  auto env = environment::extend(global);
  env->set("g", back);
  EXPECT_EQ(std::get<int64_t>(run.evaluate(parse("(g 5)"), env).v), 120);
  f->env_snapshot->bindings.clear(); // break the scope -> closure -> scope cycle
}

TEST_F(EnvironmentCodecTest, ClosuresThatShareAScopeStillShareIt) {
  auto outer = std::make_shared<environment>();
  outer->set("base", value_t{100});
  auto scope = environment::extend(outer);
  scope->set("n", value_t{1});
  auto make = [&](const char *body) {
    auto c = std::make_shared<closure>();
    c->body = {parse(body)};
    c->env_snapshot = scope;
    return value_t{c};
  };
  value_t pair = make_list({make("(+ n base)"), make("(set n (+ n 1))")});

  auto &node = ctx.root()("__env_test_shared__");
  encode_value(node, pair);
  EXPECT_EQ(cvc::state_list(node("__envs__")).size(), 2u); // scope and outer, once each

  value_t back = decode_value(node);
  const auto &l = *std::get<list_ptr>(back.v);
  ASSERT_EQ(l.size(), 2u);
  const environment_ptr &a = std::get<closure_ptr>(l[0].v)->env_snapshot;
  const environment_ptr &b = std::get<closure_ptr>(l[1].v)->env_snapshot;
  ASSERT_TRUE(a);
  EXPECT_EQ(a, b);
  ASSERT_TRUE(a->outer);
  EXPECT_EQ(std::get<int64_t>(a->lookup("base")->v), 100);
}

TEST_F(EnvironmentCodecTest, OlderSnapshotsStillDecode) {
  // The layout written before scopes got their own table: the chain inside the closure (an
  // env_chain, innermost scope first), and each body expression a walk of its own, with its
  // own __spill__ table.
  auto &node = ctx.root()("__env_test_older__");
  auto set_type = [](cvc::state &n, const char *t) { n("__type__").value(std::string(t)); };
  set_type(node, "closure");
  cvc::state_list(node("__params__")).push_back().value(std::string("x"));
  node("__variadic__").value(std::string("0"));
  cvc::state_list body(node("__body__"));
  cvc::state &expr0 = body.push_back();
  set_type(expr0, "symbol");
  expr0.value(std::string("x"));
  cvc::state &expr1 = body.push_back(); // spilled into its own table
  set_type(expr1, "spill_ref");
  expr1.value(std::string("0"));
  cvc::state &spilled = cvc::state_list(expr1("__spill__")).push_back();
  set_type(spilled, "list");
  (void)cvc::state_list(spilled("__elems__"));
  cvc::state &env = node("__env__");
  set_type(env, "env_chain");
  cvc::state_list scopes(env("__scopes__"));
  for (auto [key, val] : {std::pair<const char *, int>{"y", 5}, {"z", 6}}) {
    cvc::state &entry = cvc::state_list(scopes.push_back()("__bindings__")).push_back();
    entry("__key__").value(std::string(key));
    set_type(entry("__val__"), "int");
    entry("__val__").value(std::to_string(val));
  }

  value_t back = decode_value(node);
  ASSERT_TRUE(std::holds_alternative<closure_ptr>(back.v));
  const closure &c = *std::get<closure_ptr>(back.v);
  ASSERT_EQ(c.params.size(), 1u);
  EXPECT_EQ(c.params[0].name, "x");
  ASSERT_EQ(c.body.size(), 2u);
  EXPECT_EQ(std::get<symbol>(c.body[0].v).name, "x");
  EXPECT_TRUE(std::get<list_ptr>(c.body[1].v)->empty());
  ASSERT_TRUE(c.env_snapshot);
  EXPECT_EQ(std::get<int64_t>(c.env_snapshot->lookup("y")->v), 5);
  EXPECT_EQ(std::get<int64_t>(c.env_snapshot->lookup("z")->v), 6); // from the outer scope
}

TEST_F(EnvironmentCodecTest, BadScopeReferencesThrow) {
  auto outer = std::make_shared<environment>();
  outer->set("a", value_t{1});
  auto scope = environment::extend(outer);
  auto c = std::make_shared<closure>();
  c->env_snapshot = scope;

  auto &node = ctx.root()("__env_test_bad__");
  encode_value(node, value_t{c});
  cvc::state &ref = node("__env__");
  ASSERT_EQ(ref("__type__").value(), "env_ref");
  ref.value(std::string("7")); // past the table
  EXPECT_THROW(decode_value(node), std::runtime_error);
  ref.value(std::string("0"));
  EXPECT_NO_THROW(decode_value(node));

  // Entry 1 (the outer scope) made to enclose entry 0 again: lookups would loop forever.
  cvc::state &outer_ref = cvc::state_list(node("__envs__")).at(1)("__outer__");
  outer_ref("__type__").value(std::string("env_ref"));
  outer_ref.value(std::string("0"));
  EXPECT_THROW(decode_value(node), std::runtime_error);
}

// ===========================================================================
// Evaluator-state round-trip tests
// ===========================================================================

class EvaluatorStateCodecTest : public ::testing::Test {
protected:
  cvc::app ctx;
  std::unique_ptr<stackless_evaluator> ev;

  void SetUp() override {
    ev = std::make_unique<stackless_evaluator>(builtins::make_default_environment());
  }
};

TEST_F(EvaluatorStateCodecTest, CompletedState) {
  auto state = ev->create_state(std::string("(+ 1 2)"));
  ev->run(state);
  ASSERT_TRUE(state.done);
  EXPECT_EQ(std::get<int64_t>(state.result.v), 3);

  auto &node = ctx.root()("__es_completed__");
  encode_evaluator_state(node, state);
  auto restored = decode_evaluator_state(node);

  EXPECT_TRUE(restored.done);
  EXPECT_EQ(std::get<int64_t>(restored.result.v), 3);
  EXPECT_TRUE(restored.stack.empty());
}

TEST_F(EvaluatorStateCodecTest, StateStillReadingItsScript) {
  // parser.step_tokens: a process snapshotted mid-read keeps its source and settings, and the
  // restored state reads the script again and evaluates it.
  parse_options popts;
  popts.step_tokens = 2;
  popts.max_depth = 64;
  auto state = ev->create_state(std::string("(set x 20) (+ x 22)"), nullptr, popts);
  ev->step(state); // part way through reading
  ASSERT_TRUE(state.reading);

  auto &node = ctx.root()("__es_reading__");
  encode_evaluator_state(node, state);
  auto restored = decode_evaluator_state(node);

  ASSERT_TRUE(restored.reading);
  EXPECT_EQ(restored.reading->source(), "(set x 20) (+ x 22)");
  EXPECT_EQ(restored.reading->options().step_tokens, 2u);
  EXPECT_EQ(restored.reading->options().max_depth, 64u);

  // Native builtins aren't serialized; put them back on the restored environment's root, as
  // PauseResumeProducesCorrectResult does. Nothing is on the frame stack yet.
  ASSERT_TRUE(restored.global_env);
  environment_ptr root_env = restored.global_env;
  while (root_env->outer)
    root_env = root_env->outer;
  const auto builtins_env = builtins::make_default_environment(); // must outlive the loop
  for (auto &[name, val] : builtins_env->bindings)
    root_env->set(name, val);
  EXPECT_EQ(std::get<int64_t>(ev->run(restored).v), 42);
}

TEST_F(EvaluatorStateCodecTest, AClewScriptStillBeingReadIsReadAsClewAfterARestore) {
  // A snapshot taken mid-read keeps the script's dialect: read again as s-expressions, this
  // script would be the four forms x, <-, 20 and (+ x 22)... and fail on the unbound x.
  parse_options popts;
  popts.step_tokens = 2;
  popts.dialect = text_dialect::clew;
  const std::string script = "x <- 20\n+ x 22\n";
  auto state = ev->create_state(script, nullptr, popts);
  ev->step(state); // part way through reading
  ASSERT_TRUE(state.reading);

  auto &node = ctx.root()("__es_reading_clew__");
  encode_evaluator_state(node, state);
  EXPECT_EQ(node("reading")("dialect").value(), "clew");
  auto restored = decode_evaluator_state(node);
  ASSERT_TRUE(restored.reading);
  EXPECT_EQ(restored.reading->source(), script);
  EXPECT_EQ(restored.reading->options().dialect, text_dialect::clew);

  ASSERT_TRUE(restored.global_env);
  environment_ptr root_env = restored.global_env;
  while (root_env->outer)
    root_env = root_env->outer;
  const auto builtins_env = builtins::make_default_environment(); // must outlive the loop
  for (auto &[name, val] : builtins_env->bindings)
    root_env->set(name, val);
  EXPECT_EQ(std::get<int64_t>(ev->run(restored).v), 42);

  // An s-expression script's snapshot has no dialect, as before clew.
  parse_options classic;
  classic.step_tokens = 2;
  auto other = ev->create_state(std::string("(set x 20) (+ x 22)"), nullptr, classic);
  ev->step(other);
  ASSERT_TRUE(other.reading);
  auto &other_node = ctx.root()("__es_reading_sexp__");
  encode_evaluator_state(other_node, other);
  EXPECT_EQ(other_node.findDescendant("reading.dialect"), nullptr);
  EXPECT_EQ(decode_evaluator_state(other_node).reading->options().dialect, text_dialect::sexp);
}

TEST_F(EvaluatorStateCodecTest, PausedState) {
  // Run a program partially (10 steps of a loop)
  auto state =
      ev->create_state(std::string("(begin (set sum 0) (set i 0) "
                                   "(while (< i 100) (begin (set sum (+ sum i)) (set i (+ i 1)))) "
                                   "sum)"));
  ev->run(state, 10); // 10 steps only
  ASSERT_FALSE(state.done);

  auto &node = ctx.root()("__es_paused__");
  encode_evaluator_state(node, state);
  auto restored = decode_evaluator_state(node);

  EXPECT_FALSE(restored.done);
  EXPECT_FALSE(restored.stack.empty());

  // The restored state should have a frame stack
  EXPECT_EQ(restored.stack.size(), state.stack.size());
}

TEST_F(EvaluatorStateCodecTest, PausedLoopResumesWithItsVariables) {
  // The loop's frames and the global scope are one walk (MC.2): its frames still share the scope
  // that sum and i live in, so the resumed loop goes on from where it was. Before, each frame's
  // scope decoded as a copy, and the loop's changes never reached the frame that reads sum.
  auto state =
      ev->create_state(std::string("(begin (set sum 0) (set i 0) "
                                   "(while (< i 100) (begin (set sum (+ sum i)) (set i (+ i 1)))) "
                                   "sum)"));
  ev->run(state, 40);
  ASSERT_FALSE(state.done);
  auto &node = ctx.root()("__es_paused_loop__");
  encode_evaluator_state(node, state);
  EXPECT_EQ(node("__one_walk__").value(), "1");
  evaluator_state restored = decode_evaluator_state(node);
  for (const eval_frame &f : restored.stack)
    EXPECT_EQ(f.env, restored.global_env);
  // Rebound once, though every frame reaches the global scope: the stdlib scope past it is left
  // as it was, not made its own outer scope.
  const environment_ptr natives = builtins::make_default_environment();
  rebind_natives(restored, natives);
  ASSERT_TRUE(natives->outer);
  EXPECT_EQ(natives->outer->outer, nullptr);
  stackless_evaluator ev2(builtins::make_default_environment());
  EXPECT_EQ(to_string(ev2.run(restored)), "4950");
}

TEST_F(EvaluatorStateCodecTest, PauseResumeProducesCorrectResult) {
  // Pause/resume test using deep nested arithmetic. A loop that changes its variables across
  // frames resumes too, since a snapshot keeps the scopes its frames share
  // (PausedLoopResumesWithItsVariables, SharedScopes).
  auto state = ev->create_state(std::string("(+ 1 2 3 4 5 6 7 8 9 10)"));

  // Run 3 steps — enough to start arg evaluation but not finish
  ev->run(state, 3);
  if (state.done) {
    EXPECT_EQ(std::get<int64_t>(state.result.v), 55);
    return;
  }

  // Serialize
  auto &node = ctx.root()("__es_resume__");
  encode_evaluator_state(node, state);
  auto restored = decode_evaluator_state(node);

  // Re-register builtins in ALL environment chains
  auto builtins_env = builtins::make_default_environment();
  auto patch_env = [&](environment_ptr env) {
    if (!env)
      return;
    while (env->outer)
      env = env->outer;
    for (auto &[name, val] : builtins_env->bindings)
      env->set(name, val);
  };
  patch_env(restored.global_env);
  for (auto &frame : restored.stack) {
    patch_env(frame.env);
    patch_env(frame.extra_env);
  }

  // Resume with a new evaluator
  auto ev2 = std::make_unique<stackless_evaluator>(builtins::make_default_environment());
  ev2->run(restored);
  ASSERT_TRUE(restored.done);
  EXPECT_EQ(std::get<int64_t>(restored.result.v), 55);
}

TEST_F(EvaluatorStateCodecTest, AnAndRestoredMidWayGoesOnFromItsNextArgument) {
  // Stopped inside (and ...), with arguments still to evaluate: the frame's phase (and_next)
  // round-trips, and the restored run still stops at the falsy argument.
  auto state = ev->create_state(std::string("(and 1 (+ 1 1) 3 nil (error \"never\"))"));
  bool inside = false;
  while (!inside && !ev->step(state))
    for (const eval_frame &f : state.stack)
      inside = inside || (f.phase == eval_phase::and_next && f.index >= 1);
  ASSERT_TRUE(inside);
  ASSERT_FALSE(state.done);
  auto &node = ctx.root()("__es_and__");
  encode_evaluator_state(node, state);
  auto restored = decode_evaluator_state(node);
  bool phase_kept = false;
  for (const eval_frame &f : restored.stack)
    phase_kept = phase_kept || f.phase == eval_phase::and_next;
  EXPECT_TRUE(phase_kept);
  auto builtins_env = builtins::make_default_environment();
  auto patch_env = [&](environment_ptr env) {
    if (!env)
      return;
    while (env->outer)
      env = env->outer;
    for (auto &[name, val] : builtins_env->bindings)
      env->set(name, val);
  };
  patch_env(restored.global_env);
  for (auto &frame : restored.stack) {
    patch_env(frame.env);
    patch_env(frame.extra_env);
  }
  auto ev2 = std::make_unique<stackless_evaluator>(builtins::make_default_environment());
  ev2->run(restored);
  ASSERT_TRUE(restored.done);
  EXPECT_EQ(to_string(restored.result), "#f");
}

TEST_F(EvaluatorStateCodecTest, AnOuterAssignmentRestoredMidWayWritesTheEnclosingScope) {
  // Stopped inside (<<- n ...) in a function, its value still being evaluated: the frame's phase
  // (set_outer_value) round-trips, and the restored run assigns the global n the caller reads.
  auto state = ev->create_state(
      std::string("(begin (set n 1) (defun bump () (<<- n (+ n (begin 1)))) (bump) n)"));
  bool inside = false;
  while (!inside && !ev->step(state))
    for (const eval_frame &f : state.stack)
      inside = inside || f.phase == eval_phase::set_outer_value;
  ASSERT_TRUE(inside);
  ASSERT_FALSE(state.done);
  auto &node = ctx.root()("__es_assign_outer__");
  encode_evaluator_state(node, state);
  // The decoded global scope binds bump, whose closure captures that scope: decode in a context
  // whose registry frees the cycle once `restored` is gone (made before it, so it outlives it).
  cycle_registry_ptr registry = make_cycle_registry();
  exec_context decode_ctx;
  decode_ctx.registry = registry.get();
  auto restored = decode_evaluator_state(node, &decode_ctx);
  bool phase_kept = false;
  for (const eval_frame &f : restored.stack)
    phase_kept = phase_kept || f.phase == eval_phase::set_outer_value;
  EXPECT_TRUE(phase_kept);
  auto builtins_env = builtins::make_default_environment();
  auto patch_env = [&](environment_ptr env) {
    if (!env)
      return;
    while (env->outer)
      env = env->outer;
    for (auto &[name, val] : builtins_env->bindings)
      env->set(name, val);
  };
  patch_env(restored.global_env);
  for (auto &frame : restored.stack) {
    patch_env(frame.env);
    patch_env(frame.extra_env);
  }
  auto ev2 = std::make_unique<stackless_evaluator>(builtins::make_default_environment());
  ev2->run(restored);
  ASSERT_TRUE(restored.done);
  EXPECT_EQ(to_string(restored.result), "2");
}

TEST_F(EvaluatorStateCodecTest, WithMacros) {
  auto state = ev->create_state(std::string("(begin "
                                            "  (defmacro double-it (x) (* x 2)) "
                                            "  (double-it 21))"));
  ev->run(state);
  ASSERT_TRUE(state.done);
  EXPECT_EQ(std::get<int64_t>(state.result.v), 42);

  auto &node = ctx.root()("__es_macros__");
  encode_evaluator_state(node, state);
  auto restored = decode_evaluator_state(node);

  EXPECT_TRUE(restored.done);
  EXPECT_EQ(std::get<int64_t>(restored.result.v), 42);
  EXPECT_EQ(restored.user_macros.size(), 1u);
  EXPECT_TRUE(restored.user_macros.count("double-it"));
}

// ===========================================================================
// What a process's parts share, after a snapshot and a restore (Stage M's codec part, MC.1;
// docs/STATE_EXEC_THREADED.md 4.20). A process's frames, its global scope and its signal
// handlers hold the same scopes; a restored process must too, or a change made through one of
// them is lost to the others.
// ===========================================================================

namespace {

// `script` on the default builtins, stepped until `stop` holds (or it finished).
template <class Stop>
evaluator_state stepped_until(stackless_evaluator &ev, const std::string &script, Stop stop) {
  evaluator_state st = ev.create_state(script);
  while (!stop(st) && !ev.step(st)) {
  }
  return st;
}

bool inside_a_call(const evaluator_state &st) {
  return std::any_of(st.stack.begin(), st.stack.end(),
                     [](const eval_frame &f) { return f.function_body; });
}

bool inside_a_loop(const evaluator_state &st) {
  return std::any_of(st.stack.begin(), st.stack.end(), [](const eval_frame &f) {
    return f.phase == eval_phase::while_cond || f.phase == eval_phase::while_body;
  });
}

// A process holding `st`, snapshotted at `node` (encode_process).
void snapshot_of(cvc::state &node, evaluator_state st,
                 const std::map<std::string, value_t> &handlers = {}) {
  const process_ptr p = make_process();
  p->state = std::move(st);
  for (const auto &[sig, handler] : handlers)
    p->signal_handlers[sig] = handler;
  encode_process(node, *p);
}

} // namespace

// FM-1: a process paused inside a function that changes a global, snapshotted and restored: the
// frame that called the function then reads the change. (`set` binds in the innermost scope, so
// a function changes a global through what the global holds, here a dict.) The function's scope
// must extend the same global scope as its caller's frame. Each frame's scope chain decoded as a
// copy of its own before (MC.2), so the caller read the copy's 0.
TEST(SharedScopes, TheCallerReadsWhatAFunctionChangedAfterARestore) {
  cvc::app app;
  stackless_evaluator ev(builtins::make_default_environment());
  evaluator_state st = stepped_until(ev,
                                     "(set counter (dict)) (set-attr counter \"n\" 0) "
                                     "(defun bump () (begin (set i 0) "
                                     "  (while (< i 20) (set i (+ i 1))) "
                                     "  (set-attr counter \"n\" 1))) "
                                     "(bump) (get-attr counter \"n\")",
                                     inside_a_call);
  ASSERT_FALSE(st.done);
  ASSERT_TRUE(inside_a_call(st));
  cvc::state &node = cvc::state::instance(app)("snap");
  snapshot_of(node, std::move(st));

  scheduler sched;
  const int pid = sched.restore(node, builtins::make_default_environment());
  sched.run();
  const std::optional<value_t> result = sched.get_result(pid);
  ASSERT_TRUE(result);
  EXPECT_EQ(to_string(*result), "1");
}

// The same with a binding: frames that share the global scope, paused while an inner one has
// still to `set` a global that an outer one reads next.
TEST(SharedScopes, AFrameReadsTheGlobalAnInnerFrameSetAfterARestore) {
  cvc::app app;
  stackless_evaluator ev(builtins::make_default_environment());
  evaluator_state st = stepped_until(
      ev, "(set g 0) (+ (begin (set i 0) (while (< i 20) (set i (+ i 1))) (set g 1) 0) g)",
      inside_a_loop);
  ASSERT_FALSE(st.done);
  ASSERT_TRUE(inside_a_loop(st));
  cvc::state &node = cvc::state::instance(app)("snap");
  snapshot_of(node, std::move(st));

  scheduler sched;
  const int pid = sched.restore(node, builtins::make_default_environment());
  sched.run();
  const std::optional<value_t> result = sched.get_result(pid);
  ASSERT_TRUE(result);
  EXPECT_EQ(to_string(*result), "1");
}

// A signal handler that closes over the global scope (it calls a closure made there), restored
// with the process: the closure's scope is the restored global scope, so the program reads what
// the handler changed. The handlers were a walk of their own before (MC.2), so the closure's
// scope decoded as a copy, which rebind_natives does not reach either (it binds the natives
// again in the global scope's chain and the frames').
TEST(SharedScopes, ASignalHandlerKeepsTheGlobalScopeItClosesOver) {
  cvc::app app;
  stackless_evaluator ev(builtins::make_default_environment());
  evaluator_state st =
      stepped_until(ev,
                    "(set flags (dict)) (set-attr flags \"hit\" 0) (set i 0) "
                    "(while (and (< i 2000) (= (get-attr flags \"hit\") 0)) (set i (+ i 1))) "
                    "(get-attr flags \"hit\")",
                    inside_a_loop);
  ASSERT_FALSE(st.done);
  ASSERT_TRUE(inside_a_loop(st));
  const value_t on_hit =
      ev.evaluate(parse("(lambda () (set-attr flags \"hit\" 1))"), st.global_env);
  ASSERT_EQ(std::get<closure_ptr>(on_hit.v)->env_snapshot, st.global_env);
  // The handler is (apply <the closure> (list)): a form's head must be a name, and the closure
  // value, an argument, evaluates to itself.
  const value_t call =
      make_list({value_t{symbol{"apply"}}, on_hit, make_list({value_t{symbol{"list"}}})});
  cvc::state &node = cvc::state::instance(app)("snap");
  snapshot_of(node, std::move(st), {{"SIGUSR1", call}});

  const process_ptr back = decode_process(node);
  const value_t &handler = back->signal_handlers.at("SIGUSR1");
  ASSERT_TRUE(std::holds_alternative<list_ptr>(handler.v));
  const value_t &called = std::get<list_ptr>(handler.v)->at(1);
  ASSERT_TRUE(std::holds_alternative<closure_ptr>(called.v));
  EXPECT_EQ(std::get<closure_ptr>(called.v)->env_snapshot, back->state.global_env);

  scheduler sched;
  const int pid = sched.restore(node, builtins::make_default_environment());
  ASSERT_TRUE(sched.send_signal(pid, "SIGUSR1"));
  sched.run();
  const std::optional<value_t> result = sched.get_result(pid);
  ASSERT_TRUE(result) << sched.get_exit_error(pid).value_or("(no exit error)");
  EXPECT_EQ(to_string(*result), "1");
}

namespace {

// A context to decode in, whose registry frees what the decoded closures close into cycles (a
// defun's scope binds the function) once the decoded values are gone: make it before them.
struct decode_context {
  cycle_registry_ptr registry = make_cycle_registry();
  exec_context ctx;
  decode_context() { ctx.registry = registry.get(); }
};

// The paths under `node` whose last name is `name`.
std::vector<std::string> paths_named(cvc::state &node, const std::string &name) {
  const std::size_t prefix = node.fullName().size() + 1;
  std::vector<std::string> out;
  for (const std::string &full : node.children()) {
    const std::string path = full.substr(prefix);
    if (path == name || (path.size() > name.size() && path.ends_with("." + name)))
      out.push_back(path);
  }
  return out;
}

} // namespace

// A list a function was passed, restored: the caller's global and the function's parameter are
// one list, so the caller reads what the function set in it. The function's scope chain reaches
// the list twice (its parameter, then the global), and it was written twice before (MC.2).
TEST(SharedScopes, AListAFunctionWasPassedIsTheCallersAfterARestore) {
  cvc::app app;
  stackless_evaluator ev(builtins::make_default_environment());
  evaluator_state st = stepped_until(ev,
                                     "(set xs (list 0 0)) "
                                     "(defun mark (lst) (begin (set i 0) "
                                     "  (while (< i 20) (set i (+ i 1))) "
                                     "  (set-nth lst 0 1))) "
                                     "(mark xs) (car xs)",
                                     inside_a_call);
  ASSERT_FALSE(st.done);
  ASSERT_TRUE(inside_a_call(st));
  cvc::state &node = cvc::state::instance(app)("snap");
  snapshot_of(node, std::move(st));
  {
    decode_context dc;
    const process_ptr back = decode_process(node, &dc.ctx);
    const auto body = std::find_if(back->state.stack.begin(), back->state.stack.end(),
                                   [](const eval_frame &f) { return f.function_body; });
    ASSERT_NE(body, back->state.stack.end());
    const value_t *lst = body->env->lookup("lst");
    const value_t *xs = back->state.global_env->lookup("xs");
    ASSERT_TRUE(lst && xs);
    EXPECT_EQ(std::get<list_ptr>(lst->v), std::get<list_ptr>(xs->v));
    EXPECT_EQ(body->env->outer, back->state.global_env);
  }

  scheduler sched;
  const int pid = sched.restore(node, builtins::make_default_environment());
  sched.run();
  const std::optional<value_t> result = sched.get_result(pid);
  ASSERT_TRUE(result);
  EXPECT_EQ(to_string(*result), "1");
}

// A process's snapshot is one walk: one __envs__ table and one __spill__ table, both under the
// process's node, which says so; none under its parts.
TEST(SharedScopes, AProcessSnapshotHasOneEnvsTableAndOneSpillTable) {
  cvc::app app;
  stackless_evaluator ev(builtins::make_default_environment());
  // deep is 12 lists deep, more than a stretch of the walk (8), so part of it spills.
  const std::string deep = std::string(12, '(') + "1" + std::string(12, ')');
  evaluator_state st = stepped_until(ev,
                                     "(set deep (quote " + deep +
                                         ")) "
                                         "(defun f (x) (begin (set i 0) "
                                         "  (while (< i 20) (set i (+ i 1))) x)) "
                                         "(f deep)",
                                     inside_a_call);
  ASSERT_FALSE(st.done);
  const value_t get_deep = ev.evaluate(parse("(lambda () deep)"), st.global_env);
  const value_t handler =
      make_list({value_t{symbol{"apply"}}, get_deep, make_list({value_t{symbol{"list"}}})});
  cvc::state &node = cvc::state::instance(app)("snap");
  snapshot_of(node, std::move(st), {{"SIGUSR1", handler}});

  EXPECT_EQ(node("__one_walk__").value(), "1");
  EXPECT_EQ(paths_named(node, "__envs__"), std::vector<std::string>{"__envs__"});
  EXPECT_EQ(paths_named(node, "__spill__"), std::vector<std::string>{"__spill__"});
  EXPECT_EQ(paths_named(node, "__one_walk__"), std::vector<std::string>{"__one_walk__"});

  scheduler sched;
  const int pid = sched.restore(node, builtins::make_default_environment());
  sched.run();
  const std::optional<value_t> result = sched.get_result(pid);
  ASSERT_TRUE(result);
  EXPECT_EQ(to_string(*result), deep);
}

// ===========================================================================
// A snapshot written before it was one walk still decodes (MC.2).
// ===========================================================================

namespace {

// What encode_process wrote at b02b33470, before a snapshot was one walk, as cvc::state::json()
// writes it (one entry per line here): a process paused inside the second call of
//   (defun add3 (a b c) (+ a b c)) (+ (add3 1 2 3) (add3 4 5 6))
// run on the builtins' native functions alone (no stdlib scope, which every walk copied), with
// the SIGUSR1 handler (quote (((((((((1)))))))))), deep enough to spill. Each part is a walk of
// its own, with its tables under it.
const char *const kOldProcessSnapshot =
    R"json({
"__type__":"process",
"gid":"",
"limits.heap_check_steps":"4096",
"limits.max_alloc_bytes":"16777216",
"limits.max_memory":"0",
"limits.max_message_bytes":"0",
"limits.max_messages":"0",
"limits.max_step_time":"0",
"limits.max_steps":"0",
"limits.max_time":"0",
"name":"old-format",
"owner":"codec-test",
"parent_pid":"-1",
"priority":"0",
"root_path":"",
"signal_handlers.__entries__.000000.__key__":"SIGUSR1",
"signal_handlers.__entries__.000000.__val__.__elems__.000000":"quote",
"signal_handlers.__entries__.000000.__val__.__elems__.000000.__type__":"symbol",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.000000":"0",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.000000.__type__":"spill_ref",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.__len__":"1",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.000000.__type__":"list",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.__len__":"1",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.000000.__type__":"list",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.000000.__elems__.000000.__elems__.000000.__elems__.__len__":"1",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.000000.__elems__.000000.__elems__.000000.__type__":"list",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.000000.__elems__.000000.__elems__.__len__":"1",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.000000.__elems__.000000.__type__":"list",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.000000.__elems__.__len__":"1",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.000000.__type__":"list",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__elems__.__len__":"1",
"signal_handlers.__entries__.000000.__val__.__elems__.000001.__type__":"list",
"signal_handlers.__entries__.000000.__val__.__elems__.__len__":"2",
"signal_handlers.__entries__.000000.__val__.__type__":"list",
"signal_handlers.__entries__.__len__":"1",
"signal_handlers.__spill__.000000.__elems__.000000.__elems__.000000.__elems__.000000":"1",
"signal_handlers.__spill__.000000.__elems__.000000.__elems__.000000.__elems__.000000.__type__":"int",
"signal_handlers.__spill__.000000.__elems__.000000.__elems__.000000.__elems__.__len__":"1",
"signal_handlers.__spill__.000000.__elems__.000000.__elems__.000000.__type__":"list",
"signal_handlers.__spill__.000000.__elems__.000000.__elems__.__len__":"1",
"signal_handlers.__spill__.000000.__elems__.000000.__type__":"list",
"signal_handlers.__spill__.000000.__elems__.__len__":"1",
"signal_handlers.__spill__.000000.__type__":"list",
"signal_handlers.__spill__.__len__":"1",
"signal_handlers.__type__":"dict",
"state.__type__":"evaluator_state",
"state.done":"0",
"state.global_env":"0",
"state.global_env.__envs__.000000.__bindings__.000000.__key__":"add3",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000000":"+",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000000.__type__":"symbol",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000001":"a",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000001.__type__":"symbol",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000002":"b",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000002.__type__":"symbol",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000003":"c",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000003.__type__":"symbol",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.__len__":"4",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__type__":"list",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__body__.__len__":"1",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__env__":"0",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__env__.__type__":"env_ref",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__params__.000000":"a",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__params__.000001":"b",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__params__.000002":"c",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__params__.__len__":"3",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__type__":"closure",
"state.global_env.__envs__.000000.__bindings__.000000.__val__.__variadic__":"0",
"state.global_env.__envs__.000000.__bindings__.__len__":"1",
"state.global_env.__envs__.000000.__outer__":"1",
"state.global_env.__envs__.000000.__outer__.__type__":"env_ref",
"state.global_env.__envs__.000001.__bindings__.__len__":"0",
"state.global_env.__envs__.__len__":"2",
"state.global_env.__type__":"env_ref",
"state.result.__type__":"nil",
"state.root_expr.__elems__.000000":"begin",
"state.root_expr.__elems__.000000.__type__":"symbol",
"state.root_expr.__elems__.000001.__elems__.000000":"defun",
"state.root_expr.__elems__.000001.__elems__.000000.__type__":"symbol",
"state.root_expr.__elems__.000001.__elems__.000001":"add3",
"state.root_expr.__elems__.000001.__elems__.000001.__type__":"symbol",
"state.root_expr.__elems__.000001.__elems__.000002.__elems__.000000":"a",
"state.root_expr.__elems__.000001.__elems__.000002.__elems__.000000.__type__":"symbol",
"state.root_expr.__elems__.000001.__elems__.000002.__elems__.000001":"b",
"state.root_expr.__elems__.000001.__elems__.000002.__elems__.000001.__type__":"symbol",
"state.root_expr.__elems__.000001.__elems__.000002.__elems__.000002":"c",
"state.root_expr.__elems__.000001.__elems__.000002.__elems__.000002.__type__":"symbol",
"state.root_expr.__elems__.000001.__elems__.000002.__elems__.__len__":"3",
"state.root_expr.__elems__.000001.__elems__.000002.__type__":"list",
"state.root_expr.__elems__.000001.__elems__.000003.__elems__.000000":"+",
"state.root_expr.__elems__.000001.__elems__.000003.__elems__.000000.__type__":"symbol",
"state.root_expr.__elems__.000001.__elems__.000003.__elems__.000001":"a",
"state.root_expr.__elems__.000001.__elems__.000003.__elems__.000001.__type__":"symbol",
"state.root_expr.__elems__.000001.__elems__.000003.__elems__.000002":"b",
"state.root_expr.__elems__.000001.__elems__.000003.__elems__.000002.__type__":"symbol",
"state.root_expr.__elems__.000001.__elems__.000003.__elems__.000003":"c",
"state.root_expr.__elems__.000001.__elems__.000003.__elems__.000003.__type__":"symbol",
"state.root_expr.__elems__.000001.__elems__.000003.__elems__.__len__":"4",
"state.root_expr.__elems__.000001.__elems__.000003.__type__":"list",
"state.root_expr.__elems__.000001.__elems__.__len__":"4",
"state.root_expr.__elems__.000001.__type__":"list",
"state.root_expr.__elems__.000002.__elems__.000000":"+",
"state.root_expr.__elems__.000002.__elems__.000000.__type__":"symbol",
"state.root_expr.__elems__.000002.__elems__.000001.__elems__.000000":"add3",
"state.root_expr.__elems__.000002.__elems__.000001.__elems__.000000.__type__":"symbol",
"state.root_expr.__elems__.000002.__elems__.000001.__elems__.000001":"1",
"state.root_expr.__elems__.000002.__elems__.000001.__elems__.000001.__type__":"int",
"state.root_expr.__elems__.000002.__elems__.000001.__elems__.000002":"2",
"state.root_expr.__elems__.000002.__elems__.000001.__elems__.000002.__type__":"int",
"state.root_expr.__elems__.000002.__elems__.000001.__elems__.000003":"3",
"state.root_expr.__elems__.000002.__elems__.000001.__elems__.000003.__type__":"int",
"state.root_expr.__elems__.000002.__elems__.000001.__elems__.__len__":"4",
"state.root_expr.__elems__.000002.__elems__.000001.__type__":"list",
"state.root_expr.__elems__.000002.__elems__.000002.__elems__.000000":"add3",
"state.root_expr.__elems__.000002.__elems__.000002.__elems__.000000.__type__":"symbol",
"state.root_expr.__elems__.000002.__elems__.000002.__elems__.000001":"4",
"state.root_expr.__elems__.000002.__elems__.000002.__elems__.000001.__type__":"int",
"state.root_expr.__elems__.000002.__elems__.000002.__elems__.000002":"5",
"state.root_expr.__elems__.000002.__elems__.000002.__elems__.000002.__type__":"int",
"state.root_expr.__elems__.000002.__elems__.000002.__elems__.000003":"6",
"state.root_expr.__elems__.000002.__elems__.000002.__elems__.000003.__type__":"int",
"state.root_expr.__elems__.000002.__elems__.000002.__elems__.__len__":"4",
"state.root_expr.__elems__.000002.__elems__.000002.__type__":"list",
"state.root_expr.__elems__.000002.__elems__.__len__":"3",
"state.root_expr.__elems__.000002.__type__":"list",
"state.root_expr.__elems__.__len__":"3",
"state.root_expr.__type__":"list",
"state.stack.000000.env":"0",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__key__":"add3",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000000":"+",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000000.__type__":"symbol",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000001":"a",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000001.__type__":"symbol",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000002":"b",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000002.__type__":"symbol",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000003":"c",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000003.__type__":"symbol",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.__len__":"4",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__type__":"list",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__body__.__len__":"1",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__env__":"0",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__env__.__type__":"env_ref",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__params__.000000":"a",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__params__.000001":"b",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__params__.000002":"c",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__params__.__len__":"3",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__type__":"closure",
"state.stack.000000.env.__envs__.000000.__bindings__.000000.__val__.__variadic__":"0",
"state.stack.000000.env.__envs__.000000.__bindings__.__len__":"1",
"state.stack.000000.env.__envs__.000000.__outer__":"1",
"state.stack.000000.env.__envs__.000000.__outer__.__type__":"env_ref",
"state.stack.000000.env.__envs__.000001.__bindings__.__len__":"0",
"state.stack.000000.env.__envs__.__len__":"2",
"state.stack.000000.env.__type__":"env_ref",
"state.stack.000000.expr.__elems__.000000":"begin",
"state.stack.000000.expr.__elems__.000000.__type__":"symbol",
"state.stack.000000.expr.__elems__.000001.__elems__.000000":"defun",
)json"
    R"json("state.stack.000000.expr.__elems__.000001.__elems__.000000.__type__":"symbol",
"state.stack.000000.expr.__elems__.000001.__elems__.000001":"add3",
"state.stack.000000.expr.__elems__.000001.__elems__.000001.__type__":"symbol",
"state.stack.000000.expr.__elems__.000001.__elems__.000002.__elems__.000000":"a",
"state.stack.000000.expr.__elems__.000001.__elems__.000002.__elems__.000000.__type__":"symbol",
"state.stack.000000.expr.__elems__.000001.__elems__.000002.__elems__.000001":"b",
"state.stack.000000.expr.__elems__.000001.__elems__.000002.__elems__.000001.__type__":"symbol",
"state.stack.000000.expr.__elems__.000001.__elems__.000002.__elems__.000002":"c",
"state.stack.000000.expr.__elems__.000001.__elems__.000002.__elems__.000002.__type__":"symbol",
"state.stack.000000.expr.__elems__.000001.__elems__.000002.__elems__.__len__":"3",
"state.stack.000000.expr.__elems__.000001.__elems__.000002.__type__":"list",
"state.stack.000000.expr.__elems__.000001.__elems__.000003.__elems__.000000":"+",
"state.stack.000000.expr.__elems__.000001.__elems__.000003.__elems__.000000.__type__":"symbol",
"state.stack.000000.expr.__elems__.000001.__elems__.000003.__elems__.000001":"a",
"state.stack.000000.expr.__elems__.000001.__elems__.000003.__elems__.000001.__type__":"symbol",
"state.stack.000000.expr.__elems__.000001.__elems__.000003.__elems__.000002":"b",
"state.stack.000000.expr.__elems__.000001.__elems__.000003.__elems__.000002.__type__":"symbol",
"state.stack.000000.expr.__elems__.000001.__elems__.000003.__elems__.000003":"c",
"state.stack.000000.expr.__elems__.000001.__elems__.000003.__elems__.000003.__type__":"symbol",
"state.stack.000000.expr.__elems__.000001.__elems__.000003.__elems__.__len__":"4",
"state.stack.000000.expr.__elems__.000001.__elems__.000003.__type__":"list",
"state.stack.000000.expr.__elems__.000001.__elems__.__len__":"4",
"state.stack.000000.expr.__elems__.000001.__type__":"list",
"state.stack.000000.expr.__elems__.000002.__elems__.000000":"+",
"state.stack.000000.expr.__elems__.000002.__elems__.000000.__type__":"symbol",
"state.stack.000000.expr.__elems__.000002.__elems__.000001.__elems__.000000":"add3",
"state.stack.000000.expr.__elems__.000002.__elems__.000001.__elems__.000000.__type__":"symbol",
"state.stack.000000.expr.__elems__.000002.__elems__.000001.__elems__.000001":"1",
"state.stack.000000.expr.__elems__.000002.__elems__.000001.__elems__.000001.__type__":"int",
"state.stack.000000.expr.__elems__.000002.__elems__.000001.__elems__.000002":"2",
"state.stack.000000.expr.__elems__.000002.__elems__.000001.__elems__.000002.__type__":"int",
"state.stack.000000.expr.__elems__.000002.__elems__.000001.__elems__.000003":"3",
"state.stack.000000.expr.__elems__.000002.__elems__.000001.__elems__.000003.__type__":"int",
"state.stack.000000.expr.__elems__.000002.__elems__.000001.__elems__.__len__":"4",
"state.stack.000000.expr.__elems__.000002.__elems__.000001.__type__":"list",
"state.stack.000000.expr.__elems__.000002.__elems__.000002.__elems__.000000":"add3",
"state.stack.000000.expr.__elems__.000002.__elems__.000002.__elems__.000000.__type__":"symbol",
"state.stack.000000.expr.__elems__.000002.__elems__.000002.__elems__.000001":"4",
"state.stack.000000.expr.__elems__.000002.__elems__.000002.__elems__.000001.__type__":"int",
"state.stack.000000.expr.__elems__.000002.__elems__.000002.__elems__.000002":"5",
"state.stack.000000.expr.__elems__.000002.__elems__.000002.__elems__.000002.__type__":"int",
"state.stack.000000.expr.__elems__.000002.__elems__.000002.__elems__.000003":"6",
"state.stack.000000.expr.__elems__.000002.__elems__.000002.__elems__.000003.__type__":"int",
"state.stack.000000.expr.__elems__.000002.__elems__.000002.__elems__.__len__":"4",
"state.stack.000000.expr.__elems__.000002.__elems__.000002.__type__":"list",
"state.stack.000000.expr.__elems__.000002.__elems__.__len__":"3",
"state.stack.000000.expr.__elems__.000002.__type__":"list",
"state.stack.000000.expr.__elems__.__len__":"3",
"state.stack.000000.expr.__type__":"list",
"state.stack.000000.extra_vals.000000.__elems__.000000":"defun",
"state.stack.000000.extra_vals.000000.__elems__.000000.__type__":"symbol",
"state.stack.000000.extra_vals.000000.__elems__.000001":"add3",
"state.stack.000000.extra_vals.000000.__elems__.000001.__type__":"symbol",
"state.stack.000000.extra_vals.000000.__elems__.000002.__elems__.000000":"a",
"state.stack.000000.extra_vals.000000.__elems__.000002.__elems__.000000.__type__":"symbol",
"state.stack.000000.extra_vals.000000.__elems__.000002.__elems__.000001":"b",
"state.stack.000000.extra_vals.000000.__elems__.000002.__elems__.000001.__type__":"symbol",
"state.stack.000000.extra_vals.000000.__elems__.000002.__elems__.000002":"c",
"state.stack.000000.extra_vals.000000.__elems__.000002.__elems__.000002.__type__":"symbol",
"state.stack.000000.extra_vals.000000.__elems__.000002.__elems__.__len__":"3",
"state.stack.000000.extra_vals.000000.__elems__.000002.__type__":"list",
"state.stack.000000.extra_vals.000000.__elems__.000003.__elems__.000000":"+",
"state.stack.000000.extra_vals.000000.__elems__.000003.__elems__.000000.__type__":"symbol",
"state.stack.000000.extra_vals.000000.__elems__.000003.__elems__.000001":"a",
"state.stack.000000.extra_vals.000000.__elems__.000003.__elems__.000001.__type__":"symbol",
"state.stack.000000.extra_vals.000000.__elems__.000003.__elems__.000002":"b",
"state.stack.000000.extra_vals.000000.__elems__.000003.__elems__.000002.__type__":"symbol",
"state.stack.000000.extra_vals.000000.__elems__.000003.__elems__.000003":"c",
"state.stack.000000.extra_vals.000000.__elems__.000003.__elems__.000003.__type__":"symbol",
"state.stack.000000.extra_vals.000000.__elems__.000003.__elems__.__len__":"4",
"state.stack.000000.extra_vals.000000.__elems__.000003.__type__":"list",
"state.stack.000000.extra_vals.000000.__elems__.__len__":"4",
"state.stack.000000.extra_vals.000000.__type__":"list",
"state.stack.000000.extra_vals.000001.__elems__.000000":"+",
"state.stack.000000.extra_vals.000001.__elems__.000000.__type__":"symbol",
"state.stack.000000.extra_vals.000001.__elems__.000001.__elems__.000000":"add3",
"state.stack.000000.extra_vals.000001.__elems__.000001.__elems__.000000.__type__":"symbol",
"state.stack.000000.extra_vals.000001.__elems__.000001.__elems__.000001":"1",
"state.stack.000000.extra_vals.000001.__elems__.000001.__elems__.000001.__type__":"int",
"state.stack.000000.extra_vals.000001.__elems__.000001.__elems__.000002":"2",
"state.stack.000000.extra_vals.000001.__elems__.000001.__elems__.000002.__type__":"int",
"state.stack.000000.extra_vals.000001.__elems__.000001.__elems__.000003":"3",
"state.stack.000000.extra_vals.000001.__elems__.000001.__elems__.000003.__type__":"int",
"state.stack.000000.extra_vals.000001.__elems__.000001.__elems__.__len__":"4",
"state.stack.000000.extra_vals.000001.__elems__.000001.__type__":"list",
"state.stack.000000.extra_vals.000001.__elems__.000002.__elems__.000000":"add3",
"state.stack.000000.extra_vals.000001.__elems__.000002.__elems__.000000.__type__":"symbol",
"state.stack.000000.extra_vals.000001.__elems__.000002.__elems__.000001":"4",
"state.stack.000000.extra_vals.000001.__elems__.000002.__elems__.000001.__type__":"int",
"state.stack.000000.extra_vals.000001.__elems__.000002.__elems__.000002":"5",
"state.stack.000000.extra_vals.000001.__elems__.000002.__elems__.000002.__type__":"int",
"state.stack.000000.extra_vals.000001.__elems__.000002.__elems__.000003":"6",
"state.stack.000000.extra_vals.000001.__elems__.000002.__elems__.000003.__type__":"int",
"state.stack.000000.extra_vals.000001.__elems__.000002.__elems__.__len__":"4",
"state.stack.000000.extra_vals.000001.__elems__.000002.__type__":"list",
"state.stack.000000.extra_vals.000001.__elems__.__len__":"3",
"state.stack.000000.extra_vals.000001.__type__":"list",
"state.stack.000000.extra_vals.__len__":"2",
"state.stack.000000.index":"1",
"state.stack.000000.phase":"begin_next",
"state.stack.000000.results.000000.__body__.000000.__elems__.000000":"+",
"state.stack.000000.results.000000.__body__.000000.__elems__.000000.__type__":"symbol",
"state.stack.000000.results.000000.__body__.000000.__elems__.000001":"a",
"state.stack.000000.results.000000.__body__.000000.__elems__.000001.__type__":"symbol",
"state.stack.000000.results.000000.__body__.000000.__elems__.000002":"b",
"state.stack.000000.results.000000.__body__.000000.__elems__.000002.__type__":"symbol",
"state.stack.000000.results.000000.__body__.000000.__elems__.000003":"c",
"state.stack.000000.results.000000.__body__.000000.__elems__.000003.__type__":"symbol",
"state.stack.000000.results.000000.__body__.000000.__elems__.__len__":"4",
"state.stack.000000.results.000000.__body__.000000.__type__":"list",
"state.stack.000000.results.000000.__body__.__len__":"1",
"state.stack.000000.results.000000.__env__":"0",
"state.stack.000000.results.000000.__env__.__type__":"env_ref",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__key__":"add3",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000000":"+",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000000.__type__":"symbol",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000001":"a",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000001.__type__":"symbol",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000002":"b",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000002.__type__":"symbol",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000003":"c",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000003.__type__":"symbol",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.__len__":"4",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__type__":"list",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__body__.__len__":"1",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__env__":"0",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__env__.__type__":"env_ref",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__params__.000000":"a",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__params__.000001":"b",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__params__.000002":"c",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__params__.__len__":"3",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__type__":"closure",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.000000.__val__.__variadic__":"0",
"state.stack.000000.results.000000.__envs__.000000.__bindings__.__len__":"1",
"state.stack.000000.results.000000.__envs__.000000.__outer__":"1",
"state.stack.000000.results.000000.__envs__.000000.__outer__.__type__":"env_ref",
"state.stack.000000.results.000000.__envs__.000001.__bindings__.__len__":"0",
"state.stack.000000.results.000000.__envs__.__len__":"2",
"state.stack.000000.results.000000.__params__.000000":"a",
"state.stack.000000.results.000000.__params__.000001":"b",
"state.stack.000000.results.000000.__params__.000002":"c",
"state.stack.000000.results.000000.__params__.__len__":"3",
"state.stack.000000.results.000000.__type__":"closure",
"state.stack.000000.results.000000.__variadic__":"0",
"state.stack.000000.results.__len__":"1",
"state.stack.000001.env":"0",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__key__":"add3",
)json"
    R"json("state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000000":"+",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000000.__type__":"symbol",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000001":"a",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000001.__type__":"symbol",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000002":"b",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000002.__type__":"symbol",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000003":"c",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.000003.__type__":"symbol",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__elems__.__len__":"4",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__body__.000000.__type__":"list",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__body__.__len__":"1",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__env__":"0",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__env__.__type__":"env_ref",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__params__.000000":"a",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__params__.000001":"b",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__params__.000002":"c",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__params__.__len__":"3",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__type__":"closure",
"state.stack.000001.env.__envs__.000000.__bindings__.000000.__val__.__variadic__":"0",
"state.stack.000001.env.__envs__.000000.__bindings__.__len__":"1",
"state.stack.000001.env.__envs__.000000.__outer__":"1",
"state.stack.000001.env.__envs__.000000.__outer__.__type__":"env_ref",
"state.stack.000001.env.__envs__.000001.__bindings__.__len__":"0",
"state.stack.000001.env.__envs__.__len__":"2",
"state.stack.000001.env.__type__":"env_ref",
"state.stack.000001.expr.__elems__.000000":"+",
"state.stack.000001.expr.__elems__.000000.__type__":"symbol",
"state.stack.000001.expr.__elems__.000001.__elems__.000000":"add3",
"state.stack.000001.expr.__elems__.000001.__elems__.000000.__type__":"symbol",
"state.stack.000001.expr.__elems__.000001.__elems__.000001":"1",
"state.stack.000001.expr.__elems__.000001.__elems__.000001.__type__":"int",
"state.stack.000001.expr.__elems__.000001.__elems__.000002":"2",
"state.stack.000001.expr.__elems__.000001.__elems__.000002.__type__":"int",
"state.stack.000001.expr.__elems__.000001.__elems__.000003":"3",
"state.stack.000001.expr.__elems__.000001.__elems__.000003.__type__":"int",
"state.stack.000001.expr.__elems__.000001.__elems__.__len__":"4",
"state.stack.000001.expr.__elems__.000001.__type__":"list",
"state.stack.000001.expr.__elems__.000002.__elems__.000000":"add3",
"state.stack.000001.expr.__elems__.000002.__elems__.000000.__type__":"symbol",
"state.stack.000001.expr.__elems__.000002.__elems__.000001":"4",
"state.stack.000001.expr.__elems__.000002.__elems__.000001.__type__":"int",
"state.stack.000001.expr.__elems__.000002.__elems__.000002":"5",
"state.stack.000001.expr.__elems__.000002.__elems__.000002.__type__":"int",
"state.stack.000001.expr.__elems__.000002.__elems__.000003":"6",
"state.stack.000001.expr.__elems__.000002.__elems__.000003.__type__":"int",
"state.stack.000001.expr.__elems__.000002.__elems__.__len__":"4",
"state.stack.000001.expr.__elems__.000002.__type__":"list",
"state.stack.000001.expr.__elems__.__len__":"3",
"state.stack.000001.expr.__type__":"list",
"state.stack.000001.extra_vals.000000.__elems__.000000":"add3",
"state.stack.000001.extra_vals.000000.__elems__.000000.__type__":"symbol",
"state.stack.000001.extra_vals.000000.__elems__.000001":"1",
"state.stack.000001.extra_vals.000000.__elems__.000001.__type__":"int",
"state.stack.000001.extra_vals.000000.__elems__.000002":"2",
"state.stack.000001.extra_vals.000000.__elems__.000002.__type__":"int",
"state.stack.000001.extra_vals.000000.__elems__.000003":"3",
"state.stack.000001.extra_vals.000000.__elems__.000003.__type__":"int",
"state.stack.000001.extra_vals.000000.__elems__.__len__":"4",
"state.stack.000001.extra_vals.000000.__type__":"list",
"state.stack.000001.extra_vals.000001.__elems__.000000":"add3",
"state.stack.000001.extra_vals.000001.__elems__.000000.__type__":"symbol",
"state.stack.000001.extra_vals.000001.__elems__.000001":"4",
"state.stack.000001.extra_vals.000001.__elems__.000001.__type__":"int",
"state.stack.000001.extra_vals.000001.__elems__.000002":"5",
"state.stack.000001.extra_vals.000001.__elems__.000002.__type__":"int",
"state.stack.000001.extra_vals.000001.__elems__.000003":"6",
"state.stack.000001.extra_vals.000001.__elems__.000003.__type__":"int",
"state.stack.000001.extra_vals.000001.__elems__.__len__":"4",
"state.stack.000001.extra_vals.000001.__type__":"list",
"state.stack.000001.extra_vals.__len__":"2",
"state.stack.000001.index":"1",
"state.stack.000001.phase":"eval_args",
"state.stack.000001.results.000000":"6",
"state.stack.000001.results.000000.__type__":"int",
"state.stack.000001.results.__len__":"1",
"state.stack.000002.env":"0",
"state.stack.000002.env.__envs__.000000.__bindings__.000000.__key__":"a",
"state.stack.000002.env.__envs__.000000.__bindings__.000000.__val__":"4",
"state.stack.000002.env.__envs__.000000.__bindings__.000000.__val__.__type__":"int",
"state.stack.000002.env.__envs__.000000.__bindings__.000001.__key__":"b",
"state.stack.000002.env.__envs__.000000.__bindings__.000001.__val__":"5",
"state.stack.000002.env.__envs__.000000.__bindings__.000001.__val__.__type__":"int",
"state.stack.000002.env.__envs__.000000.__bindings__.000002.__key__":"c",
"state.stack.000002.env.__envs__.000000.__bindings__.000002.__val__":"6",
"state.stack.000002.env.__envs__.000000.__bindings__.000002.__val__.__type__":"int",
"state.stack.000002.env.__envs__.000000.__bindings__.__len__":"3",
"state.stack.000002.env.__envs__.000000.__outer__":"1",
"state.stack.000002.env.__envs__.000000.__outer__.__type__":"env_ref",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__key__":"add3",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__body__.000000.__elems__.000000":"+",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__body__.000000.__elems__.000000.__type__":"symbol",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__body__.000000.__elems__.000001":"a",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__body__.000000.__elems__.000001.__type__":"symbol",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__body__.000000.__elems__.000002":"b",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__body__.000000.__elems__.000002.__type__":"symbol",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__body__.000000.__elems__.000003":"c",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__body__.000000.__elems__.000003.__type__":"symbol",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__body__.000000.__elems__.__len__":"4",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__body__.000000.__type__":"list",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__body__.__len__":"1",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__env__":"1",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__env__.__type__":"env_ref",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__params__.000000":"a",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__params__.000001":"b",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__params__.000002":"c",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__params__.__len__":"3",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__type__":"closure",
"state.stack.000002.env.__envs__.000001.__bindings__.000000.__val__.__variadic__":"0",
"state.stack.000002.env.__envs__.000001.__bindings__.__len__":"1",
"state.stack.000002.env.__envs__.000001.__outer__":"2",
"state.stack.000002.env.__envs__.000001.__outer__.__type__":"env_ref",
"state.stack.000002.env.__envs__.000002.__bindings__.__len__":"0",
"state.stack.000002.env.__envs__.__len__":"3",
"state.stack.000002.env.__type__":"env_ref",
"state.stack.000002.expr.__elems__.000000":"+",
"state.stack.000002.expr.__elems__.000000.__type__":"symbol",
"state.stack.000002.expr.__elems__.000001":"a",
"state.stack.000002.expr.__elems__.000001.__type__":"symbol",
"state.stack.000002.expr.__elems__.000002":"b",
"state.stack.000002.expr.__elems__.000002.__type__":"symbol",
"state.stack.000002.expr.__elems__.000003":"c",
"state.stack.000002.expr.__elems__.000003.__type__":"symbol",
"state.stack.000002.expr.__elems__.__len__":"4",
"state.stack.000002.expr.__type__":"list",
"state.stack.000002.extra_vals.000000":"a",
"state.stack.000002.extra_vals.000000.__type__":"symbol",
"state.stack.000002.extra_vals.000001":"b",
"state.stack.000002.extra_vals.000001.__type__":"symbol",
"state.stack.000002.extra_vals.000002":"c",
"state.stack.000002.extra_vals.000002.__type__":"symbol",
"state.stack.000002.extra_vals.__len__":"3",
"state.stack.000002.function_body":"1",
"state.stack.000002.index":"0",
"state.stack.000002.phase":"eval_args",
"state.stack.000002.results.000000":"4",
"state.stack.000002.results.000000.__type__":"int",
"state.stack.000002.results.__len__":"1",
"state.stack.__len__":"3",
"state.step_count":"31",
"status":"ready",
"uid":"",
"used.accumulated_time":"0",
"used.async_calls":"0",
"used.async_cpu_time":"0",
"used.async_steps":"0",
"used.async_time":"0",
"used.cpu_time_charged":"0",
"used.heap_bytes":"0",
"used.heap_measurements":"0",
"used.message_bytes":"0",
"used.message_count":"0",
"used.steps.async":"0",
"used.steps.data":"0",
"used.steps.eval":"31",
"used.steps.read":"0"
})json";

} // namespace

TEST(OlderSnapshots, AProcessWrittenAsAWalkPerPartStillDecodes) {
  cvc::app app;
  cvc::state &node = cvc::state::instance(app)("old");
  node.json(kOldProcessSnapshot);
  // The older layout: no __one_walk__, and tables under the parts.
  EXPECT_EQ(node.findDescendant("__one_walk__"), nullptr);
  EXPECT_EQ(node.findDescendant("__envs__"), nullptr);
  EXPECT_NE(node.findDescendant("state.stack.000002.env.__envs__"), nullptr);
  EXPECT_NE(node.findDescendant("state.global_env.__envs__"), nullptr);
  EXPECT_NE(node.findDescendant("signal_handlers.__spill__"), nullptr);

  {
    decode_context dc;
    const process_ptr back = decode_process(node, &dc.ctx);
    EXPECT_EQ(back->name, "old-format");
    EXPECT_EQ(back->owner, "codec-test");
    ASSERT_EQ(back->state.stack.size(), 3u);
    EXPECT_TRUE(back->state.stack.back().function_body);
    // What its parts shared decodes as copies, as it always did.
    EXPECT_NE(back->state.stack.front().env, back->state.global_env);
    EXPECT_EQ(to_string(back->signal_handlers.at("SIGUSR1")), "(quote (((((((((1))))))))))");
  }

  scheduler sched;
  const int pid = sched.restore(node, builtins::make_default_environment());
  sched.run();
  const std::optional<value_t> result = sched.get_result(pid);
  ASSERT_TRUE(result);
  EXPECT_EQ(to_string(*result), "21");
}

// ===========================================================================
// Cross-evaluator consistency tests
// ===========================================================================

class CrossEvaluatorTest : public ::testing::Test {
protected:
  std::unique_ptr<evaluator> sync_eval;
  std::unique_ptr<stackless_evaluator> stackless_eval;

  void SetUp() override {
    sync_eval = std::make_unique<evaluator>(builtins::make_default_environment());
    stackless_eval = std::make_unique<stackless_evaluator>(builtins::make_default_environment());
  }

  // Run the same program on both evaluators and compare results
  void expect_consistent(const std::string &program) {
    value_t sync_result = sync_eval->evaluate_script(program);
    value_t stackless_result = stackless_eval->evaluate_script(program);
    EXPECT_TRUE(values_equal(sync_result, stackless_result))
        << "Mismatch for: " << program << "\n  sync:      " << to_string(sync_result)
        << "\n  stackless: " << to_string(stackless_result);
  }

  int64_t sync_int(const std::string &s) {
    return std::get<int64_t>(sync_eval->evaluate_script(s).v);
  }

  int64_t stackless_int(const std::string &s) {
    return std::get<int64_t>(stackless_eval->evaluate_script(s).v);
  }
};

// --- Atoms ---

TEST_F(CrossEvaluatorTest, IntegerLiteral) { expect_consistent("42"); }

TEST_F(CrossEvaluatorTest, DoubleLiteral) { expect_consistent("3.14"); }

TEST_F(CrossEvaluatorTest, StringLiteral) { expect_consistent("\"hello\""); }

TEST_F(CrossEvaluatorTest, NilLiteral) { expect_consistent("nil"); }

TEST_F(CrossEvaluatorTest, TrueLiteral) { expect_consistent("t"); }

// --- Arithmetic ---

TEST_F(CrossEvaluatorTest, Addition) { expect_consistent("(+ 1 2 3)"); }

TEST_F(CrossEvaluatorTest, Subtraction) { expect_consistent("(- 10 3)"); }

TEST_F(CrossEvaluatorTest, Multiplication) { expect_consistent("(* 4 5)"); }

TEST_F(CrossEvaluatorTest, Division) { expect_consistent("(/ 10 3)"); }

TEST_F(CrossEvaluatorTest, NestedArithmetic) { expect_consistent("(+ (* 2 3) (- 10 4))"); }

// --- Comparison ---

TEST_F(CrossEvaluatorTest, LessThan) {
  expect_consistent("(< 1 2)");
  expect_consistent("(< 2 1)");
}

TEST_F(CrossEvaluatorTest, Equality) {
  expect_consistent("(= 5 5)");
  expect_consistent("(= 5 6)");
}

// --- Special forms ---

TEST_F(CrossEvaluatorTest, IfTrue) { expect_consistent("(if t 1 2)"); }

TEST_F(CrossEvaluatorTest, IfFalse) { expect_consistent("(if nil 1 2)"); }

TEST_F(CrossEvaluatorTest, Begin) { expect_consistent("(begin 1 2 3)"); }

TEST_F(CrossEvaluatorTest, SetAndRead) { expect_consistent("(begin (set x 42) x)"); }

TEST_F(CrossEvaluatorTest, Quote) { expect_consistent("(quote (1 2 3))"); }

TEST_F(CrossEvaluatorTest, While) {
  expect_consistent("(begin (set i 0) (set sum 0) "
                    "  (while (< i 5) (begin (set sum (+ sum i)) (set i (+ i 1)))) "
                    "  sum)");
}

TEST_F(CrossEvaluatorTest, For) {
  expect_consistent("(begin (set sum 0) "
                    "  (for x (list 1 2 3 4 5) (set sum (+ sum x))) "
                    "  sum)");
}

// --- Lambda / closures ---

TEST_F(CrossEvaluatorTest, LambdaBasic) {
  // Direct application ((lambda ...) x) is not supported; bind first
  expect_consistent("(begin (set sq (lambda (x) (* x x))) (sq 5))");
}

TEST_F(CrossEvaluatorTest, LambdaClosure) {
  expect_consistent("(begin "
                    "  (set make-adder (lambda (n) (lambda (x) (+ x n)))) "
                    "  (set add5 (make-adder 5)) "
                    "  (add5 10))");
}

// --- Defun ---

TEST_F(CrossEvaluatorTest, DefunRecursive) {
  expect_consistent("(begin "
                    "  (defun fact (n) "
                    "    (if (< n 2) 1 (* n (fact (- n 1))))) "
                    "  (fact 10))");
}

// --- Let ---

TEST_F(CrossEvaluatorTest, LetBasic) { expect_consistent("(let ((a 10) (b 20)) (+ a b))"); }

TEST_F(CrossEvaluatorTest, LetNested) {
  expect_consistent("(let ((x 10)) "
                    "  (let ((y 20)) (+ x y)))");
}

// --- Return ---

TEST_F(CrossEvaluatorTest, Return) {
  expect_consistent("(begin (set f (lambda () (begin (return 42) 99))) (f))");
}

// --- Macros ---

TEST_F(CrossEvaluatorTest, Defmacro) {
  expect_consistent("(begin "
                    "  (defmacro double-it (x) (* x 2)) "
                    "  (double-it 21))");
}

// --- Eval ---

TEST_F(CrossEvaluatorTest, Eval) { expect_consistent("(eval (quote (+ 1 2)))"); }

// --- String operations ---

TEST_F(CrossEvaluatorTest, StrConcat) {
  expect_consistent("(str-concat \"hello\" \" \" \"world\")");
}

// --- List operations ---

TEST_F(CrossEvaluatorTest, CarCdrCons) {
  expect_consistent("(car (list 1 2 3))");
  expect_consistent("(cdr (list 1 2 3))");
}

TEST_F(CrossEvaluatorTest, ListLength) { expect_consistent("(length (list 1 2 3 4))"); }

// --- Dict ---

TEST_F(CrossEvaluatorTest, DictOps) {
  expect_consistent("(begin "
                    "  (set d (dict)) "
                    "  (set-attr d \"key\" 42) "
                    "  (get-attr d \"key\"))");
}

// --- Fibonacci (complex) ---

TEST_F(CrossEvaluatorTest, Fibonacci) {
  EXPECT_EQ(sync_int("(begin "
                     "  (defun fib (n) "
                     "    (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2))))) "
                     "  (fib 10))"),
            55);
  EXPECT_EQ(stackless_int("(begin "
                          "  (defun fib (n) "
                          "    (if (< n 2) n (+ (fib (- n 1)) (fib (- n 2))))) "
                          "  (fib 10))"),
            55);
}

// ===========================================================================
// with-lock in snapshots (docs/STATE_EXEC_LOCKS.md 5.8; locks plan L1.6, L1.7, L1.10): the lock
// phases, the lock_ops marker, the holder refusal, rebind_natives, the wait's handle and the
// remaining timeout.
// ===========================================================================

namespace {

// A sync scheduler with one intrinsics context per program (chroot optional).
struct lock_codec_world {
  cvc::app app;
  cvc::state &tree;
  scheduler sched;
  std::deque<intrinsics_context> contexts;

  lock_codec_world() : tree(cvc::state::instance(app)) { sched.set_watch_root(&tree); }

  environment_ptr natives(const std::string &chroot = "") {
    intrinsics_context &ctx = contexts.emplace_back();
    ctx.sched = &sched;
    ctx.root = &tree;
    if (!chroot.empty())
      apply_chroot(ctx, tree, chroot);
    ctx.proc = make_process();
    environment_ptr env = builtins::make_default_environment();
    register_intrinsics(env, &ctx);
    return env;
  }
  int submit(const std::string &script, environment_ptr env = nullptr) {
    execute_options opts;
    opts.env = env ? env : natives();
    return sched.execute(script, opts);
  }
  template <class Pred> bool step_until(Pred done, double seconds = 10.0) {
    const auto until = std::chrono::steady_clock::now() +
                       std::chrono::milliseconds(static_cast<int>(seconds * 1000));
    while (!done()) {
      if (std::chrono::steady_clock::now() >= until)
        return false;
      if (!sched.step())
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
  }
  process_status status(int pid) { return sched.get_process_info(pid)->status; }
  bool finished(int pid) { return is_finished(status(pid)); }
  std::string waiting_on(int pid) {
    const auto i = sched.get_process_info(pid);
    return i && i->waiting_on ? *i->waiting_on : std::string();
  }
  bool lock_waiting(int pid) {
    return status(pid) == process_status::waiting && waiting_on(pid).rfind("lock ", 0) == 0;
  }
  bool inside(int pid) {
    return status(pid) == process_status::waiting && sched.get_process_info(pid)->locks_held > 0 &&
           waiting_on(pid).rfind("msg ", 0) == 0;
  }
  void send(const std::string &channel) {
    sched.deliver_to_receivers(channel, value_t(std::string("go")));
  }
  std::vector<std::string> held_keys() {
    std::vector<std::string> out;
    for (const lock_info &i : sched.locks()->manager().query("", nullptr, "").held)
      out.push_back(i.key);
    return out;
  }
  // Every node under `node` whose data_object type is `type`.
  std::vector<cvc::state *> data_objects(cvc::state &node, const std::string &type) {
    static const std::string tag = ".__data_type__";
    std::vector<cvc::state *> out;
    for (const std::string &full : node.children())
      if (full.size() > tag.size() &&
          full.compare(full.size() - tag.size(), tag.size(), tag) == 0 &&
          tree(full).value() == type)
        out.push_back(&tree(full.substr(0, full.size() - tag.size())));
    return out;
  }
};

eval_frame lock_frame(eval_phase phase) {
  eval_frame f;
  f.phase = phase;
  f.expr = parse("(with-lock \"k\" 1)");
  f.extra_vals.assign(7, nil_value());
  f.extra_vals.push_back(value_t(int64_t(1))); // the body
  return f;
}

} // namespace

TEST(LockCodec, PhasesRoundTrip) {
  cvc::app app;
  cvc::state &node = cvc::state::instance(app)("snap");
  evaluator_state st;
  st.root_expr = parse("(with-lock \"k\" 1)");
  st.global_env = builtins::make_default_environment();
  st.stack.push_back(lock_frame(eval_phase::lock_enter));
  st.stack.push_back(lock_frame(eval_phase::lock_body));
  for (eval_frame &f : st.stack)
    f.env = st.global_env;
  encode_evaluator_state(node, st);
  const evaluator_state back = decode_evaluator_state(node);
  ASSERT_EQ(back.stack.size(), 2u);
  EXPECT_EQ(back.stack[0].phase, eval_phase::lock_enter);
  EXPECT_EQ(back.stack[1].phase, eval_phase::lock_body);
  EXPECT_EQ(back.stack[1].extra_vals.size(), 8u);
}

TEST(LockCodec, LockOpsDecodesNil) {
  cvc::app app;
  cvc::state &node = cvc::state::instance(app)("snap");
  intrinsics_context ctx;
  const value_t ops = detail::make_lock_ops(&ctx);
  ASSERT_NE(detail::lock_ops_of(ops), nullptr);
  encode_value(node, ops);
  EXPECT_EQ(node("__data_type__").value(), "lock_ops");
  EXPECT_TRUE(node.data().empty()); // no payload: the context pointer isn't written
  EXPECT_TRUE(decode_value(node).is_nil());
  // Inside a list too.
  cvc::state &node2 = cvc::state::instance(app)("snap2");
  encode_value(node2, make_list({value_t(int64_t(1)), ops}));
  const value_t back = decode_value(node2);
  const auto &l = *std::get<list_ptr>(back.v);
  ASSERT_EQ(l.size(), 2u);
  EXPECT_TRUE(l[1].is_nil());
}

// A process with the intrinsics, snapshotted where it never locked, and restored with another
// context's natives: no node holds a lock_ops payload, and the restored with-lock is the
// restoring context's (its chroot names the key).
TEST(LockCodec, NoLockOpsPayload) {
  lock_codec_world w;
  const int pid = w.submit(R"((begin (msg-recv "go") (with-lock "k" (msg-recv "go2"))))");
  ASSERT_TRUE(w.step_until([&] { return w.status(pid) == process_status::waiting; }));
  // (The search finds an encoded lock_ops.)
  encode_value(w.tree("probe"), make_list({detail::make_lock_ops(&w.contexts.front())}));
  ASSERT_EQ(w.data_objects(w.tree("probe"), "lock_ops").size(), 1u);
  cvc::state &node = w.tree("snap");
  ASSERT_TRUE(w.sched.snapshot(pid, node));
  for (cvc::state *n : w.data_objects(node, "lock_ops"))
    EXPECT_TRUE(n->data().empty()) << n->fullName();
  const int r = w.sched.restore(node, w.natives("r2"));
  w.sched.kill(pid);
  // MC.3: it waits again on the key it was parked on, the original context's.
  w.send("go");
  ASSERT_TRUE(w.step_until([&] { return w.inside(r); }));
  EXPECT_EQ(w.held_keys(), (std::vector<std::string>{"r2.k"}));
  w.send(resolve_channel_key("r2", "go2"));
  ASSERT_TRUE(w.step_until([&] { return w.finished(r); }));
  EXPECT_TRUE(w.held_keys().empty());
}

TEST(LockCodec, HolderRefused) {
  lock_codec_world w;
  const int pid = w.submit(R"((with-lock (list "m.n" "k") (msg-recv "go")))");
  ASSERT_TRUE(w.step_until([&] { return w.inside(pid); }));
  cvc::state &node = w.tree("snap");
  try {
    w.sched.snapshot(pid, node);
    ADD_FAILURE() << "a holder was snapshotted";
  } catch (const std::runtime_error &e) {
    EXPECT_EQ(std::string(e.what()),
              "snapshot: process " + std::to_string(pid) + " holds locks: /k, /m.n");
  }
  EXPECT_EQ(node.numChildren(), 0u); // nothing written for the process
  EXPECT_EQ(node.value(), "");
  w.send("go");
  ASSERT_TRUE(w.step_until([&] { return w.finished(pid); }));
}

TEST(LockCodec, RebindReplacesStaleLockOps) {
  lock_codec_world w;
  intrinsics_context stale;
  const environment_ptr natives = w.natives();
  const detail::lock_ops *fresh = detail::lock_ops_of(*natives->lookup("with-lock"));
  ASSERT_NE(fresh, nullptr);
  stackless_evaluator ev(builtins::make_default_environment());
  const value_t closure = ev.evaluate_script("(lambda (k b) 0)");
  struct row {
    const char *name;
    std::optional<value_t> bound; // nullopt: unbound
    bool replaced;
  };
  for (const row &r : {row{"unbound", std::nullopt, true}, row{"nil", nil_value(), true},
                       row{"stale", detail::make_lock_ops(&stale), true},
                       row{"a program's own", closure, false}}) {
    SCOPED_TRACE(r.name);
    evaluator_state st;
    st.global_env = std::make_shared<environment>();
    if (r.bound)
      st.global_env->set("with-lock", *r.bound);
    rebind_natives(st, natives);
    const value_t *now = st.global_env->lookup("with-lock");
    ASSERT_NE(now, nullptr);
    const detail::lock_ops *ops = detail::lock_ops_of(*now);
    if (r.replaced) {
      ASSERT_NE(ops, nullptr);
      EXPECT_EQ(ops->ctx, fresh->ctx);
    } else {
      EXPECT_EQ(ops, nullptr);
      EXPECT_TRUE(std::holds_alternative<closure_ptr>(now->v));
    }
  }
}

// A parked waiter's snapshot writes its wait's handle as nil, in the await frame and in the
// lock_enter frame's slot, with no payload anywhere; restored (L1.10), the copy queues afresh, and
// the original is still queued and granted on release.
TEST(LockCodec, LockWaitHandleEncodesNil) {
  lock_codec_world w;
  const int h = w.submit(R"((with-lock "k" (msg-recv "go")))");
  ASSERT_TRUE(w.step_until([&] { return w.inside(h); }));
  const environment_ptr env = w.natives();
  const int q = w.submit(R"((with-lock "k" "q"))", env);
  ASSERT_TRUE(w.step_until([&] { return w.lock_waiting(q); }));
  cvc::state &node = w.tree("snap");
  ASSERT_TRUE(w.sched.snapshot(q, node));
  EXPECT_TRUE(w.data_objects(node, "lock_wait").empty());
  const process_ptr pp = decode_process(node);
  const auto &st = pp->state.stack;
  ASSERT_GE(st.size(), 2u);
  ASSERT_EQ(st.back().phase, eval_phase::await_call);
  EXPECT_TRUE(st.back().extra_vals.at(0).is_nil()); // the handle
  ASSERT_EQ(st[st.size() - 2].phase, eval_phase::lock_enter);
  EXPECT_TRUE(st[st.size() - 2].extra_vals.at(3).is_nil()); // wait_or_outcome
  const int r = w.sched.restore(node, env);
  ASSERT_TRUE(w.step_until([&] { return w.lock_waiting(r); })); // queued afresh
  EXPECT_TRUE(w.lock_waiting(q));
  EXPECT_EQ(w.sched.locks()->manager().stats().queued, 2u);
  w.send("go");
  ASSERT_TRUE(w.step_until([&] { return w.finished(q) && w.finished(r); }));
  EXPECT_EQ(to_string(*w.sched.get_result(q)), R"("q")");
  EXPECT_EQ(to_string(*w.sched.get_result(r)), R"("q")");
  EXPECT_TRUE(w.sched.locks()->manager().table().empty());
}

TEST(LockCodec, RemainingTimeoutWritten) {
  lock_codec_world w;
  const int h = w.submit(R"((with-lock "k" (msg-recv "go")))");
  ASSERT_TRUE(w.step_until([&] { return w.inside(h); }));
  const int t30 = w.submit(R"((with-lock "k" :timeout 30 1))");
  const int forever = w.submit(R"((with-lock "k" 1))");
  ASSERT_TRUE(w.step_until([&] { return w.lock_waiting(t30) && w.lock_waiting(forever); }));
  const auto timeout_written = [&](int pid) {
    cvc::state &node = w.tree("snap." + std::to_string(pid));
    EXPECT_TRUE(w.sched.snapshot(pid, node));
    const process_ptr pp = decode_process(node);
    const eval_frame &wait = pp->state.stack.back();
    EXPECT_EQ(wait.phase, eval_phase::await_call);
    EXPECT_EQ(wait.extra_lists.size(), 1u);
    return wait.extra_lists.at(0).at(2);
  };
  const value_t left = timeout_written(t30);
  ASSERT_TRUE(std::holds_alternative<double>(left.v)) << to_string(left);
  EXPECT_GT(std::get<double>(left.v), 0.0);
  EXPECT_LE(std::get<double>(left.v), 30.0);
  EXPECT_TRUE(timeout_written(forever).is_nil());
  w.send("go");
  ASSERT_TRUE(w.step_until([&] { return w.finished(t30) && w.finished(forever); }));
}

// ===========================================================================
// The lock phases' fields (docs/STATE_EXEC_LOCKS.md)
// ===========================================================================

// The priority floor (7.2; locks plan L2.6) and whether a host gave it: written beside the
// priority and read back, through a scheduler's snapshot and restore too. A snapshot without them
// (older than the floor, or of a process no scheduler submitted) reads the decoded priority as its
// floor, not an explicit one.
TEST(LockCodec, FloorRoundTrips) {
  cvc::app ctx;
  scheduler sched;
  execute_options explicit_floor;
  explicit_floor.priority = 4;
  explicit_floor.priority_floor = 2;
  const int pid = sched.execute(std::string("(+ 1 2)"), explicit_floor);
  execute_options submit_floor;
  submit_floor.priority = 5;
  const int pid2 = sched.execute(std::string("(+ 1 2)"), submit_floor);

  auto &node = ctx.root()("__floor_explicit__");
  ASSERT_TRUE(sched.snapshot(pid, node));
  EXPECT_EQ(node("priority").value(), "4");
  EXPECT_EQ(node("priority_floor").value(), "2");
  EXPECT_EQ(node("priority_floor_explicit").value(), "1");
  const process_ptr decoded = decode_process(node);
  EXPECT_EQ(decoded->priority, 4);
  EXPECT_EQ(decoded->priority_floor, std::optional<int>(2));
  EXPECT_TRUE(decoded->priority_floor_explicit);
  const int restored = sched.restore(node);
  EXPECT_EQ(sched.get_priority(restored)->floor, 2);

  auto &node2 = ctx.root()("__floor_submit__");
  ASSERT_TRUE(sched.snapshot(pid2, node2));
  EXPECT_EQ(node2("priority_floor").value(), "5");
  EXPECT_EQ(node2("priority_floor_explicit").value(), "0");
  const process_ptr decoded2 = decode_process(node2);
  EXPECT_EQ(decoded2->priority_floor, std::optional<int>(5));
  EXPECT_FALSE(decoded2->priority_floor_explicit);

  // No floor: a process no scheduler submitted writes none, and reads its priority back.
  process_ptr bare = make_process();
  bare->priority = 7;
  auto &node3 = ctx.root()("__floor_none__");
  encode_process(node3, *bare);
  EXPECT_EQ(node3.findDescendant("priority_floor"), nullptr);
  const process_ptr decoded3 = decode_process(node3);
  EXPECT_EQ(decoded3->priority, 7);
  EXPECT_EQ(decoded3->priority_floor, std::optional<int>(7));
  EXPECT_FALSE(decoded3->priority_floor_explicit);
}

// The CBOR codec (value_cbor.h): every data value round-trips with its type; with `symbols` a
// symbol does too (tag 39), and without it (a WebAssembly guest's boundary) it crosses as its text.
TEST(ValueCbor, DataRoundTripsWithItsType) {
  namespace se = cvc::state_exec;
  const se::value_t v = se::make_dict(
      {{"nil", se::value_t()},
       {"t", se::value_t(true)},
       {"i", se::value_t(std::int64_t(-21))},
       {"big", se::value_t(std::int64_t(1) << 40)},
       {"f", se::value_t(2.0)},
       {"s", se::value_t(std::string("text"))},
       {"b", se::make_bytes(std::string("\0\x01\xff", 3))},
       {"sym", se::value_t(se::symbol{"a-symbol"})},
       {"l", se::make_list({se::value_t(std::int64_t(1)), se::make_list({se::value_t(0.5)})})}});
  const se::cbor_options typed{nullptr, /*symbols=*/true};
  const std::string wire = se::encode_cbor(v, typed);
  const se::value_t back = se::decode_cbor(wire, typed);
  EXPECT_EQ(se::encode_cbor(back, typed), wire);
  EXPECT_TRUE(std::holds_alternative<std::int64_t>(se::field(back, "i")->v));
  EXPECT_EQ(std::get<std::int64_t>(se::field(back, "big")->v), std::int64_t(1) << 40);
  EXPECT_TRUE(std::holds_alternative<double>(se::field(back, "f")->v)) << "2.0 stays a float";
  EXPECT_EQ(std::get<se::bytes_value>(se::field(back, "b")->v).data, std::string("\0\x01\xff", 3));
  const se::symbol *sym = std::get_if<se::symbol>(&se::field(back, "sym")->v);
  ASSERT_NE(sym, nullptr);
  EXPECT_EQ(sym->name, "a-symbol");
  EXPECT_TRUE(se::field(back, "nil")->is_nil());

  // Without `symbols`, as a guest reads it: the symbol is its text, and a tag 39 reads as its text.
  const se::value_t sym_v(se::symbol{"x"});
  EXPECT_EQ(se::encode_cbor(sym_v), std::string("\x61x"));
  EXPECT_EQ(se::encode_cbor(sym_v, typed), std::string("\xd8\x27\x61x", 4));
  EXPECT_EQ(std::get<std::string>(se::decode_cbor(std::string("\xd8\x27\x61x", 4)).v), "x");
  EXPECT_THROW(se::decode_cbor(std::string("\xd8\x27\x01", 3), typed), std::invalid_argument)
      << "a symbol's name is text";
}

TEST(ValueCbor, WhatDoesNotCrossIsRefused) {
  namespace se = cvc::state_exec;
  const se::value_t fn(se::native_fn([](std::span<const se::value_t>) { return se::value_t(); }));
  EXPECT_THROW(se::encode_cbor(fn), std::invalid_argument);
  EXPECT_THROW(se::decode_cbor(std::string("\x82\x01", 2)), std::invalid_argument) << "truncated";
  EXPECT_THROW(se::decode_cbor(std::string("\x01\x02", 2)), std::invalid_argument)
      << "bytes after the item";
  EXPECT_THROW(se::decode_cbor(std::string("\xa1\x01\x02", 3)), std::invalid_argument)
      << "a map key that is not text";
}

// ===========================================================================
// Stage M's codec part, MC.3-MC.5 (docs/roadmap/ARIADNE_SHELL_SH17.md section 6;
// state-exec-perf's threaded-impl/SM.md): a parked process restores parked, a process
// snapshotted inside a handler resumes its program, and the rest of what a restore brings back.
// ===========================================================================

namespace {

// An async scheduler on `app`'s tree with the intrinsics bound to a context of its own: the host
// a snapshot is taken from, or restored into.
struct async_world {
  cvc::state &tree;
  async_scheduler sched;
  memory_tracker tracker;
  intrinsics_context ictx;
  environment_ptr env = builtins::make_default_environment();

  explicit async_world(cvc::app &app) : tree(cvc::state::instance(app)) {
    sched.set_watch_root(&tree);
    ictx.sched = &sched;
    ictx.root = &tree;
    ictx.tracker = &tracker;
    register_intrinsics(env, &ictx);
  }
  // Each process gets a global scope of its own over the natives (a process's global scope is the
  // environment it runs with: shared, the processes would share their globals).
  int submit(const std::string &script) {
    execute_options opts;
    opts.env = environment::extend(env);
    return sched.execute(script, opts);
  }
  int restore(cvc::state &node) { return sched.restore(node, env); }
  // Freeze the natives environment, as an app's base is (exec_group): the isolation walk skips a
  // frozen scope, so processes that share only it share nothing. Before any submit.
  void freeze_natives() { env->frozen = true; }
  std::optional<process_status> status(int pid) const {
    const auto i = sched.get_process_info(pid);
    return i ? std::optional<process_status>(i->status) : std::nullopt;
  }
  bool waiting(int pid) const { return status(pid) == process_status::waiting; }
  bool ended(int pid) const {
    const auto s = status(pid);
    return !s || is_finished(*s);
  }
  // Apply what is posted and run what is runnable, `rounds` times: a parked process stays parked.
  void pump(int rounds = 20) {
    for (int i = 0; i < rounds; ++i) {
      sched.drain_ingress();
      sched.sync_run_steps(1000);
    }
  }
  // Pump until `done()`, waiting for timers between runs; false if it never held (a hang guard of
  // 30 s, not a timing check).
  template <class Done> bool pump_until(Done done) {
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (!done()) {
      if (std::chrono::steady_clock::now() > give_up)
        return false;
      sched.drain_ingress();
      if (sched.has_runnable())
        sched.sync_run_steps(1000);
      else
        sched.wait_for_work(0.01);
    }
    return true;
  }
  std::string describe(int pid) const {
    const auto s = status(pid);
    return "pid " + std::to_string(pid) + ": " + (s ? to_string(*s) : "gone") + " " +
           sched.get_exit_error(pid).value_or("");
  }
};

// The list `v` holds, or a failure.
const std::vector<value_t> &items_of(const value_t &v) {
  static const std::vector<value_t> none;
  const auto *l = std::get_if<list_ptr>(&v.v);
  return l && *l ? **l : none;
}

// A number a snapshot node holds, or -1 when it has none.
double number_at(cvc::state &node, const std::string &path) {
  cvc::state *n = node.findDescendant(path);
  return n && !n->value().empty() ? std::stod(n->value()) : -1.0;
}

const char *const kReceiver = "(begin (set m (msg-recv \"k.box\")) (list \"got\" m))";

} // namespace

// PK-1: a process parked in msg-recv, snapshotted and restored, waits again, and the message sent
// afterwards is what msg-recv returns. Before MC.3 restore made it ready, and msg-recv returned
// its nil placeholder.
TEST(ParkedRestore, AReceiverWaitsAgainAndGetsItsMessage) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(kReceiver);
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));

  async_world to(app);
  const int back = to.restore(node);
  to.pump();
  EXPECT_TRUE(to.waiting(back)) << to.describe(back);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.box", value_t(std::string("hello"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  const std::optional<value_t> result = to.sched.get_result(back);
  ASSERT_TRUE(result) << to.describe(back);
  ASSERT_EQ(items_of(*result).size(), 2u) << to_string(*result);
  EXPECT_EQ(to_string(items_of(*result)[1]), "\"hello\"");
  EXPECT_EQ(to.sched.pending_message_count("k.box"), 0u);
  EXPECT_TRUE(to.sched.check_tables());
}

// PK-1 on the synchronous scheduler.
TEST(ParkedRestore, AReceiverWaitsAgainOnTheSyncScheduler) {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  const auto host = [&](scheduler &s, intrinsics_context &ictx) {
    ictx.sched = &s;
    ictx.root = &tree;
    environment_ptr env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
    return env;
  };
  scheduler from;
  intrinsics_context from_ctx;
  execute_options opts;
  opts.env = host(from, from_ctx);
  const int pid = from.execute(std::string(kReceiver), opts);
  from.run(100000); // bounded: unbounded, a run waits for a receiver nothing can wake
  ASSERT_EQ(from.get_process_info(pid)->status, process_status::waiting);
  cvc::state &node = tree("snap");
  ASSERT_TRUE(from.snapshot(pid, node));

  scheduler to;
  intrinsics_context to_ctx;
  const environment_ptr env = host(to, to_ctx);
  const int back = to.restore(node, env);
  to.run(100000);
  ASSERT_TRUE(to.get_process_info(back));
  EXPECT_EQ(to.get_process_info(back)->status, process_status::waiting);
  EXPECT_EQ(to.deliver_to_receivers("k.box", value_t(std::string("hello"))), 1);
  to.run(100000);
  const std::optional<value_t> result = to.get_result(back);
  ASSERT_TRUE(result);
  ASSERT_EQ(items_of(*result).size(), 2u) << to_string(*result);
  EXPECT_EQ(to_string(items_of(*result)[1]), "\"hello\"");
}

// PK-2: a sleep keeps the time it had left. A long one is still asleep after the restore, with at
// most the time it was given left; a short one restored finishes once its time is up.
TEST(ParkedRestore, ASleepKeepsItsTimeLeft) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit("(begin (sleep 1000) \"woke\")");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  const double left = number_at(node, "park.wake_left");
  EXPECT_GT(left, 0.0);
  EXPECT_LE(left, 1000.0);

  async_world to(app);
  const int back = to.restore(node);
  to.pump();
  EXPECT_TRUE(to.waiting(back)) << to.describe(back);
  EXPECT_FALSE(to.sched.has_runnable());

  const int nap = from.submit("(begin (sleep 0.05) \"woke\")");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(nap); })) << from.describe(nap);
  cvc::state &short_node = from.tree("snap_short");
  ASSERT_TRUE(from.sched.snapshot(nap, short_node));
  const int woke = to.restore(short_node);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(woke); })) << to.describe(woke);
  ASSERT_TRUE(to.sched.get_result(woke));
  EXPECT_EQ(to_string(*to.sched.get_result(woke)), "\"woke\"");
}

// PK-3: a channel await with a time limit keeps the time it had left, and still takes the value
// delivered after the restore.
TEST(ParkedRestore, ATimedChannelAwaitKeepsItsDeadline) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit("(begin (set f (dict)) (set-attr f \"__future__\" \"k.f\") "
                              "(set v (await f 1000)) (list \"v\" v))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  const double left = number_at(node, "park.recv_left");
  EXPECT_GT(left, 0.0);
  EXPECT_LE(left, 1000.0);
  ASSERT_NE(node.findDescendant("park.recv_path"), nullptr);
  EXPECT_EQ(node("park")("recv_path").value(), "k.f");

  async_world to(app);
  const int back = to.restore(node);
  to.pump();
  EXPECT_TRUE(to.waiting(back)) << to.describe(back);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.f", value_t(std::string("x"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back)) << to.describe(back);
  const std::vector<value_t> &got = items_of(*to.sched.get_result(back));
  ASSERT_EQ(got.size(), 2u);
  EXPECT_EQ(to_string(got[1]), "\"x\"");

  // A short limit, restored: it runs out, and the await raises TimeoutError.
  const int quick = from.submit("(begin (set f (dict)) (set-attr f \"__future__\" \"k.g\") "
                                "(await f 0.5))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(quick); })) << from.describe(quick);
  cvc::state &quick_node = from.tree("snap_quick");
  ASSERT_TRUE(from.sched.snapshot(quick, quick_node));
  const int timed = to.restore(quick_node);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(timed); })) << to.describe(timed);
  EXPECT_EQ(to.status(timed), process_status::failed);
  EXPECT_NE(to.sched.get_exit_error(timed).value_or("").find("TimeoutError"), std::string::npos)
      << to.describe(timed);
}

// PK-4: a process parked by (await v) until the next frame waits for the restoring scheduler's
// frame boundary (wake_awaiting), then goes on with the value.
TEST(ParkedRestore, AFrameAwaitWaitsForTheNextFrame) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit("(begin (set r (await 42)) (list \"r\" r))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));

  async_world to(app);
  const int back = to.restore(node);
  to.pump();
  EXPECT_TRUE(to.waiting(back)) << to.describe(back);
  EXPECT_EQ(to.sched.awaiting_frame_count(), 1u);
  EXPECT_EQ(to.sched.wake_awaiting(), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back));
  const std::vector<value_t> &got = items_of(*to.sched.get_result(back));
  ASSERT_EQ(got.size(), 2u);
  EXPECT_EQ(to_string(got[1]), "42");
}

// PK-5: a receiver restored where a message already waits on its key takes it at the restore, as
// its msg-recv would have, and the key's queue is empty after.
TEST(ParkedRestore, AReceiverTakesAMessageAlreadyWaitingOnItsKey) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(kReceiver);
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));

  async_world to(app);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.box", value_t(std::string("early"))), 0);
  ASSERT_EQ(to.sched.pending_message_count("k.box"), 1u);
  const int back = to.restore(node);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back));
  const std::vector<value_t> &got = items_of(*to.sched.get_result(back));
  ASSERT_EQ(got.size(), 2u);
  EXPECT_EQ(to_string(got[1]), "\"early\"");
  EXPECT_EQ(to.sched.pending_message_count("k.box"), 0u);
}

// PK-6: an await on an async call is not parked again: its call is gone, so the restored process
// raises when it runs, as before.
TEST(ParkedRestore, AnAwaitOnAnAsyncCallIsNotParkedAgain) {
  cvc::app app;
  async_world from(app);
  async_host host(from.sched, &app);
  register_async_fn(from.env, host, "hold", [](std::span<const value_t>) -> async_kernel {
    return [](async_call &call) -> value_t {
      while (!call.cancelled())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      throw std::runtime_error("hold: cancelled");
    };
  });
  const int pid = from.submit("(begin (set v (await (hold))) v)");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  EXPECT_TRUE(from.sched.kill(pid)); // cancels the call
  host.shutdown();

  async_world to(app);
  const int back = to.restore(node);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  EXPECT_EQ(to.status(back), process_status::failed);
  EXPECT_NE(to.sched.get_exit_error(back).value_or("").find("can't resume"), std::string::npos)
      << to.describe(back);
}

// PK-7: a snapshot written before MC.3 has no park; a parked process restores ready from it, as it
// did, and its msg-recv returns nil.
TEST(ParkedRestore, ASnapshotWithoutAParkRestoresReady) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(kReceiver);
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  node.removeChild("park");
  ASSERT_EQ(node.findDescendant("park"), nullptr);

  async_world to(app);
  const int back = to.restore(node);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back));
  const std::vector<value_t> &got = items_of(*to.sched.get_result(back));
  ASSERT_EQ(got.size(), 2u);
  EXPECT_TRUE(got[1].is_nil());
}

namespace {
// Whether the bottom frame of the process `node` holds runs in a scope binding `name`: a handler
// binds __signal__ (a signal's) or its first parameter (a watch's) there.
bool handler_frame_binds(cvc::state &node, const std::string &name) {
  const process_ptr p = decode_process(node);
  return !p->state.stack.empty() && p->state.stack.front().env &&
         p->state.stack.front().env->bindings.count(name) > 0;
}
} // namespace

// PK-8: a snapshot taken inside a watch handler, restored: the handler finishes and the program it
// interrupted goes on. Before MC.3 the snapshot held the handler's stack alone, so the restored
// process ended with the handler.
TEST(ParkedRestore, ASnapshotInsideAWatchHandlerResumesTheProgram) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(
      "(begin (set flags (dict)) (set-attr flags \"hit\" 0) "
      "(state-watch \"w.x\" (lambda (p v) (begin (set i 0) (while (< i 3000) (set i (+ i 1))) "
      "  (set-attr flags \"hit\" 1)))) "
      "(set n 0) (while (= (get-attr flags \"hit\") 0) (set n (+ n 1))) "
      "(list \"done\" (get-attr flags \"hit\")))");
  for (int i = 0; i < 50; ++i)
    from.sched.sync_step(); // the watch is registered, and the loop runs
  ASSERT_FALSE(from.ended(pid)) << from.describe(pid);
  from.tree("w.x").value(std::string("1"));
  for (int i = 0; i < 3; ++i)
    from.sched.sync_step(); // the change is seen, and the handler runs
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  ASSERT_TRUE(handler_frame_binds(node, "p")) << "not inside the handler";

  async_world to(app);
  const int back = to.restore(node);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back)) << to.describe(back);
  const std::vector<value_t> &got = items_of(*to.sched.get_result(back));
  ASSERT_EQ(got.size(), 2u) << to_string(*to.sched.get_result(back));
  EXPECT_EQ(to_string(got[0]), "\"done\"");
  EXPECT_EQ(to_string(got[1]), "1");
}

// FM-5: a snapshot inside a signal handler, restored: the interrupted program resumes after the
// handler.
TEST(ParkedRestore, ASnapshotInsideASignalHandlerResumesTheProgram) {
  cvc::app app;
  stackless_evaluator ev(builtins::make_default_environment());
  evaluator_state st = stepped_until(ev,
                                     "(set flags (dict)) (set-attr flags \"hit\" 0) (set n 0) "
                                     "(while (= (get-attr flags \"hit\") 0) (set n (+ n 1))) "
                                     "(list \"after\" (get-attr flags \"hit\"))",
                                     inside_a_loop);
  ASSERT_FALSE(st.done);
  const value_t on_signal =
      ev.evaluate(parse("(lambda () (begin (set i 0) (while (< i 3000) (set i (+ i 1))) "
                        "(set-attr flags \"hit\" 1)))"),
                  st.global_env);
  const value_t call =
      make_list({value_t{symbol{"apply"}}, on_signal, make_list({value_t{symbol{"list"}}})});
  async_world from(app);
  cvc::state &first = from.tree("snap0");
  snapshot_of(first, std::move(st), {{"SIGUSR1", call}});
  const int pid = from.restore(first);
  ASSERT_TRUE(from.sched.send_signal(pid, "SIGUSR1"));
  for (int i = 0; i < 3; ++i)
    from.sched.sync_step(); // the handler runs
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  ASSERT_TRUE(handler_frame_binds(node, "__signal__")) << "not inside the handler";

  async_world to(app);
  const int back = to.restore(node);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back)) << to.describe(back);
  // The program's value, not the handler's.
  const std::vector<value_t> &got = items_of(*to.sched.get_result(back));
  ASSERT_EQ(got.size(), 2u) << to_string(*to.sched.get_result(back));
  EXPECT_EQ(to_string(got[0]), "\"after\"");
  EXPECT_EQ(to_string(got[1]), "1");
}

// FM-3: a parked receiver and a sleeper, taken from one scheduler and restored into another: the
// receiver gets its message, and the sleeper still sleeps, with no more time left than it had.
TEST(ParkedRestore, AReceiverAndASleeperTogether) {
  cvc::app app;
  async_world from(app);
  const int receiver = from.submit(kReceiver);
  const int sleeper = from.submit("(begin (sleep 1000) \"woke\")");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(receiver) && from.waiting(sleeper); }));
  cvc::state &rnode = from.tree("snap_r");
  cvc::state &snode = from.tree("snap_s");
  ASSERT_TRUE(from.sched.snapshot(receiver, rnode));
  ASSERT_TRUE(from.sched.snapshot(sleeper, snode));

  async_world to(app);
  const int r = to.restore(rnode);
  const int s = to.restore(snode);
  to.pump();
  EXPECT_TRUE(to.waiting(r)) << to.describe(r);
  EXPECT_TRUE(to.waiting(s)) << to.describe(s);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.box", value_t(std::string("hello"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(r); })) << to.describe(r);
  EXPECT_TRUE(to.waiting(s)) << to.describe(s);
  const double left = number_at(snode, "park.wake_left");
  EXPECT_GT(left, 0.0);
  EXPECT_LE(left, 1000.0);
  EXPECT_TRUE(to.sched.check_tables());
}

// ===========================================================================
// Freezing (MC.3a): a frozen process is never picked; its waits and their wakes go on as they
// would, and it runs once thawed.
// ===========================================================================

namespace {
std::uint64_t steps_of(const async_world &w, int pid) {
  const auto i = w.sched.get_process_info(pid);
  return i ? i->step_count : 0;
}
} // namespace

// FZ-1: a frozen receiver takes the message sent to its key (its wait is still indexed), but does
// not run until it is thawed.
TEST(Freeze, AFrozenReceiverTakesItsMessageAndRunsAtTheThaw) {
  cvc::app app;
  async_world w(app);
  const int pid = w.submit(kReceiver);
  ASSERT_TRUE(w.pump_until([&] { return w.waiting(pid); })) << w.describe(pid);
  ASSERT_TRUE(w.sched.freeze(pid));
  EXPECT_TRUE(w.sched.is_frozen(pid));
  EXPECT_TRUE(w.waiting(pid)); // parked, as it was
  const std::uint64_t steps = steps_of(w, pid);
  EXPECT_EQ(w.sched.deliver_to_receivers("k.box", value_t(std::string("hello"))), 1);
  EXPECT_EQ(w.sched.pending_message_count("k.box"), 0u);
  w.pump();
  EXPECT_EQ(w.status(pid), process_status::ready);
  EXPECT_FALSE(w.sched.has_runnable());
  EXPECT_EQ(steps_of(w, pid), steps);
  EXPECT_FALSE(w.sched.get_result(pid));
  EXPECT_TRUE(w.sched.check_tables());

  ASSERT_TRUE(w.sched.thaw(pid));
  EXPECT_FALSE(w.sched.is_frozen(pid));
  ASSERT_TRUE(w.pump_until([&] { return w.ended(pid); })) << w.describe(pid);
  const std::vector<value_t> &got = items_of(*w.sched.get_result(pid));
  ASSERT_EQ(got.size(), 2u);
  EXPECT_EQ(to_string(got[1]), "\"hello\"");
  EXPECT_TRUE(w.sched.check_tables());
}

// FZ-2: a frozen sleeper whose time comes is readied by its timer, and runs at the thaw.
TEST(Freeze, AFrozenSleeperRunsAtTheThaw) {
  cvc::app app;
  async_world w(app);
  const int pid = w.submit("(begin (sleep 0.3) \"woke\")");
  ASSERT_TRUE(w.pump_until([&] { return w.waiting(pid); })) << w.describe(pid);
  ASSERT_TRUE(w.sched.freeze(pid));
  const std::uint64_t steps = steps_of(w, pid);
  ASSERT_TRUE(w.pump_until([&] { return w.status(pid) == process_status::ready; }))
      << w.describe(pid);
  w.pump();
  EXPECT_EQ(steps_of(w, pid), steps);
  EXPECT_FALSE(w.sched.get_result(pid));
  ASSERT_TRUE(w.sched.thaw(pid));
  ASSERT_TRUE(w.pump_until([&] { return w.ended(pid); })) << w.describe(pid);
  EXPECT_EQ(to_string(*w.sched.get_result(pid)), "\"woke\"");
}

// FZ-3: a frozen ready process is not picked, and runs once thawed.
TEST(Freeze, AFrozenReadyProcessIsNotPicked) {
  cvc::app app;
  async_world w(app);
  const int pid = w.submit("(begin (set i 0) (while (< i 500) (set i (+ i 1))) i)");
  ASSERT_TRUE(w.sched.freeze(pid));
  EXPECT_EQ(w.status(pid), process_status::ready);
  EXPECT_FALSE(w.sched.has_runnable());
  w.pump();
  EXPECT_EQ(steps_of(w, pid), 0u);
  ASSERT_TRUE(w.sched.thaw(pid));
  EXPECT_TRUE(w.sched.has_runnable());
  ASSERT_TRUE(w.pump_until([&] { return w.ended(pid); })) << w.describe(pid);
  EXPECT_EQ(to_string(*w.sched.get_result(pid)), "500");
}

// FZ-4: pause and resume keep their meaning on a frozen process: it runs only once it is both
// resumed and thawed, in either order.
TEST(Freeze, PauseAndResumeKeepTheirMeaning) {
  cvc::app app;
  async_world w(app);
  const char *script = "(begin (set i 0) (while (< i 100) (set i (+ i 1))) i)";
  // Paused, frozen, resumed (still frozen), thawed.
  const int a = w.submit(script);
  ASSERT_TRUE(w.sched.pause(a));
  ASSERT_TRUE(w.sched.freeze(a));
  ASSERT_TRUE(w.sched.resume(a));
  EXPECT_FALSE(w.sched.has_runnable());
  w.pump();
  EXPECT_EQ(steps_of(w, a), 0u);
  ASSERT_TRUE(w.sched.thaw(a));
  ASSERT_TRUE(w.pump_until([&] { return w.ended(a); })) << w.describe(a);
  // Frozen, paused, thawed (still paused), resumed.
  const int b = w.submit(script);
  ASSERT_TRUE(w.sched.freeze(b));
  ASSERT_TRUE(w.sched.pause(b));
  ASSERT_TRUE(w.sched.thaw(b));
  EXPECT_EQ(w.status(b), process_status::paused);
  EXPECT_FALSE(w.sched.has_runnable());
  w.pump();
  EXPECT_EQ(steps_of(w, b), 0u);
  ASSERT_TRUE(w.sched.resume(b));
  ASSERT_TRUE(w.pump_until([&] { return w.ended(b); })) << w.describe(b);
  EXPECT_EQ(to_string(*w.sched.get_result(b)), "100");
  EXPECT_TRUE(w.sched.check_tables());
}

// FZ-5: freeze and thaw refuse what they can't do, and change nothing.
TEST(Freeze, RefusalsChangeNothing) {
  cvc::app app;
  async_world w(app);
  EXPECT_FALSE(w.sched.freeze(999));
  EXPECT_FALSE(w.sched.thaw(999));
  EXPECT_FALSE(w.sched.is_frozen(999));
  const int done = w.submit("1");
  ASSERT_TRUE(w.pump_until([&] { return w.ended(done); }));
  EXPECT_FALSE(w.sched.freeze(done));
  const int live = w.submit("(begin (sleep 1000) 1)");
  EXPECT_FALSE(w.sched.thaw(live));
  ASSERT_TRUE(w.sched.freeze(live));
  EXPECT_FALSE(w.sched.freeze(live)); // already frozen
  EXPECT_TRUE(w.sched.is_frozen(live));
  EXPECT_TRUE(w.sched.check_tables());
}

// FZ-6: a frozen process can be killed, and leaves every index.
TEST(Freeze, AFrozenProcessCanBeKilled) {
  cvc::app app;
  async_world w(app);
  const int parked = w.submit(kReceiver);
  const int ready = w.submit("(begin (set i 0) (while (< i 100) (set i (+ i 1))) i)");
  ASSERT_TRUE(w.pump_until([&] { return w.waiting(parked); })) << w.describe(parked);
  ASSERT_TRUE(w.sched.freeze(parked));
  ASSERT_TRUE(w.sched.freeze(ready));
  EXPECT_TRUE(w.sched.kill(parked));
  EXPECT_TRUE(w.sched.kill(ready));
  EXPECT_EQ(w.status(parked), process_status::killed);
  EXPECT_EQ(w.status(ready), process_status::killed);
  // Ended, it is no longer frozen: nothing to thaw.
  EXPECT_FALSE(w.sched.is_frozen(parked));
  EXPECT_FALSE(w.sched.thaw(parked));
  EXPECT_EQ(w.sched.deliver_to_receivers("k.box", value_t(std::string("x"))), 0);
  EXPECT_TRUE(w.sched.check_tables());
}

// FZ-7: the codec writes a frozen parked process as parked, not frozen: restored, it waits again
// and runs when its message comes.
TEST(Freeze, AFrozenProcessIsWrittenAsItsStatusSays) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(kReceiver);
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  ASSERT_TRUE(from.sched.freeze(pid));
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));

  async_world to(app);
  const int back = to.restore(node);
  EXPECT_FALSE(to.sched.is_frozen(back));
  EXPECT_TRUE(to.waiting(back));
  EXPECT_EQ(to.sched.deliver_to_receivers("k.box", value_t(std::string("hello"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
}

// FZ-8: a move refuses a frozen process, as not ready.
TEST(Freeze, AMoveRefusesAFrozenProcess) {
  cvc::app app;
  async_world w(app);
  const int pid = w.submit("(begin (set i 0) (while (< i 100) (set i (+ i 1))) i)");
  ASSERT_TRUE(w.sched.freeze(pid));
  EXPECT_EQ(w.sched.can_move(pid), move_refusal::not_ready);
}

// FM-9: a family frozen while parked; a message delivered and a timer due during the freeze. Both
// take effect at the thaw, in order, and nothing runs while frozen. In order: a timed receive
// frozen with a message delivered before its deadline takes the message; one whose deadline
// passed before the message came raises TimeoutError, and the message waits on its key.
TEST(Freeze, WakesDuringAFreezeTakeEffectAtTheThawInOrder) {
  cvc::app app;
  async_world w(app);
  // Each is frozen as soon as it parks, before its timer can fall due (0.3 s).
  std::vector<int> family;
  std::vector<std::uint64_t> steps;
  const auto parked_and_frozen = [&](const std::string &script) {
    const int p = w.submit(script);
    EXPECT_TRUE(w.pump_until([&] { return w.waiting(p); })) << w.describe(p);
    EXPECT_TRUE(w.sched.freeze(p));
    family.push_back(p);
    steps.push_back(steps_of(w, p));
    return p;
  };
  const int receiver = parked_and_frozen(kReceiver);
  const int sleeper = parked_and_frozen("(begin (sleep 0.3) \"woke\")");
  const int early = parked_and_frozen("(begin (set f (dict)) (set-attr f \"__future__\" "
                                      "\"k.early\") (await f 1000))");
  const int late = parked_and_frozen("(begin (set f (dict)) (set-attr f \"__future__\" "
                                     "\"k.late\") (await f 0.3))");
  // `early`'s message comes before its deadline, `late`'s after.
  EXPECT_EQ(w.sched.deliver_to_receivers("k.box", value_t(std::string("hello"))), 1);
  EXPECT_EQ(w.sched.deliver_to_receivers("k.early", value_t(std::string("first"))), 1);
  ASSERT_TRUE(w.pump_until([&] {
    return w.status(sleeper) == process_status::ready && w.status(late) == process_status::ready;
  }));
  EXPECT_EQ(w.sched.deliver_to_receivers("k.late", value_t(std::string("too late"))), 0);
  w.pump();
  for (std::size_t i = 0; i < family.size(); ++i) {
    EXPECT_EQ(steps_of(w, family[i]), steps[i]) << "pid " << family[i] << " ran while frozen";
    EXPECT_FALSE(w.sched.get_result(family[i]));
  }
  EXPECT_FALSE(w.sched.has_runnable());

  for (int p : family)
    ASSERT_TRUE(w.sched.thaw(p));
  ASSERT_TRUE(w.pump_until([&] {
    return std::all_of(family.begin(), family.end(), [&](int p) { return w.ended(p); });
  }));
  EXPECT_EQ(to_string(items_of(*w.sched.get_result(receiver))[1]), "\"hello\"");
  EXPECT_EQ(to_string(*w.sched.get_result(sleeper)), "\"woke\"");
  ASSERT_TRUE(w.sched.get_result(early)) << w.describe(early);
  EXPECT_EQ(to_string(*w.sched.get_result(early)), "\"first\"");
  EXPECT_EQ(w.status(late), process_status::failed);
  EXPECT_NE(w.sched.get_exit_error(late).value_or("").find("TimeoutError"), std::string::npos);
  EXPECT_EQ(w.sched.pending_message_count("k.late"), 1u);
  EXPECT_TRUE(w.sched.check_tables());
}

// ===========================================================================
// Watches and pending signals (MC.4).
// ===========================================================================

namespace {
// A program that watches w.y and has a signal handler set it a flag, parks on k.go, then waits for
// both flags and returns them, with the id of a second watch it registers after the wake.
const char *const kWatcher =
    "(begin (set flags (dict)) (set-attr flags \"watch\" 0) (set-attr flags \"sig\" 0) "
    "(state-watch \"w.y\" (lambda (p v) (set-attr flags \"watch\" 1))) "
    "(msg-recv \"k.go\") "
    "(while (or (= (get-attr flags \"watch\") 0) (= (get-attr flags \"sig\") 0)) (set n 0)) "
    "(list (get-attr flags \"watch\") (get-attr flags \"sig\") (state-watch \"w.z\" "
    "(lambda (p v) 0))))";

// `pid` from `from`, parked, written at `node` with a SIGUSR1 handler that sets the "sig" flag, the
// signal pending, and (with `event`) its first watch's event pending. No program can register a
// signal handler, so the snapshot is decoded, given one and written again.
void watcher_snapshot(async_world &from, int pid, cvc::state &node, bool event) {
  cvc::state &first = from.tree("snap_first");
  ASSERT_TRUE(from.sched.snapshot(pid, first));
  const process_ptr p = decode_process(first);
  ASSERT_EQ(p->watch_handlers.size(), 1u);
  p->signal_handlers["SIGUSR1"] = parse("(set-attr flags \"sig\" 1)");
  p->pending_signals.push_back("SIGUSR1");
  if (event)
    p->pending_watch_events.push_back({p->watch_handlers.begin()->first});
  encode_process(node, *p);
}
} // namespace

// WS-1, WS-2, FM-4: watches, a pending signal and a pending watch event are kept, and delivered
// after the restore once the process runs.
TEST(WatchRestore, WatchesAndPendingSignalsAreDeliveredAfterTheRestore) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(kWatcher);
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  watcher_snapshot(from, pid, node, /*event=*/true);

  async_world to(app);
  const int back = to.restore(node);
  to.pump();
  EXPECT_TRUE(to.waiting(back)) << to.describe(back);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back)) << to.describe(back);
  const std::vector<value_t> &got = items_of(*to.sched.get_result(back));
  ASSERT_EQ(got.size(), 3u) << to_string(*to.sched.get_result(back));
  EXPECT_EQ(to_string(got[0]), "1"); // the pending event's handler ran
  EXPECT_EQ(to_string(got[1]), "1"); // the pending signal's handler ran
}

// WS-1: a restored watch fires on a change made after the restore.
TEST(WatchRestore, ARestoredWatchSeesALaterChange) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(kWatcher);
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  watcher_snapshot(from, pid, node, /*event=*/false);

  async_world to(app);
  const int back = to.restore(node);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  to.pump(); // the signal's handler runs; the program waits for the watch
  EXPECT_FALSE(to.ended(back)) << to.describe(back);
  to.tree("w.y").value(std::string("changed"));
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  const std::vector<value_t> &got = items_of(*to.sched.get_result(back));
  ASSERT_EQ(got.size(), 3u);
  EXPECT_EQ(to_string(got[0]), "1");
}

// WS-3: next_watch_id is kept: a watch registered after the restore gets the next id, not one a
// restored watch has.
TEST(WatchRestore, TheNextWatchIdIsKept) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(kWatcher);
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  watcher_snapshot(from, pid, node, /*event=*/true);

  async_world to(app);
  const int back = to.restore(node);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  const std::vector<value_t> &got = items_of(*to.sched.get_result(back));
  ASSERT_EQ(got.size(), 3u);
  EXPECT_EQ(to_string(got[2]), "2");
}

// WS-4: a chrooted process's watch resolves under the restoring tree's node at its root_path.
TEST(WatchRestore, AChrootedWatchResolvesUnderItsRoot) {
  cvc::app app;
  async_world from(app);
  const int pid =
      from.submit("(begin (set flags (dict)) (set-attr flags \"watch\" 0) "
                  "(state-watch \"x\" (lambda (p v) (set-attr flags \"watch\" 1))) "
                  "(msg-recv \"k.go\") (while (= (get-attr flags \"watch\") 0) (set n 0)) "
                  "(get-attr flags \"watch\"))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &first = from.tree("snap_first");
  ASSERT_TRUE(from.sched.snapshot(pid, first));
  const process_ptr p = decode_process(first);
  p->root_path = "docs.a"; // as a chrooted context's process has it
  cvc::state &node = from.tree("snap");
  encode_process(node, *p);

  async_world to(app);
  const int back = to.restore(node);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  to.pump();
  to.tree("x").value(std::string("outside the root")); // not its node
  to.pump();
  EXPECT_FALSE(to.ended(back)) << to.describe(back);
  to.tree("docs.a.x").value(std::string("inside"));
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  EXPECT_EQ(to_string(*to.sched.get_result(back)), "1");
}

// WS-5: a snapshot written before MC.4 has no watches, and restores without them, as before.
TEST(WatchRestore, ASnapshotWithoutWatchesRestoresWithNone) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(kWatcher);
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  node.removeChild("watches");
  node.removeChild("next_watch_id");
  const process_ptr p = decode_process(node);
  EXPECT_TRUE(p->watch_handlers.empty());
  EXPECT_EQ(p->next_watch_id, 1);
}

// ===========================================================================
// Classes and generators (MC.5).
// ===========================================================================

namespace {
const char *const kClasses = "(defclass Point (init (self x y) (begin (set-attr self \"x\" x) "
                             "(set-attr self \"y\" y) self)) "
                             "  (sum (self) (+ (get-attr self \"x\") (get-attr self \"y\")))) "
                             "(defclass Point3 Point (z (self) 7)) "
                             "(set p (Point 1 2)) (set q (Point3 3 4)) ";
} // namespace

// UC-1, UC-2, UC-3, FM-6: classes and their instances, restored: the methods work, (Name ...)
// constructs, and a subclass that defines no init inherits its parent's.
TEST(ClassRestore, InstancesAndClassesWorkAfterTheRestore) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(std::string(kClasses) +
                              "(msg-recv \"k.go\") "
                              "(list (send p \"sum\") (send q \"sum\") (send q \"z\") "
                              "  (send (Point 10 20) \"sum\") (send (Point3 5 6) \"sum\"))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));

  async_world to(app);
  const int back = to.restore(node);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back)) << to.describe(back);
  const std::vector<value_t> &got = items_of(*to.sched.get_result(back));
  ASSERT_EQ(got.size(), 5u) << to_string(*to.sched.get_result(back));
  EXPECT_EQ(to_string(got[0]), "3");
  EXPECT_EQ(to_string(got[1]), "7");
  EXPECT_EQ(to_string(got[2]), "7");
  EXPECT_EQ(to_string(got[3]), "30");
  EXPECT_EQ(to_string(got[4]), "11");
}

// UC-6: the class a restored instance holds, the class its constructor makes instances of and the
// one Name.__cls_dict__ names are one dict.
TEST(ClassRestore, TheClassIsOneDict) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(std::string(kClasses) + "(msg-recv \"k.go\")");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  decode_context dc;
  const process_ptr p = decode_process(node, &dc.ctx);
  const value_t *point = p->state.global_env->lookup("Point");
  const value_t *cls = p->state.global_env->lookup("Point.__cls_dict__");
  const value_t *inst = p->state.global_env->lookup("p");
  ASSERT_TRUE(point && cls && inst);
  const auto *fn = std::get_if<native_fn>(&point->v);
  ASSERT_NE(fn, nullptr);
  const auto *ctor = fn->target<detail::class_constructor>();
  ASSERT_NE(ctor, nullptr);
  EXPECT_EQ(ctor->cls_dict, std::get<dict_ptr>(cls->v));
  const ordered_map &fields = *std::get<dict_ptr>(inst->v);
  ASSERT_FALSE(fields.empty());
  ASSERT_EQ(fields.front().first, "__class__");
  EXPECT_EQ(std::get<dict_ptr>(fields.front().second.v), std::get<dict_ptr>(cls->v));
}

// UC-4, FM-6: a closure generator refuses the snapshot, naming where it is.
TEST(ClassRestore, AGeneratorRefusesTheSnapshotByName) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit("(begin (set g (generator (lambda () (begin (yield 1) (yield 2))))) "
                              "(msg-recv \"k.go\") (next g))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  try {
    from.sched.snapshot(pid, node);
    ADD_FAILURE() << "the snapshot was taken";
  } catch (const std::runtime_error &e) {
    const std::string what = e.what();
    EXPECT_NE(what.find("generator"), std::string::npos) << what;
    EXPECT_NE(what.find("'g'"), std::string::npos) << what;
    EXPECT_NE(what.find("process " + std::to_string(pid)), std::string::npos) << what;
  }
}

// UC-5: a process inside (for x (range n) ...) restores, and its loop goes on from where it was:
// each of 0..5 is added once (a loop started over adds 0..2 again, one that ended stops at 3).
TEST(ClassRestore, ARangeLoopGoesOnFromWhereItWas) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit("(begin (set acc (dict)) (set-attr acc \"s\" 0) "
                              "(for i (range 0 6) (begin (if (= i 3) (msg-recv \"k.go\") nil) "
                              "  (set-attr acc \"s\" (+ (get-attr acc \"s\") i)))) "
                              "(get-attr acc \"s\"))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));

  async_world to(app);
  const int back = to.restore(node);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back)) << to.describe(back);
  EXPECT_EQ(to_string(*to.sched.get_result(back)), "15");
}

// ===========================================================================
// Review fixes (PR A's reviews).
// ===========================================================================

// A process parked inside a call that runs as deep-data work (a method send calls, apply) is
// written cut back to that call, which runs again: it carries no park. With one, the restore
// parked it, and the message delivered went into the call's arguments ((send w "hello")).
TEST(ParkedRestore, AReceiverInsideACallRunAsDataWorkRunsTheCallAgain) {
  cvc::app app;
  const char *const scripts[] = {
      "(begin (defclass W (run (self) (msg-recv \"k.box\"))) (list \"got\" (send (W) \"run\")))",
      "(list \"got\" (apply (lambda () (msg-recv \"k.box\")) (list)))"};
  for (std::size_t i = 0; i < std::size(scripts); ++i) {
    const char *script = scripts[i];
    async_world from(app);
    const int pid = from.submit(script);
    ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
    cvc::state &node = from.tree("snap_data_work_" + std::to_string(i));
    ASSERT_TRUE(from.sched.snapshot(pid, node));
    EXPECT_EQ(node.findDescendant("park"), nullptr) << script;

    async_world to(app);
    const int back = to.restore(node);
    ASSERT_TRUE(to.pump_until([&] { return to.waiting(back); })) << to.describe(back);
    EXPECT_EQ(to.sched.deliver_to_receivers("k.box", value_t(std::string("hello"))), 1);
    ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
    ASSERT_TRUE(to.sched.get_result(back)) << script << ": " << to.describe(back);
    const std::vector<value_t> &got = items_of(*to.sched.get_result(back));
    ASSERT_EQ(got.size(), 2u) << script;
    EXPECT_EQ(to_string(got[1]), "\"hello\"") << script;
  }
}

// A class dict that has exactly a built-in exception class's shape while its inherited init is
// still to be made is the program's own class, not the built-in. The reader relinked it to the
// built-in before (freeing the copy the inherited init was then written into), so the restored
// program's class was the read-only built-in.
TEST(ClassRestore, AClassShapedLikeABuiltinStaysTheProgramsOwn) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit("(begin (defclass ValueError Exception) "
                              "(del-attr ValueError.__cls_dict__ \"finalize\") "
                              "(msg-recv \"k.go\") "
                              "(set-attr ValueError.__cls_dict__ \"x\" 1) "
                              "(get-attr ValueError.__cls_dict__ \"x\"))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  async_world to(app);
  const int back = to.restore(node);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back)) << to.describe(back);
  EXPECT_EQ(to_string(*to.sched.get_result(back)), "1");
}

// A class dict holding its own constructor is written (the native refers back to it), not
// refused as a dict that contains itself.
TEST(ClassRestore, AClassDictHoldingItsOwnConstructor) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit("(begin (defclass P (m (self) 7)) "
                              "(set-attr P.__cls_dict__ \"make\" P) (msg-recv \"k.go\") "
                              "(send (apply (get-attr P.__cls_dict__ \"make\") (list)) \"m\"))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_NO_THROW(from.sched.snapshot(pid, node));
  async_world to(app);
  const int back = to.restore(node);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back)) << to.describe(back);
  EXPECT_EQ(to_string(*to.sched.get_result(back)), "7");
}

// A class native whose class is not a dict (here another class native, which would recurse once
// per level) is refused as corrupt.
TEST(ClassRestore, AClassNativeWithoutADictIsRefused) {
  cvc::app app;
  cvc::state &node = cvc::state::instance(app)("bad");
  node("__type__").value(std::string("class_ctor"));
  node("__class__")("__type__").value(std::string("class_ctor"));
  node("__class__")("__class__")("__type__").value(std::string("dict"));
  try {
    decode_value(node);
    ADD_FAILURE() << "decoded";
  } catch (const std::runtime_error &e) {
    // Refused at the inner native, before reading it (and its own, and so on, a native stack frame
    // a level): not at the end, as a constructor whose class is a native.
    EXPECT_NE(std::string(e.what()).find("a class native's class is a class_ctor"),
              std::string::npos)
        << e.what();
  }
}

// A built-in class's constructor bound to another name is written (and comes back); bound to
// its own name it is the environment's.
TEST(ClassRestore, ABuiltinClassBoundToAnotherName) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit("(begin (set E ValueError) (msg-recv \"k.go\") "
                              "(try (raise (E \"boom\")) (catch (ValueError e) \"caught\")))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  async_world to(app);
  const int back = to.restore(node);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back)) << to.describe(back);
  EXPECT_EQ(to_string(*to.sched.get_result(back)), "\"caught\"");
}

// A range held by a for loop and by a binding is one generator after the restore: the binding
// sees what the loop took.
TEST(ClassRestore, ARangeHeldTwiceIsOneGenerator) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit("(begin (set g (range 0 6)) (set acc (dict)) (set-attr acc \"s\" 0) "
                              "(for i g (begin (if (= i 3) (msg-recv \"k.go\") nil) "
                              "  (set-attr acc \"s\" (+ (get-attr acc \"s\") i)))) "
                              "(list (get-attr acc \"s\") (next g)))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  async_world to(app);
  const int back = to.restore(node);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back)) << to.describe(back);
  const std::vector<value_t> &got = items_of(*to.sched.get_result(back));
  ASSERT_EQ(got.size(), 2u) << to_string(*to.sched.get_result(back));
  EXPECT_EQ(to_string(got[0]), "15");
  EXPECT_TRUE(got[1].is_nil()) << to_string(got[1]);
}

// A watch whose node changed between the snapshot and the restore sees the change, even where the
// restoring scheduler's poll would not read it again until another write (it already polls that
// root for another watcher).
TEST(WatchRestore, AChangeBeforeTheRestoreIsDelivered) {
  cvc::app app;
  async_world from(app);
  const int pid =
      from.submit("(begin (set flags (dict)) (set-attr flags \"watch\" 0) "
                  "(state-watch \"w.before\" (lambda (p v) (set-attr flags \"watch\" 1))) "
                  "(msg-recv \"k.go\") (while (= (get-attr flags \"watch\") 0) (set n 0)) "
                  "(get-attr flags \"watch\"))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  from.tree("w.before").value(std::string("changed after the snapshot"));

  async_world to(app);
  const int other = to.submit("(begin (state-watch \"w.other\" (lambda (p v) 0)) "
                              "(msg-recv \"k.never\"))");
  ASSERT_TRUE(to.pump_until([&] { return to.waiting(other); }));
  to.pump(); // its root's changes are counted and seen
  const int back = to.restore(node);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  EXPECT_EQ(to_string(*to.sched.get_result(back)), "1");
}

// A chrooted process's watches need the restoring scheduler's watch root to find its root in:
// restored with none, they would resolve under whatever root is set later, outside the chroot.
// Refused, on both schedulers, with nothing restored.
TEST(WatchRestore, AChrootedWatchNeedsAWatchRoot) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit("(begin (state-watch \"x\" (lambda (p v) 0)) (msg-recv \"k.go\"))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); })) << from.describe(pid);
  cvc::state &first = from.tree("snap_first");
  ASSERT_TRUE(from.sched.snapshot(pid, first));
  const process_ptr p = decode_process(first);
  p->root_path = "docs.a";
  cvc::state &node = from.tree("snap");
  encode_process(node, *p);

  async_scheduler bare; // no watch root
  EXPECT_THROW(bare.restore(node, builtins::make_default_environment()), std::invalid_argument);
  EXPECT_EQ(bare.process_count(), 0);
  scheduler bare_sync;
  EXPECT_THROW(bare_sync.restore(node, builtins::make_default_environment()),
               std::invalid_argument);
  EXPECT_EQ(bare_sync.process_count(), 0);
}

// The sync scheduler's restore delivers a watched value that changed since the snapshot too.
TEST(WatchRestore, AChangeBeforeTheRestoreIsDeliveredOnTheSyncScheduler) {
  cvc::app app;
  cvc::state &tree = cvc::state::instance(app);
  const auto host = [&](scheduler &s, intrinsics_context &ictx) {
    s.set_watch_root(&tree);
    ictx.sched = &s;
    ictx.root = &tree;
    environment_ptr env = builtins::make_default_environment();
    register_intrinsics(env, &ictx);
    return env;
  };
  scheduler from;
  intrinsics_context from_ctx;
  execute_options opts;
  opts.env = host(from, from_ctx);
  const int pid = from.execute(
      std::string("(begin (set flags (dict)) (set-attr flags \"watch\" 0) "
                  "(state-watch \"w.sbefore\" (lambda (p v) (set-attr flags \"watch\" 1))) "
                  "(msg-recv \"k.go\") (while (= (get-attr flags \"watch\") 0) (set n 0)) "
                  "(get-attr flags \"watch\"))"),
      opts);
  from.run(100000);
  ASSERT_EQ(from.get_process_info(pid)->status, process_status::waiting);
  cvc::state &node = tree("snap");
  ASSERT_TRUE(from.snapshot(pid, node));
  tree("w.sbefore").value(std::string("changed after the snapshot"));

  scheduler to;
  intrinsics_context to_ctx;
  const environment_ptr env = host(to, to_ctx);
  const int back = to.restore(node, env);
  EXPECT_EQ(to.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  to.run(100000); // bounded: without the event, the loop would not end
  const std::optional<value_t> result = to.get_result(back);
  ASSERT_TRUE(result) << to_string(to.get_process_info(back)->status);
  EXPECT_EQ(to_string(*result), "1");
}

// An inherited init or finalize whose class reference names something that is not a dict (a
// list, here) is corrupt: refused, not made with no class.
TEST(ClassRestore, AnInheritedMethodWhoseClassIsNotADictIsRefused) {
  cvc::app app;
  cvc::state &node = cvc::state::instance(app)("bad");
  node("__type__").value(std::string("list"));
  cvc::state &items = node("__elems__");
  items("__len__").value(std::string("2"));
  cvc::state &shared = cvc::state_list(items).at(0);
  shared("__type__").value(std::string("list"));
  shared("__shared__").value(std::string("0"));
  (void)cvc::state_list(shared("__elems__"));
  cvc::state &inherited = cvc::state_list(items).at(1);
  inherited("__type__").value(std::string("class_inherited"));
  inherited("__name__").value(std::string("init"));
  inherited("__super__")("__type__").value(std::string("shared_ref"));
  inherited("__super__").value(std::string("0"));
  try {
    decode_value(node);
    ADD_FAILURE() << "decoded";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("whose class is a list"), std::string::npos) << e.what();
  }
}

// ===========================================================================
// Families (MC.6): several processes snapshotted as one walk, with the messages waiting on their
// keys, checked against the processes outside them, and restored frozen.
// ===========================================================================

namespace {
// A world's processes `pids`, waiting.
bool all_waiting(const async_world &w, const std::vector<int> &pids) {
  return std::all_of(pids.begin(), pids.end(), [&](int p) { return w.waiting(p); });
}
bool all_ended(const async_world &w, const std::vector<int> &pids) {
  return std::all_of(pids.begin(), pids.end(), [&](int p) { return w.ended(p); });
}
// An environment builder for `to`: its own natives, for every member.
restore_env_fn natives_of(async_world &to) {
  return [&to](const process &) { return restore_env{to.env, nullptr, nullptr}; };
}
std::vector<std::string> items_text(const value_t &v) {
  std::vector<std::string> out;
  for (const value_t &x : items_of(v))
    out.push_back(to_string(x));
  return out;
}
} // namespace

// FM-2: a fork family snapshotted together. Parent and child still share the list and the
// closure-captured scope they shared, and each keeps its own global scope.
TEST(Family, AForkFamilyKeepsWhatItShared) {
  cvc::app app;
  async_world from(app);
  // box: a closure over a let scope; (box v) stores v there, (box -1) reads it.
  const int parent = from.submit(
      "(begin (set shared (list 0)) "
      "(set box (let ((cell (list 0))) (lambda (v) (if (< v 0) (car cell) (set-nth cell 0 v))))) "
      "(set mine \"parent\") (set child (fork)) "
      "(if (= child 0) "
      "  (begin (msg-recv \"fam.c\") (set-nth shared 0 1) (box 7) (set mine \"child\") mine) "
      "  (begin (msg-recv \"fam.p\") (list (car shared) (box -1) mine))))");
  ASSERT_TRUE(from.pump_until([&] { return from.sched.process_count() == 2; }));
  std::vector<int> family;
  for (const process_info &i : from.sched.list_processes())
    family.push_back(i.pid);
  ASSERT_EQ(family.size(), 2u);
  ASSERT_TRUE(from.pump_until([&] { return all_waiting(from, family); }));
  cvc::state &node = from.tree("snap");
  const family_check check = from.sched.snapshot_family(family, node, {{"fam"}});
  ASSERT_TRUE(check.ok()) << check.message;
  std::vector<std::weak_ptr<environment>> decoded_globals;
  {
    // The decode makes one scope of the let scope both members' box closes over, and gives each
    // member a global scope of its own. Decoded in a context whose registry frees the cycle a
    // global scope and its box close (global -> box -> let scope -> global) once both are gone.
    decode_context dc;
    const decoded_family d = decode_family(node, &dc.ctx);
    ASSERT_EQ(d.members.size(), 2u);
    for (const process_ptr &m : d.members)
      decoded_globals.push_back(m->state.global_env);
    EXPECT_NE(d.members[0]->state.global_env, d.members[1]->state.global_env);
    const auto scope_of = [](const process &p) -> const environment * {
      const value_t *b = p.state.global_env ? p.state.global_env->lookup("box") : nullptr;
      const closure_ptr *c = b ? std::get_if<closure_ptr>(&b->v) : nullptr;
      return c && *c ? (*c)->env_snapshot.get() : nullptr;
    };
    ASSERT_NE(scope_of(*d.members[0]), nullptr);
    EXPECT_EQ(scope_of(*d.members[0]), scope_of(*d.members[1]));
  }
  for (const std::weak_ptr<environment> &g : decoded_globals)
    EXPECT_TRUE(g.expired()); // not leaked in a cycle

  async_world to(app);
  const family_restored back = to.sched.restore_family(node, natives_of(to));
  ASSERT_TRUE(back.ok()) << back.refused;
  ASSERT_EQ(back.pids, family); // kept
  for (int p : back.pids)
    ASSERT_TRUE(to.sched.thaw(p));
  EXPECT_EQ(to.sched.deliver_to_receivers("fam.c", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back.pids[1]); })) << to.describe(back.pids[1]);
  EXPECT_EQ(to.sched.deliver_to_receivers("fam.p", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(parent); })) << to.describe(parent);
  // The child's change to the shared list and to the shared closure's scope, and the parent's own
  // global.
  EXPECT_EQ(items_text(*to.sched.get_result(parent)),
            (std::vector<std::string>{"1", "7", "\"parent\""}));
  EXPECT_TRUE(to.sched.check_tables());
}

// FM-3 (the family form), FA-3: a parked receiver and a sleeper, restored together and frozen:
// nothing runs until they are thawed, then the receiver gets its message and the sleeper wakes.
TEST(Family, ARestoredFamilyIsFrozenUntilThawed) {
  cvc::app app;
  async_world from(app);
  const int receiver = from.submit("(begin (set m (msg-recv \"fam.box\")) (list \"got\" m))");
  const int sleeper = from.submit("(begin (sleep 0.5) \"woke\")");
  const std::vector<int> family{receiver, sleeper};
  ASSERT_TRUE(from.pump_until([&] { return all_waiting(from, family); }));
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot_family(family, node, {{"fam"}}).ok());
  // The sleeper's time left is written: more than nothing, no more than it asked for.
  const double left = number_at(cvc::state_list(node("processes")).at(1), "park.wake_left");
  EXPECT_GT(left, 0.0);
  EXPECT_LE(left, 0.5);

  async_world to(app);
  const family_restored back = to.sched.restore_family(node, natives_of(to));
  ASSERT_TRUE(back.ok()) << back.refused;
  for (int p : back.pids)
    EXPECT_TRUE(to.sched.is_frozen(p));
  EXPECT_EQ(to.sched.deliver_to_receivers("fam.box", value_t(std::string("hello"))), 1);
  to.pump();
  EXPECT_FALSE(to.sched.get_result(receiver));
  EXPECT_FALSE(to.sched.has_runnable());
  for (int p : back.pids)
    ASSERT_TRUE(to.sched.thaw(p));
  ASSERT_TRUE(to.pump_until([&] { return all_ended(to, back.pids); }));
  EXPECT_EQ(items_text(*to.sched.get_result(receiver))[1], "\"hello\"");
  EXPECT_EQ(to_string(*to.sched.get_result(sleeper)), "\"woke\"");
}

// FM-7: pids kept in a fresh scheduler, and new pids come after them; refused when one is taken,
// with nothing restored; remapped, the map is returned.
TEST(Family, PidsAreKeptOrRemapped) {
  cvc::app app;
  async_world from(app);
  for (int i = 0; i < 4; ++i)
    from.submit("1"); // pids 1-4, ended
  const int a = from.submit(kReceiver);
  const int b = from.submit(kReceiver);
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(a) && from.waiting(b); }));
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot_family(std::vector<int>{a, b}, node, {}).ok());

  async_world kept(app);
  const family_restored k = kept.sched.restore_family(node, natives_of(kept));
  ASSERT_TRUE(k.ok()) << k.refused;
  EXPECT_EQ(k.pids, (std::vector<int>{a, b}));
  EXPECT_EQ(k.pid_map.at(a), a);
  EXPECT_GT(kept.submit("1"), b); // the pid source drew past them
  EXPECT_TRUE(kept.sched.check_tables());

  const std::size_t before = kept.sched.process_count();
  const family_restored taken = kept.sched.restore_family(node, natives_of(kept));
  EXPECT_FALSE(taken.ok());
  EXPECT_NE(taken.refused.find("taken"), std::string::npos) << taken.refused;
  EXPECT_EQ(kept.sched.process_count(), before);

  const family_restored r = kept.sched.restore_family(node, natives_of(kept), family_pids::remap);
  ASSERT_TRUE(r.ok()) << r.refused;
  // A pid the pid source can't draw past is refused, with nothing restored.
  cvc::state_list(node("processes")).at(0)("pid").value(std::string("2147483647"));
  async_world top(app);
  const family_restored at_max = top.sched.restore_family(node, natives_of(top));
  EXPECT_FALSE(at_max.ok());
  EXPECT_NE(at_max.refused.find("can't be kept"), std::string::npos) << at_max.refused;
  EXPECT_EQ(top.sched.process_count(), 0);
  ASSERT_EQ(r.pids.size(), 2u);
  EXPECT_EQ(r.pid_map.at(a), r.pids[0]);
  EXPECT_EQ(r.pid_map.at(b), r.pids[1]);
  EXPECT_NE(r.pids[0], a);
  EXPECT_TRUE(kept.sched.check_tables());
}

// FM-8: a member with an async call in flight, or holding a lock: the family is refused, naming
// it, and every member is unchanged.
TEST(Family, AMemberThatCantMoveRefusesTheFamily) {
  cvc::app app;
  async_world w(app);
  async_host host(w.sched, &app);
  register_async_fn(w.env, host, "hold", [](std::span<const value_t>) -> async_kernel {
    return [](async_call &call) -> value_t {
      while (!call.cancelled())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
      throw std::runtime_error("hold: cancelled");
    };
  });
  const int calm = w.submit(kReceiver);
  const int calling = w.submit("(begin (set v (await (hold))) v)");
  const int holding = w.submit("(with-lock \"fam.lock\" (msg-recv \"fam.go\"))");
  ASSERT_TRUE(w.pump_until([&] { return all_waiting(w, {calm, calling, holding}); }));
  const int queued = w.submit("(with-lock \"fam.lock\" 1)"); // waits for holding's lock
  ASSERT_TRUE(w.pump_until([&] { return w.waiting(queued); }));
  cvc::state &node = w.tree("snap");
  const family_check call = w.sched.snapshot_family(std::vector<int>{calm, calling}, node, {});
  EXPECT_EQ(call.what, move_refusal::async_call);
  EXPECT_EQ(call.pid, calling);
  EXPECT_NE(call.message.find("async call"), std::string::npos) << call.message;
  const family_check lock = w.sched.can_snapshot(std::vector<int>{calm, holding});
  EXPECT_EQ(lock.what, move_refusal::holder);
  EXPECT_EQ(lock.pid, holding);
  const family_check wait = w.sched.can_snapshot(std::vector<int>{calm, queued});
  EXPECT_EQ(wait.what, move_refusal::lock_wait);
  EXPECT_EQ(wait.pid, queued);
  EXPECT_EQ(node.findDescendant("processes"), nullptr); // nothing written
  EXPECT_TRUE(all_waiting(w, {calm, calling, holding}));
  EXPECT_EQ(w.sched.can_snapshot(std::vector<int>{999}).what, move_refusal::unknown);
  EXPECT_TRUE(w.sched.kill(calling));
  EXPECT_TRUE(w.sched.kill(queued));
  host.shutdown();
}

// FA-1: a member holding a list a process outside the family holds is refused, naming the list's
// path and the outsider. With both in the family, it is taken.
TEST(Family, SharingWithAnOutsiderRefusesTheFamily) {
  cvc::app app;
  async_world w(app);
  // Both wait on one key, so one delivery hands both the same list (msg-send carries text only).
  const int keeper = w.submit("(begin (set kept (msg-recv \"fam.in\")) (msg-recv \"fam.wait\"))");
  const int sender = w.submit("(begin (set xs (msg-recv \"fam.in\")) (msg-recv \"fam.wait2\"))");
  ASSERT_TRUE(w.pump_until([&] { return w.waiting(sender) && w.waiting(keeper); }));
  EXPECT_EQ(
      w.sched.deliver_to_receivers("fam.in", make_list({value_t(int64_t(1)), value_t(int64_t(2))})),
      2);
  w.pump();
  ASSERT_TRUE(w.pump_until([&] { return w.waiting(sender) && w.waiting(keeper); }));
  const family_check alone = w.sched.can_snapshot(std::vector<int>{keeper});
  EXPECT_EQ(alone.what, move_refusal::shared) << alone.message;
  EXPECT_EQ(alone.pid, keeper);
  EXPECT_EQ(alone.outsider, sender);
  EXPECT_NE(alone.message.find("list"), std::string::npos) << alone.message;
  EXPECT_NE(alone.message.find("snapshot:"), std::string::npos) << alone.message;
  EXPECT_TRUE(w.sched.can_snapshot(std::vector<int>{keeper, sender}).ok());
}

// FA-2: the messages waiting on the family's keys travel with it, and a restored receiver takes
// them in order; those on other keys stay behind.
TEST(Family, PendingMessagesOnTheFamilysKeysTravel) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit("(begin (msg-recv \"fam.go\") "
                              "(list (msg-recv \"fam.box\") (msg-recv \"fam.box\")))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); }));
  EXPECT_EQ(from.sched.deliver_to_receivers("fam.box", value_t(std::string("one"))), 0);
  EXPECT_EQ(from.sched.deliver_to_receivers("fam.box", value_t(std::string("two"))), 0);
  EXPECT_EQ(from.sched.deliver_to_receivers("other.box", value_t(std::string("x"))), 0);
  cvc::state &node = from.tree("snap");
  const family_check check = from.sched.snapshot_family(std::vector<int>{pid}, node, {{"fam"}});
  ASSERT_TRUE(check.ok()) << check.message;
  EXPECT_EQ(check.carried.at("fam.box"), 2u);
  // Sent after the snapshot: not in it, so handed back for the host to send on, not dropped.
  EXPECT_EQ(from.sched.deliver_to_receivers("fam.box", value_t(std::string("three"))), 0);
  const std::vector<family_messages> since =
      from.sched.take_pending_messages(std::vector<std::string>{"fam"}, check.carried);
  ASSERT_EQ(since.size(), 1u);
  EXPECT_EQ(since[0].key, "fam.box");
  ASSERT_EQ(since[0].messages.size(), 1u);
  EXPECT_EQ(to_string(since[0].messages[0]), "\"three\"");
  EXPECT_EQ(from.sched.pending_message_count("fam.box"), 0u);
  EXPECT_EQ(from.sched.pending_message_count("other.box"), 1u);

  async_world to(app);
  const family_restored back = to.sched.restore_family(node, natives_of(to));
  ASSERT_TRUE(back.ok()) << back.refused;
  EXPECT_EQ(to.sched.pending_message_count("fam.box"), 2u);
  EXPECT_EQ(to.sched.pending_message_count("other.box"), 0u);
  ASSERT_TRUE(to.sched.thaw(pid));
  EXPECT_EQ(to.sched.deliver_to_receivers("fam.go", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(pid); })) << to.describe(pid);
  EXPECT_EQ(items_text(*to.sched.get_result(pid)),
            (std::vector<std::string>{"\"one\"", "\"two\""}));
}

// FA-4: parent links are kept, and follow a remap inside the family.
TEST(Family, ParentLinksFollowTheRemap) {
  cvc::app app;
  async_world from(app);
  from.submit("(begin (set child (fork)) (msg-recv \"fam.w\"))");
  ASSERT_TRUE(from.pump_until([&] { return from.sched.process_count() == 2; }));
  std::vector<int> family;
  for (const process_info &i : from.sched.list_processes())
    family.push_back(i.pid);
  ASSERT_TRUE(from.pump_until([&] { return all_waiting(from, family); }));
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot_family(family, node, {}).ok());
  async_world to(app);
  to.submit("1"); // pid 1 taken: a remap gives new pids
  const family_restored back = to.sched.restore_family(node, natives_of(to), family_pids::remap);
  ASSERT_TRUE(back.ok()) << back.refused;
  const std::optional<process_info> child = to.sched.get_process_info(back.pids[1]);
  ASSERT_TRUE(child);
  EXPECT_EQ(child->parent_pid, back.pids[0]);
}

// Remapped, a parent link to a process outside the family is dropped: kept, it would name whoever
// has that pid here.
TEST(Family, ARemappedParentOutsideTheFamilyIsDropped) {
  cvc::app app;
  async_world from(app);
  from.freeze_natives(); // parent and child share nothing else
  const int parent = from.submit("(begin (msg-recv \"fam.w\") 0)");
  execute_options opts;
  opts.env = environment::extend(from.env);
  opts.parent_pid = parent; // as spawn sets it
  const int child = from.sched.execute(std::string("(begin (msg-recv \"fam.c\") 0)"), opts);
  ASSERT_TRUE(from.pump_until([&] { return all_waiting(from, {parent, child}); }));
  ASSERT_EQ(from.sched.get_process_info(child)->parent_pid, parent);
  cvc::state &node = from.tree("snap");
  const family_check check = from.sched.snapshot_family(std::vector<int>{child}, node, {});
  ASSERT_TRUE(check.ok()) << check.message;
  async_world to(app);
  for (int i = 0; i < 3; ++i)
    to.submit("1"); // the parent's pid is another process's here
  const family_restored back = to.sched.restore_family(node, natives_of(to), family_pids::remap);
  ASSERT_TRUE(back.ok()) << back.refused;
  ASSERT_EQ(back.pids.size(), 1u);
  EXPECT_EQ(to.sched.get_process_info(back.pids[0])->parent_pid, -1);
}

// A chrooted member with watches and no root to pin them under refuses the family before anything
// is restored (not part-way, with the members before it in the table).
TEST(Family, AChrootedWatchWithNoRootRefusesTheWholeFamily) {
  cvc::app app;
  async_world from(app);
  const int plain = from.submit(kReceiver);
  const int watcher =
      from.submit("(begin (state-watch \"x\" (lambda (p v) 0)) (msg-recv \"k.go\"))");
  ASSERT_TRUE(from.pump_until([&] { return all_waiting(from, {plain, watcher}); }));
  cvc::state &first = from.tree("snap_first");
  ASSERT_TRUE(from.sched.snapshot_family(std::vector<int>{plain, watcher}, first, {}).ok());
  decoded_family d = decode_family(first);
  d.members[1]->root_path = "docs.a";
  std::vector<const process *> members{d.members[0].get(), d.members[1].get()};
  cvc::state &node = from.tree("snap");
  encode_family(node, members, {});

  async_scheduler bare; // no watch root
  const environment_ptr natives = builtins::make_default_environment();
  const family_restored back = bare.restore_family(
      node, [&](const process &) { return restore_env{natives, nullptr, nullptr}; });
  EXPECT_FALSE(back.ok());
  EXPECT_NE(back.refused.find("no watch root"), std::string::npos) << back.refused;
  EXPECT_EQ(bare.process_count(), 0);
}

// A family next to processes it shares nothing with is taken, when the natives environment they
// all extend is frozen, as an app's base is.
TEST(Family, AnIsolatedFamilyNextToOutsidersIsTaken) {
  cvc::app app;
  async_world w(app);
  w.freeze_natives();
  const int a = w.submit(kReceiver);
  const int b = w.submit(kReceiver);
  const int outsider = w.submit("(begin (set xs (list 1 2)) (msg-recv \"other.box\"))");
  ASSERT_TRUE(w.pump_until([&] { return all_waiting(w, {a, b, outsider}); }));
  const family_check check = w.sched.can_snapshot(std::vector<int>{a, b});
  EXPECT_TRUE(check.ok()) << check.message;
  cvc::state &node = w.tree("snap");
  EXPECT_TRUE(w.sched.snapshot_family(std::vector<int>{a, b}, node, {}).ok());
}

// can_snapshot from inside a step (a native the stepping process calls) is refused: the walk reads
// use counts, and the stepping process's temporaries are C++ locals it can't see.
TEST(Family, ASnapshotFromInsideAStepIsRefused) {
  cvc::app app;
  async_world w(app);
  std::optional<family_check> seen;
  int other = -1;
  w.env->set("probe", value_t{native_fn{[&](std::span<const value_t>) -> value_t {
               seen = w.sched.can_snapshot(std::vector<int>{other});
               return nil_value();
             }}});
  w.freeze_natives();
  other = w.submit(kReceiver);
  ASSERT_TRUE(w.pump_until([&] { return w.waiting(other); }));
  const int stepping = w.submit("(probe)");
  ASSERT_TRUE(w.pump_until([&] { return w.ended(stepping); })) << w.describe(stepping);
  ASSERT_TRUE(seen);
  EXPECT_EQ(seen->what, move_refusal::current) << seen->message;
  EXPECT_EQ(seen->pid, stepping);
  EXPECT_TRUE(w.sched.can_snapshot(std::vector<int>{other}).ok()); // between steps
}

// A value the codec refuses (a closure generator) comes back as a refusal, not a throw: the check
// passed, so SH17f's snapshot step would otherwise throw after its eligibility step said yes.
TEST(Family, AGeneratorRefusesTheFamilyWithoutAThrow) {
  cvc::app app;
  async_world w(app);
  const int pid = w.submit("(begin (set g (generator (lambda () (begin (yield 1) (yield 2))))) "
                           "(msg-recv \"fam.go\") (next g))");
  ASSERT_TRUE(w.pump_until([&] { return w.waiting(pid); })) << w.describe(pid);
  cvc::state &node = w.tree("snap");
  const family_check check = w.sched.snapshot_family(std::vector<int>{pid}, node, {});
  EXPECT_EQ(check.what, move_refusal::unwritable);
  EXPECT_NE(check.message.find("generator"), std::string::npos) << check.message;
}

// A snapshot into a node that holds one already is refused: the tables would mix.
TEST(Family, ASnapshotIntoAUsedNodeIsRefused) {
  cvc::app app;
  async_world w(app);
  const int pid = w.submit(kReceiver);
  ASSERT_TRUE(w.pump_until([&] { return w.waiting(pid); }));
  cvc::state &node = w.tree("snap");
  ASSERT_TRUE(w.sched.snapshot_family(std::vector<int>{pid}, node, {}).ok());
  EXPECT_THROW(w.sched.snapshot_family(std::vector<int>{pid}, node, {}), std::invalid_argument);
}

// SH17f (ARIADNE_SHELL_SH17.md 4.14): a process moved at any step boundary of its run ends as an
// unmoved one does, its step count included (ariadne_sandbox_move_test's
// AFamilyMovedMidRunEndsAsAnUnmovedOneDoes lost one step now and then, where the move landed).
namespace {
// How a run of a process ended: its steps, its heap measurements and its result.
struct run_count {
  uint64_t steps = 0;
  uint64_t measurements = 0;
  std::string result;
};

run_count count_of(const async_world &w, int pid) {
  run_count c;
  if (const std::optional<process_info> i = w.sched.get_process_info(pid)) {
    c.steps = i->step_count;
    c.measurements = i->heap_measurements;
  }
  if (const std::optional<value_t> r = w.sched.get_result(pid))
    c.result = to_string(*r);
  return c;
}

// `script` in `w`, with a memory budget when `max_memory` is not 0 (its heap is measured then).
int submit_budgeted(async_world &w, const std::string &script, uint64_t max_memory) {
  execute_options opts;
  opts.env = environment::extend(w.env);
  opts.max_memory = max_memory;
  return w.sched.execute(script, opts);
}

// Runs `script` unmoved, then again a step at a time, and at each step boundary moves it as SH17f
// does: can_snapshot, snapshot_family, restore_family in another scheduler, thaw, run to its end.
// Where can_snapshot refuses for work in flight (data work, or what the process dropped and has
// not freed yet: its isolation walk counts the release backlog opaque), the move tries again, as
// SH17f's does a frame later: the next boundary is tried. Returns how the moved runs ended
// unlike the unmoved one ("" when none did); `freeing` counts the boundaries refused for the
// backlog.
std::string moved_at_each_step(cvc::app &app, const std::string &script, uint64_t max_memory,
                               int &freeing, run_count &unmoved) {
  {
    async_world w(app);
    w.freeze_natives(); // as an app's base is: its heap walks and isolation walks skip it
    const int pid = submit_budgeted(w, script, max_memory);
    if (!w.pump_until([&] { return w.ended(pid); }))
      return "the unmoved run did not end: " + w.describe(pid);
    unmoved = count_of(w, pid);
  }
  std::string unlike;
  int moves = 0, differing = 0;
  async_world from(app);
  async_world to(app); // each move restored here, with a pid of its own (remapped)
  from.freeze_natives();
  to.freeze_natives();
  const int pid = submit_budgeted(from, script, max_memory);
  for (int at = 0; !from.ended(pid); ++at, from.sched.sync_run_steps(1)) {
    const family_check check = from.sched.can_snapshot(std::vector<int>{pid});
    if (!check.ok()) {
      const bool backlog = check.message.find("release backlog") != std::string::npos;
      if (check.what != move_refusal::data_work && !backlog)
        return "at step " + std::to_string(at) + ": " + check.message;
      freeing += backlog ? 1 : 0;
      continue;
    }
    cvc::state &node = from.tree("moved_at_each_step");
    const family_check wrote = from.sched.snapshot_family(std::vector<int>{pid}, node, {});
    if (!wrote.ok())
      return "at step " + std::to_string(at) + ": " + wrote.message;
    const family_restored back = to.sched.restore_family(node, natives_of(to), family_pids::remap);
    from.tree.removeChild("moved_at_each_step");
    if (!back.ok() || back.pids.size() != 1)
      return "at step " + std::to_string(at) + ": " + back.refused;
    const int there = back.pids[0];
    to.sched.thaw(there);
    if (!to.pump_until([&] { return to.ended(there); }))
      return "moved at step " + std::to_string(at) + ", it did not end: " + to.describe(there);
    const run_count moved = count_of(to, there);
    ++moves;
    if (moved.steps == unmoved.steps && moved.measurements == unmoved.measurements &&
        moved.result == unmoved.result)
      continue;
    if (++differing <= 3)
      unlike += "moved at step " + std::to_string(at) + ": " + std::to_string(moved.steps) +
                " steps, " + std::to_string(moved.measurements) + " measurements, " + moved.result +
                "; ";
  }
  if (moves == 0)
    return "no step boundary took a snapshot";
  if (differing > 0)
    unlike += std::to_string(differing) + " of " + std::to_string(moves) +
              " moves ended unlike the unmoved run (" + std::to_string(unmoved.steps) + " steps, " +
              std::to_string(unmoved.measurements) + " measurements, " + unmoved.result + ")";
  return unlike;
}
} // namespace

// A measurement of its heap is a data step, due once heap_check_steps steps (or enough allocation)
// have passed since the last. Those steps and that allocation cross with the snapshot: restored,
// the process measures at the step it would have. (Reset, it measured later, and a run that ended
// before the late one took a data step fewer.)
TEST(Family, AProcessMovedAtAnyStepMeasuresItsHeapWhenAnUnmovedOneDoes) {
  cvc::app app;
  cvc::state::instance(app)("state_exec.defaults.limits.heap_check_steps").value(std::string("16"));
  int freeing = 0;
  run_count unmoved;
  const std::string unlike = moved_at_each_step(
      app,
      "(begin (set acc (list)) (set i 0) "
      "(while (< i 6) (set acc (append acc (* i i))) (set i (+ i 1))) (length acc))",
      std::uint64_t{64} << 20, freeing, unmoved);
  EXPECT_EQ(unlike, "");
  EXPECT_EQ(unmoved.result, "6");
  EXPECT_GT(unmoved.measurements, 4u) << "measured as the steps pass";
}

// A slicing step (data.step_nodes) hands what it drops to the process's release backlog, and
// frees it a slice at a time; the steps that free the rest are data steps of the process's own. A
// snapshot does not carry the backlog (nothing reaches it), and a restored process would skip
// them: a process with some of it left is not snapshotted yet (the isolation walk counts it
// opaque), and is once it has freed it.
TEST(Family, AProcessMovedAtAnyStepFreesWhatItDroppedAsAnUnmovedOneDoes) {
  cvc::app app;
  cvc::state::instance(app)("state_exec.defaults.data.step_nodes").value(std::string("4"));
  int freeing = 0;
  run_count unmoved;
  // Each turn drops a list of six lists: freeing it takes more than a slice of 4 nodes.
  const std::string unlike = moved_at_each_step(
      app,
      "(begin (set i 0) "
      "(while (< i 3) (set tmp (list (list i) (list i) (list i) (list i) (list i) (list i))) "
      "(set tmp nil) (set i (+ i 1))) i)",
      0, freeing, unmoved);
  EXPECT_EQ(unlike, "");
  EXPECT_EQ(unmoved.result, "3");
  EXPECT_GT(freeing, 0) << "a step boundary with what it dropped left to free";
}

// ===========================================================================
// Restore environments (MC.7): natives for every closure decoded, and the host's environment.
// ===========================================================================

// RB-1: a closure whose scope chain no frame reaches (a host made it, in a scope of its own) gets
// its natives too. Before MC.7 only the frames' and the global scope's chains did.
TEST(RestoreEnv, AClosureInAScopeOfItsOwnGetsItsNatives) {
  cvc::app app;
  stackless_evaluator ev(builtins::make_default_environment());
  evaluator_state st =
      stepped_until(ev, "(set i 0) (while (< i 20) (set i (+ i 1))) (f)", inside_a_loop);
  ASSERT_FALSE(st.done);
  // Its own scope extends a natives environment of its own, which no frame's chain reaches.
  auto own = std::make_shared<environment>();
  own->outer = builtins::make_default_environment();
  own->set("x", value_t(static_cast<int64_t>(41)));
  auto f = std::make_shared<closure>();
  f->env_snapshot = own;
  f->body = {parse("(+ x 1)")};
  st.global_env->set("f", value_t(f));
  cvc::state &node = cvc::state::instance(app)("snap");
  snapshot_of(node, std::move(st));
  async_world to(app);
  const int pid = to.restore(node);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(pid); })) << to.describe(pid);
  ASSERT_TRUE(to.sched.get_result(pid)) << to.describe(pid);
  EXPECT_EQ(to_string(*to.sched.get_result(pid)), "42");
}

// RB-3, RB-4: restore with an environment builder: called once, with the decoded process; its
// keep_alive is the process's; with its context, a restored watch is pinned at the context's root
// and state-unwatch finds it.
TEST(RestoreEnv, TheHostBuildsTheEnvironment) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit("(begin (state-watch \"w.q\" (lambda (p v) 0)) (msg-recv \"k.go\") "
                              "(state-unwatch 1))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); }));
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));

  async_world to(app);
  int calls = 0;
  auto alive = std::make_shared<int>(7);
  const std::weak_ptr<int> watch_alive = alive;
  to.ictx.root_pins.push_back(cvc::state::instance(app).shared_from_this());
  const int back = to.sched.restore_with(node, [&](const process &decoded) {
    ++calls;
    EXPECT_EQ(decoded.watch_handlers.size(), 1u);
    return restore_env{to.env, alive, &to.ictx};
  });
  alive.reset();
  EXPECT_EQ(calls, 1);
  EXPECT_FALSE(watch_alive.expired()); // the process keeps it
  EXPECT_EQ(to.ictx.watches.count(1), 1u);
  EXPECT_EQ(to.sched.deliver_to_receivers("k.go", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  EXPECT_EQ(to_string(*to.sched.get_result(back)), "#t"); // state-unwatch found it
}

// restore(node, nullptr) (no natives) compiles, as before restore_with took the environment
// builder's overload, and restores.
TEST(RestoreEnv, ARestoreWithNullNativesStillCompiles) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(kReceiver);
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); }));
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  async_scheduler a;
  EXPECT_GT(a.restore(node, nullptr), 0);
  scheduler s;
  EXPECT_GT(s.restore(node, nullptr), 0);
}

// env_for is called once per group of members that shared a context, with the group's first
// member at the pid it gets here: a fork family is one group, two processes that ran with one
// environment are one, and an unrelated process is one of its own.
TEST(RestoreEnv, OneEnvironmentPerContextGroup) {
  cvc::app app;
  async_world from(app);
  const int parent = from.submit("(begin (set child (fork)) (msg-recv \"fam.w\"))");
  execute_options shared;
  shared.env = environment::extend(from.env);
  const int a = from.sched.execute(std::string("(begin (msg-recv \"fam.a\") 0)"), shared);
  const int b = from.sched.execute(std::string("(begin (msg-recv \"fam.b\") 0)"), shared);
  const int lone = from.submit("(begin (msg-recv \"fam.l\") 0)");
  ASSERT_TRUE(from.pump_until([&] { return from.sched.process_count() == 5; }));
  std::vector<int> family;
  for (const process_info &i : from.sched.list_processes())
    family.push_back(i.pid);
  std::sort(family.begin(), family.end()); // parent, a, b, lone, the child
  ASSERT_EQ(family, (std::vector<int>{parent, a, b, lone, lone + 1}));
  ASSERT_TRUE(from.pump_until([&] { return all_waiting(from, family); })) << [&] {
    std::string all;
    for (int p : family)
      all += from.describe(p) + "; ";
    return all;
  }();
  cvc::state &node = from.tree("snap");
  const family_check check = from.sched.snapshot_family(family, node, {});
  ASSERT_TRUE(check.ok()) << check.message;

  async_world to(app);
  to.submit("1"); // pid 1 taken: the remap's pids differ from the snapshot's
  std::vector<int> called;
  std::map<int, std::weak_ptr<int>> kept; // each group's keep_alive, by the pid env_for saw
  const family_restored back = to.sched.restore_family(
      node,
      [&](const process &p) {
        called.push_back(p.pid);
        auto alive = std::make_shared<int>(p.pid);
        kept[p.pid] = alive;
        return restore_env{to.env, alive, nullptr};
      },
      family_pids::remap);
  ASSERT_TRUE(back.ok()) << back.refused;
  EXPECT_EQ(called,
            (std::vector<int>{back.pid_map.at(parent), back.pid_map.at(a), back.pid_map.at(lone)}));
  // The fork child holds its group's keep_alive too: the parent's reap doesn't free it.
  const int new_parent = back.pid_map.at(parent);
  ASSERT_TRUE(to.sched.kill(new_parent));
  ASSERT_TRUE(to.sched.reap(new_parent));
  EXPECT_FALSE(kept.at(new_parent).expired());
}

// A spawned child (its parent link set, and no context of its own, as a spawn without the host's
// spawn context leaves it) is not its parent's fork family: env_for builds its environment, and it
// gets none of its parent's intrinsics.
TEST(RestoreEnv, ASpawnedChildIsNotGroupedWithItsParent) {
  cvc::app app;
  async_world from(app);
  const int parent = from.submit("(begin (msg-recv \"fam.p\") 0)");
  execute_options bare;
  bare.env = builtins::make_default_environment(); // the bare builtins, as such a spawn gets
  bare.parent_pid = parent;
  const int child = from.sched.execute(
      std::string("(begin (set r (try (state-get \"x\") (catch (NameError e) \"unbound\"))) r)"),
      bare);
  ASSERT_TRUE(from.sched.pause(child)); // held until after the restore
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(parent); }));
  cvc::state &node = from.tree("snap");
  const family_check check = from.sched.snapshot_family(std::vector<int>{parent, child}, node, {});
  ASSERT_TRUE(check.ok()) << check.message;

  async_world to(app);
  std::vector<int> called;
  const family_restored back = to.sched.restore_family(node, [&](const process &p) {
    called.push_back(p.pid);
    return restore_env{p.pid == child ? builtins::make_default_environment() : to.env, nullptr,
                       nullptr};
  });
  ASSERT_TRUE(back.ok()) << back.refused;
  EXPECT_EQ(called, (std::vector<int>{parent, child}));
  for (int p : back.pids)
    ASSERT_TRUE(to.sched.thaw(p)); // the child comes back ready: a restore keeps no pause
  ASSERT_TRUE(to.pump_until([&] { return to.ended(child); })) << to.describe(child);
  ASSERT_TRUE(to.sched.get_result(child)) << to.describe(child);
  EXPECT_EQ(to_string(*to.sched.get_result(child)), "\"unbound\"");
}

// env_for sees the pid the process gets, even when it starts a process on the restoring scheduler
// (which takes the next pid, not this one), on both schedulers.
TEST(RestoreEnv, EnvForSeesThePidTheProcessGets) {
  cvc::app app;
  async_world from(app);
  const int pid = from.submit(kReceiver);
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); }));
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));
  async_world to(app);
  int seen = -1;
  const int back = to.sched.restore_with(node, [&](const process &p) {
    seen = p.pid;
    to.submit("1");
    return restore_env{to.env, nullptr, nullptr};
  });
  EXPECT_EQ(seen, back);
  scheduler s;
  int sync_seen = -1;
  const int sync_back = s.restore_with(node, [&](const process &p) {
    sync_seen = p.pid;
    s.execute(std::string("1"));
    return restore_env{};
  });
  EXPECT_EQ(sync_seen, sync_back);
}

// A member whose environment has no natives gets none of another member's through the scope their
// chains share.
TEST(RestoreEnv, AMemberWithNoNativesGetsNoneOfAnothers) {
  cvc::app app;
  async_world from(app);
  const native_fn provider = [](std::span<const value_t>) -> value_t {
    return value_t(static_cast<int64_t>(7));
  };
  execute_options with_provider;
  with_provider.env = environment::extend(from.env);
  with_provider.env->set("only-zero", value_t{provider});
  const int zero =
      from.sched.execute(std::string("(begin (msg-recv \"fam.go0\") (only-zero))"), with_provider);
  const int none = from.submit(
      "(begin (msg-recv \"fam.go1\") (try (only-zero) (catch (NameError e) \"unbound\")))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(zero) && from.waiting(none); }));
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot_family(std::vector<int>{zero, none}, node, {}).ok());

  async_world to(app);
  const environment_ptr zero_env = environment::extend(to.env);
  zero_env->set("only-zero", value_t{provider});
  const family_restored back = to.sched.restore_family(node, [&](const process &p) {
    return p.pid == zero ? restore_env{zero_env, nullptr, nullptr} : restore_env{};
  });
  ASSERT_TRUE(back.ok()) << back.refused;
  for (int p : back.pids)
    ASSERT_TRUE(to.sched.thaw(p));
  EXPECT_EQ(to.sched.deliver_to_receivers("fam.go1", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(none); })) << to.describe(none);
  ASSERT_TRUE(to.sched.get_result(none)) << to.describe(none);
  EXPECT_EQ(to_string(*to.sched.get_result(none)), "\"unbound\"");
}

// The review's leak: member 0 ran with a provider native member 1 lacks, and both scope chains end
// at one decoded copy of the scope their natives extend. That scope gets only what both natives
// bind, so member 1 still can't call the provider after the restore.
TEST(RestoreEnv, OneMembersNativesDontReachAnother) {
  cvc::app app;
  async_world from(app);
  const native_fn provider = [](std::span<const value_t>) -> value_t {
    return value_t(static_cast<int64_t>(7));
  };
  execute_options with_provider;
  with_provider.env = environment::extend(from.env);
  with_provider.env->set("only-zero", value_t{provider});
  const int zero =
      from.sched.execute(std::string("(begin (msg-recv \"fam.go0\") (only-zero))"), with_provider);
  const int one = from.submit(
      "(begin (msg-recv \"fam.go1\") (try (only-zero) (catch (NameError e) \"unbound\")))");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(zero) && from.waiting(one); }));
  cvc::state &node = from.tree("snap");
  const family_check check = from.sched.snapshot_family(std::vector<int>{zero, one}, node, {});
  ASSERT_TRUE(check.ok()) << check.message;

  async_world to(app);
  const environment_ptr zero_env = environment::extend(to.env);
  zero_env->set("only-zero", value_t{provider});
  const family_restored back = to.sched.restore_family(node, [&](const process &p) {
    return restore_env{p.pid == zero ? zero_env : to.env, nullptr, nullptr};
  });
  ASSERT_TRUE(back.ok()) << back.refused;
  for (int p : back.pids)
    ASSERT_TRUE(to.sched.thaw(p));
  EXPECT_EQ(to.sched.deliver_to_receivers("fam.go0", value_t(std::string("go"))), 1);
  EXPECT_EQ(to.sched.deliver_to_receivers("fam.go1", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return all_ended(to, back.pids); }));
  ASSERT_TRUE(to.sched.get_result(zero)) << to.describe(zero);
  EXPECT_EQ(to_string(*to.sched.get_result(zero)), "7");
  ASSERT_TRUE(to.sched.get_result(one)) << to.describe(one);
  EXPECT_EQ(to_string(*to.sched.get_result(one)), "\"unbound\"");
}

// SH17f: restore_env::account charges a restored member to that frame account, as
// execute_options::account charges a new process: held at its limit until the next frame. A member
// restored without one runs unbudgeted, as before. Killed and reaped, the held member leaves
// nothing of the account in the scheduler.
TEST(RestoreEnv, AMemberIsChargedToTheAccountGivenAndOneWithoutRunsOn) {
  cvc::app app;
  async_world from(app);
  const int held =
      from.submit("(begin (msg-recv \"fam.go0\") (set x 0) (while #t (set x (+ x 1))))");
  const int unbudgeted =
      from.submit("(begin (msg-recv \"fam.go1\") (set i 0) (while (< i 2000) (set i (+ i 1))) i)");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(held) && from.waiting(unbudgeted); }));
  cvc::state &node = from.tree("snap");
  const family_check check =
      from.sched.snapshot_family(std::vector<int>{held, unbudgeted}, node, {});
  ASSERT_TRUE(check.ok()) << check.message;

  async_world to(app);
  auto account = std::make_shared<frame_account>();
  account->max_steps = 300;
  int calls = 0;
  const family_restored back = to.sched.restore_family(node, [&](const process &p) {
    ++calls;
    return restore_env{to.env, nullptr, nullptr, p.pid == held ? account : nullptr};
  });
  ASSERT_TRUE(back.ok()) << back.refused;
  ASSERT_EQ(calls, 2) << "one environment each: the account is only the held member's";
  EXPECT_EQ(to.sched.accounts_seen(), 1u);
  for (int p : back.pids)
    ASSERT_TRUE(to.sched.thaw(p));
  EXPECT_EQ(to.sched.deliver_to_receivers("fam.go0", value_t(std::string("go"))), 1);
  EXPECT_EQ(to.sched.deliver_to_receivers("fam.go1", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return account->held.load() && to.ended(unbudgeted); }))
      << to.describe(held) << "; " << to.describe(unbudgeted);
  EXPECT_TRUE(to.waiting(held)) << "held for the next frame";
  EXPECT_GE(account->steps.load(), 300u);
  ASSERT_TRUE(to.sched.get_result(unbudgeted)) << to.describe(unbudgeted);
  EXPECT_EQ(to_string(*to.sched.get_result(unbudgeted)), "2000") << "not held: no account";
  // The next frame runs the held member again, to the limit again.
  EXPECT_EQ(to.sched.wake_awaiting(), 1);
  ASSERT_TRUE(to.pump_until([&] { return account->held.load(); })) << to.describe(held);
  EXPECT_GE(account->steps.load(), 300u);
  // Killed and reaped, as an executed process is: the account is the test's alone again (the
  // scheduler notes it weakly), and once the test lets it go the next frame drops that note.
  ASSERT_TRUE(to.sched.kill(held));
  to.sched.reap(held);
  to.sched.reap(unbudgeted);
  EXPECT_EQ(account.use_count(), 1);
  const std::weak_ptr<frame_account> gone = account;
  account.reset();
  EXPECT_TRUE(gone.expired());
  to.sched.wake_awaiting();
  EXPECT_EQ(to.sched.accounts_seen(), 0u);
  EXPECT_TRUE(to.sched.check_tables());
}

// SH17f: restore_with charges its process to the account given, and the process ending releases it
// as it does a new process's.
TEST(RestoreEnv, RestoreWithChargesTheAccountGivenUntilItsProcessEnds) {
  cvc::app app;
  async_world from(app);
  const int pid =
      from.submit("(begin (msg-recv \"fam.go\") (set i 0) (while (< i 500) (set i (+ i 1))) i)");
  ASSERT_TRUE(from.pump_until([&] { return from.waiting(pid); }));
  cvc::state &node = from.tree("snap");
  ASSERT_TRUE(from.sched.snapshot(pid, node));

  async_world to(app);
  auto account = std::make_shared<frame_account>(); // counted, with no limit
  const int back = to.sched.restore_with(
      node, [&](const process &) { return restore_env{to.env, nullptr, nullptr, account}; });
  EXPECT_EQ(to.sched.accounts_seen(), 1u);
  EXPECT_EQ(to.sched.deliver_to_receivers("fam.go", value_t(std::string("go"))), 1);
  ASSERT_TRUE(to.pump_until([&] { return to.ended(back); })) << to.describe(back);
  ASSERT_TRUE(to.sched.get_result(back)) << to.describe(back);
  EXPECT_EQ(to_string(*to.sched.get_result(back)), "500");
  EXPECT_GE(account->steps.load(), 500u) << "its steps charged to the account";
  to.sched.reap(back);
  EXPECT_EQ(account.use_count(), 1);
  const std::weak_ptr<frame_account> gone = account;
  account.reset();
  EXPECT_TRUE(gone.expired());
  to.sched.wake_awaiting();
  EXPECT_EQ(to.sched.accounts_seen(), 0u);
}

// SH17f an application that moved takes its frame accounts with it: release_accounts takes each
// account given that no live process here holds out of the scheduler's, so the next frame here
// leaves what its new place reports into it as it is. It need not be held as it moves: an idle one
// (its last process reaped) goes, and so does one held only by a process that ended. One a live
// process here holds stays and is reset, and a process started here on a released one notes it
// again.
TEST(RestoreEnv, AMovedApplicationsAccountsLeaveTheScheduler) {
  cvc::app app;
  async_world w(app);
  const auto start = [&](const std::shared_ptr<frame_account> &a, const char *script) {
    execute_options opts;
    opts.env = environment::extend(w.env);
    opts.account = a;
    return w.sched.execute(std::string(script), opts);
  };
  const char *const waits = "(begin (msg-recv \"fam.go\") 1)";
  const char *const ends = "(begin 1)";
  auto moved = std::make_shared<frame_account>(); // its family's, whose copies here are killed
  auto kept = std::make_shared<frame_account>();  // a live process here holds it too
  auto idle = std::make_shared<frame_account>();  // its last process was reaped before the move
  auto ended = std::make_shared<frame_account>(); // held by a process that ended, not yet reaped
  const int a = start(moved, waits), b = start(moved, waits), c = start(kept, waits);
  const int d = start(kept, waits), e = start(idle, ends), f = start(ended, ends);
  const auto ready = [&] {
    return w.waiting(a) && w.waiting(b) && w.waiting(c) && w.waiting(d) && w.ended(e) && w.ended(f);
  };
  ASSERT_TRUE(w.pump_until(ready)) << w.describe(a) << "; " << w.describe(e);
  w.sched.reap(e);
  ASSERT_EQ(w.sched.accounts_seen(), 4u);
  EXPECT_EQ(w.sched.release_accounts({}), 0u) << "none given, none go";
  EXPECT_EQ(w.sched.accounts_seen(), 4u);
  for (const int pid : {a, b, c}) { // its copies here
    w.sched.kill(pid);
    w.sched.reap(pid);
  }
  const std::vector<std::shared_ptr<frame_account>> its{moved, kept, idle, ended};
  EXPECT_EQ(w.sched.release_accounts(its), 3u) << "d, live here, still holds the kept one";
  EXPECT_EQ(w.sched.accounts_seen(), 1u);
  moved->steps.store(7);
  kept->steps.store(9);
  w.sched.wake_awaiting();
  EXPECT_EQ(moved->steps.load(), 7u) << "released: no new frame here";
  EXPECT_EQ(moved->frames.load(), 0u);
  EXPECT_EQ(idle->frames.load(), 0u);
  EXPECT_EQ(ended->frames.load(), 0u);
  EXPECT_EQ(kept->last_steps.load(), 9u) << "kept: this frame's use became the last frame's";
  const int g = start(moved, waits);
  EXPECT_EQ(w.sched.accounts_seen(), 2u) << "started here on it again, it is noted again";
  for (const int pid : {d, f, g}) {
    w.sched.kill(pid);
    w.sched.reap(pid);
  }
  EXPECT_TRUE(w.sched.check_tables());
}

// ===========================================================================
// Moved-away pids (MC.8).
// ===========================================================================

// MV-1..MV-5: once a family moved away, its old pids' directory entries say where; a control from
// the same owner goes to the router's forwarder, and its answer is the program's; another owner's
// gets #f; the entry outlives the copy's reap, until the host forgets it.
TEST(MovedAway, ControlsForAMovedPidGoToTheForwarder) {
  cvc::app app;
  exec_group::options o;
  o.name = "src";
  o.app = &app;
  exec_group g(o);
  async_scheduler &s = g.sched();
  memory_tracker tracker;
  intrinsics_context ictx;
  ictx.sched = &s;
  ictx.root = &cvc::state::instance(app);
  ictx.tracker = &tracker;
  environment_ptr env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  execute_options opts;
  opts.env = env;
  opts.owner = "doc";
  const int moved = s.execute(std::string("(msg-recv \"k.never\")"), opts);
  ASSERT_TRUE(s.kill(moved)); // the host killed its copy once the family was restored there
  const std::size_t written =
      s.moved_away(std::vector<int>{moved}, "sandbox:3", {{moved, moved + 100}});
  EXPECT_EQ(written, 1u);
  const std::optional<directory_entry> e = app.exec_router().directory().find(moved);
  ASSERT_TRUE(e && e->moved);
  EXPECT_EQ(e->moved->place, "sandbox:3");
  EXPECT_EQ(e->moved->pid, moved + 100);
  ASSERT_TRUE(app.exec_router().moved_away(moved));
  EXPECT_EQ(app.exec_router().moved_away(moved)->place, "sandbox:3");
  EXPECT_TRUE(s.reap(moved));
  EXPECT_TRUE(app.exec_router().directory().find(moved)); // the reap left it

  // No forwarder: refused.
  EXPECT_FALSE(s.control_as("doc", moved, control_cmd::kind::kill));
  std::vector<std::pair<int, control_cmd::kind>> forwarded;
  app.exec_router().set_moved_away_forwarder(
      [&](const directory_entry &entry, const control_cmd &cmd) {
        forwarded.emplace_back(entry.moved->pid, cmd.what);
        return true;
      });
  EXPECT_TRUE(s.control_as("doc", moved, control_cmd::kind::kill));
  EXPECT_FALSE(s.control_as("other", moved, control_cmd::kind::kill)); // the owner rule
  // A posted command: its done hears the forwarder's answer.
  std::optional<bool> done;
  control_cmd pause;
  pause.what = control_cmd::kind::pause;
  pause.done = [&](bool r) { done = r; };
  ASSERT_TRUE(s.post_control(moved, std::move(pause)));
  s.drain_ingress();
  EXPECT_EQ(done, std::optional<bool>(true));
  ASSERT_EQ(forwarded.size(), 2u);
  EXPECT_EQ(forwarded[0], std::make_pair(moved + 100, control_cmd::kind::kill));
  EXPECT_EQ(forwarded[1], std::make_pair(moved + 100, control_cmd::kind::pause));

  app.exec_router().directory().forget_moved_away(moved);
  EXPECT_FALSE(app.exec_router().directory().find(moved));
  app.exec_router().set_moved_away_forwarder(nullptr);
}

// moved_away writes only this scheduler's entries; exec_router::post_control calls a moved pid's
// done only when the forwarder took it, and forwards no query; forget_moved_away_to drops one
// place's entries.
TEST(MovedAway, OnlyOwnEntriesAndForwardableControls) {
  cvc::app app;
  exec_group::options o1;
  o1.name = "src";
  o1.app = &app;
  exec_group g1(o1);
  exec_group::options o2;
  o2.name = "other";
  o2.app = &app;
  exec_group g2(o2);
  async_scheduler &s = g1.sched();
  execute_options opts;
  opts.owner = "doc";
  const int p = s.execute(std::string("1"), opts);
  const int q = s.execute(std::string("1"), opts);
  const int theirs = g2.sched().execute(std::string("1"), opts);
  ASSERT_TRUE(s.kill(p));
  ASSERT_TRUE(s.kill(q));
  exec_directory &dir = app.exec_router().directory();
  EXPECT_EQ(s.moved_away(std::vector<int>{p, theirs}, "sandbox:3"), 1u); // not another group's
  EXPECT_EQ(s.moved_away(std::vector<int>{p}, "sandbox:3"), 0u);         // nor one already moved
  ASSERT_TRUE(dir.find(theirs));
  EXPECT_FALSE(dir.find(theirs)->moved);
  EXPECT_EQ(s.moved_away(std::vector<int>{q}, "sandbox:4"), 1u);

  int calls = 0;
  bool take = false;
  app.exec_router().set_moved_away_forwarder([&](const directory_entry &, const control_cmd &) {
    ++calls;
    return take;
  });
  int refused_dones = 0;
  control_cmd kill;
  kill.what = control_cmd::kind::kill;
  kill.done = [&](bool) { ++refused_dones; };
  EXPECT_FALSE(app.exec_router().post_control(p, kill));
  EXPECT_EQ(refused_dones, 0); // false: done not called
  take = true;
  std::optional<bool> done;
  control_cmd pause;
  pause.what = control_cmd::kind::pause;
  pause.done = [&](bool r) { done = r; };
  EXPECT_TRUE(app.exec_router().post_control(p, pause));
  EXPECT_EQ(done, std::optional<bool>(true));
  EXPECT_EQ(calls, 2);
  // The killed copy here, not yet reaped, is not the process: a program's control from its owner
  // and a posted control go to the forwarder.
  EXPECT_TRUE(s.control_as("doc", p, control_cmd::kind::kill));
  EXPECT_EQ(calls, 3);
  std::optional<bool> posted;
  control_cmd resume;
  resume.what = control_cmd::kind::resume;
  resume.done = [&](bool r) { posted = r; };
  ASSERT_TRUE(s.post_control(p, std::move(resume)));
  s.drain_ingress();
  EXPECT_EQ(posted, std::optional<bool>(true));
  EXPECT_EQ(calls, 4);
  EXPECT_FALSE(s.control_as("other", p, control_cmd::kind::kill)); // the owner rule still holds
  control_cmd kill_owner; // means nothing across processes: not forwarded
  kill_owner.what = control_cmd::kind::kill_owner;
  kill_owner.owner = "doc";
  EXPECT_FALSE(app.exec_router().post_control(p, kill_owner));
  EXPECT_EQ(calls, 4);
  control_cmd query; // its function must run where the process is: not forwarded
  query.what = control_cmd::kind::query;
  query.query = [](scheduler_base &) {};
  EXPECT_FALSE(app.exec_router().post_control(p, query));
  EXPECT_EQ(calls, 4);

  EXPECT_EQ(dir.forget_moved_away_to("sandbox:3"), 1u);
  EXPECT_FALSE(dir.find(p));
  EXPECT_TRUE(dir.find(q)); // sandbox:4's
  app.exec_router().set_moved_away_forwarder(nullptr);
}

// --- S2c (F2) ---

// R2b N-1: a set_priority_as (S2c, S2-Q8: a program's set-priority of a pid in another group) for
// a pid whose family moved away is not the forwarder's (it takes kill, pause, resume, signal and
// set_priority) and is settled false: counted in priority_refused, as its target's refusals are,
// never in control_refused. Before, it was counted nowhere. A forwardable control is not counted.
TEST(MovedAway, F2_ASetPriorityAsForAMovedPidIsCountedRefused) {
  cvc::app app;
  exec_group::options o;
  o.name = "src";
  o.app = &app;
  exec_group g(o);
  async_scheduler &s = g.sched();
  execute_options opts;
  opts.owner = "doc";
  const int moved = s.execute(std::string("1"), opts);
  ASSERT_TRUE(s.kill(moved));
  ASSERT_EQ(s.moved_away(std::vector<int>{moved}, "sandbox:3", {{moved, moved + 100}}), 1u);
  ASSERT_TRUE(s.reap(moved));
  std::vector<control_cmd::kind> forwarded;
  app.exec_router().set_moved_away_forwarder([&](const directory_entry &, const control_cmd &cmd) {
    forwarded.push_back(cmd.what);
    return true;
  });
  const async_scheduler::ingress_stats before = s.ingress_counters();
  std::optional<bool> done;
  control_cmd set;
  set.what = control_cmd::kind::set_priority_as;
  set.value = 5;
  auto caller = std::make_shared<caller_identity>();
  caller->pid = moved + 1;
  caller->owner = "doc";
  set.caller = std::move(caller);
  set.done = [&](bool r) { done = r; };
  ASSERT_TRUE(s.post_control(moved, std::move(set)));
  s.drain_ingress();
  EXPECT_EQ(done, std::optional<bool>(false));
  EXPECT_TRUE(forwarded.empty()) << "a set_priority_as was forwarded";
  async_scheduler::ingress_stats after = s.ingress_counters();
  EXPECT_EQ(after.priority_refused, before.priority_refused + 1);
  EXPECT_EQ(after.control_refused, before.control_refused);

  std::optional<bool> paused;
  control_cmd pause;
  pause.what = control_cmd::kind::pause;
  pause.done = [&](bool r) { paused = r; };
  ASSERT_TRUE(s.post_control(moved, std::move(pause)));
  s.drain_ingress();
  EXPECT_EQ(paused, std::optional<bool>(true));
  EXPECT_EQ(forwarded, std::vector<control_cmd::kind>{control_cmd::kind::pause});
  after = s.ingress_counters();
  EXPECT_EQ(after.priority_refused, before.priority_refused + 1);
  EXPECT_EQ(after.control_refused, before.control_refused);

  app.exec_router().directory().forget_moved_away(moved);
  app.exec_router().set_moved_away_forwarder(nullptr);
}

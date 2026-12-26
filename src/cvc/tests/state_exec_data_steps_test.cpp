// Deep-data work on the executor ("Deep data on the executor" in docs/STATE_EXEC_GRAMMAR.md):
// walks that run a slice at a time (data_job), the stackless evaluator slicing them
// (evaluator_state::data_step_nodes), the schedulers taking data.step_nodes from the state tree,
// and the budget split by kind (read / eval / data) that process_info, inspect and budget-usage
// report.

#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/generator.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stackless_evaluator.h>
#include <cvc/state/state_exec/state_value_codec.h>
#include <cvc/state/state_exec/stdlib.h>
#include <cvc/state/state_exec/types.h>
#include <gtest/gtest.h>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

using namespace cvc::state_exec;

namespace {

value_t sym(const char *s) { return value_t{symbol{s}}; }

value_t nested_list(std::size_t n, value_t leaf = value_t{int64_t{1}}) {
  value_t v = make_list({std::move(leaf)});
  for (std::size_t i = 1; i < n; ++i)
    v = make_list({std::move(v)});
  return v;
}

// Lists and dicts alternating, each level also holding a string and a number.
value_t nested_mixed(std::size_t n) {
  value_t v = value_t{int64_t{0}};
  for (std::size_t i = 0; i < n; ++i)
    v = i % 2 ? make_dict({{"i", value_t{int64_t(i)}}, {"v", std::move(v)}})
              : make_list({value_t{std::string("s")}, std::move(v), value_t{1.5}});
  return v;
}

// Run `job` in slices of `slice` nodes. Returns its result and how many step() calls it took.
// Step `job` `slice` nodes at a time, in `ctx` (null: none), to its end.
std::pair<value_t, int> run_sliced(data_job &job, std::size_t slice, exec_context *ctx = nullptr) {
  job.bind(ctx);
  int calls = 1;
  while (!job.step(slice))
    ++calls;
  return {job.result(), calls};
}

// The script that builds two separate n-deep lists and compares them.
std::string compare_script(int n) {
  return "(begin (set a 1) (set b 1) (set i 0)"
         " (while (< i " +
         std::to_string(n) +
         ") (begin (set a (list a)) (set b (list b)) (set i (+ i 1))))"
         " (= a b))";
}

// Step `st` until it is done; returns the steps it took.
int step_to_done(stackless_evaluator &ev, evaluator_state &st) {
  int steps = 0;
  while (!ev.step(st))
    ++steps;
  return steps + 1;
}

} // namespace

// ---- the jobs ---------------------------------------------------------------

TEST(DataJob, SlicedWalksMatchWholeOnes) {
  const value_t a = nested_mixed(300), b = nested_mixed(300), shorter = nested_mixed(299);
  for (std::size_t slice : {1u, 2u, 7u, 100000u}) {
    SCOPED_TRACE("slice " + std::to_string(slice));
    auto eq = make_equal_job(a, b);
    auto [equal, calls] = run_sliced(*eq, slice);
    EXPECT_TRUE(std::get<bool>(equal.v));
    if (slice == 1)
      EXPECT_GE(calls, 600); // a node per call
    auto ne = make_equal_job(a, shorter);
    EXPECT_FALSE(std::get<bool>(run_sliced(*ne, slice).first.v));

    auto print = make_print_job(a);
    EXPECT_EQ(std::get<std::string>(run_sliced(*print, slice).first.v), to_string(a));

    auto copy = make_copy_job(a);
    value_t c = run_sliced(*copy, slice).first;
    EXPECT_TRUE(values_equal(c, a));
    EXPECT_NE(std::get<dict_ptr>(c.v).get(), std::get<dict_ptr>(a.v).get()); // 300 levels: a dict

    auto concat = make_concat_job({value_t{std::string("<")}, a, value_t{int64_t{3}}}, " ", "test");
    EXPECT_EQ(std::get<std::string>(run_sliced(*concat, slice).first.v),
              "< " + to_string(a) + " 3");

    const value_t tmpl = make_list({sym("x"), nested_list(50, sym("y")), sym("z")});
    auto sub =
        make_substitute_job(tmpl, {{"x", value_t{int64_t{1}}}, {"y", value_t{std::string("Y")}}});
    EXPECT_TRUE(values_equal(
        run_sliced(*sub, slice).first,
        make_list({value_t{int64_t{1}}, nested_list(50, value_t{std::string("Y")}), sym("z")})));
  }
}

TEST(DataJob, ConcatChecksTheAllocationLimit) {
  // str-concat's sliced path (a list or dict among its parts) is held to the same allocation
  // limit as its fast path: the same string passed many times can outgrow every part.
  exec_context ctx;
  eval_alloc_guard limit(ctx, std::size_t{100});
  const value_t big{std::string(60, 'x')};
  auto job = make_concat_job({big, make_list({value_t{int64_t{1}}}), big}, "", "str-concat");
  try {
    run_sliced(*job, 1, &ctx);
    FAIL() << "expected the allocation limit to stop it";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("str-concat"), std::string::npos) << e.what();
  }
}

TEST(DataJob, NodesDoNotDependOnTheSlice) {
  const value_t v = nested_mixed(200);
  auto whole = make_print_job(v);
  whole->step(0);
  auto sliced = make_print_job(v);
  run_sliced(*sliced, 3);
  EXPECT_EQ(whole->nodes(), sliced->nodes());
  EXPECT_GE(whole->nodes(), 200u);
}

TEST(DataJob, CopyKeepsSharingAndCycles) {
  value_t inner = make_list({value_t{int64_t{3}}});
  auto copy = make_copy_job(make_list({inner, inner}));
  value_t c = run_to_completion(nullptr, *copy);
  auto &l = *std::get<list_ptr>(c.v);
  EXPECT_EQ(std::get<list_ptr>(l[0].v).get(), std::get<list_ptr>(l[1].v).get());
  EXPECT_NE(std::get<list_ptr>(l[0].v).get(), std::get<list_ptr>(inner.v).get());

  auto cyclic = std::make_shared<std::vector<value_t>>();
  cyclic->push_back(value_t{cyclic});
  auto cc = make_copy_job(value_t{cyclic});
  value_t cy = run_sliced(*cc, 1).first;
  auto copied = std::get<list_ptr>(cy.v);
  EXPECT_EQ(std::get<list_ptr>((*copied)[0].v).get(), copied.get());
  copied->clear(); // break both cycles
  cyclic->clear();
}

TEST(DataJob, ValueChangedBetweenSlices) {
  // A job reads what it walks by index, holding it by owning pointer: a change between two
  // slices (another process's) changes the answer, never memory safety.
  list_ptr inner = std::make_shared<std::vector<value_t>>();
  for (int i = 0; i < 10; ++i)
    inner->push_back(value_t{int64_t(i)});
  value_t a = make_list({value_t{inner}});
  value_t b = make_list({make_list(std::vector<value_t>(*inner))});
  auto eq = make_equal_job(a, b);
  EXPECT_FALSE(eq->step(3));
  inner->clear();
  inner->shrink_to_fit();
  EXPECT_FALSE(std::get<bool>(run_sliced(*eq, 3).first.v));

  list_ptr printed = std::make_shared<std::vector<value_t>>(20, value_t{int64_t{7}});
  auto print = make_print_job(value_t{printed});
  EXPECT_FALSE(print->step(4));
  printed->clear();
  printed->shrink_to_fit();
  const std::string out = std::get<std::string>(run_sliced(*print, 4).first.v);
  EXPECT_EQ(out.front(), '(');
  EXPECT_EQ(out.back(), ')');
}

TEST(DataJob, RunDataJobOutsideAStepRunsToCompletion) {
  value_t r = run_data_job(nullptr, make_equal_job(nested_list(100), nested_list(100)));
  EXPECT_TRUE(std::get<bool>(r.v));
  r = run_data_job(nullptr, make_print_job(nested_list(3)),
                   [](value_t s) { return value_t{std::get<std::string>(s.v) + "!"}; });
  EXPECT_EQ(std::get<std::string>(r.v), "(((1)))!");
}

// ---- the isolating copy (spawn-isolated's; state-data-set's store mode, td 4.3) -----------

namespace {

// One value of each kind the isolating copy refuses (S0.2, S0-Q4), with the kind its message
// names.
std::vector<std::pair<std::string, value_t>> refused_kinds() {
  const auto call = std::make_shared<async_call>("f", 1);
  auto wait = std::make_shared<data_object>();
  wait->type_name = detail::kLockWaitType;
  const value_t box = make_dict({{"__name__", value_t{std::string("Box")}}});
  // A user class derived from a built-in one is still a user class.
  const value_t derived = make_dict({{"__name__", value_t{std::string("V")}},
                                     {"__super__", value_t{exception_class("ValueError")}}});
  return {
      {"closure", value_t{std::make_shared<closure>()}},
      {"native function",
       value_t{native_fn{[](std::span<const value_t>) -> value_t { return nil_value(); }}}},
      {"generator", value_t{std::make_shared<generator>(std::make_shared<environment>())}},
      {"future", make_async_future(call)},
      {"future", detail::make_awaitable_handle(call)},
      {"lock form", detail::make_lock_ops(nullptr)},
      {"lock wait", value_t{wait}},
      {"object instance", make_dict({{"__class__", box}, {"n", value_t{int64_t{1}}}})},
      {"object instance", make_dict({{"__class__", derived}, {"message", value_t{"m"}}})},
  };
}

// state-data-set's refusal of `kind`, at the root.
std::string refusal_text(const std::string &kind) {
  return "state-data-set: cannot store " + std::string(kind[0] == 'o' ? "an " : "a ") + kind;
}

// The isolating copy of `v`, made in slices of `slice` nodes.
value_t isolate(const value_t &v, std::size_t slice = 0) {
  auto job = make_copy_job(v, copy_mode::isolate, "state-data-set");
  return run_sliced(*job, slice).first;
}

// What the isolating copy of `v` throws, or "" when it copies it.
std::string isolate_refusal(const value_t &v, std::size_t slice = 0) {
  try {
    isolate(v, slice);
  } catch (const std::runtime_error &e) {
    return e.what();
  }
  return "";
}

} // namespace

TEST(DataJob, IsolatingCopyRefusesAtAnyDepth) {
  // Each kind at the root, in a list and in a dict, and deep: the message names the kind and the
  // container it was found in.
  for (const auto &[kind, v] : refused_kinds()) {
    SCOPED_TRACE(kind);
    const std::string refused = refusal_text(kind);
    for (std::size_t slice : {0u, 1u}) {
      EXPECT_EQ(isolate_refusal(v, slice), refused);
      EXPECT_EQ(isolate_refusal(make_list({value_t{int64_t{1}}, v}), slice),
                refused + " (nested in a list)");
      EXPECT_EQ(isolate_refusal(make_dict({{"a", value_t{int64_t{1}}}, {"k", v}}), slice),
                refused + " (nested in a dict)");
      EXPECT_EQ(isolate_refusal(nested_list(40, v), slice), refused + " (nested in a list)");
      EXPECT_EQ(isolate_refusal(nested_list(40, make_dict({{"k", v}})), slice),
                refused + " (nested in a dict)");
    }
  }
}

TEST(DataJob, IsolatingCopyRefusesInALaterSlice) {
  // The slice that reaches the value refuses it; the slices before it built only the job's own
  // copy, and a refused job gives no result, so state-data-set's write (its job's `then`) never
  // runs.
  for (const auto &[kind, v] : refused_kinds()) {
    SCOPED_TRACE(kind);
    std::vector<value_t> elems(100, value_t{int64_t{7}});
    elems.push_back(make_dict({{"k", v}}));
    auto job = make_copy_job(make_list(std::move(elems)), copy_mode::isolate, "state-data-set");
    for (int i = 0; i < 10; ++i)
      ASSERT_FALSE(job->step(5));
    EXPECT_EQ(job->nodes(), 50u);
    try {
      run_sliced(*job, 5);
      ADD_FAILURE() << "not refused";
    } catch (const std::runtime_error &e) {
      EXPECT_EQ(std::string(e.what()), refusal_text(kind) + " (nested in a dict)");
    }
    EXPECT_EQ(job->nodes(), 102u); // the 101 elements and the dict's "k"

    bool written = false;
    EXPECT_THROW(run_data_job(nullptr,
                              make_copy_job(make_list({value_t{int64_t{1}}, v}), copy_mode::isolate,
                                            "state-data-set"),
                              [&](value_t) {
                                written = true;
                                return nil_value();
                              }),
                 std::runtime_error);
    EXPECT_FALSE(written);
  }
}

TEST(DataJob, IsolatingCopySharesDataObjectsAndBuiltinClasses) {
  // An ordinary data_object is shared under its read-only contract, at the root and nested.
  auto thing = std::make_shared<data_object>();
  thing->type_name = "thing";
  thing->payload = 42;
  EXPECT_EQ(std::get<data_object_ptr>(isolate(value_t{thing}).v), thing);
  const value_t holder = make_list({value_t{thing}, make_dict({{"t", value_t{thing}}})});
  const value_t held = isolate(holder, 1);
  const auto &hl = *std::get<list_ptr>(held.v);
  EXPECT_NE(std::get<list_ptr>(held.v), std::get<list_ptr>(holder.v));
  EXPECT_EQ(std::get<data_object_ptr>(hl[0].v), thing);
  EXPECT_EQ(std::get<data_object_ptr>(field(hl[1], "t")->v), thing);

  // Every built-in class dict is shared as it is: they are read-only (S0.1).
  ASSERT_EQ(exception_class_names().size(), 19u);
  for (const std::string &name : exception_class_names()) {
    const dict_ptr cls = exception_class(name);
    EXPECT_EQ(std::get<dict_ptr>(isolate(value_t{cls}).v), cls) << name;
  }

  // A built-in exception's instance is copied with its class shared: still a ValueError, its
  // own fields copied.
  const value_t exc =
      make_exception(exception_class("ValueError"), "bad", make_list({value_t{int64_t{1}}}), "dsl");
  const value_t copied = isolate(make_list({exc, exc}), 1);
  const auto &cl = *std::get<list_ptr>(copied.v);
  EXPECT_EQ(std::get<dict_ptr>(cl[0].v), std::get<dict_ptr>(cl[1].v)); // reached twice, one copy
  EXPECT_NE(std::get<dict_ptr>(cl[0].v), std::get<dict_ptr>(exc.v));
  EXPECT_EQ(class_of_instance(cl[0]), exception_class("ValueError"));
  EXPECT_NE(std::get<list_ptr>(field(cl[0], "data")->v), std::get<list_ptr>(field(exc, "data")->v));
  EXPECT_TRUE(is_instance(cl[0], exception_class("ValueError")));
  EXPECT_TRUE(values_equal(cl[0], exc));

  // Plain data that only looks like an instance or a future is copied: a `__class__` that is no
  // dict, a channel's future (a one-key dict naming the channel).
  for (const value_t &plain :
       {make_dict({{"__class__", value_t{std::string("Box")}}}), make_future("reply.1")}) {
    const value_t c = isolate(plain);
    EXPECT_NE(std::get<dict_ptr>(c.v), std::get<dict_ptr>(plain.v));
    EXPECT_TRUE(values_equal(c, plain)) << to_string(plain);
  }
}

TEST(DataJob, IsolatingCopyKeepsSharingAndCycles) {
  const value_t inner = make_list({value_t{int64_t{3}}});
  const value_t shared = make_dict({{"x", value_t{int64_t{1}}}});
  value_t c = isolate(make_list({inner, inner, shared, shared}));
  const auto &l = *std::get<list_ptr>(c.v);
  EXPECT_EQ(std::get<list_ptr>(l[0].v), std::get<list_ptr>(l[1].v));
  EXPECT_NE(std::get<list_ptr>(l[0].v), std::get<list_ptr>(inner.v));
  EXPECT_EQ(std::get<dict_ptr>(l[2].v), std::get<dict_ptr>(l[3].v));
  EXPECT_NE(std::get<dict_ptr>(l[2].v), std::get<dict_ptr>(shared.v));

  // A cycle through a list and a dict is copied as a cycle, each node once.
  auto cyclic = std::make_shared<std::vector<value_t>>();
  auto back = std::make_shared<ordered_map>();
  back->emplace_back("back", value_t{cyclic});
  cyclic->push_back(value_t{back});
  auto job = make_copy_job(value_t{cyclic}, copy_mode::isolate, "state-data-set");
  const value_t cy = run_sliced(*job, 1).first;
  EXPECT_EQ(job->nodes(), 2u);
  const list_ptr copied = std::get<list_ptr>(cy.v);
  const dict_ptr copied_back = std::get<dict_ptr>((*copied)[0].v);
  EXPECT_NE(copied, cyclic);
  EXPECT_NE(copied_back, back);
  EXPECT_EQ(std::get<list_ptr>((*copied_back)[0].second.v), copied);
  copied->clear(); // break both cycles
  cyclic->clear();
}

TEST(DataJob, IsolatingCopyKeepsWhatItMemoizedAlive) {
  // The memo is keyed by each source list's address. A source another process drops between two
  // slices stays allocated until the copy is done, or its address could come back as a new list
  // that the copy would take for it (R0a-mem-2). Share mode too: async arguments use it.
  for (copy_mode mode : {copy_mode::isolate, copy_mode::share}) {
    SCOPED_TRACE(mode == copy_mode::isolate ? "isolate" : "share");
    auto big = std::make_shared<std::vector<value_t>>();
    for (int i = 0; i < 100; ++i)
      big->push_back(make_list({value_t{int64_t{i}}}));
    auto job = make_copy_job(value_t{big}, mode, "state-data-set");
    for (int i = 0; i < 20; ++i)
      ASSERT_FALSE(job->step(1));
    const std::weak_ptr<std::vector<value_t>> first = std::get<list_ptr>((*big)[0].v);
    (*big)[0] = nil_value(); // copied, and in the memo
    EXPECT_FALSE(first.expired()) << "a memoized source was freed mid-copy";
    const value_t c = run_sliced(*job, 1).first;
    EXPECT_EQ(to_string((*std::get<list_ptr>(c.v))[0]), "(0)");
    job.reset();
    EXPECT_TRUE(first.expired()); // and freed with the job
  }
}

TEST(DataJob, IsolatingCopyRefusesOnlyAnInstancesShape) {
  // An object instance has the shape defclass and make_exception give it: "__class__" first, and
  // its class's "__name__" first, a class of any size. Any other dict holding a "__class__" key is
  // data, and is copied (R0-mid semantics 4).
  const value_t box = make_dict({{"__name__", value_t{std::string("Box")}}});
  // JSON's {"__class__": {"a": 1}}; "__class__" not first; an empty "class".
  for (const value_t &plain : {make_dict({{"__class__", make_dict({{"a", value_t{1}}})}}),
                               make_dict({{"a", value_t{1}}, {"__class__", box}}),
                               make_dict({{"__class__", make_dict()}})}) {
    SCOPED_TRACE(to_string(plain));
    const value_t c = isolate(plain);
    EXPECT_NE(std::get<dict_ptr>(c.v), std::get<dict_ptr>(plain.v));
    EXPECT_TRUE(values_equal(c, plain));
  }
  // A user class with many methods is still a class.
  const value_t big = make_dict({{"__name__", value_t{std::string("Big")}},
                                 {"a", value_t{1}},
                                 {"b", value_t{2}},
                                 {"c", value_t{3}},
                                 {"d", value_t{4}}});
  EXPECT_EQ(isolate_refusal(make_dict({{"__class__", big}})), refusal_text("object instance"));
  EXPECT_EQ(isolate_refusal(make_list({make_dict({{"__class__", box}, {"x", value_t{1}}})})),
            refusal_text("object instance") + " (nested in a list)");
}

namespace {

// The store copy of `v` (state-data-set's), or what it throws as "!" + the message.
std::string stored_or_refusal(const value_t &v, std::size_t slice = 0) {
  try {
    auto job = make_copy_job(v, copy_mode::store, "state-data-set");
    return to_string(run_sliced(*job, slice).first);
  } catch (const std::runtime_error &e) {
    return std::string("!") + e.what();
  }
}

value_t text(const char *s) { return value_t{std::string(s)}; }

// An instance of `cls` with an x and a list of tags, as defclass's constructor and set-attr make
// it.
value_t instance_of(const value_t &cls, int64_t x) {
  return make_dict({{"__class__", cls}, {"x", value_t{x}}, {"tags", make_list({text("t")})}});
}

} // namespace

TEST(DataJob, StoreModeKeepsAnInstanceByItsClassNames) {
  // DI-3: copy_mode::store (state-data-set's) copies a user-class instance's fields and makes its
  // class a dict of names only, down the chain, ending at the root or at a built-in class
  // (shared): one per class per copy. Its methods, natives and class-level fields stay behind.
  const value_t method{std::make_shared<closure>()};
  const value_t native{native_fn{[](std::span<const value_t>) -> value_t { return nil_value(); }}};
  const value_t base =
      make_dict({{"__name__", text("Base")}, {"init", native}, {"count", value_t{int64_t{7}}}});
  const value_t point = make_dict(
      {{"__name__", text("Point")}, {"__super__", base}, {"init", native}, {"describe", method}});
  const value_t err = make_dict({{"__name__", text("MyErr")},
                                 {"__super__", value_t{exception_class("ValueError")}},
                                 {"init", native}});
  const value_t source =
      make_list({instance_of(point, 1), instance_of(point, 2), instance_of(err, 3)});
  for (std::size_t slice : {0u, 1u}) {
    SCOPED_TRACE(slice);
    auto job = make_copy_job(source, copy_mode::store, "state-data-set");
    const value_t c = run_sliced(*job, slice).first;
    const auto &l = *std::get<list_ptr>(c.v);
    ASSERT_EQ(l.size(), 3u);
    EXPECT_EQ(to_string(l[0]),
              R"({"__class__": {"__name__": "Point", "__super__": {"__name__": "Base"}}, "x": 1, )"
              R"("tags": ("t")})");
    EXPECT_EQ(class_of_instance(l[0]), class_of_instance(l[1])); // one names-only class per class
    EXPECT_EQ(to_string(l[1]),
              R"({"__class__": {"__name__": "Point", "__super__": {"__name__": "Base"}}, "x": 2, )"
              R"("tags": ("t")})");
    const dict_ptr e = class_of_instance(l[2]);
    ASSERT_NE(e, nullptr);
    EXPECT_EQ(e->size(), 2u);
    EXPECT_EQ(class_name(e), "MyErr");
    EXPECT_EQ(std::get<dict_ptr>(field(value_t{e}, "__super__")->v), exception_class("ValueError"));
    EXPECT_TRUE(is_instance(l[2], exception_class("ValueError")));
    // 3 elements; each instance's class entry, x, tags and tags' element; the classes Point, Base
    // and MyErr.
    EXPECT_EQ(job->nodes(), 3u + 3u * 4u + 3u);
    // It is data the isolating copy still takes for instances (spawn-isolated's refusal stands),
    // and store mode stores again as it is.
    EXPECT_EQ(isolate_refusal(c), refusal_text("object instance") + " (nested in a list)");
    EXPECT_EQ(stored_or_refusal(c), to_string(c));
  }
}

TEST(DataJob, StoreModeRefusesWhatIsolateDoesButInstances) {
  // Every other kind the isolating copy refuses, store mode refuses with the same message.
  for (const auto &[kind, v] : refused_kinds()) {
    if (kind == "object instance")
      continue;
    SCOPED_TRACE(kind);
    for (std::size_t slice : {0u, 1u}) {
      EXPECT_EQ(stored_or_refusal(v, slice), "!" + refusal_text(kind));
      EXPECT_EQ(stored_or_refusal(make_list({value_t{int64_t{1}}, v}), slice),
                "!" + refusal_text(kind) + " (nested in a list)");
      EXPECT_EQ(stored_or_refusal(nested_list(40, make_dict({{"k", v}})), slice),
                "!" + refusal_text(kind) + " (nested in a dict)");
    }
  }
  // An instance's fields are copied as any dict's: a closure in one is refused.
  const value_t box = make_dict({{"__name__", text("Box")}});
  EXPECT_EQ(stored_or_refusal(
                make_dict({{"__class__", box}, {"f", value_t{std::make_shared<closure>()}}})),
            "!" + refusal_text("closure") + " (nested in a dict)");
}

TEST(DataJob, StoreModeRefusesAClassItCannotName) {
  // A class whose name is not a string, whose "__super__" is a dict that is no class, or whose
  // chain loops, can't be stored by its names: refused as an object instance, naming where the
  // instance is.
  auto looped = std::make_shared<ordered_map>();
  looped->emplace_back("__name__", text("L"));
  looped->emplace_back("__super__",
                       make_dict({{"__name__", text("M")}, {"__super__", value_t{looped}}}));
  const value_t unnamed = make_dict({{"__name__", value_t{int64_t{5}}}});
  const value_t bad_super =
      make_dict({{"__name__", text("P")}, {"__super__", make_dict({{"a", value_t{1}}})}});
  for (const value_t &cls : {value_t{looped}, unnamed, bad_super}) {
    EXPECT_EQ(stored_or_refusal(make_dict({{"__class__", cls}})),
              "!" + refusal_text("object instance"));
    EXPECT_EQ(stored_or_refusal(make_list({make_dict({{"__class__", cls}})})),
              "!" + refusal_text("object instance") + " (nested in a list)");
  }
  looped->clear(); // break the cycle
  // A "__super__" that is no dict ends the chain, as class_chain reads it.
  EXPECT_EQ(stored_or_refusal(make_dict(
                {{"__class__", make_dict({{"__name__", text("P")}, {"__super__", value_t{1}}})}})),
            R"({"__class__": {"__name__": "P"}})");
}

TEST(DataJob, TheReadCopyRebuildsAnInstanceWithTheReadersClass) {
  // DI-1, DI-2, DI-4, DI-6: make_read_copy_job (state-data-get's) gives each instance the reader's
  // class of its most-derived name when that class's chain of names is the instance's, else a list
  // of the names (a plain dict). Each chain is looked up once per copy. The writer's class, names
  // only or real, is nowhere in the copy.
  const value_t native{native_fn{[](std::span<const value_t>) -> value_t { return nil_value(); }}};
  const value_t writers_method{std::make_shared<closure>()};
  const value_t stored = make_dict(
      {{"__name__", text("Point")}, {"__super__", make_dict({{"__name__", text("Base")}})}});
  const value_t real =
      make_dict({{"__name__", text("Point")},
                 {"__super__", make_dict({{"__name__", text("Base")}, {"init", native}})},
                 {"init", native},
                 {"describe", writers_method}});
  const auto readers_class = [&](const char *name, const value_t &super) {
    std::vector<std::pair<std::string, value_t>> d = {{"__name__", text(name)}};
    if (!super.is_nil())
      d.emplace_back("__super__", super);
    d.emplace_back("init", native);
    d.emplace_back("describe", value_t{std::make_shared<closure>()});
    return std::get<dict_ptr>(make_dict(std::move(d)).v);
  };
  const dict_ptr base = readers_class("Base", nil_value());
  const dict_ptr point = readers_class("Point", value_t{base});
  const dict_ptr flat = readers_class("Point", nil_value());
  std::unordered_map<std::string, dict_ptr> classes;
  int lookups = 0;
  const class_lookup lookup = [&](const std::string &name) -> dict_ptr {
    ++lookups;
    auto found = classes.find(name);
    return found == classes.end() ? nullptr : found->second;
  };
  const value_t shared = instance_of(stored, 1);
  const value_t source = make_list({shared, shared, instance_of(stored, 2), instance_of(real, 3),
                                    make_exception(exception_class("KeyError"), "k")});
  const auto read = [&](class_lookup with, std::size_t slice) {
    lookups = 0;
    return run_sliced(*make_read_copy_job(source, std::move(with)), slice).first;
  };
  for (std::size_t slice : {0u, 1u}) {
    SCOPED_TRACE(slice);
    // The reader's Point < Base: every Point is the reader's, the writer's method is gone, the
    // fields are copied, an instance reached twice is one copy, and a built-in exception keeps
    // its class.
    classes = {{"Point", point}, {"Base", base}};
    value_t c = read(lookup, slice);
    const auto &l = *std::get<list_ptr>(c.v);
    ASSERT_EQ(l.size(), 5u);
    for (std::size_t i = 0; i < 4; ++i)
      EXPECT_EQ(class_of_instance(l[i]), point) << i;
    EXPECT_EQ(std::get<dict_ptr>(l[0].v), std::get<dict_ptr>(l[1].v));
    EXPECT_NE(std::get<dict_ptr>(l[0].v), std::get<dict_ptr>(shared.v));
    EXPECT_EQ(std::get<int64_t>(field(l[3], "x")->v), 3);
    EXPECT_NE(std::get<list_ptr>(field(l[0], "tags")->v),
              std::get<list_ptr>(field(shared, "tags")->v));
    EXPECT_EQ(class_of_instance(l[4]), exception_class("KeyError"));
    EXPECT_EQ(lookups, 1); // one chain of names: looked up once

    // A Point with another chain, and no lookup at all: plain dicts, the names as a list.
    classes = {{"Point", flat}, {"Base", base}};
    for (const value_t &plain : {read(lookup, slice), read(nullptr, slice)}) {
      const auto &pl = *std::get<list_ptr>(plain.v);
      EXPECT_EQ(to_string(pl[0]), R"({"__class__": ("Point" "Base"), "x": 1, "tags": ("t")})");
      EXPECT_EQ(to_string(pl[3]), R"({"__class__": ("Point" "Base"), "x": 3, "tags": ("t")})");
      EXPECT_EQ(class_of_instance(pl[4]), exception_class("KeyError"));
    }
  }
}

TEST(DataJob, ShareModeStillSharesClosures) {
  // Share mode (state-data-get's copy, async arguments) is as before, but for the built-in class
  // dicts: it refuses nothing, shares everything that is not a list or dict, copies every other
  // dict, and shares a built-in class's (read-only since S0.1), so a read-back exception can be
  // stored again.
  const auto clo = std::make_shared<closure>();
  const auto gen = std::make_shared<generator>(std::make_shared<environment>());
  const auto call = std::make_shared<async_call>("f", 1);
  const value_t future = make_async_future(call);
  const value_t lock = detail::make_lock_ops(nullptr);
  const value_t box = make_dict(
      {{"__class__", make_dict({{"__name__", value_t{std::string("Box")}}})}, {"n", value_t{1}}});
  const value_t exc = make_exception(exception_class("KeyError"), "k", nil_value(), "dsl");
  const value_t source = make_list(
      {value_t{clo}, value_t{gen},
       value_t{native_fn{[](std::span<const value_t>) -> value_t { return nil_value(); }}}, future,
       lock, box, exc});
  for (bool explicit_mode : {false, true}) {
    SCOPED_TRACE(explicit_mode ? "copy_mode::share" : "the defaults");
    auto job = explicit_mode ? make_copy_job(source, copy_mode::share, "state-data-get")
                             : make_copy_job(source);
    const value_t c = run_sliced(*job, 1).first;
    const auto &l = *std::get<list_ptr>(c.v);
    ASSERT_EQ(l.size(), 7u);
    EXPECT_EQ(std::get<closure_ptr>(l[0].v), clo);
    EXPECT_EQ(std::get<generator_ptr>(l[1].v), gen);
    EXPECT_TRUE(std::holds_alternative<native_fn>(l[2].v));
    EXPECT_NE(std::get<dict_ptr>(l[3].v), std::get<dict_ptr>(future.v)); // the dict is copied,
    EXPECT_TRUE(is_async_future(l[3]));                                  // its handle shared
    EXPECT_EQ(std::get<data_object_ptr>(field(l[3], "__async_call__")->v),
              std::get<data_object_ptr>(field(future, "__async_call__")->v));
    EXPECT_EQ(std::get<data_object_ptr>(l[4].v), std::get<data_object_ptr>(lock.v));
    EXPECT_NE(std::get<dict_ptr>(l[5].v), std::get<dict_ptr>(box.v)); // an instance and its class
    EXPECT_NE(class_of_instance(l[5]), class_of_instance(box));       // are copied
    EXPECT_EQ(class_of_instance(l[6]), exception_class("KeyError"));  // a built-in one is shared
    EXPECT_TRUE(is_instance(l[6], exception_class("KeyError")));
    EXPECT_EQ(isolate_refusal(c), "state-data-set: cannot store a closure (nested in a list)");
    EXPECT_EQ(isolate_refusal(l[6]), ""); // the read-back exception is stored again
  }
}

TEST(DataJob, CopyNamesItsCallerAtTheDeadline) {
  // The copy's deadline names its caller: state-data-get by default, as before.
  exec_context ctx;
  eval_deadline_guard spent(ctx, 0.0);
  const value_t v = make_list({value_t{int64_t{1}}});
  const auto timeout_of = [&ctx](data_job &job) -> std::string {
    try {
      job.bind(&ctx);
      job.step(0);
    } catch (const evaluation_timeout &e) {
      return e.what();
    }
    return "";
  };
  EXPECT_EQ(timeout_of(*make_copy_job(v)), "state-data-get: evaluation exceeded timeout");
  EXPECT_EQ(timeout_of(*make_copy_job(v, copy_mode::isolate, "state-data-set")),
            "state-data-set: evaluation exceeded timeout");
}

// ---- values restored from a snapshot ---------------------------------------------------

namespace {

// An async scheduler with the state intrinsics on the app tree, as a host has one.
struct intrinsics_world {
  async_scheduler sched;
  process_ptr proc = make_process();
  intrinsics_context ictx;
  environment_ptr env = builtins::make_default_environment();

  explicit intrinsics_world(cvc::state &tree, std::size_t step_nodes = 0) {
    data_options data;
    data.step_nodes = step_nodes;
    sched.set_data_defaults(data);
    ictx.sched = &sched;
    ictx.proc = proc;
    apply_chroot(ictx, tree, "");
    register_intrinsics(env, &ictx);
  }
  int submit(const std::string &script) {
    execute_options opts;
    opts.env = environment::extend(env);
    opts.max_time = 60.0;
    const int pid = sched.execute(script, opts);
    adopt(pid);
    return pid;
  }
  void adopt(int pid) {
    ictx.pid = pid;
    proc->pid = pid;
  }
  // Step until `done`, at most `max` steps.
  template <class Done> bool step_until(Done done, int max = 100000) {
    for (int i = 0; i < max && !done(); ++i) {
      sched.drain_ingress();
      sched.sync_step();
    }
    return done();
  }
  bool finished(int pid) const {
    const auto info = sched.get_process_info(pid);
    return !info || is_finished(info->status);
  }
  std::string outcome(int pid) const {
    if (const auto r = sched.get_result(pid))
      return to_string(*r);
    return "<" + sched.get_exit_error(pid).value_or("no result") + ">";
  }
};

std::string value_at(cvc::state &root, const std::string &path) {
  cvc::state *node = root.findDescendant(path);
  return node ? node->value() : std::string();
}

} // namespace

TEST(DataJob, ARestoredBuiltinClassIsTheBuiltinOne) {
  // A snapshot writes a built-in class dict as data, its init as a native that decodes as nil.
  // Decoded, it is that class again: read-only, and shared by the isolating copy, so a restored
  // exception is stored as one made here would be (R0-mid semantics 3).
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  for (const std::string &name : exception_class_names()) {
    SCOPED_TRACE(name);
    const value_t exc = make_exception(exception_class(name), "m");
    encode_value(root("snap.each." + name), exc);
    const value_t restored = decode_value(root("snap.each." + name));
    EXPECT_NE(std::get<dict_ptr>(restored.v), std::get<dict_ptr>(exc.v));
    EXPECT_EQ(class_of_instance(restored), exception_class(name));
    const value_t stored = isolate(make_list({restored}));
    EXPECT_EQ(class_of_instance((*std::get<list_ptr>(stored.v))[0]), exception_class(name));
  }
  // A class dict alone (an environment's ValueError.__cls_dict__), and one deep enough to be
  // written into the spill table.
  encode_value(root("snap.cls"), value_t{exception_class("DeadlockError")});
  EXPECT_EQ(std::get<dict_ptr>(decode_value(root("snap.cls")).v), exception_class("DeadlockError"));
  encode_value(root("snap.deep"), nested_list(20, value_t{exception_class("KeyError")}));
  value_t at = decode_value(root("snap.deep"));
  for (int i = 0; i < 20; ++i)
    at = value_t{(*std::get<list_ptr>(at.v))[0]};
  EXPECT_EQ(std::get<dict_ptr>(at.v), exception_class("KeyError"));
}

TEST(DataJob, ARestoredUserClassNamedLikeABuiltinStaysAUserClass) {
  // Only the built-in shape is relinked: a class with an init or finalize of its own, or whose
  // superclass is not the built-in one, stays the user class it was: its instance is refused by
  // the isolating copy (spawn-isolated's), and state-data-set's stores it by its names (DI-3).
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  const value_t own_init{std::make_shared<closure>()};
  const value_t native{native_fn{[](std::span<const value_t>) -> value_t { return nil_value(); }}};
  const value_t exception{exception_class("Exception")};
  const value_t named{std::string("ValueError")};
  const std::vector<value_t> classes = {
      // (defclass ValueError Exception (init (self m) ...))
      make_dict({{"__name__", named}, {"__super__", exception}, {"init", own_init}}),
      // (defclass ValueError Exception): inherited init and finalize
      make_dict(
          {{"__name__", named}, {"__super__", exception}, {"init", native}, {"finalize", native}}),
      // Exception's keys, but not its name
      make_dict({{"__name__", named}, {"init", native}}),
      // its superclass a user class named Exception
      make_dict({{"__name__", named},
                 {"__super__",
                  make_dict({{"__name__", value_t{std::string("Exception")}}, {"init", own_init}})},
                 {"init", native}}),
      // Exception's shape, but an init that is no native's nil
      make_dict({{"__name__", value_t{std::string("Exception")}}, {"init", value_t{1}}}),
  };
  for (std::size_t i = 0; i < classes.size(); ++i) {
    SCOPED_TRACE(i);
    const std::string path = "snap.user." + std::to_string(i);
    encode_value(root(path), make_dict({{"__class__", classes[i]}, {"message", value_t{"m"}}}));
    const value_t restored = decode_value(root(path));
    const dict_ptr cls = class_of_instance(restored);
    ASSERT_NE(cls, nullptr);
    EXPECT_FALSE(is_builtin_class_dict(cls.get()));
    EXPECT_EQ(isolate_refusal(restored), refusal_text("object instance"));
    const value_t stored =
        run_sliced(*make_copy_job(restored, copy_mode::store, "state-data-set"), 0).first;
    EXPECT_EQ(class_chain(class_of_instance(stored)), class_chain(cls));
    EXPECT_FALSE(is_builtin_class_dict(class_of_instance(stored).get()));
  }
}

TEST(DataStepsStateDataSet, ARestoredProcessStoresItsCaughtException) {
  // A process holding a caught ValueError is snapshotted on one scheduler and restored on another
  // (a migration's path). It still catches it by class, and state-data-set stores it. A user class
  // named ValueError comes back as that user class (mutable), and its instance is stored by its
  // chain of names (DI-3).
  const struct {
    const char *define;
    const char *expected;
  } programs[] = {
      {"", R"(("caught" "ValueError" "read-only" "stored"))"},
      {R"((defclass ValueError Exception (init (self m) (set-attr self "message" m) self)))",
       R"(("caught" "ValueError" "changed" "stored"))"},
  };
  for (const auto &p : programs) {
    SCOPED_TRACE(p.define);
    cvc::app app;
    cvc::state &root = cvc::state::instance(app);
    intrinsics_world a(root), b(root);
    const int pid = a.submit("(begin " + std::string(p.define) + R"(
        (set e (try (raise (ValueError "v")) (catch (x) x)))
        (state-set "ready" "1")
        (while (not (state-exists "go")) nil)
        (list (try (raise e) (catch (ValueError y) "caught"))
              (get-attr (get-attr e "__class__") "__name__")
              (try (begin (set-attr (get-attr e "__class__") "x" 1) "changed")
                   (catch (TypeError t) "read-only"))
              (try (begin (state-data-set "k" e) "stored") (catch (z) (get-attr z "message"))))))");
    ASSERT_TRUE(a.step_until([&] { return value_at(root, "ready") == "1"; }));
    ASSERT_TRUE(a.sched.snapshot(pid, root("snap")));
    a.sched.kill(pid);
    const int moved = b.sched.restore(root("snap"), b.env);
    b.adopt(moved);
    root("go").value(std::string("1"));
    ASSERT_TRUE(b.step_until([&] { return b.finished(moved); }));
    EXPECT_EQ(b.outcome(moved), p.expected);
  }
}

TEST(DataStepsStateDataSet, ASlicedStoreKeepsWhatItCopiedAlive) {
  // state-data-set copying a slice a step (a host's data.step_nodes, here 1) while another process
  // sharing the value (a common environment's binding) drops an element it copied already: that
  // element stays allocated to the end of the copy, which stores what it copied (R0a-mem-2).
  cvc::app app;
  intrinsics_world w(cvc::state::instance(app), 1);
  auto big = std::make_shared<std::vector<value_t>>();
  for (int i = 0; i < 400; ++i)
    big->push_back(make_list({value_t{std::string("old")}, value_t{int64_t{i}}}));
  w.env->set("big", value_t{big});
  const int pid = w.submit(R"((begin (state-data-set "k" big) (state-data-get "k")))");
  for (int s = 0; s < 600 && !w.finished(pid); ++s) {
    w.sched.drain_ingress();
    w.sched.sync_step();
  }
  ASSERT_FALSE(w.finished(pid)) << "the copy ended before the drop";
  const std::weak_ptr<std::vector<value_t>> first = std::get<list_ptr>((*big)[0].v);
  (*big)[0] = nil_value(); // the other process's set-nth
  EXPECT_FALSE(first.expired()) << "a copied source was freed mid-copy";
  ASSERT_TRUE(w.step_until([&] { return w.finished(pid); }));
  const value_t got = w.sched.get_result(pid).value_or(nil_value());
  ASSERT_TRUE(std::holds_alternative<list_ptr>(got.v)) << w.outcome(pid);
  EXPECT_EQ(to_string((*std::get<list_ptr>(got.v))[0]), R"(("old" 0))");
  EXPECT_EQ(std::get<list_ptr>(got.v)->size(), 400u);
}

TEST(DataStepsStateDataSet, AJsonDictWithAClassKeyIsStored) {
  // Parsed JSON with a "__class__" key is data, whatever that key holds (R0-mid semantics 4).
  cvc::app app;
  intrinsics_world w(cvc::state::instance(app));
  const int pid = w.submit(R"((begin
      (state-data-set "a" (json-parse "{\"__class__\": {\"a\": 1}}"))
      (state-data-set "b" (json-parse "{\"x\": 1, \"__class__\": {\"__name__\": \"Box\"}}"))
      (list (state-data-get "a") (state-data-get "b"))))");
  ASSERT_TRUE(w.step_until([&] { return w.finished(pid); }));
  EXPECT_EQ(w.outcome(pid),
            R"(({"__class__": {"a": 1}} {"x": 1, "__class__": {"__name__": "Box"}}))");
}

// ---- object instances on the data channel (DI-1..DI-7) -----------------------------------
//
// state-data-set stores an instance as its fields and its class's chain of names; state-data-get
// rebuilds it with the reader's own class of that name, found where the reader calls, or gives a
// plain dict when the reader has none (docs/roadmap/STATE_EXEC_ROADMAP.md, decisions DI-1..DI-7).
// Two programs on one tree, each with its own environment: one writes, the other reads.

namespace {

// `script` run to its end on `w`: its outcome.
std::string run_on(intrinsics_world &w, const std::string &script) {
  const int pid = w.submit(script);
  if (!w.step_until([&] { return w.finished(pid); }))
    return "<not finished>";
  return w.outcome(pid);
}

// The writer's Point: an init, a method the readers' Points have too, and one they don't.
const std::string kWriterPoint =
    R"((defclass Point (init (self x y) (set-attr self "x" x) (set-attr self "y" y) self)
                       (describe (self) (list "writer" (get-attr self "x")))
                       (secret (self) "the writer's")))";

// The writer's program: its Point, then `body`.
std::string writer_program(const std::string &body) {
  return "(begin " + kWriterPoint + " " + body + ")";
}

} // namespace

TEST(DataInstances, AReaderRebuildsAnInstanceWithItsOwnClass) {
  // The reader's Point is the one that runs: its method, not the writer's; the writer's other
  // method is not there; isinstance holds; the reader's change is its own copy's. Whole and a
  // node per step (the lookup then runs in a later slice).
  for (std::size_t slice : {0u, 1u}) {
    SCOPED_TRACE(slice);
    cvc::app app;
    cvc::state &root = cvc::state::instance(app);
    intrinsics_world writer(root, slice), reader(root, slice);
    ASSERT_EQ(run_on(writer, writer_program(R"((state-data-set "p" (Point 1 2)) (list "stored"))")),
              R"(("stored"))");
    EXPECT_EQ(run_on(reader, R"((begin
        (defclass Point (describe (self) (list "reader" (get-attr self "x"))))
        (set p (state-data-get "p"))
        (set-attr p "x" 9)
        (list (send p "describe") (get-attr p "y") (isinstance p Point)
              (try (send p "secret") (catch (KeyError e) "no secret"))
              (get-attr (state-data-get "p") "x"))))"),
              R"((("reader" 9) 2 #t "no secret" 1))");
  }
}

TEST(DataInstances, AReaderWithoutTheClassGetsAPlainDict) {
  // DI-4: the fields in their order, "__class__" the chain of names as a list. It is plain data:
  // stored again it is a dict, even to a reader that has the class.
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  intrinsics_world writer(root), reader(root);
  ASSERT_EQ(run_on(writer, R"((begin (defclass Base) (defclass Derived Base)
                                 (set d (Derived)) (set-attr d "n" 1)
                                 (state-data-set "d" d) (list "stored")))"),
            R"(("stored"))");
  ASSERT_EQ(run_on(writer, writer_program(R"((state-data-set "p" (Point 1 2)) (list "stored"))")),
            R"(("stored"))");
  EXPECT_EQ(
      run_on(reader, R"((list (state-data-get "d") (state-data-get "p")))"),
      R"(({"__class__": ("Derived" "Base"), "n": 1} {"__class__": ("Point"), "x": 1, "y": 2}))");
  EXPECT_EQ(run_on(reader, R"((begin (set p (state-data-get "p")) (state-data-set "p2" p)
                                (list (get-attr p "x") (try (send p "describe") (catch (e) "no object")))))"),
            R"((1 "no object"))");
  EXPECT_EQ(run_on(reader, R"((begin (defclass Point)
                                (set p2 (state-data-get "p2"))
                                (list (get-attr p2 "__class__") (isinstance p2 Point))))"),
            R"((("Point") #f))");
}

TEST(DataInstances, AClassMatchesByItsWholeChainOfNames) {
  // DI-2: the reader's class of that name is used only when its chain of names is the stored one;
  // otherwise the reader has no class of that name for it, and gets the plain dict.
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  intrinsics_world writer(root), reader(root);
  ASSERT_EQ(
      run_on(writer, R"((begin (defclass Base) (defclass Point Base (describe (self) "writer"))
                                 (state-data-set "p" (Point)) (list "stored")))"),
      R"(("stored"))");
  const std::string read =
      R"( (set p (state-data-get "p"))
          (if (= (type-of (get-attr p "__class__")) "list") (get-attr p "__class__")
              (send p "describe")))";
  const std::pair<const char *, const char *> readers[] = {
      {R"((defclass Point (describe (self) "flat")))", R"(("Point" "Base"))"},
      {R"((defclass Shape) (defclass Point Shape (describe (self) "shape")))",
       R"(("Point" "Base"))"},
      {R"((defclass Root) (defclass Base Root) (defclass Point Base (describe (self) "deeper")))",
       R"(("Point" "Base"))"},
      {R"((set Point.__cls_dict__ 5))", R"(("Point" "Base"))"},
      {R"((set Point.__cls_dict__ (dict "__name__" "Point")))", R"(("Point" "Base"))"},
      {R"((defclass Base) (defclass Point Base (describe (self) "match")))", R"("match")"},
  };
  for (const auto &[define, expected] : readers) {
    SCOPED_TRACE(define);
    EXPECT_EQ(run_on(reader, std::string("(begin ") + define + read + ")"), expected);
  }
}

TEST(DataInstances, TheClassIsTheOneTheNameMeansWhereTheReaderCalls) {
  // DI-1: the name is looked up from the frame that calls state-data-get, through its scopes: a
  // class defined inside a function shadows the program's own there, and is found nowhere else.
  // Also when state-data-get is the function a job calls (collections.map's), in later slices.
  for (std::size_t slice : {0u, 1u}) {
    SCOPED_TRACE(slice);
    cvc::app app;
    cvc::state &root = cvc::state::instance(app);
    intrinsics_world writer(root, slice), reader(root, slice);
    ASSERT_EQ(run_on(writer, writer_program(R"((state-data-set "p" (Point 1 2)) (list "stored"))")),
              R"(("stored"))");
    EXPECT_EQ(run_on(reader, R"((begin
        (defclass Point (describe (self) "global"))
        (defun local-read ()
          (begin (defclass Point (describe (self) "local")) (send (state-data-get "p") "describe")))
        (defun plain-read () (send (state-data-get "p") "describe"))
        (list (local-read) (plain-read) (send (state-data-get "p") "describe"))))"),
              R"(("local" "global" "global"))");
    EXPECT_EQ(run_on(reader, R"((begin
        (defun inner-read ()
          (begin (defclass Point (describe (self) "inner"))
                 (list (send (state-data-get "p") "describe")
                       (collections.map (collections.map (list "p" "p" "p") state-data-get)
                                        (lambda (q) (send q "describe"))))))
        (list (inner-read) (get-attr (state-data-get "p") "__class__"))))"),
              R"((("inner" ("inner" "inner" "inner")) ("Point")))");
  }
}

TEST(DataInstances, NestedInstancesAreRebuiltAndKeepTheirSharing) {
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  intrinsics_world writer(root), reader(root);
  ASSERT_EQ(run_on(writer, R"((begin
      (defclass Point (init (self x) (set-attr self "x" x) self))
      (defclass Line (init (self a b) (set-attr self "a" a) (set-attr self "b" b) self))
      (set q (Point 3))
      (state-data-set "v" (list (Line q q) (Point 4)))
      (list "stored")))"),
            R"(("stored"))");
  // Both classes: both rebuilt, and the Point reached twice is one Point.
  EXPECT_EQ(run_on(reader, R"((begin (defclass Point) (defclass Line)
      (set v (state-data-get "v")) (set l (nth v 0))
      (set-attr (get-attr l "a") "x" 30)
      (list (isinstance l Line) (isinstance (get-attr l "a") Point) (get-attr (get-attr l "b") "x")
            (isinstance (nth v 1) Point) (get-attr (nth v 1) "x"))))"),
            R"((#t #t 30 #t 4))");
  // Point only: the Line is a plain dict, the Points in it are Points.
  EXPECT_EQ(run_on(reader, R"((begin (defclass Point)
      (set l (nth (state-data-get "v") 0))
      (list (get-attr l "__class__") (isinstance (get-attr l "a") Point))))"),
            R"((("Line") #t))");
}

TEST(DataInstances, RebuildingRunsNoInit) {
  // DI-5: the reader's init is not called: the fields are the stored ones, and nothing it does
  // happens.
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  intrinsics_world writer(root), reader(root);
  ASSERT_EQ(run_on(writer, writer_program(R"((state-data-set "p" (Point 1 2)) (list "stored"))")),
            R"(("stored"))");
  EXPECT_EQ(run_on(reader, R"((begin
      (defclass Point (init (self x y) (state-set "init.ran" "1") (set-attr self "x" 100) self))
      (set p (state-data-get "p"))
      (list (get-attr p "x") (isinstance p Point) (state-exists "init.ran"))))"),
            R"((1 #t #f))");
}

TEST(DataInstances, UserExceptionsAreStoredAndRebuilt) {
  // DI-7: a user exception class's instance is stored, and so is a built-in exception whose cause
  // is one (both refused before). The reader with the class raises and catches it by its built-in
  // ancestor; the reader without it gets the plain dict.
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  intrinsics_world writer(root), reader(root);
  ASSERT_EQ(run_on(writer, R"((begin (defclass MyErr ValueError)
      (state-data-set "e" (try (raise (MyErr "m")) (catch (x) x)))
      (state-data-set "c" (try (try (raise (MyErr "inner")) (catch (x) (raise (KeyError "outer"))))
                               (catch (y) y)))
      (list "stored")))"),
            R"(("stored"))");
  EXPECT_EQ(run_on(reader, R"((begin (defclass MyErr ValueError)
      (set e (state-data-get "e")) (set c (state-data-get "c"))
      (list (try (raise e) (catch (ValueError z) (get-attr z "message"))) (isinstance e MyErr)
            (get-attr c "message") (isinstance (get-attr c "cause") MyErr)
            (get-attr (get-attr c "cause") "message"))))"),
            R"(("m" #t "outer" #t "inner"))");
  EXPECT_EQ(run_on(reader, R"((begin (set e (state-data-get "e"))
      (list (get-attr e "__class__") (get-attr e "message")
            (isinstance (state-data-get "c") KeyError))))"),
            R"((("MyErr" "ValueError" "Exception") "m" #t))");
}

TEST(DataInstances, DataOfAnInstancesShapeIsStoredAsOne) {
  // DI-3: parsed JSON of exactly an instance's shape (refused before) is stored as an instance of
  // P, and read back as the reader's P.
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  intrinsics_world writer(root), reader(root);
  // Kept out of the macro's arguments: MSVC's preprocessor misreads a \" in a raw string there.
  const char *store_json = R"((begin
      (state-data-set "j" (json-parse "{\"__class__\": {\"__name__\": \"P\"}, \"v\": 1}"))
      (list "stored")))";
  ASSERT_EQ(run_on(writer, store_json), R"(("stored"))");
  EXPECT_EQ(run_on(reader, R"((begin (defclass P (get-v (self) (get-attr self "v")))
      (set j (state-data-get "j")) (list (send j "get-v") (isinstance j P))))"),
            R"((1 #t))");
}

TEST(DataInstances, AnInstanceAHostParkedIsRebuiltToo) {
  // DI-6: an instance with its real class, put on a node by a host without state-data-set's copy,
  // still reaches a reader with the reader's class, never with the writer's methods. Neither
  // world outlives its scheduler: the reader's rebuilt instance keeps nothing of the reader's
  // past it, and the writer's goes once the host has taken its instance off the node.
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  std::weak_ptr<environment> writer_env, reader_env;
  std::weak_ptr<dict_ptr::element_type> writer_class;
  {
    intrinsics_world writer(root), reader(root);
    writer_env = writer.env;
    reader_env = reader.env;
    // The host takes the instance off the node before the worlds go (this guard goes first, on
    // an ASSERT's return too). The instance holds the writer's class, whose methods hold the
    // environment the class is bound in: a cycle the writer's last collection, as its scheduler
    // goes, frees only when nothing outside it holds it (heap.h, cycle_registry_deleter).
    struct unpark {
      cvc::state &node;
      ~unpark() { node.data(boost::any()); }
    } unpark_h{root("h")};
    const int pid = writer.submit(writer_program("(Point 5 6)"));
    ASSERT_TRUE(writer.step_until([&] { return writer.finished(pid); }));
    const std::optional<value_t> made = writer.sched.get_result(pid);
    ASSERT_TRUE(made && class_of_instance(*made)) << writer.outcome(pid);
    writer_class = class_of_instance(*made);
    root("h").data(boost::any(*made));
    EXPECT_EQ(
        run_on(reader,
               R"((begin (defclass Point (describe (self) (list "reader" (get-attr self "x"))))
        (set h (state-data-get "h"))
        (list (send h "describe") (try (send h "secret") (catch (KeyError e) "no secret")))))"),
        R"((("reader" 5) "no secret"))");
    EXPECT_EQ(run_on(reader, R"((state-data-get "h"))"),
              R"({"__class__": ("Point"), "x": 5, "y": 6})");
  }
  EXPECT_TRUE(writer_class.expired());
  EXPECT_TRUE(writer_env.expired());
  EXPECT_TRUE(reader_env.expired());
}

// ---- the evaluator ------------------------------------------------------------

class DataStepsEvaluator : public ::testing::Test {
protected:
  environment_ptr env = builtins::make_default_environment();
  stackless_evaluator ev{env};

  // A state evaluating `script`, with data_step_nodes = `slice`, in an environment where `a` and
  // `b` are separately built n-deep lists.
  evaluator_state state(const std::string &script, std::size_t slice, std::size_t n = 1000) {
    auto run_env = environment::extend(env);
    run_env->set("a", nested_list(n));
    run_env->set("b", nested_list(n));
    evaluator_state st = ev.create_state(parse(script), run_env);
    st.data_step_nodes = slice;
    st.stats.start();
    return st;
  }
};

TEST_F(DataStepsEvaluator, NativeCallRunsASlicePerStep) {
  evaluator_state whole = state("(= a b)", 0);
  const int whole_steps = step_to_done(ev, whole);
  EXPECT_TRUE(std::get<bool>(whole.result.v));
  EXPECT_EQ(whole.stats.steps(step_kind::data), 0u);
  EXPECT_GE(whole.stats.data_nodes(), 1000u); // counted, though done in one step

  evaluator_state sliced = state("(= a b)", 64);
  const int sliced_steps = step_to_done(ev, sliced);
  EXPECT_TRUE(std::get<bool>(sliced.result.v));
  EXPECT_GE(sliced.stats.steps(step_kind::data), 1000u / 64 - 1);
  EXPECT_EQ(sliced_steps, whole_steps + static_cast<int>(sliced.stats.steps(step_kind::data)));
  EXPECT_EQ(sliced.stats.steps(step_kind::eval), whole.stats.steps(step_kind::eval));
}

TEST_F(DataStepsEvaluator, PrintingAndNotEqualSlice) {
  evaluator_state s = state("(str a)", 50);
  step_to_done(ev, s);
  EXPECT_EQ(std::get<std::string>(s.result.v), to_string(nested_list(1000)));
  EXPECT_GT(s.stats.steps(step_kind::data), 10u);

  evaluator_state ne = state("(!= a b)", 50);
  step_to_done(ev, ne);
  EXPECT_FALSE(std::get<bool>(ne.result.v));
  EXPECT_GT(ne.stats.steps(step_kind::data), 10u);

  evaluator_state cat = state("(str-concat \"a=\" a)", 50);
  step_to_done(ev, cat);
  EXPECT_EQ(std::get<std::string>(cat.result.v), "a=" + to_string(nested_list(1000)));
}

TEST_F(DataStepsEvaluator, SmallWorkTakesNoExtraSteps) {
  evaluator_state few = state("(= (list 1 2 3) (list 1 2 3))", 64);
  evaluator_state whole = state("(= (list 1 2 3) (list 1 2 3))", 0);
  EXPECT_EQ(step_to_done(ev, few), step_to_done(ev, whole));
  EXPECT_EQ(few.stats.steps(step_kind::data), 0u);
}

TEST_F(DataStepsEvaluator, MacroExpansionSlices) {
  const std::size_t n = 2000;
  value_t expr = make_list({sym("begin"),
                            make_list({sym("defmacro"), sym("m"), make_list({sym("x")}),
                                       make_list({sym("quote"), nested_list(n, sym("x"))})}),
                            make_list({sym("m"), value_t{int64_t{7}}})});
  evaluator_state st = ev.create_state(expr);
  st.data_step_nodes = 64;
  step_to_done(ev, st);
  EXPECT_TRUE(values_equal(st.result, nested_list(n, value_t{int64_t{7}})));
  EXPECT_GE(st.stats.steps(step_kind::data), n / 64 - 1);
}

TEST_F(DataStepsEvaluator, FreeingADeepValueSpreadsOverSteps) {
  const std::size_t n = 10000;
  auto run_env = environment::extend(env);
  run_env->set("big", nested_list(n)); // its only owner
  evaluator_state st = ev.create_state(parse("(begin (set big nil) 1)"), run_env);
  st.data_step_nodes = 100;
  st.stats.start();
  const int steps = step_to_done(ev, st);
  EXPECT_EQ(std::get<int64_t>(st.result.v), 1);
  EXPECT_GE(st.stats.steps(step_kind::data), n / 100 - 2);
  EXPECT_GE(st.stats.data_nodes(), n);
  // Evaluation waits while the backlog is freed, so the last step is an evaluation step.
  EXPECT_EQ(static_cast<uint64_t>(steps), st.stats.get_step_count());
}

TEST_F(DataStepsEvaluator, StepBudgetStopsDeepWorkMidway) {
  evaluator_state st = state("(= a b)", 16);
  ev.run(st, 8);
  EXPECT_FALSE(st.done);
  EXPECT_NE(st.data_work, nullptr); // waiting in the comparison
  ev.run(st);
  EXPECT_TRUE(st.done);
  EXPECT_TRUE(std::get<bool>(st.result.v));
}

TEST_F(DataStepsEvaluator, SnapshotMidWorkRunsTheCallAgain) {
  cvc::app ctx;
  evaluator_state st = state("(= a b)", 16, 300);
  ev.run(st, 8);
  ASSERT_NE(st.data_work, nullptr); // in the middle of the comparison

  auto &node = cvc::state::instance(ctx)("snapshot");
  encode_evaluator_state(node, st);
  evaluator_state back = decode_evaluator_state(node);
  EXPECT_EQ(back.data_step_nodes, 16u);
  EXPECT_EQ(back.data_work, nullptr); // work in flight is not kept...
  // (native functions are not serialized: put the builtins back, as the codec tests do)
  auto patch = [&](environment_ptr e) {
    for (; e && e->outer; e = e->outer) {
    }
    if (e)
      for (auto &[name, val] : env->bindings)
        e->set(name, val);
  };
  patch(back.global_env);
  for (auto &f : back.stack)
    patch(f.env);
  ev.run(back); // ...the waiting call runs again
  ASSERT_TRUE(back.done);
  EXPECT_TRUE(std::get<bool>(back.result.v));
  EXPECT_GT(back.stats.steps(step_kind::data), 0u);
}

// ---- jobs that call functions -----------------------------------------------------

// A job asks for a call and the evaluator makes it: a native function in the data step, a DSL
// function as frames above the call waiting on the job, so its body runs as the program's own
// evaluation steps.
TEST_F(DataStepsEvaluator, ALambdaAJobCallsRunsAsFramesAboveTheCall) {
  evaluator_state st = ev.create_state(
      parse("(+ 1 (length (collections.map (collections.range 40) (lambda (x) (* x 2)))))"));
  st.data_step_nodes = 4;
  st.stats.start();
  bool saw_call = false;
  while (!ev.step(st)) {
    // While the lambda runs its frames are on top; once it returns (stack back at base) the
    // next step hands its value to the job.
    if (st.data_work && st.data_work->calling && st.stack.size() > st.data_work->base) {
      saw_call = true;
      EXPECT_EQ(st.stack[st.data_work->base - 1].phase, eval_phase::apply); // the waiting call
    }
  }
  EXPECT_TRUE(saw_call);
  EXPECT_EQ(std::get<int64_t>(st.result.v), 41);
  EXPECT_GE(st.stats.steps(step_kind::data), 40u);
}

TEST_F(DataStepsEvaluator, SnapshotWhileAJobsLambdaRunsRunsTheCallAgain) {
  cvc::app ctx;
  evaluator_state st = ev.create_state(
      parse("(+ 1 (length (collections.map (collections.range 40) (lambda (x) (* x 2)))))"));
  st.data_step_nodes = 4;
  st.stats.start();
  while (!(st.data_work && st.data_work->calling && st.stack.size() > st.data_work->base &&
           st.stats.steps(step_kind::data) >= 10))
    ASSERT_FALSE(ev.step(st));
  const std::size_t base = st.data_work->base;
  const std::size_t args = st.data_work->frame_args;
  ASSERT_GT(st.stack.size(), base);

  auto &node = cvc::state::instance(ctx)("snapshot");
  encode_evaluator_state(node, st);
  evaluator_state back = decode_evaluator_state(node);
  EXPECT_EQ(back.data_work, nullptr);
  EXPECT_EQ(back.stack.size(), base);                // the lambda's frames are left out...
  EXPECT_EQ(back.stack.back().results.size(), args); // ...and the waiting call keeps its args
  // Native functions are not serialized: give each decoded scope chain the builtins and the
  // stdlib again.
  const auto patch = [&](environment_ptr e) {
    for (; e && e->outer && !e->outer->frozen; e = e->outer) {
    }
    if (!e || e->outer)
      return; // no scope, or patched already
    for (auto &[name, val] : env->bindings)
      e->set(name, val);
    e->outer = stdlib_registry::make_scope();
  };
  patch(back.global_env);
  for (auto &f : back.stack) {
    patch(f.env);
    for (auto &v : f.results)
      if (auto *c = std::get_if<closure_ptr>(&v.v))
        patch((*c)->env_snapshot);
  }
  ev.run(back); // the map runs again from its first element
  ASSERT_TRUE(back.done);
  EXPECT_EQ(std::get<int64_t>(back.result.v), 41);
  ev.run(st);
  EXPECT_EQ(std::get<int64_t>(st.result.v), 41);
}

// A native function a job calls may leave deep-data work of its own (str of a value bigger than
// the slice): its result is that call's value, not the whole job's. Before jobs made their calls
// through the evaluator, (collections.map (list a b) str) came back as one string.
TEST_F(DataStepsEvaluator, ANativeFunctionsOwnWorkIsItsCallsValue) {
  const std::string expected =
      "(\"" + to_string(nested_list(1000)) + "\" \"" + to_string(nested_list(1000)) + "\")";
  for (const char *script :
       {"(collections.map (list a b) str)", "(collections.filter (list a b) (lambda (x) (= x b)))",
        "(collections.reduce (list a b) (lambda (acc x) (cons (str x) acc)) "
        "(list))"}) {
    SCOPED_TRACE(script);
    evaluator_state whole = state(script, 0);
    step_to_done(ev, whole);
    evaluator_state sliced = state(script, 16);
    step_to_done(ev, sliced);
    EXPECT_EQ(to_string(sliced.result), to_string(whole.result));
    EXPECT_GT(sliced.stats.steps(step_kind::data), 10u);
  }
  evaluator_state mapped = state("(collections.map (list a b) str)", 16);
  step_to_done(ev, mapped);
  ASSERT_TRUE(std::holds_alternative<list_ptr>(mapped.result.v));
  EXPECT_EQ(std::get<list_ptr>(mapped.result.v)->size(), 2u);
  EXPECT_EQ(to_string(mapped.result), expected);
}

TEST_F(DataStepsEvaluator, ALambdaAJobCallsIsGatedLikeTheProgram) {
  // The special-form gate of a restricted evaluator (Ariadne's predicates) covers the body of a
  // function a job calls, since that body runs on the same evaluator.
  stackless_evaluator gated(env);
  gated.restrict_special_forms(std::make_shared<const std::set<std::string>>(
      std::set<std::string>{"lambda", "if", "quote"}));
  for (std::size_t slice : {0u, 16u}) {
    evaluator_state st =
        gated.create_state(parse("(collections.map (list 1) (lambda (x) (defmacro m () 1)))"));
    st.data_step_nodes = slice;
    std::string err;
    try {
      gated.run(st);
    } catch (const std::runtime_error &e) {
      err = e.what();
    }
    EXPECT_NE(err.find("special form 'defmacro' is not permitted"), std::string::npos) << err;
  }
}

// ---- the schedulers -------------------------------------------------------------

class DataStepsScheduler : public ::testing::Test {
protected:
  cvc::app app_ctx;
  cvc::state &root = cvc::state::instance(app_ctx);
};

TEST_F(DataStepsScheduler, SettingsComeFromTheTree) {
  scheduler plain;
  plain.set_watch_root(&root);
  plain.set_id("plain");
  plain.load_settings();
  EXPECT_EQ(plain.data_settings().step_nodes, 0u);
  EXPECT_EQ(root("state_exec.schedulers.plain.data.step_nodes").value(), "0"); // published

  root("state_exec.defaults.data.step_nodes").value("32");
  scheduler sched;
  sched.set_watch_root(&root);
  sched.set_id("ds");
  sched.load_settings();
  EXPECT_EQ(sched.data_settings().step_nodes, 32u);
  EXPECT_EQ(root("state_exec.schedulers.ds.data.step_nodes").value(), "32");
  root("state_exec.schedulers.ds.data.step_nodes").value("8");
  sched.load_settings();
  EXPECT_EQ(sched.data_settings().step_nodes, 8u);
  root("state_exec.schedulers.ds.data.step_nodes").value("lots"); // skipped
  sched.load_settings();
  EXPECT_EQ(sched.data_settings().step_nodes, 32u);

  async_scheduler async;
  EXPECT_EQ(async.data_settings().step_nodes, 0u);
  async.set_data_defaults(async_scheduler::host_data_defaults());
  EXPECT_EQ(async.data_settings().step_nodes, async_scheduler::host_data_defaults().step_nodes);
  async.set_watch_root(&root); // state_exec.defaults.data.step_nodes = 32 overrides it
  EXPECT_EQ(async.data_settings().step_nodes, 32u);
}

TEST_F(DataStepsScheduler, DeepWorkCountsAgainstMaxSteps) {
  root("state_exec.defaults.data.step_nodes").value("16");
  scheduler sched;
  sched.set_watch_root(&root);
  sched.load_settings();

  const int done = sched.execute(compare_script(500));
  sched.run();
  auto info = sched.get_process_info(done);
  ASSERT_TRUE(info);
  EXPECT_EQ(info->status, process_status::terminated);
  EXPECT_TRUE(std::get<bool>(sched.get_result(done)->v));
  EXPECT_GE(info->data_steps, 500u / 16 - 1);
  EXPECT_GT(info->eval_steps, 0u);
  EXPECT_EQ(info->read_steps, 0u);
  EXPECT_GE(info->data_nodes, 500u);
  EXPECT_EQ(info->eval_steps + info->data_steps + info->read_steps, info->step_count);
  EXPECT_GT(info->eval_time, 0.0);
  EXPECT_GT(info->data_time, 0.0);

  // The same program with room for its evaluation but not its comparison.
  execute_options opts;
  opts.max_steps = info->eval_steps + 2;
  const int killed = sched.execute(compare_script(500), opts);
  sched.run();
  EXPECT_EQ(sched.get_process_info(killed)->status, process_status::killed);
}

TEST_F(DataStepsScheduler, OtherProcessesRunBetweenSlices) {
  root("state_exec.defaults.data.step_nodes").value("4");
  scheduler sched;
  sched.set_watch_root(&root);
  sched.load_settings();
  const int slow = sched.execute(compare_script(400));
  // Let it reach its comparison.
  while (sched.get_process_info(slow)->data_steps == 0)
    sched.step();
  const int quick = sched.execute(std::string("(begin 1 2 3)"));
  while (sched.get_process_info(quick)->status != process_status::terminated)
    sched.step();
  EXPECT_NE(sched.get_process_info(slow)->status, process_status::terminated);
  sched.run();
  EXPECT_TRUE(std::get<bool>(sched.get_result(slow)->v));
}

TEST_F(DataStepsScheduler, NoForkWhileAJobsFunctionRuns) {
  // The job is not copied, so a child could not finish the call: fork refuses until it is done.
  scheduler sched;
  const int pid =
      sched.execute(std::string("(collections.map (collections.range 50) (lambda (x) (* x 2)))"));
  while (sched.get_process_info(pid)->data_steps < 5)
    sched.step();
  EXPECT_EQ(sched.fork(pid), -1);
  sched.run();
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::terminated);
  EXPECT_EQ(sched.list_processes().size(), 1u);
}

namespace {

// A native's data job that makes one call: in its first step, inside the native call that made
// it, or after `wait` steps that do nothing, in a later step, the evaluator's. Its result is the
// call's value.
class calling_job final : public data_job {
public:
  // The job's step makes the call itself, on the native stack, as a host's script slice calls a
  // function it was asked for (Ariadne's ScriptSlice::call_now).
  calling_job(std::function<value_t(exec_context &)> call, int wait)
      : make_(std::move(call)), wait_(wait) {}
  // The job asks for `fn` to be called (take_call), as collections.map asks for its function.
  calling_job(int wait, value_t fn) : fn_(std::move(fn)), wait_(wait) {}

  bool step(std::size_t) override {
    if (wait_ > 0) {
      --wait_;
      ++nodes_;
      return false; // as a slice that ran out
    }
    if (make_) {
      result_ = make_(*ctx_);
      return true;
    }
    if (!asked_) {
      asked_ = true;
      call_ = call_request{&fn_, {}, "ask-fork-in-job"};
      return false;
    }
    return true;
  }
  void call_returned(value_t value) override { result_ = std::move(value); }
  value_t result() override { return std::move(result_); }

private:
  std::function<value_t(exec_context &)> make_;
  value_t fn_;
  int wait_;
  bool asked_ = false;
  value_t result_;
};

// RAII: deferral off in `cx`'s data step, as ScriptSlice::call_now turns it off around its call.
struct no_defer {
  detail::data_step_scope *scope;
  bool was;
  explicit no_defer(exec_context *cx)
      : scope(cx ? cx->data : nullptr), was(scope && scope->defer_allowed()) {
    if (scope)
      scope->allow_defer(false);
  }
  ~no_defer() {
    if (scope)
      scope->allow_defer(was);
  }
  no_defer(const no_defer &) = delete;
  no_defer &operator=(const no_defer &) = delete;
};

// The processes `sched` lists whose parent is `pid`.
std::size_t children_of(const scheduler_base &sched, int pid) {
  std::size_t n = 0;
  for (const process_info &p : sched.list_processes())
    if (p.parent_pid == pid)
      ++n;
  return n;
}

// A job's step that forks the process stepping, through the fork native or the scheduler's own
// fork (a host's code calling it), finds that process's top frame waiting on the job, which the
// copy could not finish: the child would finish the call with 0 and run the rest of the program
// a second time. fork refuses there, in the job's first step and in a later one, in a job run to
// completion where deferral is off, and in a generator's body (a job's step too, or a host native
// advancing it with generator_next), and makes no child.
template <class Sched>
void expect_no_fork_inside_a_data_job(Sched &sched, cvc::state &root,
                                      const std::function<void()> &run) {
  memory_tracker tracker;
  intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.root = &root;
  ictx.tracker = &tracker;
  environment_ptr env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  const value_t fork = *env->lookup("fork");
  // (fork-in-job wait): the job calls the fork native, a level down, as call_now does.
  builtins::register_fn(env, "fork-in-job", [fork](call_args a) {
    auto call = [fork](exec_context &cx) {
      detail::native_nesting level(cx, "fork-in-job");
      return std::get<native_fn>(fork.v)(call_args(std::span<const value_t>(), &cx));
    };
    return run_data_job(a.context(), std::make_unique<calling_job>(
                                         call, static_cast<int>(std::get<int64_t>(a[0].v))));
  });
  // (ask-fork-in-job wait): the job asks for fork to be called, by run_data_job or the evaluator.
  builtins::register_fn(env, "ask-fork-in-job", [fork](call_args a) {
    return run_data_job(a.context(), std::make_unique<calling_job>(
                                         static_cast<int>(std::get<int64_t>(a[0].v)), fork));
  });
  // (sched-fork-in-job wait): the job forks the stepping process through the scheduler.
  builtins::register_fn(env, "sched-fork-in-job", [&sched](call_args a) {
    auto call = [&sched](exec_context &) {
      return value_t(static_cast<int64_t>(sched.fork(sched.current_pid())));
    };
    return run_data_job(a.context(), std::make_unique<calling_job>(
                                         call, static_cast<int>(std::get<int64_t>(a[0].v))));
  });
  // (nodefer-fork-in-job) and (nodefer-ask-fork-in-job): the same jobs with deferral off, as
  // ScriptSlice::call_now turns it off around the call it makes, so run_data_job runs them to
  // completion here (run_to_completion; the asked-for call is call_here's).
  builtins::register_fn(env, "nodefer-fork-in-job", [fork](call_args a) {
    auto call = [fork](exec_context &cx) {
      detail::native_nesting level(cx, "nodefer-fork-in-job");
      return std::get<native_fn>(fork.v)(call_args(std::span<const value_t>(), &cx));
    };
    const no_defer off(a.context());
    return run_data_job(a.context(), std::make_unique<calling_job>(call, 0));
  });
  builtins::register_fn(env, "nodefer-ask-fork-in-job", [fork](call_args a) {
    const no_defer off(a.context());
    return run_data_job(a.context(), std::make_unique<calling_job>(0, fork));
  });
  // (host-next g): a host native advancing a DSL generator itself, through generator_next.
  builtins::register_fn(env, "host-next", [](call_args a) {
    std::optional<value_t> v = generator_next(*a.context(), *std::get<generator_ptr>(a[0].v));
    return v ? std::move(*v) : nil_value();
  });

  struct probe {
    std::string key;
    std::string call;
    value_t expected;
  };
  const value_t refused(std::string("data-job"));
  const std::vector<probe> probes = {
      {"native0", "(fork-in-job 0)", refused},
      {"native2", "(fork-in-job 2)", refused},
      {"ask0", "(ask-fork-in-job 0)", refused},
      {"ask2", "(ask-fork-in-job 2)", refused},
      {"nodefer_native", "(nodefer-fork-in-job)", refused},
      {"nodefer_ask", "(nodefer-ask-fork-in-job)", refused},
      // Only sched0 reaches the schedulers' data_jobs check: in sched2's later step the older
      // waits_on_data_work check refuses first (state.data_work still names the job).
      {"sched0", "(sched-fork-in-job 0)", value_t(int64_t{-1})},
      {"sched2", "(sched-fork-in-job 2)", value_t(int64_t{-1})},
      {"generator", "(next (generator (lambda () (yield (fork)))))", refused},
      {"host_next", "(host-next (generator (lambda () (yield (fork)))))", refused},
  };
  for (const probe &p : probes) {
    SCOPED_TRACE(p.call);
    execute_options opts;
    opts.env = environment::extend(env);
    const int pid = sched.execute(
        "(begin (set r (try " + p.call +
            " (catch (RuntimeError e) (get-attr e \"reason\")))) (state-incr \"fork_in_job." +
            p.key + "\") r)",
        opts);
    run();
    auto info = sched.get_process_info(pid);
    ASSERT_TRUE(info);
    ASSERT_EQ(info->status, process_status::terminated) << info->exit_error.value_or("");
    EXPECT_EQ(children_of(sched, pid), 0u);
    EXPECT_EQ(root("fork_in_job." + p.key).value(), "1"); // the rest ran once
    EXPECT_TRUE(values_equal(*sched.get_result(pid), p.expected))
        << to_string(*sched.get_result(pid));
  }
  // Outside a job the same program forks as before: the child goes on after the call.
  execute_options opts;
  opts.env = environment::extend(env);
  const int pid = sched.execute(
      std::string("(begin (set c (fork)) (state-incr \"fork_in_job.plain\") c)"), opts);
  run();
  EXPECT_EQ(children_of(sched, pid), 1u);
  EXPECT_EQ(root("fork_in_job.plain").value(), "2");
}

} // namespace

TEST_F(DataStepsScheduler, NoForkInsideADataJob) {
  scheduler sched;
  sched.set_watch_root(&root);
  expect_no_fork_inside_a_data_job(sched, root, [&sched] { sched.run(); });
}

TEST_F(DataStepsScheduler, NoForkInsideADataJobAsync) {
  async_scheduler sched;
  sched.set_watch_root(&root);
  expect_no_fork_inside_a_data_job(sched, root, [&sched] { sched.sync_run(); });
}

TEST_F(DataStepsScheduler, SignalsWaitForDeepWork) {
  root("state_exec.defaults.data.step_nodes").value("4");
  scheduler sched;
  sched.set_watch_root(&root);
  sched.load_settings();
  execute_options opts;
  opts.signal_handlers["SIGUSR1"] = make_list({sym("begin"), value_t{int64_t{42}}});
  const int pid = sched.execute(compare_script(200), opts);
  while (sched.get_process_info(pid)->data_steps == 0)
    sched.step();
  ASSERT_TRUE(sched.send_signal(pid, "SIGUSR1"));
  const uint64_t before = sched.get_process_info(pid)->data_steps;
  sched.step();
  EXPECT_EQ(sched.get_process_info(pid)->data_steps, before + 1); // the work went on
  sched.run();
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::terminated);
  EXPECT_TRUE(std::get<bool>(sched.get_result(pid)->v));
}

TEST_F(DataStepsScheduler, BudgetUsageAndInspectReportTheKinds) {
  async_scheduler sched;
  sched.set_watch_root(&root);
  root("state_exec.defaults.data.step_nodes").value("16");
  memory_tracker tracker;
  intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.root = &root;
  ictx.tracker = &tracker;
  auto env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  execute_options opts;
  opts.env = env;
  const int pid = sched.execute(
      std::string("(begin (set a 1) (set b 1) (set i 0)"
                  " (while (< i 300) (begin (set a (list a)) (set b (list b)) (set i (+ i 1))))"
                  " (= a b) (set used (budget-usage)) (set me (inspect (self-pid)))"
                  " (list used me))"),
      opts);
  sched.sync_run();
  auto result = sched.get_result(pid);
  ASSERT_TRUE(result);
  auto &pair = *std::get<list_ptr>(result->v);
  for (const value_t &d : pair) {
    std::unordered_map<std::string, value_t> fields;
    for (auto &[k, v] : *std::get<dict_ptr>(d.v))
      fields[k] = v;
    for (const char *key : {"read_steps", "eval_steps", "data_steps", "data_nodes", "read_time",
                            "eval_time", "data_time", "steps"})
      EXPECT_TRUE(fields.count(key)) << key;
    EXPECT_GE(std::get<int64_t>(fields["data_steps"].v), 300 / 16 - 1);
    EXPECT_GE(std::get<int64_t>(fields["data_nodes"].v), 300);
    EXPECT_GT(std::get<int64_t>(fields["eval_steps"].v), 0);
  }
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info);
  EXPECT_GT(info->data_time, 0.0);
}

TEST_F(DataStepsScheduler, StateSetOfADeepValueSlices) {
  async_scheduler sched;
  sched.set_watch_root(&root);
  root("state_exec.defaults.data.step_nodes").value("16");
  memory_tracker tracker;
  intrinsics_context ictx;
  ictx.sched = &sched;
  ictx.root = &root;
  ictx.tracker = &tracker;
  auto env = builtins::make_default_environment();
  register_intrinsics(env, &ictx);
  execute_options opts;
  opts.env = env;
  const int pid =
      sched.execute(std::string("(begin (set a 1) (set i 0)"
                                " (while (< i 300) (begin (set a (list a)) (set i (+ i 1))))"
                                " (state-set \"deep.text\" a) (state-set \"deep.n\" 7)"
                                " (state-get \"deep.text\"))"),
                    opts);
  // The list prints a slice per step, and the node is written once the whole string is ready.
  while (sched.get_process_info(pid)->data_steps == 0)
    sched.sync_step();
  EXPECT_EQ(root.findDescendant("deep.text"), nullptr);
  sched.sync_run();
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info);
  EXPECT_EQ(info->status, process_status::terminated);
  EXPECT_EQ(root("deep.text").value(), to_string(nested_list(300)));
  EXPECT_EQ(root("deep.n").value(), "7");
  EXPECT_EQ(std::get<std::string>(sched.get_result(pid)->v), root("deep.text").value());
  EXPECT_GE(info->data_steps, 300u / 16 - 1);
  EXPECT_GE(info->data_nodes, 300u);
}

// ---- state-json / state-from-json ------------------------------------------------------
//
// cvc::state::json() and json(j) as data jobs: the same writer and reader (state_json.h), a
// slice of data.step_nodes units per step.

class DataStepsStateJson : public ::testing::Test {
protected:
  cvc::app app_ctx;
  cvc::state &root = cvc::state::instance(app_ctx);
  async_scheduler sched;
  memory_tracker tracker;
  intrinsics_context ictx;
  environment_ptr env = builtins::make_default_environment();

  void SetUp() override {
    root("state_exec.defaults.data.step_nodes").value("64");
    sched.set_watch_root(&root);
    ictx.sched = &sched;
    ictx.root = &root;
    ictx.tracker = &tracker;
    register_intrinsics(env, &ictx);
    // deep: a 1000-level chain with a value on every node; wide: 20000 children.
    cvc::state *node = &root("deep");
    node->value("0");
    for (int i = 1; i <= 1000; ++i) {
      node = &(*node)("n");
      node->value(std::to_string(i));
    }
    cvc::state &wide = root("wide");
    for (int i = 0; i < 20000; ++i)
      wide("k" + std::to_string(i)).value("v" + std::to_string(i));
  }

  int submit(const std::string &script, execute_options opts = {}) {
    opts.env = environment::extend(env);
    return sched.execute(script, opts);
  }

  std::string error(int pid) const { return sched.get_exit_error(pid).value_or(""); }
};

TEST_F(DataStepsStateJson, StateJsonWritesWhatJsonWritesASliceAStep) {
  for (const char *path : {"deep", "wide"}) {
    SCOPED_TRACE(path);
    const int pid = submit(std::string("(state-json \"") + path + "\")");
    sched.sync_run();
    const auto info = sched.get_process_info(pid);
    ASSERT_TRUE(info);
    ASSERT_EQ(info->status, process_status::terminated) << error(pid);
    const std::string doc = root(path).json();
    EXPECT_EQ(std::get<std::string>(sched.get_result(pid)->v), doc);
    // A unit per node and per 256 bytes of text, 64 units a step (a slice overruns by at most its
    // last node's bytes: deep's longest key is ~2 KB, 8 units).
    const std::size_t units = root(path).children().size() + 1 + doc.size() / kDataNodeBytes;
    EXPECT_GE(info->data_nodes, units);
    EXPECT_GE(info->data_steps, units / (64 + 8) - 1);
    EXPECT_GT(info->data_steps, 50u);
  }
  // A missing node is nil, like state-get.
  const int missing = submit("(state-json \"no.such.node\")");
  sched.sync_run();
  EXPECT_TRUE(sched.get_result(missing)->is_nil());
}

TEST_F(DataStepsStateJson, StateFromJsonLoadsWhatJsonLoadsASliceAStep) {
  const int pid = submit("(state-from-json \"copy\" (state-json \"wide\"))");
  sched.sync_run();
  const auto info = sched.get_process_info(pid);
  ASSERT_EQ(info->status, process_status::terminated) << error(pid);
  EXPECT_EQ(root("copy").json(), root("wide").json());
  EXPECT_GT(info->data_steps, 200u);

  // Keys are relative to the node, so a document goes back into the node it came from.
  const std::string doc = root("deep").json();
  root("saved").value(doc);
  root("deep").reset(false); // its value and the whole chain
  const int restore = submit("(state-from-json \"deep\" (state-get \"saved\"))");
  sched.sync_run();
  ASSERT_EQ(sched.get_process_info(restore)->status, process_status::terminated) << error(restore);
  EXPECT_EQ(root("deep").json(), doc);
}

// A typed value keeps its type through state-json and state-from-json: the document lists its
// type name (state_json.h's ".types"), so state-ref reads the copy as the type state-put wrote.
TEST_F(DataStepsStateJson, TypedValuesKeepTheirTypes) {
  const int pid =
      submit("(begin (state-put \"src.n\" 5) (state-put \"src.f\" 2.5)"
             " (state-put \"src.b\" #t) (state-set \"src.s\" \"hi\")"
             " (state-from-json \"dst\" (state-json \"src\"))"
             " (str-concat (+ (state-ref \"dst.n\") 1) \" \" (state-ref \"dst.f\")"
             " \" \" (if (state-ref \"dst.b\") \"yes\" \"no\") \" \" (state-ref \"dst.s\")))");
  sched.sync_run();
  ASSERT_EQ(sched.get_process_info(pid)->status, process_status::terminated) << error(pid);
  EXPECT_EQ(std::get<std::string>(sched.get_result(pid)->v), "6 2.5 yes hi");
  EXPECT_EQ(root("dst.n").valueTypeName(), "int");
  EXPECT_EQ(root("dst.f").valueTypeName(), "double");
  EXPECT_EQ(root("dst.b").valueTypeName(), "bool");
  EXPECT_EQ(root("dst.s").valueTypeName(), "std::string");
  EXPECT_NE(root("src").json().find("\".types\""), std::string::npos);
}

TEST_F(DataStepsStateJson, OtherProcessesRunBetweenSlices) {
  root("state_exec.defaults.data.step_nodes").value("4");
  const int slow = submit("(state-json \"wide\")");
  while (sched.get_process_info(slow)->data_steps == 0)
    sched.sync_step();
  const int quick = submit("(begin 1 2 3)");
  while (sched.get_process_info(quick)->status != process_status::terminated)
    sched.sync_step();
  EXPECT_NE(sched.get_process_info(slow)->status, process_status::terminated);
  sched.sync_run();
  EXPECT_EQ(std::get<std::string>(sched.get_result(slow)->v), root("wide").json());
}

TEST_F(DataStepsStateJson, TheWorkCountsAgainstMaxSteps) {
  execute_options opts;
  opts.max_steps = 20;
  const int pid = submit("(state-json \"wide\")", opts);
  sched.sync_run();
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::killed);
}

TEST_F(DataStepsStateJson, AMalformedDocumentSetsNothingThoughItsCheckSpansSteps) {
  // Thousands of good entries, then an error: the first pass finds it before any is set.
  std::string doc = "{";
  for (int i = 0; i < 5000; ++i)
    doc += "\"k" + std::to_string(i) + "\": \"v\", ";
  doc += "\"bad\": }";
  root("doc").value(doc);
  const int pid = submit("(state-from-json \"target\" (state-get \"doc\"))");
  sched.sync_run();
  const auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::failed); // the native's error, uncaught
  EXPECT_NE(error(pid).find("state-from-json: line 1: expected value"), std::string::npos)
      << error(pid);
  EXPECT_GT(info->data_steps, 10u);
  EXPECT_EQ(root.findDescendant("target.k0"), nullptr);
}

TEST_F(DataStepsStateJson, TheDocumentIsHeldToTheAllocationLimit) {
  root("state_exec.defaults.limits.max_alloc_bytes").value("4096");
  const int pid = submit("(state-json \"wide\")");
  sched.sync_run();
  // The refused allocation is a MemoryError the program didn't catch.
  EXPECT_EQ(sched.get_process_info(pid)->status, process_status::failed);
  EXPECT_NE(error(pid).find("MemoryError: "), std::string::npos) << error(pid);
  EXPECT_NE(error(pid).find("state-json"), std::string::npos) << error(pid);
}

TEST_F(DataStepsStateJson, NodesRemovedBetweenSlicesAreStillWritten) {
  // The walk holds the children it has yet to visit, so dropping them from the tree mid-walk
  // neither crashes it nor loses them: they are written as they were.
  root("state_exec.defaults.data.step_nodes").value("16");
  const std::string before = root("wide").json();
  const int pid = submit("(state-json \"wide\")");
  while (sched.get_process_info(pid)->data_steps < 3)
    sched.sync_step();
  root("wide").reset(false); // destroys the children the tree owned
  sched.sync_run();
  ASSERT_EQ(sched.get_process_info(pid)->status, process_status::terminated) << error(pid);
  EXPECT_EQ(std::get<std::string>(sched.get_result(pid)->v), before);
  EXPECT_EQ(root("wide").numChildren(), 0u);
}

// ---- JSON: json-parse, json-encode, state-set-tree ------------------------------------

namespace {

// A feed reply: `n` items, each with a string `i` bytes long, numbers, a nested list; and a
// deep tail.
std::string feed_json(int n) {
  std::string doc = "{\"items\": [";
  for (int i = 0; i < n; ++i)
    doc += std::string(i ? ", " : "") + "{\"id\": " + std::to_string(i) + ", \"text\": \"" +
           std::string(static_cast<std::size_t>(i), 'x') +
           "\\u00e9\", \"tags\": [1, 2.5, null, true, false]}";
  doc += "], \"title\": \"feed\", \"deep\": " + std::string(100, '[') + std::string(100, ']') + "}";
  return doc;
}

} // namespace

// A scheduler slicing deep data 64 nodes a step, as DataStepsStateJson's, without its trees.
class DataStepsJson : public ::testing::Test {
protected:
  cvc::app app_ctx;
  cvc::state &root = cvc::state::instance(app_ctx);
  async_scheduler sched;
  memory_tracker tracker;
  intrinsics_context ictx;
  environment_ptr env = builtins::make_default_environment();

  void SetUp() override {
    root("state_exec.defaults.data.step_nodes").value("64");
    sched.set_watch_root(&root);
    ictx.sched = &sched;
    ictx.root = &root;
    ictx.tracker = &tracker;
    register_intrinsics(env, &ictx);
  }

  int submit(const std::string &script) {
    execute_options opts;
    opts.env = environment::extend(env);
    return sched.execute(script, opts);
  }

  std::string error(int pid) const { return sched.get_exit_error(pid).value_or(""); }
};

TEST(DataJob, JsonJobsMatchWholeRunsInAnySlice) {
  const std::string doc = feed_json(300);
  auto whole = make_json_parse_job(doc);
  const value_t expect = run_sliced(*whole, 0).first;
  auto whole_text = make_json_encode_job(expect);
  const std::string text = std::get<std::string>(run_sliced(*whole_text, 0).first.v);
  auto whole_pretty = make_json_encode_job(expect, 2);
  const std::string pretty = std::get<std::string>(run_sliced(*whole_pretty, 0).first.v);
  for (std::size_t slice : {1u, 7u, 100000u}) {
    SCOPED_TRACE("slice " + std::to_string(slice));
    auto parse = make_json_parse_job(doc);
    auto [v, calls] = run_sliced(*parse, slice);
    EXPECT_TRUE(values_equal(v, expect));
    if (slice == 1)
      EXPECT_GE(calls, 300 * 8); // a node per value, and per 256 bytes
    auto encode = make_json_encode_job(v);
    EXPECT_EQ(std::get<std::string>(run_sliced(*encode, slice).first.v), text);
    auto indented = make_json_encode_job(v, 2);
    EXPECT_EQ(std::get<std::string>(run_sliced(*indented, slice).first.v), pretty);
  }
  auto back = make_json_parse_job(pretty);
  EXPECT_TRUE(values_equal(run_sliced(*back, 3).first, expect));
}

TEST(DataJob, JsonJobsAreHeldToTheAllocationLimit) {
  const std::string doc = feed_json(100);
  exec_context ctx;
  {
    eval_alloc_guard limit(ctx, std::size_t{4096});
    auto parse = make_json_parse_job(doc);
    EXPECT_THROW(run_sliced(*parse, 16, &ctx), std::runtime_error);
  }
  auto parse = make_json_parse_job(doc);
  const value_t v = run_sliced(*parse, 0, &ctx).first;
  eval_alloc_guard limit(ctx, std::size_t{4096});
  auto encode = make_json_encode_job(v);
  EXPECT_THROW(run_sliced(*encode, 16, &ctx), std::runtime_error);
}

TEST_F(DataStepsJson, JsonParseAndEncodeRunASliceAStep) {
  const std::string doc = feed_json(300);
  root("doc").value(doc);
  const int pid = submit("(json-encode (json-parse (state-get \"doc\")) 2)");
  sched.sync_run();
  const auto info = sched.get_process_info(pid);
  ASSERT_EQ(info->status, process_status::terminated) << error(pid);
  auto parse = make_json_parse_job(doc);
  auto encode = make_json_encode_job(run_to_completion(nullptr, *parse), 2);
  EXPECT_EQ(std::get<std::string>(sched.get_result(pid)->v),
            std::get<std::string>(run_to_completion(nullptr, *encode).v));
  EXPECT_GT(info->data_steps, 100u);
}

TEST_F(DataStepsJson, AJsonErrorIsCatchableThoughItsParseSpansSteps) {
  std::string doc = "[";
  for (int i = 0; i < 5000; ++i)
    doc += "1,\n";
  doc += "]";
  root("doc").value(doc);
  const int pid = submit("(try (json-parse (state-get \"doc\"))"
                         " (catch (ValueError e) (list (get-attr e \"line\") (get-attr e \"col\")"
                         " (get-attr e \"message\"))))");
  sched.sync_run();
  const auto info = sched.get_process_info(pid);
  ASSERT_EQ(info->status, process_status::terminated) << error(pid);
  const value_t r = *sched.get_result(pid);
  ASSERT_TRUE(std::holds_alternative<list_ptr>(r.v)) << to_string(r);
  const auto &l = *std::get<list_ptr>(r.v);
  EXPECT_EQ(std::get<int64_t>(l.at(0).v), 5001);
  EXPECT_EQ(std::get<int64_t>(l.at(1).v), 1);
  EXPECT_EQ(std::get<std::string>(l.at(2).v), "json-parse: line 5001, column 1: expected a value");
  EXPECT_GT(info->data_steps, 10u);
}

TEST_F(DataStepsJson, StateSetTreeWritesAParsedReplyASliceAStep) {
  root("doc").value(feed_json(300));
  const int pid = submit("(state-set-tree \"feed\" (json-parse (state-get \"doc\")))");
  sched.sync_run();
  const auto info = sched.get_process_info(pid);
  ASSERT_EQ(info->status, process_status::terminated) << error(pid);
  EXPECT_GT(info->data_steps, 100u);
  EXPECT_EQ(root("feed").value(), "");
  EXPECT_EQ(root("feed.title").value(), "feed");
  EXPECT_EQ(root("feed.items").value(), "300");
  EXPECT_EQ(root("feed.items.0.id").value(), "0");
  EXPECT_EQ(root("feed.items.299.text").value(), std::string(299, 'x') + "\xC3\xA9");
  EXPECT_EQ(root("feed.items.5.tags.1").value(), "2.5");
  EXPECT_EQ(root("feed.items.5.tags.2").value(), "");
  EXPECT_EQ(root("feed.items.5.tags.4").value(), "false");
  EXPECT_EQ(root("feed.deep").value(), "1");

  // The next reply replaces it.
  root("doc").value(R"({"items": [{"id": 7}], "error": "rate limited"})");
  const int again = submit("(state-set-tree \"feed\" (json-parse (state-get \"doc\")))");
  sched.sync_run();
  ASSERT_EQ(sched.get_process_info(again)->status, process_status::terminated) << error(again);
  EXPECT_EQ(root("feed.items").value(), "1");
  EXPECT_EQ(root("feed.items").numChildren(), 1u);
  EXPECT_EQ(root("feed.items.0").childNames(), std::vector<std::string>{"id"});
  EXPECT_EQ(root.findDescendant("feed.title"), nullptr);
  EXPECT_EQ(root("feed.error").value(), "rate limited");
}

TEST_F(DataStepsJson, StateSetTreeChecksTheWholeValueThoughTheCheckSpansSteps) {
  std::string doc = "[";
  for (int i = 0; i < 3000; ++i)
    doc += "{\"k\": " + std::to_string(i) + "}, ";
  doc += "{\"a.b\": 1}]";
  root("doc").value(doc);
  const int pid = submit("(state-set-tree \"target\" (json-parse (state-get \"doc\")))");
  sched.sync_run();
  const auto info = sched.get_process_info(pid);
  EXPECT_EQ(info->status, process_status::failed);
  EXPECT_NE(error(pid).find("ValueError: state-set-tree: the key \"a.b\" can't name a node"),
            std::string::npos)
      << error(pid);
  EXPECT_GT(info->data_steps, 40u);
  EXPECT_EQ(root.findDescendant("target"), nullptr);
}

// ---- methods and generators inside the process ----------------------------------
//
// A class method is a closure run as frames of the process that sends to it, and a DSL
// generator's body is advanced as a job (make_generator_job): both are the process's own steps,
// counted against its budget, where each used to run to completion on an evaluator of its own
// inside one step.

TEST_F(DataStepsScheduler, MethodStepsCountAgainstMaxSteps) {
  scheduler sched;
  sched.set_watch_root(&root);
  sched.load_settings();
  const std::string script = "(begin (defclass C (spin (self n) (begin (set i 0)"
                             " (while (< i n) (set i (+ i 1))) i))) (set o (C))"
                             " (send o \"spin\" 2000))";
  const int done = sched.execute(script);
  sched.run();
  auto info = sched.get_process_info(done);
  ASSERT_TRUE(info);
  EXPECT_EQ(info->status, process_status::terminated);
  EXPECT_EQ(std::get<int64_t>(sched.get_result(done)->v), 2000);
  EXPECT_GT(info->eval_steps, 2000u); // the method's loop, step by step

  execute_options opts;
  opts.max_steps = 500;
  const int killed = sched.execute(script, opts);
  sched.run();
  EXPECT_EQ(sched.get_process_info(killed)->status, process_status::killed);
}

TEST_F(DataStepsScheduler, GeneratorBodiesRunASlicePerStep) {
  root("state_exec.defaults.data.step_nodes").value("16");
  scheduler sched;
  sched.set_watch_root(&root);
  sched.load_settings();
  const std::string script = "(begin (set g (generator (lambda () (begin (set k 0)"
                             " (while (< k 500) (set k (+ k 1))) (yield k) (yield 7)))))"
                             " (list (next g) (next g) (next g) (length (collect (range 0 100)))))";
  const int done = sched.execute(script);
  sched.run();
  auto info = sched.get_process_info(done);
  ASSERT_TRUE(info);
  ASSERT_EQ(info->status, process_status::terminated);
  const auto &r = *std::get<list_ptr>(sched.get_result(done)->v);
  ASSERT_EQ(r.size(), 4u);
  EXPECT_EQ(std::get<int64_t>(r[0].v), 500);
  EXPECT_EQ(std::get<int64_t>(r[1].v), 7);
  EXPECT_TRUE(r[2].is_nil()); // exhausted
  EXPECT_EQ(std::get<int64_t>(r[3].v), 100);
  EXPECT_GT(info->data_nodes, 2000u); // the body's steps, and range's values
  EXPECT_GT(info->data_steps, 100u);

  execute_options opts;
  opts.max_steps = info->eval_steps + 20; // room for the program, not the generator's body
  const int killed = sched.execute(script, opts);
  sched.run();
  EXPECT_EQ(sched.get_process_info(killed)->status, process_status::killed);
}

TEST_F(DataStepsScheduler, ForOverAGeneratorGivesTheSameSlicedOrNot) {
  const std::string script = "(begin (set g (generator (lambda () (begin (set j 0)"
                             " (while (< j 50) (begin (yield j) (set j (+ j 1))))))))"
                             " (set s 0) (for x g (set s (+ s x))) s)";
  for (const char *slice : {"0", "4"}) {
    root("state_exec.defaults.data.step_nodes").value(slice);
    scheduler sched;
    sched.set_watch_root(&root);
    sched.load_settings();
    const int pid = sched.execute(script);
    sched.run();
    ASSERT_EQ(sched.get_process_info(pid)->status, process_status::terminated) << slice;
    EXPECT_EQ(std::get<int64_t>(sched.get_result(pid)->v), 49 * 50 / 2) << slice;
  }
}

TEST_F(DataStepsScheduler, ConstructorReturnsTheInstanceAfterInitDefers) {
  // K inherits P's init, a closure that compares two deep lists: the comparison runs as data
  // steps inside init's frames, and the constructor's value is still the instance, not init's.
  root("state_exec.defaults.data.step_nodes").value("16");
  scheduler sched;
  sched.set_watch_root(&root);
  sched.load_settings();
  const int pid = sched.execute(
      std::string("(begin (set a 1) (set b 1) (set i 0)"
                  " (while (< i 300) (begin (set a (list a)) (set b (list b)) (set i (+ i 1))))"
                  " (defclass P (init (self x) (begin (set-attr self \"same\" (= a b)) 42)))"
                  " (defclass K P) (set o (K 1)) (get-attr o \"same\"))"));
  sched.run();
  auto info = sched.get_process_info(pid);
  ASSERT_TRUE(info);
  ASSERT_EQ(info->status, process_status::terminated);
  EXPECT_TRUE(std::get<bool>(sched.get_result(pid)->v));
  EXPECT_GT(info->data_steps, 0u);
}

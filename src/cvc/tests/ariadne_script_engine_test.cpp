// The scripting engines' seam (script_engine.h; docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md §3.1,
// §8.3–8.7), through a stub engine: registration and its block key, a document's block handed to
// the engine with the document's lane (two documents on one app, each with its own exports),
// unload on a reload, activations run as processes of the program lane (slices charged as steps
// under the lane's caps, frames yielded, the language's frame budget, calls into the lane's
// functions and their narrowing, awaits, errors, stop and teardown), and the hooks (an on: event,
// every frame, a value that changes).

#include "temp_path.h"

#include <algorithm>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/loader.h> // has_ari_block
#include <cvc/ariadne/requires.h>
#include <cvc/ariadne/script_engine.h>
#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h> // pool_options: an isolated document's workers
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h> // register_fn: a process's own native
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/exec_group.h> // an isolated document's group
#include <cvc/state/state_exec/intrinsics.h> // make_future, resolve_channel_key
#include <cvc/state/state_exec/process.h>    // a slice's process, by name
#include <cvc/state/state_exec/types.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <set>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

using namespace cvc::ariadne;
namespace se = cvc::state_exec;
namespace fs = std::filesystem;

namespace {

#define REQUIRE_YAML()                                                                             \
  do {                                                                                             \
    if (!AppRuntime::have_yaml())                                                                  \
      GTEST_SKIP() << "libcvc built without yaml-cpp";                                             \
  } while (0)

constexpr const char *kLanguage = "stubscript";

std::string val(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

fs::path write_doc(const std::string &name, const std::string &text) {
  const fs::path dir = cvc_test::process_temp_path("ariadne_script_engine_test");
  fs::create_directories(dir);
  const fs::path p = dir / (name + ".ari");
  std::ofstream(p) << text;
  return p;
}

bool any_contains(const std::vector<std::string> &v, const std::string &needle) {
  for (const std::string &s : v)
    if (s.find(needle) != std::string::npos)
      return true;
  return false;
}

std::string text_of(const se::value_t &v) {
  const auto *s = std::get_if<std::string>(&v.v);
  return s ? *s : std::string();
}

std::int64_t int_of(const se::value_t &v) {
  const auto *i = std::get_if<std::int64_t>(&v.v);
  return i ? *i : -1;
}

// A field of an event dict, as text.
std::string field_text(const se::value_t &dict, const char *key) {
  const se::value_t *f = se::field(dict, key);
  return f ? text_of(*f) : std::string();
}

// An activation whose slices the test scripts: slice n (from 0) runs body(slice, n).
class ScriptedActivation : public ScriptActivation {
public:
  using Body = std::function<void(ScriptSlice &, int)>;
  explicit ScriptedActivation(Body body) : body_(std::move(body)) {}
  void step(ScriptSlice &slice) override { body_(slice, steps++); }
  void cancel() override { cancelled = true; }
  int steps = 0;
  bool cancelled = false;

private:
  Body body_;
};

// A language engine that records what it is handed, and runs a test's on_load in load_block.
class StubEngine : public ScriptEngine {
public:
  std::string language() const override { return kLanguage; }
  bool has_module(const std::string &module) const override { return module == "present"; }
  void load_block(const ScriptBlock &block, ScriptLane &lane,
                  std::vector<std::string> &warnings) override {
    blocks.push_back(block);
    lanes.push_back(&lane);
    if (on_load)
      on_load(block, lane, warnings);
  }
  void unload(ScriptLane &) override { ++unloads; }
  std::vector<ScriptBlock> blocks;
  std::vector<ScriptLane *> lanes;
  int unloads = 0;
  std::function<void(const ScriptBlock &, ScriptLane &, std::vector<std::string> &)> on_load;
};

// Each test makes the stub; a runtime that uses it (use_script_engine) registers it on its app, as
// a scripting host's attach does.
class ScriptEngineTest : public ::testing::Test {
protected:
  void SetUp() override { engine = std::make_shared<StubEngine>(); }

  // Drain until `done` holds, at most `max` times; how many drains it took (max + 1: never).
  static int drain_until(AppRuntime &art, const std::function<bool()> &done, int max = 50) {
    for (int i = 1; i <= max; ++i) {
      art.drain();
      if (done())
        return i;
    }
    return max + 1;
  }

  std::shared_ptr<StubEngine> engine;
};

const char kDoc[] = "requires: [stub-add]\n"
                    "functions: |\n"
                    "  (defun twice (x) (* 2 x))\n"
                    "stubscript:\n"
                    "  source: hi\n"
                    "init: (state-set \"x\" (stub-add 2 3))\n"
                    "root:\n"
                    "  - text: hi\n";

// The stub's block exports (stub-add a b) through its lane, and warns.
void export_stub_add(const ScriptBlock &, ScriptLane &lane, std::vector<std::string> &warnings) {
  lane.export_function("stub-add", [](std::span<const se::value_t> a) -> se::value_t {
    return se::value_t(int_of(a[0]) + int_of(a[1]));
  });
  warnings.push_back("from the stub's block");
}

} // namespace

// An engine is registered on an app by its language, which becomes a block key that app's loads
// keep; its tokens are its language's (python's are the documented ones, so a stub's language
// answers has_script_engine but is no capability token). Another app has none of it.
TEST_F(ScriptEngineTest, AnEngineIsRegisteredByItsLanguage) {
  cvc::app app, other_app;
  register_script_engine(app, engine);
  EXPECT_EQ(find_script_engine(app, kLanguage), engine);
  EXPECT_TRUE(has_script_engine(app, kLanguage));
  EXPECT_TRUE(has_ari_block(app, kLanguage));
  EXPECT_EQ(find_script_engine(app, "no-such-language"), nullptr);
  EXPECT_EQ(find_script_engine(other_app, kLanguage), nullptr) << "another app sees it";
  EXPECT_FALSE(has_ari_block(other_app, kLanguage));

  auto other = std::make_shared<StubEngine>();
  register_script_engine(app, other); // the same language: it replaces the first
  EXPECT_EQ(find_script_engine(app, kLanguage), other);
  unregister_script_engine(app, kLanguage);
  EXPECT_FALSE(has_script_engine(app, kLanguage));
  EXPECT_EQ(find_script_engine(app, kLanguage), nullptr);
}

// A runtime that uses an engine registers it on its app, and only there.
TEST_F(ScriptEngineTest, UsingAnEngineRegistersItOnTheRuntimesApp) {
  cvc::app app, other_app;
  AppRuntime art(app, "ui.se");
  art.use_script_engine(engine);
  EXPECT_EQ(find_script_engine(app, kLanguage), engine);
  EXPECT_EQ(find_script_engine(other_app, kLanguage), nullptr);
}

// A runtime that uses the engine hands it the document's block at load, with the document's
// path, directory and prefix and the runtime's lane for the engine; what it exports there is a
// host function that requires: and init: see, and its warnings are the load's.
TEST_F(ScriptEngineTest, ADocumentsBlockReachesItsEngineWithTheLane) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  EXPECT_EQ(art.script_lane(kLanguage), &lane);
  EXPECT_EQ(art.script_lane("python"), nullptr);
  EXPECT_EQ(lane.language(), kLanguage);
  EXPECT_EQ(lane.prefix(), "ui.se");
  EXPECT_EQ(&lane.app(), &app);
  engine->on_load = export_stub_add;

  const fs::path doc = write_doc("block", kDoc);
  std::vector<std::string> warns;
  ASSERT_NO_THROW(warns = art.load(doc.string()));
  ASSERT_EQ(engine->blocks.size(), 1u);
  const ScriptBlock &b = engine->blocks[0];
  EXPECT_EQ(b.language, kLanguage);
  ASSERT_TRUE(b.content.is_map());
  ASSERT_NE(b.content.find("source"), nullptr);
  EXPECT_EQ(b.content.find("source")->as_string(), "hi");
  EXPECT_EQ(b.document, doc.string());
  EXPECT_EQ(fs::path(b.dir), fs::absolute(doc).parent_path());
  EXPECT_EQ(b.prefix, "ui.se");
  EXPECT_EQ(b.module, "");
  EXPECT_EQ(engine->lanes[0], &lane);
  EXPECT_EQ(val(app, "ui.se.x"), "5") << "init: called the block's export";
  EXPECT_TRUE(any_contains(warns, "from the stub's block"));
  EXPECT_FALSE(any_contains(warns, "stub-add")) << "the load's scan saw the export";
}

// Two documents on one app, each with a runtime that uses the engine, export the same names, and
// both load before either runs: each document's programs reach its own exports (an action, the
// -async form, its init: on a reload), and a third document that exports nothing has none of
// them.
TEST_F(ScriptEngineTest, TwoDocumentsOnOneAppEachCallTheirOwnExports) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime first(app, "ui.s1");
  AppRuntime second(app, "ui.s2");
  AppRuntime bare(app, "ui.s3");
  first.use_script_engine(engine);
  second.use_script_engine(engine);
  engine->on_load = [](const ScriptBlock &block, ScriptLane &lane, std::vector<std::string> &) {
    const std::string who = block.prefix; // which document's export answered
    lane.export_function("stub-who",
                         [who](std::span<const se::value_t>) { return se::value_t(who); });
    lane.export_activation("stub-who-later", [who](std::span<const se::value_t>) {
      return std::make_shared<ScriptedActivation>([who](ScriptSlice &s, int n) {
        if (n == 0)
          s.yield_frame();
        else
          s.finish(se::value_t(who));
      });
    });
  };
  const std::string doc = "requires: [stub-who, stub-who-later]\n"
                          "stubscript: hi\n"
                          "init: (state-set \"boot\" (stub-who-later))\n"
                          "root:\n"
                          "  - text: hi\n";
  ASSERT_NO_THROW(first.load(write_doc("who1", doc).string()));
  ASSERT_NO_THROW(second.load(write_doc("who2", doc).string()));
  ASSERT_NO_THROW(bare.load(write_doc("who3", "root:\n  - text: hi\n").string()));
  const auto run = [](AppRuntime &art, const std::string &program) {
    bool ended = false;
    std::string how = "unset";
    art.run_program(program, [&](const std::string &h) {
      ended = true;
      how = h;
    });
    drain_until(art, [&] { return ended; });
    return how;
  };
  const std::string calls = "(state-set \"now\" (stub-who))\n"
                            "(state-set \"later\" (stub-who-later))\n"
                            "(state-set \"future\" (await (stub-who-later-async)))";
  EXPECT_EQ(run(first, calls), "");
  EXPECT_EQ(run(second, calls), "");
  for (const std::string prefix : {"ui.s1", "ui.s2"}) {
    EXPECT_EQ(val(app, prefix + ".now"), prefix) << "a function";
    EXPECT_EQ(val(app, prefix + ".later"), prefix) << "an activation";
    EXPECT_EQ(val(app, prefix + ".future"), prefix) << "its -async form";
  }

  // The first document again, the second still loaded: its init: reaches its own export.
  ASSERT_NO_THROW(first.load(write_doc("who1", doc).string()));
  EXPECT_EQ(val(app, "ui.s1.boot"), "ui.s1");
  EXPECT_EQ(run(bare, "(state-set \"has\" (if (has? \"stub-who\") \"yes\" \"no\"))"), "");
  EXPECT_EQ(val(app, "ui.s3.has"), "no") << "a document that exports nothing sees the others'";
}

// A runtime that does not use the engine leaves the block alone (the scripting hosts attach their
// engine to each runtime they run a document in).
TEST_F(ScriptEngineTest, ARuntimeThatDoesNotUseTheEngineLeavesItsBlockAlone) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.plain");
  const fs::path doc = write_doc("unused", "stubscript: hi\nroot:\n  - text: hi\n");
  ASSERT_NO_THROW(art.load(doc.string()));
  EXPECT_TRUE(engine->blocks.empty());
}

// A block that throws fails the load, with what it threw.
TEST_F(ScriptEngineTest, ABlockThatThrowsFailsTheLoad) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.se");
  art.use_script_engine(engine);
  engine->on_load = [](const ScriptBlock &, ScriptLane &, std::vector<std::string> &) {
    throw std::runtime_error("stubscript: the block is broken");
  };
  const fs::path doc = write_doc("throws", "stubscript: hi\nroot:\n  - text: hi\n");
  try {
    art.load(doc.string());
    FAIL() << "the load should fail";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("the block is broken"), std::string::npos) << e.what();
  }
}

// From the second load on, the engine is unloaded before its block runs again, and the hooks it
// set go with the document.
TEST_F(ScriptEngineTest, AReloadUnloadsTheLastDocumentFirst) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  int frames = 0;
  engine->on_load = [&](const ScriptBlock &, ScriptLane &l, std::vector<std::string> &) {
    if (engine->blocks.size() == 1) // the first load sets a frame hook; the reload doesn't
      l.on_frame([&](const se::value_t &) {
        ++frames;
        return nullptr;
      });
  };
  const fs::path doc = write_doc("reload", "stubscript: hi\nroot:\n  - text: hi\n");
  art.load(doc.string());
  art.drain();
  EXPECT_EQ(frames, 1);
  EXPECT_EQ(engine->unloads, 0);
  art.load(doc.string());
  EXPECT_EQ(engine->unloads, 1);
  EXPECT_EQ(engine->blocks.size(), 2u);
  art.drain();
  EXPECT_EQ(frames, 1) << "the first document's hook went with it";
  (void)lane;
}

// W-1 (cvc/state/state_exec/activation.h): a slice says how it ended as a guest's poll and a
// scheduler's pick do, and an activation's poll() is its step() and that. Its steps are what it
// charged; a throw is the trapped end, and goes on up as from step().
TEST(ScriptSliceOutcome, ASliceEndsInOneOfThePollStates) {
  using se::poll_state;
  using se::poll_wait;
  const auto poll = [](const std::function<void(ScriptSlice &)> &body) {
    ScriptedActivation a([&](ScriptSlice &s, int) { body(s); });
    ScriptSlice s;
    const se::poll_result r = a.poll(s);
    EXPECT_EQ(a.steps, 1);
    const se::poll_result again = s.outcome();
    EXPECT_EQ(again.state, r.state);
    EXPECT_EQ(again.steps, r.steps);
    return r;
  };
  se::poll_result r = poll([](ScriptSlice &s) { s.charge(3); });
  EXPECT_EQ(r.state, poll_state::sliced);
  EXPECT_EQ(r.wait, poll_wait::none);
  EXPECT_EQ(r.steps, 3u);
  r = poll([](ScriptSlice &s) {
    s.charge(2);
    s.charge(5);
    s.finish(se::value_t(std::int64_t(7)));
  });
  EXPECT_EQ(r.state, poll_state::done);
  EXPECT_EQ(r.wait, poll_wait::none);
  EXPECT_EQ(r.steps, 7u);
  r = poll([](ScriptSlice &s) { s.yield_frame(); });
  EXPECT_EQ(r.state, poll_state::waiting);
  EXPECT_EQ(r.wait, poll_wait::frame);
  EXPECT_EQ(r.steps, 0u);
  r = poll([](ScriptSlice &s) { s.await(se::value_t()); });
  EXPECT_EQ(r.state, poll_state::waiting);
  EXPECT_EQ(r.wait, poll_wait::future);
  r = poll([](ScriptSlice &s) {
    s.charge(1);
    s.call("state-get", {se::value_t(std::string("x"))});
  });
  EXPECT_EQ(r.state, poll_state::waiting);
  EXPECT_EQ(r.wait, poll_wait::call);
  EXPECT_EQ(r.steps, 1u);
  ScriptedActivation throws([](ScriptSlice &, int) { throw std::runtime_error("trapped"); });
  ScriptSlice s;
  EXPECT_THROW(throws.poll(s), std::runtime_error);
}

// An activation runs as a process of the document's program lane, named as (ps) shows it, a
// slice at a time; slices that need no frame run in the drain that starts them, and its result
// reaches on_done.
TEST_F(ScriptEngineTest, AnActivationRunsInSlicesInOneDrain) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  auto a = std::make_shared<ScriptedActivation>([](ScriptSlice &s, int n) {
    EXPECT_EQ(s.budget(), 64u) << "ariadne.limits.stubscript_slice_steps' default";
    EXPECT_FALSE(s.has_reply());
    s.charge(10);
    if (n == 4)
      s.finish(se::value_t(std::int64_t(42)));
  });
  ActivationOptions opt;
  opt.name = "stubscript/count";
  bool ended = false;
  ActivationOutcome out;
  opt.on_done = [&](const ActivationOutcome &o) {
    ended = true;
    out = o;
  };
  const int pid = lane.start(a, std::move(opt));
  const auto info = app.exec_scheduler().get_process_info(pid);
  ASSERT_TRUE(info.has_value());
  EXPECT_EQ(info->name, "stubscript/count");
  EXPECT_TRUE(lane.running(pid));

  EXPECT_EQ(drain_until(art, [&] { return ended; }), 1) << "quick work finishes in its drain";
  EXPECT_TRUE(out.ok) << out.error;
  EXPECT_EQ(int_of(out.value), 42);
  EXPECT_EQ(a->steps, 5);
  EXPECT_FALSE(a->cancelled);
  EXPECT_FALSE(lane.running(pid));
}

// on_done may start the next activation: the runtime's sweep is still walking its processes when
// it calls on_done, and the new one joins them after.
TEST_F(ScriptEngineTest, AnOnDoneMayStartTheNextActivation) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  int finished = 0;
  std::function<void()> next = [&] {
    ActivationOptions opt;
    opt.on_done = [&](const ActivationOutcome &o) {
      EXPECT_TRUE(o.ok) << o.error;
      if (++finished < 3)
        next();
    };
    lane.start(std::make_shared<ScriptedActivation>([](ScriptSlice &s, int) { s.finish(); }),
               std::move(opt));
  };
  next();
  EXPECT_LE(drain_until(art, [&] { return finished == 3; }), 3);
  EXPECT_EQ(finished, 3);
}

// What a slice charges is DSL steps of its process, so the lane's step cap is the activation's gas
// cap: an action's ariadne.limits.action_max_steps (5000), lowered by its own max_steps, never
// raised; a resident has no total.
TEST_F(ScriptEngineTest, TheLanesStepCapBoundsWhatTheSlicesCharge) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  const auto run = [&](ProgramLane which, std::uint64_t own_cap, int finish_at) {
    auto a = std::make_shared<ScriptedActivation>([finish_at](ScriptSlice &s, int n) {
      s.charge(1000);
      if (n == finish_at)
        s.finish();
    });
    ActivationOptions opt;
    opt.lane = which;
    opt.max_steps = own_cap;
    bool ended = false;
    ActivationOutcome out;
    opt.on_done = [&](const ActivationOutcome &o) {
      ended = true;
      out = o;
    };
    lane.start(a, std::move(opt));
    drain_until(art, [&] { return ended; });
    EXPECT_TRUE(ended);
    return std::make_tuple(out, a->steps, a->cancelled);
  };

  auto [capped, slices, cancelled] = run(ProgramLane::action, 0, 1000);
  EXPECT_FALSE(capped.ok);
  EXPECT_NE(capped.error.find("max_steps_exceeded"), std::string::npos) << capped.error;
  EXPECT_LE(slices, 6) << "5000 steps at 1000 a slice";
  EXPECT_TRUE(cancelled) << "an activation that never finished is cancelled";

  auto [lowered, few, c2] = run(ProgramLane::action, 2500, 1000);
  EXPECT_FALSE(lowered.ok);
  EXPECT_LE(few, 3) << "its own cap lowers the lane's";
  (void)c2;

  auto [raised, all, c3] = run(ProgramLane::action, 100000, 9);
  EXPECT_FALSE(raised.ok) << "its own cap never raises the lane's";
  EXPECT_LE(all, 6);
  (void)c3;

  auto [resident, ten, c4] = run(ProgramLane::resident, 0, 9);
  EXPECT_TRUE(resident.ok) << resident.error;
  EXPECT_EQ(ten, 10) << "a resident has no total";
  EXPECT_FALSE(c4);
}

// A slice that yields the frame resumes in the next one.
TEST_F(ScriptEngineTest, AYieldResumesInTheNextFrame) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  auto a = std::make_shared<ScriptedActivation>([](ScriptSlice &s, int n) {
    if (n < 3)
      s.yield_frame();
    else
      s.finish();
  });
  bool ended = false;
  ActivationOptions opt;
  opt.on_done = [&](const ActivationOutcome &o) {
    ended = true;
    EXPECT_TRUE(o.ok) << o.error;
  };
  lane.start(a, std::move(opt));
  art.drain();
  EXPECT_EQ(a->steps, 1);
  art.drain();
  EXPECT_EQ(a->steps, 2);
  EXPECT_EQ(drain_until(art, [&] { return ended; }), 2);
  EXPECT_EQ(a->steps, 4);
}

// A language's activations share ariadne.limits.<language>_frame_budget of a frame: once it is
// spent, the rest yield to the next frame. With no budget, the same work fits in one drain.
TEST_F(ScriptEngineTest, ALanguagesActivationsShareAFrameBudget) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  const auto busy = [](ScriptSlice &s, int n) {
    const auto t0 = std::chrono::steady_clock::now();
    while (std::chrono::steady_clock::now() - t0 < std::chrono::microseconds(1500)) {
    }
    if (n == 3)
      s.finish();
  };
  const auto run_two = [&] {
    int ended = 0;
    for (int i = 0; i < 2; ++i) {
      ActivationOptions opt;
      opt.on_done = [&](const ActivationOutcome &o) {
        ++ended;
        EXPECT_TRUE(o.ok) << o.error;
      };
      lane.start(std::make_shared<ScriptedActivation>(busy), std::move(opt));
    }
    return drain_until(art, [&] { return ended == 2; });
  };
  auto &st = cvc::state::instance(app);
  st("ariadne.limits.stubscript_frame_budget").value(std::string("0.002"));
  EXPECT_GE(run_two(), 3) << "8 slices of 1.5 ms, about 2 ms of them a frame";
  st("ariadne.limits.stubscript_frame_budget").value(std::string("0"));
  EXPECT_EQ(run_two(), 1) << "no budget: all in the drain that starts them";
}

// The drain's pump budget (200,000 steps) counts what the slices charge, not one step a pick, so
// a guest can't stretch a drain: with no caps and no frame budget, an activation whose slices
// charge 10,000 steps each gets about twenty of them a drain.
TEST_F(ScriptEngineTest, ADrainCountsWhatTheSlicesCharge) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  auto &st = cvc::state::instance(app);
  st("ariadne.limits.stubscript_frame_budget").value(std::string("0"));
  st("ariadne.limits.action_max_steps").value(std::string("0"));
  st("ariadne.limits.action_max_time").value(std::string("60"));
  auto a = std::make_shared<ScriptedActivation>([](ScriptSlice &s, int) { s.charge(10000); });
  const int pid = lane.start(a, {});
  art.drain();
  EXPECT_GE(a->steps, 10);
  EXPECT_LE(a->steps, 21);
  const int first = a->steps;
  art.drain();
  EXPECT_GE(a->steps - first, 10) << "and as many the next";
  lane.stop(pid);
  art.drain();
}

// call() calls what the lane holds, in the activation's process: the state natives under the
// document's chroot, a host function, the document's functions:. Its value or its exception comes
// back to the next slice, and a name that isn't there is a NameError.
TEST_F(ScriptEngineTest, ACallReachesTheLanesFunctionsInItsChroot) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  engine->on_load = export_stub_add;
  ASSERT_NO_THROW(art.load(write_doc("calls", kDoc).string()));

  std::vector<std::string> got;
  auto a = std::make_shared<ScriptedActivation>([&](ScriptSlice &s, int n) {
    if (n > 0) {
      EXPECT_TRUE(s.has_reply());
      got.push_back(s.failed() ? "error " + s.error() : text_of(s.reply()));
      if (!s.failed() && std::get_if<std::int64_t>(&s.reply().v))
        got.back() = std::to_string(int_of(s.reply()));
    }
    switch (n) {
    case 0:
      s.call("state-set", {se::value_t(std::string("y")), se::value_t(std::string("7"))});
      break;
    case 1:
      s.call("state-get", {se::value_t(std::string("y"))});
      break;
    case 2:
      s.call("twice", {se::value_t(std::int64_t(21))});
      break;
    case 3:
      s.call("stub-add", {se::value_t(std::int64_t(1)), se::value_t(std::int64_t(2))});
      break;
    case 4:
      s.call("state-get", {});
      break;
    case 5:
      s.call("no-such-function", {});
      break;
    default:
      s.finish();
    }
  });
  bool ended = false;
  ActivationOptions opt;
  opt.on_done = [&](const ActivationOutcome &o) {
    ended = true;
    EXPECT_TRUE(o.ok) << o.error;
  };
  lane.start(a, std::move(opt));
  EXPECT_EQ(drain_until(art, [&] { return ended; }), 1);
  ASSERT_EQ(got.size(), 6u);
  EXPECT_EQ(val(app, "ui.se.y"), "7") << "written under the document's prefix";
  EXPECT_EQ(got[1], "7");
  EXPECT_EQ(got[2], "42") << "a document function";
  EXPECT_EQ(got[3], "3") << "a host function";
  EXPECT_EQ(got[4].rfind("error ", 0), 0u) << got[4];
  EXPECT_NE(got[5].find("NameError"), std::string::npos) << got[5];
}

// ActivationOptions::may_call narrows what call() reaches (a guest's imports:): a name outside it
// is a PermissionError, which the activation sees and may go on from.
TEST_F(ScriptEngineTest, MayCallNarrowsWhatACallReaches) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  cvc::state::instance(app)("ui.se.z").value(std::string("zed"));
  std::vector<std::string> got;
  auto a = std::make_shared<ScriptedActivation>([&](ScriptSlice &s, int n) {
    if (n > 0)
      got.push_back(s.failed() ? s.error() : text_of(s.reply()));
    if (n == 0)
      s.call("state-set", {se::value_t(std::string("z")), se::value_t(std::string("no"))});
    else if (n == 1)
      s.call("state-get", {se::value_t(std::string("z"))});
    else
      s.finish();
  });
  ActivationOptions opt;
  opt.may_call = [](const std::string &f) { return f == "state-get"; };
  bool ended = false;
  opt.on_done = [&](const ActivationOutcome &) { ended = true; };
  lane.start(a, std::move(opt));
  drain_until(art, [&] { return ended; });
  ASSERT_EQ(got.size(), 2u);
  EXPECT_NE(got[0].find("PermissionError"), std::string::npos) << got[0];
  EXPECT_EQ(got[1], "zed");
  EXPECT_EQ(val(app, "ui.se.z"), "zed");
}

// ARIADNE_STDIO.md 5.10: an activation (a WASM guest's above all) never reaches a proc-* verb,
// whatever its may_call allows, though the document's own programs have it.
TEST_F(ScriptEngineTest, AnActivationNeverRunsPrograms) {
  for (const bool narrowed : {false, true}) {
    cvc::app app;
    AppRuntime art(app, "ui.se");
    ScriptLane &lane = art.use_script_engine(engine);
    int ran = 0;
    const std::vector<std::string> verbs = {"proc-run", "proc-run-async", "proc-spawn",
                                            "proc-spawn-async", "proc-kill"};
    for (const std::string &verb : verbs)
      art.register_function(verb, [&ran](std::span<const se::value_t>) -> se::value_t {
        ++ran;
        return se::value_t(std::string("ran"));
      });
    std::vector<std::string> got;
    auto a = std::make_shared<ScriptedActivation>([&](ScriptSlice &s, int n) {
      if (n > 0)
        got.push_back(s.failed() ? s.error() : text_of(s.reply()));
      if (static_cast<std::size_t>(n) < verbs.size()) {
        EXPECT_FALSE(s.call_now(verbs[n], {})) << "call_now neither: " << verbs[n];
        s.call(verbs[n], {se::value_t(std::string("git"))});
      } else {
        s.finish();
      }
    });
    ActivationOptions opt;
    if (narrowed)
      opt.may_call = [](const std::string &) { return true; }; // imports: that allow every call
    bool ended = false;
    opt.on_done = [&](const ActivationOutcome &) { ended = true; };
    lane.start(a, std::move(opt));
    drain_until(art, [&] { return ended; });
    ASSERT_EQ(got.size(), verbs.size());
    for (const std::string &g : got) {
      EXPECT_NE(g.find("PermissionError"), std::string::npos) << g;
      EXPECT_NE(g.find("never runs programs"), std::string::npos) << g;
    }
    EXPECT_EQ(ran, 0);
  }
}

// await() parks the process until its future settles, costing nothing meanwhile; the next slice
// gets the value.
TEST_F(ScriptEngineTest, AnAwaitParksUntilItsFutureSettles) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  const std::string channel = se::resolve_channel_key(std::string(), "script_engine_test#1");
  std::string got;
  auto a = std::make_shared<ScriptedActivation>([&](ScriptSlice &s, int n) {
    if (n == 0) {
      s.await(se::make_future(channel));
      return;
    }
    got = text_of(s.reply());
    s.finish();
  });
  bool ended = false;
  ActivationOptions opt;
  opt.on_done = [&](const ActivationOutcome &o) {
    ended = true;
    EXPECT_TRUE(o.ok) << o.error;
  };
  lane.start(a, std::move(opt));
  art.drain();
  art.drain();
  EXPECT_EQ(a->steps, 1) << "parked";
  app.exec_scheduler().post_message(channel, se::value_t(std::string("hello")));
  EXPECT_LE(drain_until(art, [&] { return ended; }), 2);
  EXPECT_EQ(got, "hello");
}

// A step that throws fails the activation with what it threw, as an uncaught exception fails a
// program: a dsl_error keeps its class.
TEST_F(ScriptEngineTest, AStepThatThrowsFailsTheActivation) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  auto a = std::make_shared<ScriptedActivation>(
      [](ScriptSlice &, int) { throw se::dsl_error("ValueError", "the guest trapped"); });
  bool ended = false;
  ActivationOutcome out;
  ActivationOptions opt;
  opt.on_done = [&](const ActivationOutcome &o) {
    ended = true;
    out = o;
  };
  lane.start(a, std::move(opt));
  drain_until(art, [&] { return ended; });
  EXPECT_FALSE(out.ok);
  EXPECT_NE(out.error.find("ValueError"), std::string::npos) << out.error;
  EXPECT_NE(out.error.find("the guest trapped"), std::string::npos) << out.error;
  EXPECT_TRUE(a->cancelled);
}

// stop() kills an activation; one still running when its runtime goes is cancelled with it.
TEST_F(ScriptEngineTest, AnActivationEndsWithStopOrItsDocument) {
  cvc::app app;
  const auto forever = [](ScriptSlice &s, int) { s.yield_frame(); };
  {
    AppRuntime art(app, "ui.se");
    ScriptLane &lane = art.use_script_engine(engine);
    auto a = std::make_shared<ScriptedActivation>(forever);
    bool ended = false;
    ActivationOutcome out;
    ActivationOptions opt;
    opt.on_done = [&](const ActivationOutcome &o) {
      ended = true;
      out = o;
    };
    const int pid = lane.start(a, std::move(opt));
    art.drain();
    EXPECT_TRUE(lane.running(pid));
    lane.stop(pid);
    drain_until(art, [&] { return ended; });
    EXPECT_FALSE(out.ok);
    EXPECT_TRUE(a->cancelled);
  }
  auto b = std::make_shared<ScriptedActivation>(forever);
  {
    AppRuntime art(app, "ui.se2");
    ScriptLane &lane = art.use_script_engine(engine);
    lane.start(b, {});
    art.drain();
    art.drain();
    EXPECT_FALSE(b->cancelled);
  }
  EXPECT_TRUE(b->cancelled) << "the document went, and its activation with it";
}

// export_activation: a function whose calls are activations. A program calling it gets what its
// activation finished with (a yield takes a frame); the -async form returns a future; a failure
// raises at the call with its own class; and where the caller can't park (init:) the call runs it
// to its end.
TEST_F(ScriptEngineTest, AnExportedCallReturnsWhatItsActivationFinishedWith) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  int slices = 0;
  lane.export_activation("stub-slow-double", [&](std::span<const se::value_t> args) {
    const std::int64_t x = args.empty() ? 0 : int_of(args[0]);
    return std::make_shared<ScriptedActivation>([&slices, x](ScriptSlice &s, int n) {
      ++slices;
      if (n < 2)
        s.yield_frame(); // takes three frames
      else
        s.finish(se::value_t(2 * x));
    });
  });
  lane.export_activation("stub-fail", [](std::span<const se::value_t>) {
    return std::make_shared<ScriptedActivation>(
        [](ScriptSlice &, int) { throw se::dsl_error("ValueError", "the guest refused"); });
  });
  const auto run = [&](const std::string &program) {
    bool ended = false;
    std::string how = "unset";
    art.run_program(program, [&](const std::string &h) {
      ended = true;
      how = h;
    });
    drain_until(art, [&] { return ended; });
    return how;
  };

  EXPECT_EQ(run("(state-set \"d\" (stub-slow-double 21))"), "");
  EXPECT_EQ(val(app, "ui.se.d"), "42");
  EXPECT_EQ(slices, 3);
  EXPECT_EQ(run("(let ((f (stub-slow-double-async 5))) (state-set \"f\" (await f)))"), "");
  EXPECT_EQ(val(app, "ui.se.f"), "10");
  EXPECT_EQ(
      run("(state-set \"c\" (try (stub-fail) (catch (ValueError e) (get-attr e \"message\"))))"),
      "");
  EXPECT_NE(val(app, "ui.se.c").find("the guest refused"), std::string::npos)
      << val(app, "ui.se.c");
  EXPECT_NE(run("(stub-fail)").find("ValueError"), std::string::npos);

  std::vector<std::string> warns;
  ASSERT_NO_THROW(
      warns = art.load(write_doc("export_init", "init: (state-set \"i\" (stub-slow-double 1))\n"
                                                "root:\n"
                                                "  - text: hi\n")
                           .string()));
  EXPECT_FALSE(any_contains(warns, "init:")) << "init: runs the activation to its end";
  EXPECT_EQ(val(app, "ui.se.i"), "2");
}

// From a program on the app's scheduler an exported call is the program's own sliced work: its
// slices run in the program's process and are charged to it, so the program's step cap stops a
// heavy one, cancelling the activation with the call. The -async form's activation runs in a
// process of its own.
TEST_F(ScriptEngineTest, AnExportedCallIsTheCallingProgramsOwnWork) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  std::vector<std::string> where; // the process each slice ran in
  std::vector<std::shared_ptr<ScriptedActivation>> made;
  lane.export_activation("stub-heavy", [&](std::span<const se::value_t> args) {
    const std::int64_t slices = args.empty() ? 1 : int_of(args[0]);
    auto a = std::make_shared<ScriptedActivation>([&app, &where, slices](ScriptSlice &s, int n) {
      const se::process_ptr &p = app.exec_scheduler().current_process();
      where.push_back(p ? p->name : std::string("none"));
      s.charge(1000);
      if (n + 1 >= slices)
        s.finish(se::value_t(std::int64_t(n + 1)));
    });
    made.push_back(a);
    return a;
  });
  const auto run = [&](const std::string &program) {
    bool ended = false;
    std::string how = "unset";
    art.run_program(program, [&](const std::string &h) {
      ended = true;
      how = h;
    });
    drain_until(art, [&] { return ended; });
    return how;
  };

  EXPECT_EQ(run("(state-set \"n\" (stub-heavy 3))"), "");
  EXPECT_EQ(val(app, "ui.se.n"), "3");
  ASSERT_EQ(where.size(), 3u);
  for (const std::string &w : where)
    EXPECT_NE(w, "stubscript/stub-heavy") << "the calling program's process, not one of its own";
  where.clear();
  EXPECT_EQ(run("(state-set \"m\" (await (stub-heavy-async 2)))"), "");
  EXPECT_EQ(val(app, "ui.se.m"), "2");
  ASSERT_FALSE(where.empty());
  EXPECT_EQ(where.front(), "stubscript/stub-heavy") << "the future's activation";

  // 20 slices of 1000 steps are over an action's 5000.
  const std::string capped = run("(stub-heavy 20)");
  EXPECT_NE(capped.find("max_steps_exceeded"), std::string::npos) << capped;
  EXPECT_LT(made.back()->steps, 20);
  EXPECT_TRUE(made.back()->cancelled);
}

// A sliced call's call()s and await()s are the calling program's: a function the program defined
// is reached, one that throws comes back to the next slice as its error, a name outside may_call
// is a PermissionError, and an await parks the program until its future settles.
TEST_F(ScriptEngineTest, ASlicedCallsCallsAndAwaitsAreTheProgramsOwn) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  art.register_function("test-refuse", [](std::span<const se::value_t>) -> se::value_t {
    throw se::dsl_error("ValueError", "not today");
  });
  const std::string channel = se::resolve_channel_key(std::string(), "script_engine_test#2");
  std::vector<std::string> got;
  ActivationOptions opt;
  opt.may_call = [](const std::string &f) { return f != "state-set"; };
  lane.export_activation(
      "stub-asks",
      [&](std::span<const se::value_t>) {
        return std::make_shared<ScriptedActivation>([&](ScriptSlice &s, int n) {
          if (n > 0) {
            const auto *i = std::get_if<std::int64_t>(&s.reply().v);
            got.push_back(s.failed() ? "error " + s.error()
                          : i        ? std::to_string(*i)
                                     : text_of(s.reply()));
          }
          switch (n) {
          case 0:
            s.call("triple", {se::value_t(std::int64_t(7))});
            break;
          case 1:
            s.call("test-refuse", {});
            break;
          case 2:
            s.call("state-set", {se::value_t(std::string("q")), se::value_t(std::string("no"))});
            break;
          case 3:
            s.await(se::make_future(channel));
            break;
          default:
            s.finish(se::value_t(std::string("done")));
          }
        });
      },
      opt);
  bool ended = false;
  std::string how = "unset";
  art.run_program("(defun triple (x) (* 3 x))\n"
                  "(state-set \"r\" (stub-asks))",
                  [&](const std::string &h) {
                    ended = true;
                    how = h;
                  });
  art.drain();
  art.drain();
  EXPECT_FALSE(ended) << "parked on the future";
  app.exec_scheduler().post_message(channel, se::value_t(std::string("hello")));
  drain_until(art, [&] { return ended; });
  EXPECT_EQ(how, "");
  EXPECT_EQ(val(app, "ui.se.r"), "done");
  ASSERT_EQ(got.size(), 4u);
  EXPECT_EQ(got[0], "21") << "a function the program defined";
  EXPECT_NE(got[1].find("ValueError"), std::string::npos) << got[1];
  EXPECT_NE(got[2].find("PermissionError"), std::string::npos) << got[2];
  EXPECT_EQ(got[3], "hello");
  EXPECT_EQ(val(app, "ui.se.q"), "") << "refused";
}

// ARIADNE_STDIO.md 5.10: a sliced call's calls run in the calling program's own process, so there a
// guest may not spawn by any spawn verb (the child would get that process's verbs; IO-2's
// spawn-opts and spawn-isolated-opts included, and restore), nor fork (the child would be a copy of
// that process, going on with the program's code), nor run a program.
TEST_F(ScriptEngineTest, ASlicedCallNeitherSpawnsNorRunsPrograms) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  int after = 0; // how many times the program's code after the call ran
  art.register_function("after", [&after](std::span<const se::value_t>) -> se::value_t {
    ++after;
    return se::value_t();
  });
  std::vector<std::string> got;
  lane.export_activation("stub-spawns", [&](std::span<const se::value_t>) {
    return std::make_shared<ScriptedActivation>([&](ScriptSlice &s, int n) {
      if (n > 0)
        got.push_back(s.failed() ? s.error() : text_of(s.reply()));
      const se::value_t child(std::string("(state-set \"c\" \"ran\")"));
      switch (n) {
      case 0:
        s.call("spawn", {child});
        break;
      case 1:
        s.call("spawn-isolated", {child});
        break;
      case 2:
        s.call("proc-run", {se::value_t(std::string("git"))});
        break;
      case 3:
        // call_now runs fork inside the call's data work, where the scheduler would fork the
        // program's process; a call() of it would find that work in flight.
        EXPECT_FALSE(s.call_now("fork", {})) << "call_now neither";
        s.call("fork", {});
        break;
      case 4: {
        const se::value_t opts_args[] = {se::make_dict(), child};
        EXPECT_FALSE(s.call_now("spawn-opts", opts_args)) << "call_now neither";
        s.call("spawn-opts", {se::make_dict(), child});
        break;
      }
      case 5: {
        const se::value_t opts_args[] = {se::make_dict(), child};
        EXPECT_FALSE(s.call_now("spawn-isolated-opts", opts_args)) << "call_now neither";
        s.call("spawn-isolated-opts", {se::make_dict(), child});
        break;
      }
      case 6: { // refused by name, before what it was given is looked at
        const se::value_t snap[] = {se::make_bytes("a snapshot")};
        EXPECT_FALSE(s.call_now("restore", snap)) << "call_now neither";
        s.call("restore", {se::make_bytes("a snapshot")});
        break;
      }
      default:
        s.finish(se::value_t(std::string("done")));
      }
    });
  });
  bool ended = false;
  std::string how = "unset";
  art.run_program("(begin (state-set \"r\" (stub-spawns)) (after))", [&](const std::string &h) {
    ended = true;
    how = h;
  });
  drain_until(art, [&] { return ended; });
  for (int i = 0; i < 5; ++i)
    art.drain();
  EXPECT_EQ(how, "");
  EXPECT_EQ(val(app, "ui.se.r"), "done");
  EXPECT_EQ(after, 1) << "no fork child went on with the program";
  ASSERT_EQ(got.size(), 7u);
  for (const std::string &g : got) {
    EXPECT_NE(g.find("PermissionError"), std::string::npos) << g;
    EXPECT_NE(g.find("never runs programs"), std::string::npos) << g;
  }
  EXPECT_EQ(val(app, "ui.se.c"), "") << "no child ran";
}

// An activation's lock (ActivationOptions::lock) is a with-lock key under the document's prefix.
// While a program holds it, an activation started with it and a program's sliced call of an
// export with it both wait, and run once the program lets go.
TEST_F(ScriptEngineTest, AnActivationsLockIsAWithLockLock) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  auto &st = cvc::state::instance(app);
  std::vector<std::string> seen; // "held" as each activation's first slice found it
  const auto locked = [&] {
    return std::make_shared<ScriptedActivation>([&](ScriptSlice &s, int) {
      seen.push_back(st("ui.se.held").value());
      s.finish();
    });
  };
  ActivationOptions o;
  o.lock = "stub.k";
  lane.export_activation("stub-locked", [&](std::span<const se::value_t>) { return locked(); }, o);
  int ended = 0;
  const auto done = [&](const std::string &how) {
    EXPECT_EQ(how, "");
    ++ended;
  };
  art.run_program("(with-lock \"stub.k\" (state-set \"held\" \"yes\") (await #f) (await #f)\n"
                  "  (state-set \"held\" \"no\"))",
                  done);
  art.drain(); // the program holds the lock, parked for a frame
  ASSERT_EQ(val(app, "ui.se.held"), "yes");
  ActivationOptions started = o;
  started.on_done = [&](const ActivationOutcome &out) {
    EXPECT_TRUE(out.ok) << out.error;
    ++ended;
  };
  lane.start(locked(), started);
  art.run_program("(stub-locked)", done);
  EXPECT_LE(drain_until(art, [&] { return ended == 3; }), 50);
  EXPECT_EQ(seen, (std::vector<std::string>{"no", "no"}));
}

// run(): an activation to its end now, the app's scheduler pumped a frame at a time (so a yield
// passes), under the lane's caps; the init lane's let it do more than an action could.
TEST_F(ScriptEngineTest, RunFinishesAnActivationNow) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  auto yields = std::make_shared<ScriptedActivation>([](ScriptSlice &s, int n) {
    if (n < 3)
      s.yield_frame();
    else
      s.finish(se::value_t(std::int64_t(5)));
  });
  ActivationOutcome out = lane.run(yields, {});
  EXPECT_TRUE(out.ok) << out.error;
  EXPECT_EQ(int_of(out.value), 5);
  EXPECT_EQ(yields->steps, 4);

  const auto heavy = [] {
    return std::make_shared<ScriptedActivation>([](ScriptSlice &s, int n) {
      s.charge(1000);
      if (n == 19)
        s.finish(); // 20000 steps: over an action's 5000, under init's 10 million
    });
  };
  ActivationOptions action;
  out = lane.run(heavy(), action);
  EXPECT_FALSE(out.ok);
  EXPECT_NE(out.error.find("max_steps_exceeded"), std::string::npos) << out.error;
  ActivationOptions init;
  init.lane = ProgramLane::init;
  out = lane.run(heavy(), init);
  EXPECT_TRUE(out.ok) << out.error;

  // From inside a step of the app's scheduler it would re-enter it: refused, with the reason.
  bool refused = false;
  auto outer = std::make_shared<ScriptedActivation>([&](ScriptSlice &s, int) {
    try {
      lane.run(std::make_shared<ScriptedActivation>([](ScriptSlice &t, int) { t.finish(); }), {});
    } catch (const std::exception &e) {
      refused = std::string(e.what()).find("inside a step") != std::string::npos;
    }
    s.finish();
  });
  out = lane.run(outer, {});
  EXPECT_TRUE(out.ok) << out.error;
  EXPECT_TRUE(refused);
}

// on_event: an on: event the document fires (here a key binding's) is delivered to the
// activation the hook makes, as an action, in the drain that fires it.
TEST_F(ScriptEngineTest, AnEventHookRunsAnActivationPerEvent) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write_doc("event", "keys:\n"
                                              "  replan:\n"
                                              "    key: R\n"
                                              "    on: replan\n"
                                              "root:\n"
                                              "  - text: hi\n")
                               .string()));
  std::vector<std::string> events;
  int finished = 0;
  ActivationOptions opt;
  opt.on_done = [&](const ActivationOutcome &o) {
    EXPECT_TRUE(o.ok) << o.error;
    ++finished;
  };
  lane.on_event(
      "replan",
      [&](const se::value_t &event) {
        events.push_back(field_text(event, "event"));
        return std::make_shared<ScriptedActivation>([](ScriptSlice &s, int) { s.finish(); });
      },
      opt);
  art.post_key(true, "R");
  art.drain();
  EXPECT_EQ(events, std::vector<std::string>{"replan"});
  EXPECT_EQ(finished, 1) << "finished in the drain that fired it";
  art.post_key(true, "R");
  art.drain();
  EXPECT_EQ(events.size(), 2u);
  EXPECT_EQ(finished, 2);
}

// on_frame: a delivery at the end of every drain, one in flight, so a slow one coalesces the
// frames it spans.
TEST_F(ScriptEngineTest, AFrameHookDeliversOneAtATime) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  std::vector<std::int64_t> frames;
  lane.on_frame([&](const se::value_t &event) {
    const se::value_t *f = se::field(event, "frame");
    frames.push_back(f ? int_of(*f) : -1);
    return std::make_shared<ScriptedActivation>([](ScriptSlice &s, int n) {
      if (n < 2)
        s.yield_frame(); // spans three frames
      else
        s.finish();
    });
  });
  for (int i = 0; i < 6; ++i)
    art.drain();
  EXPECT_GE(frames.size(), 2u);
  EXPECT_LE(frames.size(), 3u) << "one in flight: the frames it spans are coalesced";
  for (std::size_t i = 1; i < frames.size(); ++i)
    EXPECT_GT(frames[i], frames[i - 1]);
}

// on_watch: a value under the document's prefix that changed since the last delivery (or since
// the hook was set) is delivered at the end of the drain, with its path and value.
TEST_F(ScriptEngineTest, AWatchHookDeliversAChangedValue) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  auto &st = cvc::state::instance(app);
  st("ui.se.w").value(std::string("a"));
  std::vector<std::pair<std::string, std::string>> seen;
  lane.on_watch("w", [&](const se::value_t &event) {
    seen.emplace_back(field_text(event, "path"), field_text(event, "value"));
    return std::make_shared<ScriptedActivation>([](ScriptSlice &s, int) { s.finish(); });
  });
  art.drain();
  EXPECT_TRUE(seen.empty()) << "unchanged since the hook was set";
  st("ui.se.w").value(std::string("b"));
  art.drain();
  ASSERT_EQ(seen.size(), 1u);
  EXPECT_EQ(seen[0].first, "w");
  EXPECT_EQ(seen[0].second, "b");
  art.drain();
  EXPECT_EQ(seen.size(), 1u);
}

// An isolated document (ariadne.exec.isolate_documents, docs/STATE_EXEC_THREADED.md 4.12) whose
// runtime uses an engine is pumped on the host thread: an activation's natives run its language
// inline in the calling step, charged to its process, under a frame budget its language's
// activations share, so a worker never runs them. Its activations are the document's processes,
// in the document's group, where running and stop reach them.
TEST_F(ScriptEngineTest, AnIsolatedDocumentThatUsesAnEngineRunsOnTheHostThread) {
  REQUIRE_YAML();
  cvc::app app;
  cvc::pool_options pool;
  pool.threads = 4;
  app.exec_pool(pool);
  cvc::state::instance(app)("ariadne.exec.isolate_documents").value(std::string("1"));
  AppRuntime art(app, "ui.iso");
  ScriptLane &lane = art.use_script_engine(engine);
  const fs::path doc = write_doc("isolated", "meta: {min_libcvc: 3.4.0}\n"
                                             "channels:\n"
                                             "  - box\n"
                                             "stubscript:\n"
                                             "  source: hi\n"
                                             "root:\n"
                                             "  - text: hi\n");
  art.load(doc.string());
  se::exec_group *const group = art.runtime().isolated_group();
  ASSERT_NE(group, nullptr) << "it stayed in group 0: " << art.runtime().isolation_reason();
  EXPECT_EQ(group->opts().affinity, se::group_affinity::host)
      << "a document that uses an engine is pumped on workers";

  std::mutex m;
  std::set<std::thread::id> threads;
  auto a = std::make_shared<ScriptedActivation>([&](ScriptSlice &s, int) {
    {
      std::lock_guard<std::mutex> lock(m);
      threads.insert(std::this_thread::get_id());
    }
    s.yield_frame();
  });
  bool ended = false;
  ActivationOutcome out;
  ActivationOptions opt;
  opt.on_done = [&](const ActivationOutcome &o) {
    ended = true;
    out = o;
  };
  const int pid = lane.start(a, std::move(opt));
  EXPECT_TRUE(group->sched().get_process_info(pid).has_value())
      << "the activation is not in the document's group";
  const auto frame = [&] {
    art.drain_begin();
    app.exec_pump_frame();
    art.drain_end();
  };
  for (int f = 0; f < 4; ++f)
    frame();
  EXPECT_GE(a->steps, 2);
  EXPECT_TRUE(lane.running(pid));
  {
    std::lock_guard<std::mutex> lock(m);
    EXPECT_EQ(threads, std::set<std::thread::id>{std::this_thread::get_id()})
        << "a slice ran off the frame thread";
  }
  lane.stop(pid);
  for (int f = 0; f < 10 && !ended; ++f)
    frame();
  EXPECT_TRUE(ended) << "stop did not reach the activation";
  EXPECT_FALSE(out.ok);
  EXPECT_TRUE(a->cancelled);
  EXPECT_FALSE(lane.running(pid));
}

// A process with natives of its own (LaneProcess::extend) started while the isolated document's
// programs run in an `any` group is refused: a worker would run its natives. The document is not
// moved under its running programs; its next load puts it on the host thread.
TEST_F(ScriptEngineTest, AProcessWithNativesIsRefusedInAWorkersGroup) {
  REQUIRE_YAML();
  cvc::app app;
  cvc::pool_options pool;
  pool.threads = 4;
  app.exec_pool(pool);
  cvc::state::instance(app)("ariadne.exec.isolate_documents").value(std::string("1"));
  AppRuntime art(app, "ui.late");
  const fs::path doc = write_doc("late", "meta: {min_libcvc: 3.4.0}\n"
                                         "channels:\n"
                                         "  - box\n"
                                         "on_tick: (state-set \"t\" \"1\")\n"
                                         "root:\n"
                                         "  - text: hi\n");
  art.load(doc.string());
  se::exec_group *const group = art.runtime().isolated_group();
  ASSERT_NE(group, nullptr) << "it stayed in group 0: " << art.runtime().isolation_reason();
  ASSERT_EQ(group->opts().affinity, se::group_affinity::any);
  for (int i = 0; i < 10 && val(app, "ui.late.t") != "1"; ++i)
    art.drain();
  ASSERT_EQ(val(app, "ui.late.t"), "1") << "the resident never ran";

  LaneProcess p;
  p.program = "(late-native)";
  p.name = "late/probe";
  p.extend = [](const se::environment_ptr &env, se::intrinsics_context &) {
    se::builtins::register_fn(env, "late-native",
                              [](std::span<const se::value_t>) { return se::value_t(); });
  };
  EXPECT_THROW(art.runtime().start_process(std::move(p)), std::runtime_error);
  EXPECT_EQ(art.runtime().current_group(), group) << "the document moved under its programs";

  art.load(doc.string());
  se::exec_group *const after = art.runtime().isolated_group();
  ASSERT_NE(after, nullptr) << "it went to group 0: " << art.runtime().isolation_reason();
  EXPECT_EQ(after->opts().affinity, se::group_affinity::host)
      << "its next load left it on the pool's workers";
}

// Exported calls (export_activation) from an isolated document's program. (name ...) is the sliced
// form, the program's own work: its slices step in the program's process, on its group's scheduler
// (master's lookup on group 0's found no process there and raised RuntimeError). (name-async ...)
// is the parked form: the call is made on the program's own host, its group's, and the activation
// finishes it through that host, so the caller resumes with the result, as it does in group 0
// (AnExportedCallParksOnItsActivation).
TEST_F(ScriptEngineTest, AnIsolatedDocumentsExportedCallFinishesOnItsGroup) {
  REQUIRE_YAML();
  cvc::app app;
  cvc::pool_options pool;
  pool.threads = 4;
  app.exec_pool(pool);
  cvc::state::instance(app)("ariadne.exec.isolate_documents").value(std::string("1"));
  AppRuntime art(app, "ui.ex");
  ScriptLane &lane = art.use_script_engine(engine);
  se::exec_group *group = nullptr; // the document's, once placed
  std::vector<std::string> where;  // the process each slice ran in, on the group's scheduler
  lane.export_activation("stub-iso-double", [&](std::span<const se::value_t> args) {
    const std::int64_t x = args.empty() ? 0 : int_of(args[0]);
    return std::make_shared<ScriptedActivation>([x, &group, &where](ScriptSlice &s, int n) {
      const se::process_ptr *p = group ? &group->sched().current_process() : nullptr;
      where.push_back(p && *p ? (*p)->name : std::string("none"));
      if (n < 1)
        s.yield_frame();
      else
        s.finish(se::value_t(2 * x));
    });
  });
  art.load(write_doc("isolated_export", "meta: {min_libcvc: 3.4.0}\n"
                                        "channels:\n"
                                        "  - box\n"
                                        "root:\n"
                                        "  - text: hi\n")
               .string());
  group = art.runtime().isolated_group();
  ASSERT_NE(group, nullptr) << "it stayed in group 0: " << art.runtime().isolation_reason();
  EXPECT_EQ(group->opts().affinity, se::group_affinity::host);

  const auto run = [&](const std::string &program) {
    bool ended = false;
    std::string how = "unset";
    art.run_program(program, [&](const std::string &h) {
      ended = true;
      how = h;
    });
    for (int f = 0; f < 20 && !ended; ++f) {
      art.drain_begin();
      app.exec_pump_frame();
      art.drain_end();
    }
    EXPECT_TRUE(ended) << program << ": the caller never resumed";
    return how;
  };

  EXPECT_EQ(run("(state-set \"d\" (stub-iso-double 21))"), "");
  EXPECT_EQ(val(app, "ui.ex.d"), "42");
  ASSERT_EQ(where.size(), 2u);
  for (const std::string &w : where) {
    EXPECT_NE(w, "none") << "a slice ran outside a step of the document's group";
    EXPECT_NE(w, "stubscript/stub-iso-double") << "the calling program's process, not its own";
  }

  where.clear();
  EXPECT_EQ(run("(state-set \"e\" (await (stub-iso-double-async 4)))"), "")
      << "the caller never resumed: its call was finished on another host";
  EXPECT_EQ(val(app, "ui.ex.e"), "8");
  ASSERT_FALSE(where.empty());
  EXPECT_EQ(where.front(), "stubscript/stub-iso-double") << "the future's activation";
}

// An exported call from an isolated document's init: gets the blocking form (init:'s host runs its
// calls inline, so it can't park), which runs the activation to its end in the load
// (ScriptLane::run). At the first load init: runs before the document is placed, so in group 0; at
// a reload the document is in its group, and run pumps that group (Runtime::pump), not group 0
// alone, where the activation would never step.
TEST_F(ScriptEngineTest, AnIsolatedDocumentsInitCallRunsInItsGroup) {
  REQUIRE_YAML();
  cvc::app app;
  cvc::pool_options pool;
  pool.threads = 4;
  app.exec_pool(pool);
  cvc::state::instance(app)("ariadne.exec.isolate_documents").value(std::string("1"));
  AppRuntime art(app, "ui.ei");
  ScriptLane &lane = art.use_script_engine(engine);
  se::exec_group *group = nullptr; // the document's, once placed
  bool stepped_in_group = false;
  lane.export_activation("stub-init-triple", [&](std::span<const se::value_t> args) {
    const std::int64_t x = args.empty() ? 0 : int_of(args[0]);
    return std::make_shared<ScriptedActivation>(
        [x, &group, &stepped_in_group](ScriptSlice &s, int n) {
          if (group && group->sched().current_pid() >= 0)
            stepped_in_group = true;
          if (n < 1)
            s.yield_frame(); // a frame passes: run pumps again
          else
            s.finish(se::value_t(3 * x));
        });
  });
  const std::string doc =
      write_doc("isolated_init_export", "meta: {min_libcvc: 3.4.0}\n"
                                        "channels:\n"
                                        "  - box\n"
                                        "init: (state-set \"t\" (stub-init-triple 7))\n"
                                        "root:\n"
                                        "  - text: hi\n")
          .string();
  const std::vector<std::string> first = art.load(doc);
  EXPECT_EQ(val(app, "ui.ei.t"), "21") << "init:'s call did not return its activation's value";
  for (const std::string &w : first)
    EXPECT_EQ(w.find("init:"), std::string::npos) << w;
  group = art.runtime().isolated_group();
  ASSERT_NE(group, nullptr) << "it stayed in group 0: " << art.runtime().isolation_reason();
  EXPECT_EQ(group->opts().affinity, se::group_affinity::host);

  cvc::state::instance(app)("ui.ei.t").value(std::string("0"));
  const std::vector<std::string> again = art.load(doc);
  for (const std::string &w : again)
    EXPECT_EQ(w.find("init:"), std::string::npos) << w;
  EXPECT_EQ(val(app, "ui.ei.t"), "21") << "the reload's init: call did not finish";
  EXPECT_EQ(art.runtime().current_group(), group) << "the reload moved the document";
  EXPECT_TRUE(stepped_in_group) << "the reload's activation did not run in the document's group";
}

// on_key: every key event, in order, none coalesced, with the dict an on_key: program reads. One
// activation at a time: a slow one holds the next back, and a burst is taken in the drain it came
// in.
TEST_F(ScriptEngineTest, AKeyHookTakesEveryKeyInOrder) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  std::vector<std::string> seen;
  int running = 0, most = 0, finished = 0;
  ActivationOptions opt;
  opt.on_done = [&](const ActivationOutcome &o) {
    EXPECT_TRUE(o.ok) << o.error;
    ++finished;
  };
  lane.on_key(
      [&](const se::value_t &event) {
        const std::string key = field_text(event, "key");
        const std::string kind = field_text(event, "kind");
        seen.push_back(kind + " " + key);
        most = std::max(most, ++running);
        return std::make_shared<ScriptedActivation>([&, key, kind](ScriptSlice &s, int n) {
          if (kind == "key_down" && key == "A" && n == 0) {
            s.yield_frame(); // A spans two frames: B and C wait for it
            return;
          }
          --running;
          s.finish();
        });
      },
      opt);
  art.post_key(true, "A");
  art.post_key(false, "A");
  art.post_key(true, "B");
  art.drain();
  EXPECT_EQ(seen, std::vector<std::string>{"key_down A"}) << "A first, and the rest wait for it";
  art.drain();
  EXPECT_EQ(seen, (std::vector<std::string>{"key_down A", "key_up A", "key_down B"}));
  EXPECT_EQ(finished, 3) << "the rest in the drain A finished in";
  EXPECT_EQ(most, 1) << "one at a time";
  for (int i = 0; i < 5; ++i)
    art.post_key(true, std::string(1, static_cast<char>('a' + i)));
  art.drain();
  EXPECT_EQ(seen.size(), 8u) << "a burst, in the drain it came in";
  EXPECT_EQ(seen.back(), "key_down e");
}

// on_pointer: the on_pointer: dict, every field there, beside a document's own on_pointer: program,
// which still gets every event too.
TEST_F(ScriptEngineTest, APointerHookGetsTheEventBesideTheDocumentsProgram) {
  REQUIRE_YAML();
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  ASSERT_NO_THROW(art.load(write_doc("pointer", "on_pointer: (state-set \"last\" (get-attr event "
                                                "\"kind\"))\n"
                                                "root:\n"
                                                "  - text: hi\n")
                               .string()));
  std::vector<std::string> seen;
  lane.on_pointer([&](const se::value_t &event) {
    const se::value_t *x = se::field(event, "x");
    const se::value_t *b = se::field(event, "button");
    const auto *xd = x ? std::get_if<double>(&x->v) : nullptr;
    seen.push_back(field_text(event, "kind") + " " + std::to_string(xd ? *xd : -1.0) + " " +
                   std::to_string(b ? int_of(*b) : -1));
    return std::make_shared<ScriptedActivation>([](ScriptSlice &s, int) { s.finish(); });
  });
  art.post_pointer(static_cast<int>(InputEvent::Kind::MouseMove), 3, 4, 1, 1, 0, 0);
  art.post_pointer(static_cast<int>(InputEvent::Kind::MouseButtonDown), 5, 6, 0, 0, 1, 1);
  art.drain();
  art.drain();
  ASSERT_EQ(seen.size(), 2u);
  EXPECT_EQ(seen[0].rfind("mouse_move 3.0", 0), 0u) << seen[0];
  EXPECT_EQ(seen[1].rfind("mouse_button_down 5.0", 0), 0u) << seen[1];
  EXPECT_EQ(seen[1].substr(seen[1].size() - 2), " 1");
  EXPECT_EQ(val(app, "ui.se.last"), "mouse_button_down") << "the document's program got them too";
}

// on_signal: the hook takes the signal over, as an on_signal: program does, so post_signal tells
// the host it is handled; once the hook is dropped, it isn't.
TEST_F(ScriptEngineTest, ASignalHookTakesTheSignalOver) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  EXPECT_FALSE(art.post_signal("SIGINT", "terminal")) << "no handler: the host's default";
  std::vector<std::string> seen;
  lane.on_signal([&](const se::value_t &event) {
    seen.push_back(field_text(event, "kind") + " " + field_text(event, "signal") + " " +
                   field_text(event, "source"));
    return std::make_shared<ScriptedActivation>([](ScriptSlice &s, int) { s.finish(); });
  });
  EXPECT_TRUE(art.post_signal("SIGINT", "terminal"));
  art.drain();
  EXPECT_EQ(seen, std::vector<std::string>{"signal SIGINT terminal"});
  art.use_script_engine(engine); // the engine again: its hooks are dropped
  EXPECT_FALSE(art.post_signal("SIGTERM", "os"));
  art.drain();
  EXPECT_EQ(seen.size(), 1u);
}

// A failed event's activation is over, and the next event goes on: on_done hears each, and
// without one the failure is the runtime's warning, once per message.
TEST_F(ScriptEngineTest, AFailedEventLetsTheNextOneGo) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  std::vector<std::string> outcomes;
  ActivationOptions opt;
  opt.on_done = [&](const ActivationOutcome &o) { outcomes.push_back(o.ok ? "ok" : o.error); };
  const auto make = [](const se::value_t &event) {
    const std::string key = field_text(event, "key");
    return std::make_shared<ScriptedActivation>([key](ScriptSlice &s, int) {
      if (key == "X")
        throw se::dsl_error("ValueError", "no X here");
      s.finish();
    });
  };
  lane.on_key(make, opt);
  art.post_key(true, "X");
  art.post_key(true, "Y");
  // A drain may give the rest of the queue to the next frame once the frame budget is spent.
  for (int i = 0; i < 10 && outcomes.size() < 2; ++i)
    art.drain();
  ASSERT_EQ(outcomes.size(), 2u);
  EXPECT_NE(outcomes[0].find("failed: ValueError: no X here"), std::string::npos) << outcomes[0];
  EXPECT_EQ(outcomes[1], "ok");

  cvc::app app2;
  AppRuntime art2(app2, "ui.se");
  ScriptLane &lane2 = art2.use_script_engine(engine);
  lane2.on_key(make);
  art2.post_key(true, "X");
  art2.post_key(true, "X");
  art2.post_key(true, "Y");
  for (int i = 0; i < 10; ++i)
    art2.drain();
  int warned = 0;
  for (const std::string &w : art2.take_warnings())
    warned += w.find("no X here") != std::string::npos;
  EXPECT_EQ(warned, 1) << "once per message";
}

// on_message: a message on the channel, as (msg-recv channel) would take it, with the channel and
// the message; each in turn.
TEST_F(ScriptEngineTest, AMessageHookTakesTheChannelsMessages) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  std::vector<std::string> seen;
  lane.on_message("jobs", [&](const se::value_t &event) {
    const se::value_t *v = se::field(event, "value");
    seen.push_back(field_text(event, "channel") + " " + (v ? field_text(*v, "payload") : ""));
    return std::make_shared<ScriptedActivation>([](ScriptSlice &s, int) { s.finish(); });
  });
  bool sent = false;
  art.run_program("(msg-send \"jobs\" \"one\") (msg-send \"jobs\" \"two\")",
                  [&](const std::string &how) {
                    EXPECT_EQ(how, "");
                    sent = true;
                  });
  EXPECT_LE(drain_until(art, [&] { return seen.size() >= 2; }), 5);
  EXPECT_TRUE(sent);
  EXPECT_EQ(seen, (std::vector<std::string>{"jobs one", "jobs two"}));
  art.run_program("(msg-send \"jobs\" \"three\")", nullptr);
  EXPECT_LE(drain_until(art, [&] { return seen.size() >= 3; }), 5) << "it waits again";
}

// A message hook whose channel the document's policy refuses stops each time it waits, so it is
// started again as a resident is, and given up after 8 such stops in a row.
TEST_F(ScriptEngineTest, AMessageHookThatKeepsStoppingIsGivenUp) {
  cvc::app app;
  AppRuntime art(app, "ui.se");
  ScriptLane &lane = art.use_script_engine(engine);
  art.runtime().set_channel_policy({"other"}, {}, true, false);
  lane.on_message("jobs", [](const se::value_t &) {
    return std::make_shared<ScriptedActivation>([](ScriptSlice &s, int) { s.finish(); });
  });
  bool refused = false, given_up = false;
  for (int i = 0; i < 200 && !given_up; ++i) {
    art.drain();
    for (const std::string &w : art.take_warnings()) {
      refused = refused || w.find("undeclared channel 'jobs'") != std::string::npos;
      given_up = given_up || w.find("not restarted again") != std::string::npos;
    }
  }
  EXPECT_TRUE(refused);
  EXPECT_TRUE(given_up);
}

/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The job layer's core (cvc/core/jobs.h, roadmap §5 row J0): the kinds in an app, submit by id,
// the published jobs.* keys, cancel, failures, the pages a kind's split makes, the store across a
// restart, the limits, and the DSL's jobs.* forms. Two apps at once keep their own kinds and their
// own jobs, which is what "no singletons" means here. The steppers are this file's own, so nothing
// here waits on a real computation. Runs natively and under node (the ports lane).

#include <algorithm>
#include <atomic>
#include <boost/any.hpp>
#include <chrono>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/core/jobs.h>
#include <cvc/core/result_job.h>
#include <cvc/core/sliced_task.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/types.h>
#include <filesystem>
#include <functional>
#include <gtest/gtest.h>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace se = cvc::state_exec;
using steady = std::chrono::steady_clock;

// A stepper that counts to n, throwing at `throw_at`, and never ends by itself when n is 0.
struct counter {
  std::uint64_t n = 0, i = 0, throw_at = ~std::uint64_t(0);
  std::chrono::microseconds each{0}; // what one count costs, for a job slow enough to watch
  counter(std::uint64_t n_, std::uint64_t t, std::chrono::microseconds e = {})
      : n(n_), throw_at(t), each(e) {}
  bool step(std::size_t budget) {
    const std::uint64_t end = budget == 0 ? (n ? n : i + 1000) : i + budget;
    for (; i < (n ? std::min(n, end) : end); ++i) {
      if (i == throw_at)
        throw std::invalid_argument("boom at " + std::to_string(i));
      if (each.count() > 0) {
        // A spin, not a sleep: a sleep of tens of microseconds takes milliseconds on Windows, so
        // a job sized in sleeps takes minutes rather than the fifth of a second meant.
        const steady::time_point until = steady::now() + each;
        while (steady::now() < until) {
        }
      }
    }
    return n != 0 && i >= n;
  }
  double progress() const { return n ? double(i) / double(n) : 0.0; }
  const char *phase() const { return "counting"; }
  std::int64_t take() { return static_cast<std::int64_t>(i); }
};

// (test.count n) as a kind: one input, the count; the parameters carry throw_at. Its result is the
// count reached, and `split` makes a summary and one page per ten counts, so the paging has
// something to page.
cvc::job_kind count_kind(cvc::sliced_threading mode = cvc::sliced_threading::cooperative) {
  cvc::job_kind k;
  k.name = "test.count";
  k.inputs = 1;
  k.threading = mode;
  k.make = [](const cvc::job_call &c) {
    const std::int64_t *n = std::get_if<std::int64_t>(&c.input(0).v);
    if (!n)
      throw std::invalid_argument(c.where(0) + " is a count (a whole number)");
    std::uint64_t throw_at = ~std::uint64_t(0);
    std::chrono::microseconds each{0};
    if (const se::dict_ptr *d = std::get_if<se::dict_ptr>(&c.params().v))
      for (const auto &kv : **d) {
        const std::int64_t *v = std::get_if<std::int64_t>(&kv.second.v);
        if (kv.first == "throw_at" && v)
          throw_at = static_cast<std::uint64_t>(*v);
        else if (kv.first == "each_us" && v)
          each = std::chrono::microseconds(*v);
      }
    std::shared_ptr<cvc::result_job<std::int64_t>> job(cvc::make_result_job(
        std::make_unique<counter>(*n < 0 ? 0 : static_cast<std::uint64_t>(*n), throw_at, each)));
    cvc::job_start js;
    js.job = job;
    js.result = [job] { return se::value_t(job->take_result()); };
    js.subject = "count";
    return js;
  };
  k.split = [](se::value_t &&result) {
    cvc::job_output out;
    const std::int64_t n =
        std::get_if<std::int64_t>(&result.v) ? std::get<std::int64_t>(result.v) : 0;
    out.summary = se::make_dict({{"counted", se::value_t(n)}});
    for (std::int64_t from = 0; from < n; from += 10) {
      std::vector<se::value_t> rows;
      for (std::int64_t i = from; i < std::min<std::int64_t>(n, from + 10); ++i)
        rows.push_back(se::value_t(i));
      out.pages.push_back(se::make_list(std::move(rows)));
    }
    return out;
  };
  return k;
}

// The same counter, but its result is rows: a page of dicts, as a real kind's pages are, so the
// store has to carry dicts and not only numbers.
cvc::job_kind rows_kind() {
  cvc::job_kind k = count_kind();
  k.name = "test.rows";
  k.split = [](se::value_t &&result) {
    cvc::job_output out;
    const std::int64_t n =
        std::get_if<std::int64_t>(&result.v) ? std::get<std::int64_t>(result.v) : 0;
    out.summary = se::make_dict(
        {{"counted", se::value_t(n)},
         {"names",
          se::make_list({se::value_t(std::string("first")), se::value_t(std::string("last"))})},
         {"where", se::make_dict({{"room", se::value_t(std::string("lab"))}})}});
    std::vector<se::value_t> rows;
    for (std::int64_t i = 0; i < n; ++i)
      rows.push_back(se::make_dict({{"i", se::value_t(i)},
                                    {"even", se::value_t(i % 2 == 0)},
                                    {"half", se::value_t(double(i) / 2.0)}}));
    out.pages.push_back(se::make_list(std::move(rows)));
    return out;
  };
  return k;
}

se::value_t count_input(std::int64_t n) { return se::value_t(n); }

// A store directory of this run's own: two jobs_test processes at once (the native lane and the
// node one, a ctest -j, two sessions on one box) must not empty each other's.
std::filesystem::path store_dir(const char *what) {
  static const std::string run = std::to_string(
      static_cast<unsigned long long>(std::chrono::steady_clock::now().time_since_epoch().count()) ^
      static_cast<unsigned long long>(std::hash<std::thread::id>()(std::this_thread::get_id())));
  return std::filesystem::temp_directory_path() /
         ("cvc_jobs_test_" + std::string(what) + "_" + run);
}

// A dict's entry, for reading a summary back.
se::value_t entry(const se::value_t &v, const std::string &key) {
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v);
  if (!d || !*d)
    return se::value_t();
  for (const auto &kv : **d)
    if (kv.first == key)
      return kv.second;
  return se::value_t();
}

class Jobs : public ::testing::Test {
protected:
  // Pump frames until `pred` holds (or `seconds` pass), as a Runtime would.
  template <class Pred> bool pump_until(Pred pred, double seconds = 30.0) {
    const auto t0 = steady::now();
    se::async_scheduler &sched = app.exec_scheduler();
    while (!pred()) {
      if (std::chrono::duration<double>(steady::now() - t0).count() > seconds)
        return false;
      sched.drain_ingress();
      sched.wake_awaiting();
      sched.sync_step();
      sched.sync_run(200000, 0.1);
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
  }
  std::string key(const std::string &k) { return app.root()(k).value(); }

  cvc::app app;
};

// ---- the kinds ------------------------------------------------------------------------------

TEST_F(Jobs, AKindIsKnownByItsNameAndOnlyInItsOwnApp) {
  cvc::app other;
  cvc::register_job_kind(app, count_kind());
  EXPECT_NE(cvc::find_job_kind(app, "test.count"), nullptr);
  EXPECT_EQ(cvc::find_job_kind(other, "test.count"), nullptr) << "no singleton: another app's own";
  EXPECT_EQ(cvc::job_kind_names(app), std::vector<std::string>{"test.count"});
  EXPECT_TRUE(cvc::job_kind_names(other).empty());
}

TEST_F(Jobs, AKindHasANameAndAMake) {
  cvc::job_kind nameless = count_kind();
  nameless.name.clear();
  EXPECT_THROW(cvc::register_job_kind(app, nameless), std::invalid_argument);
  cvc::job_kind makeless = count_kind();
  makeless.make = nullptr;
  EXPECT_THROW(cvc::register_job_kind(app, makeless), std::invalid_argument);
}

TEST_F(Jobs, AnUnknownKindSaysWhatIsRegistered) {
  cvc::register_job_kind(app, count_kind());
  try {
    cvc::jobs(app).submit({.kind = "test.nothing"});
    FAIL() << "an unknown kind throws";
  } catch (const std::invalid_argument &e) {
    const std::string what = e.what();
    EXPECT_NE(what.find("test.nothing"), std::string::npos);
    EXPECT_NE(what.find("test.count"), std::string::npos) << "and says what there is";
  }
}

TEST_F(Jobs, TheInputsAreCounted) {
  cvc::register_job_kind(app, count_kind());
  EXPECT_THROW(cvc::jobs(app).submit({.kind = "test.count"}), std::invalid_argument);
  EXPECT_THROW(
      cvc::jobs(app).submit({.kind = "test.count", .inputs = {count_input(4), count_input(4)}}),
      std::invalid_argument);
}

// ---- a job from start to end ------------------------------------------------------------------

TEST_F(Jobs, AJobRunsAndItsRecordAndKeysSayWhereItGot) {
  cvc::register_job_kind(app, count_kind());
  cvc::job_service &svc = cvc::jobs(app);
  const std::string id = svc.submit(
      {.kind = "test.count", .inputs = {count_input(50)}, .owner = "ada", .room = "lab"});
  ASSERT_FALSE(id.empty());
  const std::optional<cvc::job_record> queued = svc.record(id);
  ASSERT_TRUE(queued);
  EXPECT_EQ(queued->kind, "test.count");
  EXPECT_EQ(queued->owner, "ada");
  EXPECT_EQ(queued->room, "lab");
  EXPECT_GT(queued->created_ms, 0);

  ASSERT_TRUE(svc.wait(id, 30.0)) << "the job ends";
  const std::optional<cvc::job_record> r = svc.record(id);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->state, cvc::job_state::done);
  EXPECT_EQ(r->error, "");
  EXPECT_DOUBLE_EQ(r->progress, 1.0);
  EXPECT_GE(r->started_ms, r->created_ms);
  EXPECT_GE(r->finished_ms, r->started_ms);
  EXPECT_EQ(r->pid, -1) << "its task is gone";

  // The keys a watcher reads, under the service's root.
  EXPECT_EQ(key("jobs." + id + ".kind"), "test.count");
  EXPECT_EQ(key("jobs." + id + ".owner"), "ada");
  EXPECT_EQ(key("jobs." + id + ".room"), "lab");
  EXPECT_EQ(key("jobs." + id + ".state"), "done");
  EXPECT_EQ(key("jobs." + id + ".progress"), "100");
  EXPECT_EQ(key("jobs." + id + ".error"), "");
  EXPECT_EQ(key("jobs." + id + ".pages"), "5") << "50 counts, ten to a page";

  // The result: a small summary, and the rows by page.
  const se::value_t summary = svc.summary(id);
  ASSERT_TRUE(std::get_if<se::dict_ptr>(&summary.v)) << "the summary is the kind's dict";
  const se::value_t page0 = svc.page(id, 0);
  const se::list_ptr *rows = std::get_if<se::list_ptr>(&page0.v);
  ASSERT_TRUE(rows && *rows);
  ASSERT_EQ((*rows)->size(), 10u);
  EXPECT_EQ(std::get<std::int64_t>((**rows)[0].v), 0);
  EXPECT_EQ(std::get<std::int64_t>((**rows)[9].v), 9);
  EXPECT_TRUE(svc.page(id, 5).is_nil()) << "there is no sixth page";
  EXPECT_TRUE(svc.page("j404", 0).is_nil()) << "nor a job j404";
}

TEST_F(Jobs, ARunningJobIsWatchedWithoutPolling) {
  cvc::register_job_kind(app, count_kind());
  cvc::job_service &svc = cvc::jobs(app);
  // 4000 counts at 50 us each: about 200 ms of work, in many cooperative slices, so the task
  // layer's progress notes (at most one every 100 ms, and only at the end of a slice that did not
  // finish the job) land while it runs. A job of a few slow units reports nothing before it ends,
  // because a slice runs at least kMinChunk of them: this is about the layer, not the stepper.
  const std::string id =
      svc.submit({.kind = "test.count",
                  .inputs = {count_input(4000)},
                  .params = se::make_dict({{"each_us", se::value_t(std::int64_t(50))}})});
  // The keys are there from the submit, before a frame has run.
  EXPECT_FALSE(key("jobs." + id + ".state").empty());
  ASSERT_TRUE(pump_until([&] { return key("jobs." + id + ".state") == "running"; }));
  // The phase is the stepper's own while it runs, and the state's once it ends, so latch it.
  bool counting = false;
  double rose = 0.0;
  ASSERT_TRUE(pump_until([&] {
    const std::optional<cvc::job_record> r = svc.record(id);
    if (!r)
      return true;
    if (!r->ended()) {
      counting = counting || r->phase == "counting";
      rose = std::max(rose, r->progress);
    }
    return r->ended();
  }));
  EXPECT_TRUE(counting) << "the stepper's phase was published while it ran";
  EXPECT_GT(rose, 0.0) << "and so was its progress, before it ended";
  ASSERT_TRUE(svc.wait(id, 30.0));
  EXPECT_EQ(svc.record(id)->state, cvc::job_state::done);
  EXPECT_EQ(svc.record(id)->phase, "done") << "the phase is the state once it has ended";
}

TEST_F(Jobs, CancelEndsAJobWithNoResult) {
  cvc::register_job_kind(app, count_kind());
  cvc::job_service &svc = cvc::jobs(app);
  // 0 counts for ever: only a cancel ends it.
  const std::string id = svc.submit({.kind = "test.count", .inputs = {count_input(0)}});
  ASSERT_TRUE(pump_until([&] { return svc.record(id)->state == cvc::job_state::running; }));
  EXPECT_TRUE(svc.cancel(id));
  ASSERT_TRUE(pump_until([&] { return svc.record(id)->ended(); }));
  const std::optional<cvc::job_record> r = svc.record(id);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->state, cvc::job_state::cancelled);
  EXPECT_EQ(key("jobs." + id + ".state"), "cancelled");
  EXPECT_TRUE(svc.summary(id).is_nil()) << "a cancelled job has no result";
  EXPECT_EQ(r->pages, 0u);
  EXPECT_FALSE(svc.cancel(id)) << "and cancelling it again does nothing";
}

TEST_F(Jobs, AQueuedJobIsCancelledWhereItStands) {
  cvc::job_kind one = count_kind();
  one.limits.concurrent = 1;
  cvc::register_job_kind(app, one);
  cvc::job_service &svc = cvc::jobs(app);
  const std::string first = svc.submit({.kind = "test.count", .inputs = {count_input(0)}});
  const std::string second = svc.submit({.kind = "test.count", .inputs = {count_input(10)}});
  ASSERT_TRUE(pump_until([&] { return svc.record(first)->state == cvc::job_state::running; }));
  EXPECT_EQ(svc.record(second)->state, cvc::job_state::queued) << "one at a time";
  EXPECT_TRUE(svc.cancel(second));
  EXPECT_EQ(svc.record(second)->state, cvc::job_state::cancelled) << "it never started";
  EXPECT_EQ(svc.record(first)->state, cvc::job_state::running) << "and the first is untouched";
  svc.cancel(first);
  ASSERT_TRUE(pump_until([&] { return svc.record(first)->ended(); }));
}

TEST_F(Jobs, AStepThatThrowsFailsTheJobAndSaysWhat) {
  cvc::register_job_kind(app, count_kind());
  cvc::job_service &svc = cvc::jobs(app);
  const std::string id =
      svc.submit({.kind = "test.count",
                  .inputs = {count_input(100)},
                  .params = se::make_dict({{"throw_at", se::value_t(std::int64_t(7))}})});
  ASSERT_TRUE(svc.wait(id, 30.0));
  const std::optional<cvc::job_record> r = svc.record(id);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->state, cvc::job_state::failed);
  EXPECT_NE(r->error.find("boom at 7"), std::string::npos);
  EXPECT_EQ(key("jobs." + id + ".state"), "failed");
  EXPECT_NE(key("jobs." + id + ".error").find("boom"), std::string::npos);
  EXPECT_TRUE(svc.summary(id).is_nil());
}

TEST_F(Jobs, AMakeThatThrowsFailsTheJobRatherThanTheSubmit) {
  cvc::job_kind k = count_kind();
  cvc::register_job_kind(app, k);
  cvc::job_service &svc = cvc::jobs(app);
  // The count is a string: the kind's make refuses it, which is a failed job, not a throw here.
  const std::string id =
      svc.submit({.kind = "test.count", .inputs = {se::value_t(std::string("four"))}});
  ASSERT_FALSE(id.empty());
  const std::optional<cvc::job_record> r = svc.record(id);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->state, cvc::job_state::failed);
  EXPECT_NE(r->error.find("a count"), std::string::npos);
}

TEST_F(Jobs, ParametersAreCheckedAtTheSubmit) {
  // A kind with a table: the check is the table's, and a bad dict is refused before anything runs.
  cvc::job_kind k = count_kind();
  k.params = std::make_shared<const cvc::param_table_entry>(
      cvc::make_param_table_entry<cvc::no_params>("test.count"));
  cvc::register_job_kind(app, k);
  try {
    cvc::jobs(app).submit({.kind = "test.count",
                           .inputs = {count_input(4)},
                           .params = se::make_dict({{"nonesuch", se::value_t(std::int64_t(1))}})});
    FAIL() << "a key the table does not know is refused";
  } catch (const std::invalid_argument &e) {
    EXPECT_NE(std::string(e.what()).find("nonesuch"), std::string::npos);
  }
  EXPECT_TRUE(cvc::jobs(app).list().empty()) << "and nothing was submitted";
}

// ---- listing, ids and idempotency ---------------------------------------------------------

TEST_F(Jobs, ListAnswersNewestFirstAndFilters) {
  cvc::register_job_kind(app, count_kind());
  cvc::job_service &svc = cvc::jobs(app);
  const std::string a = svc.submit(
      {.kind = "test.count", .inputs = {count_input(10)}, .owner = "ada", .room = "lab"});
  const std::string b = svc.submit(
      {.kind = "test.count", .inputs = {count_input(10)}, .owner = "bob", .room = "lab"});
  const std::string c = svc.submit(
      {.kind = "test.count", .inputs = {count_input(10)}, .owner = "ada", .room = "hall"});
  ASSERT_TRUE(svc.wait(c, 30.0));

  const std::vector<cvc::job_record> all = svc.list();
  ASSERT_EQ(all.size(), 3u);
  EXPECT_EQ(all[0].id, c) << "newest first";
  EXPECT_EQ(all[2].id, a);
  EXPECT_EQ(svc.list({.owner = "ada"}).size(), 2u);
  EXPECT_EQ(svc.list({.room = "lab"}).size(), 2u);
  EXPECT_EQ(svc.list({.owner = "ada", .room = "lab"}).size(), 1u);
  EXPECT_EQ(svc.list({.kind = "test.nothing"}).size(), 0u);
  EXPECT_EQ(svc.list({.limit = 2}).size(), 2u);
  EXPECT_EQ(svc.list({.state = cvc::job_state::done}).size(), 3u);
  EXPECT_EQ(svc.list({.state = cvc::job_state::failed}).size(), 0u);
  EXPECT_NE(a, b);
  EXPECT_NE(b, c);
}

TEST_F(Jobs, TheSameKeySubmittedTwiceIsOneJob) {
  cvc::register_job_kind(app, count_kind());
  cvc::job_service &svc = cvc::jobs(app);
  const cvc::job_submission s{
      .kind = "test.count", .inputs = {count_input(10)}, .idempotency_key = "abc"};
  const std::string first = svc.submit(s);
  const std::string again = svc.submit(s);
  EXPECT_EQ(first, again);
  EXPECT_EQ(svc.list().size(), 1u);
  ASSERT_TRUE(svc.wait(first, 30.0));
  EXPECT_EQ(svc.submit(s), first) << "even once it is done";
}

TEST_F(Jobs, ForgetTakesAJobAndItsKeysAway) {
  cvc::register_job_kind(app, count_kind());
  cvc::job_service &svc = cvc::jobs(app);
  const std::string id = svc.submit({.kind = "test.count", .inputs = {count_input(20)}});
  ASSERT_TRUE(svc.wait(id, 30.0));
  EXPECT_EQ(key("jobs." + id + ".state"), "done");
  EXPECT_TRUE(svc.forget(id));
  EXPECT_FALSE(svc.record(id).has_value());
  EXPECT_TRUE(svc.list().empty());
  EXPECT_EQ(key("jobs." + id + ".state"), "") << "the node is gone";
  EXPECT_FALSE(svc.forget(id)) << "and forgetting it again does nothing";
}

TEST_F(Jobs, ARunningJobIsCancelledWhenItIsForgotten) {
  cvc::register_job_kind(app, count_kind());
  cvc::job_service &svc = cvc::jobs(app);
  const std::string id = svc.submit({.kind = "test.count", .inputs = {count_input(0)}});
  ASSERT_TRUE(pump_until([&] { return svc.record(id)->state == cvc::job_state::running; }));
  EXPECT_TRUE(svc.forget(id));
  EXPECT_FALSE(svc.record(id).has_value());
  // The task ends by itself at its next step; nothing here may touch the forgotten record.
  EXPECT_TRUE(pump_until([&] { return cvc::sliced_jobs_running(app) == 0; }));
}

TEST_F(Jobs, AThreadedJobIsTheSameFromOutside) {
  // The kinds a port registers are `automatic`, which is threaded where there are threads: the
  // record, the keys and the result come the same way, from the pool rather than the frame.
  cvc::job_kind threaded = count_kind(cvc::sliced_threading::threaded);
  cvc::register_job_kind(app, threaded);
  cvc::job_service &svc = cvc::jobs(app);
  const std::string id =
      svc.submit({.kind = "test.count", .inputs = {count_input(200)}, .owner = "ada"});
  ASSERT_TRUE(svc.wait(id, 30.0));
  const std::optional<cvc::job_record> r = svc.record(id);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->state, cvc::job_state::done) << "error: " << r->error;
  EXPECT_DOUBLE_EQ(r->progress, 1.0);
  EXPECT_EQ(key("jobs." + id + ".state"), "done");
  EXPECT_EQ(key("jobs." + id + ".owner"), "ada");
  EXPECT_EQ(key("jobs." + id + ".pages"), "20");
  const se::value_t page = svc.page(id, 19);
  const se::list_ptr *rows = std::get_if<se::list_ptr>(&page.v);
  ASSERT_TRUE(rows && *rows);
  EXPECT_EQ(std::get<std::int64_t>((**rows)[9].v), 199);
}

TEST_F(Jobs, AThreadedJobStopsWhenItIsCancelled) {
  cvc::register_job_kind(app, count_kind(cvc::sliced_threading::threaded));
  cvc::job_service &svc = cvc::jobs(app);
  const std::string id = svc.submit({.kind = "test.count", .inputs = {count_input(0)}});
  ASSERT_TRUE(pump_until([&] { return svc.record(id)->state == cvc::job_state::running; }));
  EXPECT_TRUE(svc.cancel(id));
  ASSERT_TRUE(pump_until([&] { return svc.record(id)->ended(); }));
  EXPECT_EQ(svc.record(id)->state, cvc::job_state::cancelled);
  EXPECT_TRUE(pump_until([&] { return cvc::sliced_jobs_running(app) == 0; }));
}

// ---- the limits -----------------------------------------------------------------------------

TEST_F(Jobs, ConcurrentHoldsTheRestBackUntilOneEnds) {
  cvc::job_kind two = count_kind();
  two.limits.concurrent = 2;
  cvc::register_job_kind(app, two);
  cvc::job_service &svc = cvc::jobs(app);
  std::vector<std::string> ids;
  for (int i = 0; i < 5; ++i)
    ids.push_back(svc.submit({.kind = "test.count", .inputs = {count_input(200)}}));
  std::size_t queued = 0;
  for (const std::string &id : ids)
    if (svc.record(id)->state == cvc::job_state::queued)
      ++queued;
  EXPECT_EQ(queued, 3u) << "two run, three wait";
  for (const std::string &id : ids)
    EXPECT_TRUE(svc.wait(id, 30.0)) << id << " gets its turn";
  for (const std::string &id : ids)
    EXPECT_EQ(svc.record(id)->state, cvc::job_state::done);
}

// How many of the kind are running right now, by the records.
std::size_t running_now(cvc::job_service &svc, const std::vector<std::string> &ids) {
  std::size_t n = 0;
  for (const std::string &id : ids)
    if (svc.record(id) && svc.record(id)->state == cvc::job_state::running)
      ++n;
  return n;
}

TEST_F(Jobs, CancellingAQueuedJobDoesNotLetAnExtraOneRun) {
  // The limit counts what is RUNNING, not what has ended: a queued job that is cancelled was never
  // running, so nothing takes its place beside the one that is.
  cvc::job_kind one = count_kind();
  one.limits.concurrent = 1;
  cvc::register_job_kind(app, one);
  cvc::job_service &svc = cvc::jobs(app);
  std::vector<std::string> ids;
  for (int i = 0; i < 3; ++i)
    ids.push_back(svc.submit({.kind = "test.count", .inputs = {count_input(0)}}));
  ASSERT_EQ(running_now(svc, ids), 1u);
  EXPECT_TRUE(svc.cancel(ids[1])); // the middle one, while it waits
  EXPECT_EQ(svc.record(ids[1])->state, cvc::job_state::cancelled);
  EXPECT_EQ(running_now(svc, ids), 1u) << "one at a time still";
  EXPECT_EQ(svc.record(ids[2])->state, cvc::job_state::queued);
  EXPECT_TRUE(svc.cancel(ids[0]));
  ASSERT_TRUE(pump_until([&] { return svc.record(ids[2])->state == cvc::job_state::running; }));
  EXPECT_TRUE(svc.cancel(ids[2]));
  EXPECT_TRUE(pump_until([&] { return cvc::sliced_jobs_running(app) == 0; }));
}

TEST_F(Jobs, ForgettingARunningJobLetsTheNextOneRun) {
  // forget() takes the record away, so the hook that ends the task finds nothing to end and cannot
  // be what starts the next job: forget does it itself, or the queue would never move again.
  cvc::job_kind one = count_kind();
  one.limits.concurrent = 1;
  cvc::register_job_kind(app, one);
  cvc::job_service &svc = cvc::jobs(app);
  const std::string first = svc.submit({.kind = "test.count", .inputs = {count_input(0)}});
  const std::string second = svc.submit({.kind = "test.count", .inputs = {count_input(60)}});
  ASSERT_EQ(svc.record(second)->state, cvc::job_state::queued);
  EXPECT_TRUE(svc.forget(first));
  EXPECT_FALSE(svc.record(first));
  ASSERT_TRUE(svc.wait(second, 30.0)) << "the queue moved on without the forgotten job's hook";
  EXPECT_EQ(svc.record(second)->state, cvc::job_state::done);
}

TEST_F(Jobs, AQueuedJobCancelledAsItStartsStaysCancelled) {
  // cancel() and the start of a queued job can cross: the record says cancelled while start() is
  // still building the task. The start must not put `running` back, and the task it made must not
  // be left stepping with nothing watching it.
  cvc::job_kind one = count_kind();
  one.limits.concurrent = 1;
  cvc::register_job_kind(app, one);
  cvc::job_service &svc = cvc::jobs(app);
  const std::string first = svc.submit({.kind = "test.count", .inputs = {count_input(0)}});
  const std::string second = svc.submit({.kind = "test.count", .inputs = {count_input(0)}});
  ASSERT_EQ(svc.record(second)->state, cvc::job_state::queued);
  // Cancel the waiting job first, then let the running one end: the pump then reaches a job that
  // has already ended and must leave it alone.
  EXPECT_TRUE(svc.cancel(second));
  EXPECT_TRUE(svc.cancel(first));
  ASSERT_TRUE(pump_until([&] { return cvc::sliced_jobs_running(app) == 0; }));
  EXPECT_EQ(svc.record(second)->state, cvc::job_state::cancelled) << "not started after all";
  EXPECT_EQ(svc.record(second)->pid, -1) << "no task of its own was left running";
  EXPECT_EQ(svc.record(first)->state, cvc::job_state::cancelled);
}

TEST_F(Jobs, AJobOverItsTimeLimitIsCancelled) {
  // The limit is enforced where the layer hears from the job: at a progress report, which the
  // scheduler makes at most every 100 ms. A job is therefore cancelled at the first report past its
  // limit, not at the limit, and a kind whose one step takes an hour is not bounded by this at all.
  cvc::job_kind brief = count_kind();
  brief.limits.seconds = 0.05;
  cvc::register_job_kind(app, brief);
  cvc::job_service &svc = cvc::jobs(app);
  const std::string id = svc.submit({.kind = "test.count", .inputs = {count_input(0)}});
  ASSERT_TRUE(pump_until([&] { return svc.record(id)->ended(); }, 30.0));
  const std::optional<cvc::job_record> r = svc.record(id);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->state, cvc::job_state::cancelled);
  EXPECT_NE(r->error.find("time limit"), std::string::npos);
}

// ---- the store ------------------------------------------------------------------------------

TEST_F(Jobs, TheRecordsComeBackFromAFileStore) {
  const std::filesystem::path dir = store_dir("store");
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::string id;
  {
    cvc::app first;
    cvc::register_job_kind(first, count_kind());
    cvc::job_service &svc = cvc::jobs(first);
    svc.store(std::make_shared<cvc::file_job_store>(dir.string()));
    id = svc.submit({.kind = "test.count",
                     .inputs = {count_input(30)},
                     .owner = "ada",
                     .room = "a room with a space"});
    ASSERT_TRUE(svc.wait(id, 30.0));
    EXPECT_EQ(svc.record(id)->pages, 3u);
    EXPECT_EQ(svc.record(id)->pages_stored, 3u) << "rows of numbers go to the store";
    EXPECT_EQ(svc.store_errors(), 0u);
  }
  // Another app, the same directory: the records are there, and so are the pages.
  cvc::app second;
  cvc::register_job_kind(second, count_kind());
  cvc::job_service &svc = cvc::jobs(second);
  auto store = std::make_shared<cvc::file_job_store>(dir.string());
  svc.store(store);
  EXPECT_EQ(store->skipped(), 0u);
  const std::optional<cvc::job_record> r = svc.record(id);
  ASSERT_TRUE(r) << "the job is known again";
  EXPECT_EQ(r->kind, "test.count");
  EXPECT_EQ(r->owner, "ada");
  EXPECT_EQ(r->room, "a room with a space") << "a value is written as the reader reads it back";
  EXPECT_EQ(r->state, cvc::job_state::done);
  EXPECT_EQ(r->pages, 3u);
  EXPECT_EQ(second.root()("jobs." + id + ".state").value(), "done") << "republished";
  const se::value_t page1 = svc.page(id, 1);
  const se::list_ptr *rows = std::get_if<se::list_ptr>(&page1.v);
  ASSERT_TRUE(rows && *rows) << "a page is read back from the store";
  ASSERT_EQ((*rows)->size(), 10u);
  EXPECT_EQ(std::get<std::int64_t>((**rows)[0].v), 10);
  // And a new job here does not take an id the store already holds.
  const std::string next = svc.submit({.kind = "test.count", .inputs = {count_input(10)}});
  EXPECT_NE(next, id);
  std::filesystem::remove_all(dir, ec);
}

TEST_F(Jobs, RowsAndASummaryComeBackFromTheStoreAsTheyWere) {
  // A page of dicts and a summary holding a list and a nested dict: the printer cannot write a
  // dict, so the store writes each as a tagged form and reads it back (store_form).
  const std::filesystem::path dir = store_dir("rows");
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  std::string id;
  {
    cvc::app first;
    cvc::register_job_kind(first, rows_kind());
    cvc::job_service &svc = cvc::jobs(first);
    svc.store(std::make_shared<cvc::file_job_store>(dir.string()));
    id = svc.submit({.kind = "test.rows", .inputs = {count_input(4)}});
    ASSERT_TRUE(svc.wait(id, 30.0));
    EXPECT_EQ(svc.record(id)->pages_stored, 1u) << "a page of rows is storable";
    EXPECT_EQ(svc.store_errors(), 0u);
  }
  cvc::app second;
  cvc::register_job_kind(second, rows_kind());
  cvc::job_service &svc = cvc::jobs(second);
  svc.store(std::make_shared<cvc::file_job_store>(dir.string()));
  ASSERT_TRUE(svc.record(id));

  const se::value_t summary = svc.summary(id);
  ASSERT_TRUE(std::get_if<se::dict_ptr>(&summary.v)) << "a dict summary survives the restart";
  EXPECT_EQ(std::get<std::int64_t>(entry(summary, "counted").v), 4);
  const se::value_t names_value = entry(summary, "names");
  const se::list_ptr *names = std::get_if<se::list_ptr>(&names_value.v);
  ASSERT_TRUE(names && *names);
  ASSERT_EQ((*names)->size(), 2u);
  EXPECT_EQ(std::get<std::string>((**names)[0].v), "first");
  const se::value_t where = entry(summary, "where");
  ASSERT_TRUE(std::get_if<se::dict_ptr>(&where.v)) << "and so does a dict inside it";
  EXPECT_EQ(std::get<std::string>(entry(where, "room").v), "lab");

  const se::value_t page = svc.page(id, 0);
  const se::list_ptr *rows = std::get_if<se::list_ptr>(&page.v);
  ASSERT_TRUE(rows && *rows);
  ASSERT_EQ((*rows)->size(), 4u);
  const se::value_t row = (**rows)[3];
  ASSERT_TRUE(std::get_if<se::dict_ptr>(&row.v)) << "each row is the dict it was";
  EXPECT_EQ(std::get<std::int64_t>(entry(row, "i").v), 3);
  EXPECT_EQ(std::get<bool>(entry(row, "even").v), false) << "a bool stays a bool";
  EXPECT_DOUBLE_EQ(std::get<double>(entry(row, "half").v), 1.5) << "and a float a float";
  std::filesystem::remove_all(dir, ec);
}

TEST_F(Jobs, AJobTheStoreSawRunningComesBackFailed) {
  const std::filesystem::path dir = store_dir("store2");
  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  auto store = std::make_shared<cvc::file_job_store>(dir.string());
  cvc::job_record running;
  running.id = "j1";
  running.kind = "test.count";
  running.state = cvc::job_state::running;
  running.created_ms = 1;
  running.started_ms = 2;
  store->save(running);

  cvc::register_job_kind(app, count_kind());
  cvc::jobs(app).store(store);
  const std::optional<cvc::job_record> r = cvc::jobs(app).record("j1");
  ASSERT_TRUE(r);
  EXPECT_EQ(r->state, cvc::job_state::failed) << "nothing is stepping it any more";
  EXPECT_NE(r->error.find("process"), std::string::npos);
  EXPECT_GT(r->finished_ms, 0);

  // And the file still says what it said: that reading is how a record is understood, not a change
  // made to it. `cvc jobs list DIR` on the directory a live app is writing must not mark that app's
  // jobs failed under it.
  const std::vector<cvc::job_record> again = cvc::file_job_store(dir.string()).load();
  ASSERT_EQ(again.size(), 1u);
  EXPECT_EQ(again[0].state, cvc::job_state::running) << "the store was only read";
  EXPECT_TRUE(again[0].error.empty());
  std::filesystem::remove_all(dir, ec);
}

TEST_F(Jobs, AStoreThatThrowsIsCountedAndTheJobRunsOn) {
  // A store that refuses every write: the job still runs, and the service says how often it threw.
  struct angry_store : cvc::job_store {
    void save(const cvc::job_record &) override { throw std::runtime_error("no"); }
    std::vector<cvc::job_record> load() override { return {}; }
    void save_page(const std::string &, std::size_t, const std::string &) override {
      throw std::runtime_error("no");
    }
    std::optional<std::string> load_page(const std::string &, std::size_t) override {
      return std::nullopt;
    }
    void erase(const std::string &) override { throw std::runtime_error("no"); }
  };
  cvc::register_job_kind(app, count_kind());
  cvc::job_service &svc = cvc::jobs(app);
  svc.store(std::make_shared<angry_store>());
  const std::string id = svc.submit({.kind = "test.count", .inputs = {count_input(20)}});
  ASSERT_TRUE(svc.wait(id, 30.0));
  EXPECT_EQ(svc.record(id)->state, cvc::job_state::done);
  EXPECT_GT(svc.store_errors(), 0u);
  EXPECT_EQ(svc.record(id)->pages_stored, 0u);
  EXPECT_FALSE(svc.summary(id).is_nil()) << "the summary is still here in memory";
  const se::value_t page0 = svc.page(id, 0);
  EXPECT_TRUE(std::get_if<se::list_ptr>(&page0.v)) << "the pages are still here in memory";
}

// ---- two apps at once -------------------------------------------------------------------------

TEST_F(Jobs, TwoAppsKeepTheirOwnJobs) {
  cvc::app other;
  cvc::register_job_kind(app, count_kind());
  cvc::register_job_kind(other, count_kind());
  const std::string mine =
      cvc::jobs(app).submit({.kind = "test.count", .inputs = {count_input(40)}});
  const std::string theirs =
      cvc::jobs(other).submit({.kind = "test.count", .inputs = {count_input(40)}});
  ASSERT_TRUE(cvc::jobs(app).wait(mine, 30.0));
  ASSERT_TRUE(cvc::jobs(other).wait(theirs, 30.0));
  EXPECT_EQ(cvc::jobs(app).list().size(), 1u) << "one job each, not two";
  EXPECT_EQ(cvc::jobs(other).list().size(), 1u);
  EXPECT_EQ(cvc::jobs(app).list().front().id, mine);
  EXPECT_EQ(cvc::jobs(other).list().front().id, theirs);
  EXPECT_EQ(app.root()("jobs." + mine + ".state").value(), "done");
  EXPECT_EQ(other.root()("jobs." + theirs + ".state").value(), "done");
  // Each app publishes under its own tree: neither holds a node for the other's job.
  EXPECT_EQ(app.root()("jobs." + theirs + ".kind").value(), mine == theirs ? "test.count" : "");
  EXPECT_EQ(other.root()("jobs." + mine + ".kind").value(), mine == theirs ? "test.count" : "");
  EXPECT_NE(cvc::jobs_probe(app), nullptr);
  cvc::app untouched;
  EXPECT_EQ(cvc::jobs_probe(untouched), nullptr) << "probing builds nothing";
}

TEST_F(Jobs, TheRootIsTheServicesOwn) {
  cvc::register_job_kind(app, count_kind());
  cvc::job_service &svc = cvc::jobs(app);
  svc.root("doc.runs");
  const std::string id = svc.submit({.kind = "test.count", .inputs = {count_input(10)}});
  ASSERT_TRUE(svc.wait(id, 30.0));
  EXPECT_EQ(key("doc.runs." + id + ".state"), "done");
  EXPECT_EQ(key("jobs." + id + ".state"), "");
}

// ---- the DSL's forms ---------------------------------------------------------------------------

class JobsDsl : public Jobs {
protected:
  void SetUp() override {
    se::async_scheduler &sched = app.exec_scheduler();
    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app);
    ictx.tracker = &tracker;
    ictx.host = &app.exec_async_host();
    ictx.proc = se::make_process();
    ictx.proc->status = se::process_status::ready;
    env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &ictx);
    cvc::register_job_kind(app, count_kind());
    cvc::register_jobs_intrinsics(env, ictx, app);
  }
  int run(const std::string &program) {
    se::execute_options eo;
    eo.env = env;
    return app.exec_scheduler().execute(program, eo);
  }
  bool finished(int pid) {
    const auto info = app.exec_scheduler().get_process_info(pid);
    return !info || se::is_finished(info->status);
  }
  std::string error_of(int pid) {
    const auto info = app.exec_scheduler().get_process_info(pid);
    return info ? info->exit_error.value_or(std::string()) : std::string();
  }

  se::memory_tracker tracker;
  se::intrinsics_context ictx;
  se::environment_ptr env;
};

TEST_F(JobsDsl, SubmitReturnsAnIdAndTheDocumentWatchesTheKeys) {
  const int pid = run("(state-set \"doc.id\" (jobs.submit \"test.count\" 40))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(error_of(pid), "");
  const std::string id = key("doc.id");
  ASSERT_FALSE(id.empty());
  ASSERT_TRUE(cvc::jobs(app).wait(id, 30.0));
  EXPECT_EQ(key("jobs." + id + ".state"), "done");
}

TEST_F(JobsDsl, ListRecordAndResultReadTheSameService) {
  const std::string id =
      cvc::jobs(app).submit({.kind = "test.count", .inputs = {count_input(30)}, .owner = "ada"});
  ASSERT_TRUE(cvc::jobs(app).wait(id, 30.0));
  const int pid = run("(begin"
                      "  (state-set \"doc.n\" (length (jobs.list)))"
                      "  (state-set \"doc.mine\" (length (jobs.list (dict \"owner\" \"ada\"))))"
                      "  (state-set \"doc.state\" (get-attr (jobs.record \"" +
                      id +
                      "\") \"state\"))"
                      "  (state-set \"doc.counted\" (get-attr (jobs.result \"" +
                      id +
                      "\") \"counted\"))"
                      "  (state-set \"doc.rows\" (length (jobs.result \"" +
                      id +
                      "\" 0)))"
                      "  (state-set \"doc.kinds\" (length (jobs.kinds))))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(error_of(pid), "");
  EXPECT_EQ(key("doc.n"), "1");
  EXPECT_EQ(key("doc.mine"), "1");
  EXPECT_EQ(key("doc.state"), "done");
  EXPECT_EQ(key("doc.counted"), "30");
  EXPECT_EQ(key("doc.rows"), "10");
  EXPECT_EQ(key("doc.kinds"), "1");
}

TEST_F(JobsDsl, CancelFromADocumentStopsTheJob) {
  const std::string id = cvc::jobs(app).submit({.kind = "test.count", .inputs = {count_input(0)}});
  ASSERT_TRUE(
      pump_until([&] { return cvc::jobs(app).record(id)->state == cvc::job_state::running; }));
  const int pid = run("(state-set \"doc.ok\" (jobs.cancel \"" + id + "\"))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(key("doc.ok"), "true");
  ASSERT_TRUE(pump_until([&] { return cvc::jobs(app).record(id)->ended(); }));
  EXPECT_EQ(cvc::jobs(app).record(id)->state, cvc::job_state::cancelled);
}

TEST_F(JobsDsl, BadCallsRaiseAndSayWhy) {
  struct Case {
    const char *program;
    const char *in_message;
  };
  const Case cases[] = {
      {"(jobs.submit \"test.nothing\" 1)", "test.count"},
      {"(jobs.submit)", "kind"},
      {"(jobs.cancel 7)", "a job's id"},
      {"(jobs.record)", "a job's id"},
      {"(jobs.list \"ada\")", "dict"},
      {"(jobs.list (dict \"state\" \"sideways\"))", "sideways"},
      {"(jobs.result \"j1\" -1)", "whole number"},
      {"(jobs.kinds 1)", "no arguments"},
  };
  for (const Case &c : cases) {
    const int pid = run(c.program);
    ASSERT_TRUE(pump_until([&] { return finished(pid); })) << c.program;
    const std::string error = error_of(pid);
    EXPECT_NE(error.find(c.in_message), std::string::npos) << c.program << " said: " << error;
  }
}

TEST_F(JobsDsl, AStatePathIsAnInputInADocumentAndNotOutsideOne) {
  // In a document a path names a node whose data channel holds the object; outside one there is no
  // program to resolve it under, and the job says so rather than guessing.
  cvc::job_kind echo;
  echo.name = "test.echo";
  echo.inputs = 1;
  echo.threading = cvc::sliced_threading::cooperative;
  echo.make = [](const cvc::job_call &c) {
    const boost::any held = c.input_any(0); // a path here throws: there is no program to resolve it
    (void)held;
    std::shared_ptr<cvc::result_job<std::int64_t>> job(
        cvc::make_result_job(std::make_unique<counter>(1, ~std::uint64_t(0))));
    cvc::job_start js;
    js.job = job;
    js.result = [job] { return se::value_t(job->take_result()); };
    return js;
  };
  cvc::register_job_kind(app, echo);
  const std::string id =
      cvc::jobs(app).submit({.kind = "test.echo", .inputs = {se::value_t(std::string("doc.vol"))}});
  const std::optional<cvc::job_record> r = cvc::jobs(app).record(id);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->state, cvc::job_state::failed);
  EXPECT_NE(r->error.find("outside a document"), std::string::npos);
}

TEST_F(JobsDsl, APathInputIsResolvedAtTheSubmitAndHeldFromThen) {
  // A queued job may start long after the program that submitted it has gone, and the node it
  // named may be gone too, so the object is taken at the submit and held. One at a time makes the
  // second job wait; the state node is then removed, and it still runs on what it was given.
  cvc::job_kind held = count_kind();
  held.name = "test.held";
  held.limits.concurrent = 1;
  held.make = [](const cvc::job_call &c) {
    const boost::any a = c.input_any(0);
    const std::shared_ptr<const std::int64_t> *n =
        boost::any_cast<std::shared_ptr<const std::int64_t>>(&a);
    if (!n || !*n)
      throw std::invalid_argument(c.where(0) + " is no count");
    std::shared_ptr<cvc::result_job<std::int64_t>> job(cvc::make_result_job(
        std::make_unique<counter>(static_cast<std::uint64_t>(**n), ~std::uint64_t(0))));
    cvc::job_start js;
    js.job = job;
    js.result = [job] { return se::value_t(job->take_result()); };
    return js;
  };
  cvc::register_job_kind(app, held);
  app.root()("doc.count").data(boost::any(std::make_shared<const std::int64_t>(12)));

  cvc::job_service &svc = cvc::jobs(app);
  // 0 counts for ever, so the second job stays queued until this one is cancelled. Its input is an
  // object of its own, which is what a submit from outside a document passes.
  const std::string first = svc.submit_in_context(
      {.kind = "test.held",
       .inputs = {cvc::job_input<std::int64_t>(std::make_shared<const std::int64_t>(0), "count")}},
      ictx);
  ASSERT_TRUE(pump_until([&] { return svc.record(first)->state == cvc::job_state::running; }));
  const std::string second = svc.submit_in_context(
      {.kind = "test.held", .inputs = {se::value_t(std::string("doc.count"))}}, ictx);
  ASSERT_EQ(svc.record(second)->state, cvc::job_state::queued) << "one at a time";

  // The node goes, and with it anything a later resolve could have read.
  ASSERT_TRUE(cvc::state::instance(app).findThroughLinks("doc"));
  cvc::state::instance(app).findThroughLinks("doc")->removeChild("count");
  EXPECT_FALSE(cvc::state::instance(app).findThroughLinks("doc.count"));

  svc.cancel(first);
  ASSERT_TRUE(svc.wait(second, 30.0));
  const std::optional<cvc::job_record> r = svc.record(second);
  ASSERT_TRUE(r);
  EXPECT_EQ(r->state, cvc::job_state::done) << "error: " << r->error;
  EXPECT_EQ(std::get<std::int64_t>(entry(svc.summary(second), "counted").v), 12)
      << "it counted what the node held at the submit";
}

TEST_F(JobsDsl, APathThatNamesNoNodeIsRefusedAtTheSubmit) {
  cvc::job_kind k = count_kind();
  cvc::register_job_kind(app, k);
  try {
    cvc::jobs(app).submit_in_context(
        {.kind = "test.count", .inputs = {se::value_t(std::string("doc.nowhere"))}}, ictx);
    FAIL() << "a path with no node is refused before a job is made";
  } catch (const std::invalid_argument &e) {
    EXPECT_NE(std::string(e.what()).find("doc.nowhere"), std::string::npos);
  }
  EXPECT_TRUE(cvc::jobs(app).list().empty());
}

} // namespace

/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::jobs: one job layer for every computation a client can ask for
// (docs/roadmap/TEXMOL-F2DOCK-ARISRV-ROADMAP.md §5, row J0). A docking run, a segmentation and a
// skeleton are submitted, watched, cancelled and read the same way, by an id, whether they run in
// a local app, under the CLI, in a browser tab or behind a server. This header is the core: the
// kinds, the in-process executor, the published `jobs.*` layout and the store. The server fronts
// (room-call, FastAPI) and worker processes are J1's and are not here.
//
//   cvc::register_job_kind(app, cvc::kind_from_op(cvc::skeleton_compute_op()));
//   const std::string id = cvc::jobs(app).submit({.kind = "skeleton.compute",
//                                                 .inputs = {cvc::job_input(surface)}});
//   while (cvc::jobs(app).record(id)->running()) pump_a_frame();
//   const cvc::job_record r = *cvc::jobs(app).record(id);   // state, phase, progress, timings
//   const cvc::state_exec::value_t summary = cvc::jobs(app).summary(id);
//
// A KIND is a computation this app can run: its name (`dock`, `segment.seeded`,
// `mol.pockets`), how many inputs come before its parameters, its parameter table, how to make its
// job, and its limits. Every port that has a DSL op already has all of that in a cvc::job_op
// (cvc/core/job_intrinsics.h), so kind_from_op() is usually the whole registration; a kind whose
// result is rows adds `split`, which says what of the result is the small summary and what is
// paged. Kinds live in the app (app.data, like the parameter tables), never in a static, so two
// apps in one process keep their own: registering a kind in one does not give it to the other.
//
// THE EXECUTOR is in-process. submit() builds the kind's cvc::result_job and schedules it as a
// sliced task (schedule_sliced_job, cvc/core/sliced_task.h), so it is threaded where there are
// threads and cooperative in a single-threaded host, and the task's own process owns it: (ps)
// lists it and (job.cancel pid) asks it to stop, which ends the job as cancel() does. The task is
// deliberately UNOWNED in the scheduler's sense, so no document's teardown takes it with it: a job
// outlives the document that asked for it, and this service is the only thing that stops its
// tasks. A task stopped any other way (cancel_sliced_job, (kill pid), the scheduler's teardown)
// runs no hook, so the service is not told; its record is put right at the next wait(), and until
// then it reads `running`. submit() returns the id at once -- an hours-long job never rides a
// call's deadline -- and nothing polls: a watcher reads the state tree. Something must pump
// app.exec_scheduler(), as every Ariadne Runtime does; a test or a tool with no runtime uses
// wait_sliced_job or jobs(app).wait(id).
//
// WHAT A JOB PUBLISHES, under the service's root (`jobs` unless the app says otherwise):
//
//   jobs.<id>.kind        the kind's name
//   jobs.<id>.owner       who submitted it ("" when nobody said)
//   jobs.<id>.room        the room it belongs to ("" when none)
//   jobs.<id>.state       queued, running, done, cancelled or failed
//   jobs.<id>.phase       the stepper's phase while it runs, then the state
//   jobs.<id>.progress    0..100, an int
//   jobs.<id>.created     ms since the epoch, as a string of digits
//   jobs.<id>.started     the same, 0 until it starts
//   jobs.<id>.finished    the same, 0 until it ends
//   jobs.<id>.error       the failure's message, "" otherwise
//   jobs.<id>.pages       how many result pages there are, an int
//   jobs.<id>.summary     the result's small part, as text
//   jobs.<id>.stats.work_ms  what the job has spent stepping, as a string of digits
//   jobs.<id>.pid         the task's process, -1 once it has ended
//   jobs.<id>.pages.<n>   the nth page, on the node's data channel as a state_exec value
//
// The writes go through cvc::state::childThroughLinks as Ariadne's binds write, and never throw.
// They are the scheduler thread's while a job runs, and the submitting thread's at the submit. No
// lock of the service's is held across them, so a node's listener may ask this service anything it
// likes (a component binds `progress:` to `jobs.<id>.progress` labelled by `phase`, with a Stop
// button while `state` is running; the job panel itself is J1's).
//
// THE STORE keeps the records, the summary and the pages, so a process that restarts can
// republish them: `jobs(app).store(std::make_shared<cvc::file_job_store>(dir))` before the first
// submit, and every record goes there as it changes. Reading one changes nothing in it, so a tool
// may read the directory a running app is writing (`cvc jobs list --store DIR`) without touching
// that app's jobs. The default store keeps them in memory for
// the app's life. A summary or a page goes as text the reader reads back, dicts and lists of them
// included -- a page of rows is the usual case -- but one holding a data object (a geometry, a
// volume) is not text and stays in this process: `job_record::pages_stored` says how many of the
// pages a restart would find. A record the store last saw `running` comes back `failed`, because
// nothing is stepping it any more. sqlite, and blobs for the pages text cannot hold, wait for J1,
// where a server needs them.
//
// LIMITS. A kind's `concurrent` caps how many of its jobs run at once; a submit past it leaves the
// job `queued` until one ends, which is also what a cooperative host wants. `seconds` cancels a
// job that has run longer (its own cancel, so it stops at its next step and its result is
// dropped). Memory and a quota per principal wait for J1's principals (S5, S6).
//
// THREADS. jobs(app) may be called from any thread; submit, cancel and the reads below take the
// service's own lock. The writes to the tree and a kind's make() are the scheduler thread's.

#ifndef CVC_CORE_JOBS_H
#define CVC_CORE_JOBS_H

#include <cstddef>
#include <cstdint>
#include <cvc/core/job_intrinsics.h>
#include <cvc/core/param_dsl.h>
#include <cvc/core/sliced_task.h>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <typeinfo>
#include <vector>

namespace cvc {

class app;

// ---- kinds ---------------------------------------------------------------------------------

// What a kind's result is, once the job is done: the small part a watcher reads, and the rows,
// a few hundred to a page, that a client asks for by page. A kind with no `split` has the whole
// result as its summary and no pages.
struct job_output {
  state_exec::value_t summary;
  std::vector<state_exec::value_t> pages;
};

// How many of a kind's jobs may run at once, and how long one may take. 0 means no limit.
struct job_limits {
  std::size_t concurrent = 0;
  double seconds = 0.0;
};

// A computation this app can run. `make` is the op's own (cvc/core/job_intrinsics.h): it reads the
// parameters through `params`, builds the cvc::result_job and says how its result becomes a value.
struct job_kind {
  std::string name;
  std::size_t inputs = 0;
  // The kind's parameter table: submit checks the dict against it and says what is wrong before
  // anything runs. Null leaves the dict unchecked, for a kind whose make reads it itself.
  std::shared_ptr<const param_table_entry> params;
  std::function<job_start(const job_call &)> make;
  std::function<job_output(state_exec::value_t &&)> split; // null: all summary, no pages
  job_limits limits;
  sliced_threading threading = sliced_threading::automatic;
};

// A kind from a port's op, which already carries the name, the inputs, the table, the make and the
// threading. `split` is how its result dict becomes a summary and pages; without one the dict is
// the summary.
job_kind kind_from_op(job_op op, std::function<job_output(state_exec::value_t &&)> split = {});

// Register a kind in the app, replacing one of the same name. Its parameter table is registered
// too (register_params), so (params.defaults "<name>") knows it. Throws std::invalid_argument on
// a kind with no name or no make.
void register_job_kind(app &app, job_kind kind);

// The kind by that name, or null. The returned kind is a copy of the registered one.
std::shared_ptr<const job_kind> find_job_kind(app &app, const std::string &name);

// Every registered kind's name, sorted.
std::vector<std::string> job_kind_names(app &app);

// ---- records -------------------------------------------------------------------------------

enum class job_state { queued, running, done, cancelled, failed };

// "queued", "running", "done", "cancelled", "failed".
const char *to_string(job_state s);
// The state that name stands for; nothing for a name that is none of them.
std::optional<job_state> job_state_from_string(const std::string &name);

// What the service knows about one job. The result itself is not here: summary() and page() hand
// that out.
struct job_record {
  std::string id;
  std::string kind;
  std::string owner;
  std::string room;
  job_state state = job_state::queued;
  std::string phase;
  std::string error;
  std::string summary_text;
  double progress = 0.0;
  std::int64_t created_ms = 0;
  std::int64_t started_ms = 0;
  std::int64_t finished_ms = 0;
  std::size_t pages = 0;
  std::size_t pages_stored = 0; // of `pages`, how many the store holds (the rest are in memory)
  std::int64_t work_ms = 0;     // the job's own stepping time, once it has ended
  int pid = -1;                 // the sliced task's, -1 once it has ended
  std::string idempotency_key;

  bool running() const { return state == job_state::queued || state == job_state::running; }
  bool ended() const { return !running(); }
};

// Which jobs list() answers with: every field that is set has to match, and `limit` caps how many
// come back (0: all of them). The newest are first.
struct job_filter {
  std::string kind;
  std::string owner;
  std::string room;
  std::optional<job_state> state;
  std::size_t limit = 0;
};

// What to run. `inputs` are data objects (state_exec::data_object_ptr values), or state paths when
// the submit comes from a document (submit_in_context, which resolves them at once); `params` is a
// dict, or nil for the kind's defaults. A submit that repeats an `idempotency_key` the service has
// seen returns that job's id and starts nothing.
struct job_submission {
  std::string kind;
  std::vector<state_exec::value_t> inputs;
  state_exec::value_t params; // nil: the defaults
  std::string owner;
  std::string room;
  std::string idempotency_key;
};

// An input from an object a port takes: a cvc::geometry, a cvc::volume, a cvc::mol::molecule. The
// value shares the object rather than copying it, and a kind's make() reads it back with
// job_call::input_as<T> (which goes by the payload's own type, not by `type_name`). `type_name` is
// what a message and to_string show; give the type as a reader would write it ("cvc::volume"),
// since typeid's name is a compiler's own spelling.
template <class T>
state_exec::value_t job_input(std::shared_ptr<const T> object, std::string type_name = {}) {
  auto obj = std::make_shared<state_exec::data_object>();
  obj->payload = std::move(object);
  obj->type_name = type_name.empty() ? typeid(T).name() : std::move(type_name);
  return state_exec::value_t(obj);
}
template <class T> state_exec::value_t job_input(T object, std::string type_name = {}) {
  return job_input<T>(std::make_shared<const T>(std::move(object)), std::move(type_name));
}

// ---- the store -----------------------------------------------------------------------------

// Where the records live across a restart. A write (save, save_page, erase) is called with the
// service's lock held, from the thread that changed the job; a read (load, load_page) is called
// without it. Every member may throw: the service catches, keeps going and counts the failure
// (store_errors()), because losing a record must not lose the job. A store is shared between
// threads, so it does its own locking.
class job_store {
public:
  virtual ~job_store() = default;
  // Write the record, replacing the one with its id.
  virtual void save(const job_record &r) = 0;
  // Every record the store holds, in any order.
  virtual std::vector<job_record> load() = 0;
  // A page as the printer wrote it (DSL text the reader reads back as the same value). The
  // summary is the page at `summary_index`, so a store has one thing to implement and not two.
  virtual void save_page(const std::string &id, std::size_t index, const std::string &text) = 0;
  virtual std::optional<std::string> load_page(const std::string &id, std::size_t index) = 0;
  static constexpr std::size_t summary_index = ~std::size_t(0);
  // Forget the job and its pages.
  virtual void erase(const std::string &id) = 0;
};

// The default: the records stay in this object for as long as the service holds it.
class memory_job_store : public job_store {
public:
  void save(const job_record &r) override;
  std::vector<job_record> load() override;
  void save_page(const std::string &id, std::size_t index, const std::string &text) override;
  std::optional<std::string> load_page(const std::string &id, std::size_t index) override;
  void erase(const std::string &id) override;

private:
  std::mutex _mu;
  std::map<std::string, job_record> _records;
  std::map<std::string, std::map<std::size_t, std::string>> _pages;
};

// A directory: `<dir>/<id>.job` is the record, `<dir>/<id>.page.<n>` a page and
// `<dir>/<id>.summary` the summary. The directory is made when it is first written to. A file that
// cannot be read is skipped by load(), which reports how many it skipped when `skipped` is given.
class file_job_store : public job_store {
public:
  explicit file_job_store(std::string dir);
  void save(const job_record &r) override;
  std::vector<job_record> load() override;
  void save_page(const std::string &id, std::size_t index, const std::string &text) override;
  std::optional<std::string> load_page(const std::string &id, std::size_t index) override;
  void erase(const std::string &id) override;

  const std::string &dir() const { return _dir; }
  std::size_t skipped() const; // records load() could not read

private:
  std::string _dir;
  mutable std::mutex _mu;
  std::size_t _skipped = 0;
};

// ---- the service ---------------------------------------------------------------------------

class job_service {
public:
  // Built by jobs(app); one per app.
  explicit job_service(app &app);
  ~job_service();
  job_service(const job_service &) = delete;
  job_service &operator=(const job_service &) = delete;

  // Where the keys go: `jobs` unless this is called before the first submit. An empty root puts
  // them at the tree's top, which is what a chrooted document wants.
  void root(std::string path);
  std::string root() const;

  // Use this store from now on, and republish every record it holds (a restart's jobs come back
  // as they ended; one that was still running comes back `failed` with "the process ended").
  // Replaces the default memory store. Call it before the first submit.
  void store(std::shared_ptr<job_store> store);
  std::shared_ptr<job_store> store() const;
  // How many times the store threw and was ignored.
  std::size_t store_errors() const;

  // Start a job and return its id. Throws std::invalid_argument for an unknown kind, the wrong
  // number of inputs, parameters the kind's table refuses (naming every problem), or a state path
  // that names no node with data. What a job can only find out by running -- an input of the wrong
  // type, a task the scheduler will not take -- is a `failed` record with the reason in `error`,
  // not a throw, since by then the job has an id and a watcher. Inputs given as state paths need a
  // document's context: submit_in_context for those.
  std::string submit(const job_submission &s);

  // submit() for a call from a document: a state path input is resolved under the calling
  // program's root, as the op's own forms resolve it, and the object it names is held from then
  // on. The resolving happens in this call, so the job needs nothing of the program afterwards
  // (a queued job may start long after it has gone), and a path that names no node, or a node
  // with no data, is refused here rather than failing the job later.
  std::string submit_in_context(const job_submission &s, state_exec::intrinsics_context &ictx);

  // Ask the job to stop: it ends at its next step, its result is dropped and its state becomes
  // `cancelled`. False for an unknown id or one that has already ended. Safe from any thread.
  bool cancel(const std::string &id);

  // The record, or nothing for an unknown id.
  std::optional<job_record> record(const std::string &id) const;

  // The jobs the filter picks, newest first.
  std::vector<job_record> list(const job_filter &f = {}) const;

  // The result's small part, once the job is done, read back from the store when this process no
  // longer holds it; nil while it runs, and for a failed or cancelled one.
  state_exec::value_t summary(const std::string &id) const;

  // Page `index` of the result, counting from 0: the value a kind's `split` put there, read back
  // from the store when the service no longer holds it. Nil for an unknown id or page.
  state_exec::value_t page(const std::string &id, std::size_t index) const;

  // Forget a job and its result (and its store entry), so a long-running app does not keep every
  // job it ever ran. A job still running is cancelled first. False for an unknown id.
  bool forget(const std::string &id);

  // Pump the app's scheduler until the job ends or `timeout_s` passes; true when it ended. For
  // tests and tools with no Ariadne Runtime. Never call it from inside a scheduler step.
  bool wait(const std::string &id, double timeout_s = 60.0);

  // How many jobs of that kind are running (or queued) right now; "" counts them all.
  std::size_t running(const std::string &kind = std::string()) const;

  // Stop every task of this service's, so none of them touches the app while it is torn down.
  // ~app calls it through the slot, before the app's own members go.
  void stop();

private:
  std::string submit_with(const job_submission &s, state_exec::intrinsics_context *ictx);
  // Start every queued job the kinds' limits have room for, oldest first: the one place a job is
  // started. Called with the lock not held, after a submit and after a job has ended or been
  // forgotten (the scheduler thread, for the hooks).
  void pump_queue();
  // Build one queued job's result_job and schedule it. Only pump_queue calls it.
  void start(const std::string &id);
  // The scheduler's hooks, on its own thread.
  void progressed(const std::string &id, const sliced_job &j);
  void finished(const std::string &id);
  // The one way out: done, cancelled or failed. Splits the result, stores the pages it can, and
  // starts the next queued job of the kind.
  void ended(const std::string &id, job_state state, const std::string &error,
             const std::shared_ptr<result_job_base> &job,
             state_exec::value_t result = state_exec::value_t());
  // A line for the tree and the store: what the summary holds, at most 400 characters.
  static std::string summary_text(const state_exec::value_t &summary);

  struct impl;
  std::unique_ptr<impl> _impl;
};

// The app's job service, built on first use.
job_service &jobs(app &app);
// The service if it has been built, else null; never builds it.
job_service *jobs_probe(app &app);

// (jobs.submit kind inputs... [params]), (jobs.cancel id), (jobs.list [filter]),
// (jobs.result id [page]), (jobs.record id) and (jobs.kinds) in `env`
// (docs/ARIADNE_SPEC.md §11.7, *The job layer*). `ictx` is the environment's intrinsics context,
// for inputs given as state paths; it and the app must outlive the environment's evaluations.
void register_jobs_intrinsics(state_exec::environment_ptr env, state_exec::intrinsics_context &ictx,
                              cvc::app &app);

// Registers those forms with this app's Ariadne documents, under the provider key `jobs`, and the
// kinds of register_default_job_kinds with the app. A document asks for them with `requires: jobs`.
// host_only, like the ports' own installers: the forms schedule and publish on group 0's
// scheduler, which the frame's thread may be pumping.
void install_jobs_intrinsics(app &app);

// ── The kinds a plain libcvc app can run (default_job_kinds.cpp) ────────────────────────────────

// Every port that publishes a job_op factory, as an op: the same make, parameter table and stream
// of steps its own (<op> ...) form runs, under the op's own name.
std::vector<job_op> default_job_ops();

// Registers each of those as a kind of this app, leaving a kind already registered under that name
// alone (one given a split of its own, say). Returns how many it added. An app that wants a job
// layer at all calls this once; it is not automatic, because a kind an app cannot run is noise in
// its list.
std::size_t register_default_job_kinds(app &app);

} // namespace cvc

#endif // CVC_CORE_JOBS_H

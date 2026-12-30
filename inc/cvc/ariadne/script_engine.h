// script_engine.h — the scripting engines' seam: what a language engine (Python in arix, ariglx and
// arisrvx; later Lua and WebAssembly guests) gets from a document and from the runtime that runs it
// (docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md §3.1 and §8.3–8.7).
//
// An engine is registered once per process (register_script_engine), as its interpreter is booted
// once. That makes its language a block key (`python:`) the loader keeps, and its tokens hold:
// `python`, and `python.<module>` for a module has_module() finds. A runtime then runs the blocks
// of the engines it was given (AppRuntime::use_script_engine): at every load, after the parse and
// before requires: is checked and init: runs, it hands each block to its engine's load_block()
// with the document's ScriptLane.
//
// The lane is everything an engine reaches the document through, and it is the program lane's own,
// so an engine gets what a DSL program of the document gets and no more (§8.6):
//   - functions: one registry. An export is a host function (AppRuntime::register_function), which
//     every program of the document can call and which requires: and the load's scan see. Python's
//     exports reach the same registry through pycvc.host_function. A pure export is a function of
//     the read lane too (export_pure), for the reactive expressions.
//   - hooks (§8.7): an on: event, every frame, a value that changes, a key, the pointer, a signal,
//     a message. Each delivery is an activation, run under the lane the DSL would run it in: an
//     event as an action, the rest as residents, one at a time.
//   - activations (§8.5): an engine's long work runs as processes on app.exec_scheduler(), built
//     like a sliced task (cvc/core/sliced_task.h). The process is a small DSL loop around a native
//     that steps the activation one slice at a time:
//
//       (let ((k (script-step)))
//         (while (not (= k "done"))
//           ...                 ; "yield": (await #f); "await": (await f); "call": (apply f args)
//           (set k (script-step))))
//       (script-finish)
//
//     An activation with a lock (ActivationOptions::lock) runs the loop inside
//     (with-lock key ...), so the activations with that lock run one at a time.
//
//     It is one of the document's programs (Runtime::start_process): its owner tag, so it is reaped
//     with the document; writes chrooted to the document's prefix; the document's channel policy
//     and lock manager; and the lane's caps from ariadne.limits.* (an action's, or a resident's
//     per-step cap). A slice charges the work it did as DSL steps, so the step cap is the
//     activation's gas cap. The activations of one language share a time budget per frame,
//     ariadne.limits.<language>_frame_budget (0.008 s): once it is spent, the rest yield to the
//     next frame. A function the activation calls (call()) is called by the loop, in the process,
//     so it is exactly what a DSL program there could call, with the same chroot, link: holes and
//     locks, and a call that waits parks the process as it would park a program.
//
//     A slice ends the way every slice-at-a-time runner's does (cvc/state/state_exec/activation.h,
//     W-1): ScriptActivation::poll() is step() and then the slice's outcome(), a poll_result. The
//     guests' Call::poll reports the same poll_state, and a pick on the async scheduler its
//     process's (async_scheduler::last_poll).
//
// Everything here runs on the thread that drains the runtime, except has_module(), which any
// thread may ask.
#ifndef CVC_ARIADNE_SCRIPT_ENGINE_H
#define CVC_ARIADNE_SCRIPT_ENGINE_H

#include <cstdint>
#include <cvc/ariadne/ariadne.h> // ProgramLane
#include <cvc/ariadne/value.h>
#include <cvc/state/state_exec/activation.h> // poll_result
#include <cvc/state/state_exec/async_call.h> // async_marshal
#include <cvc/state/state_exec/types.h>      // value_t, native_fn
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

class AppRuntime;
class ScriptActivation;
class ScriptLane;

// Code a client sent its relay to run as its own (ARIADNE_SCRIPTING_HOSTS.md §6.3; G4: a client's
// WebAssembly guest), for an engine that runs it (ScriptEngine::client_activation).
struct ClientCode {
  std::string bytes;            // the module, as sent
  std::string entry;            // what to call in it (a guest's export)
  std::string name;             // for messages: "client <pid>"
  std::uint64_t max_memory = 0; // its memory, in bytes; 0: the engine's own cap
};

// A document's block in an engine's language, as the load found it.
struct ScriptBlock {
  std::string language; // its key, and the engine's: "python"
  Value content;        // as written: a bare string, or a map
  std::string document; // the document's path, as load() was given it
  std::string dir;      // its directory, absolute: where the block's relative paths resolve
  std::string prefix;   // the state prefix the document's programs run under
  std::string module;   // "" for the top document; a load:ed module's name once module blocks run
};

// A language engine.
class ScriptEngine {
public:
  virtual ~ScriptEngine() = default;
  // Its language: the block's key, the requires: token, and the head of `<language>.<module>`.
  virtual std::string language() const = 0;
  // `<language>.<module>`: whether `module` is there to use (Python: importable). Any thread.
  virtual bool has_module(const std::string &module) const {
    (void)module;
    return false;
  }
  // Run a document's block (at every load, a reload too): register what it exports and its hooks
  // through `lane`, which stays valid while the runtime lives. Throw to fail the load; push onto
  // `warnings` to warn.
  virtual void load_block(const ScriptBlock &block, ScriptLane &lane,
                          std::vector<std::string> &warnings) = 0;
  // The document `lane` ran is going: another load is about to run the blocks again, or the
  // runtime is going. Let go of what load_block made for it. The lane's hooks are dropped for
  // the engine; its activations still running go on unless it stops them.
  virtual void unload(ScriptLane &lane) { (void)lane; }
  // A client's code (§6.3, G4), as the activation that runs `code.entry` with `args` (a list) and
  // finishes with its value. It belongs to no document: it reaches only what the process it runs
  // in holds (run_as_program_work), so the caller decides its chroot, its functions and its caps.
  // On `app`'s thread that drains it. Null with `error` set when the code can't be run at all (not
  // this engine's format); a mistake found later (a module that doesn't compile) is raised from a
  // step. Null with an error by default: an engine runs no client's code unless it says so.
  virtual std::shared_ptr<ScriptActivation> client_activation(cvc::app &app, ClientCode code,
                                                              cvc::state_exec::value_t args,
                                                              std::string &error) {
    (void)app;
    (void)code;
    (void)args;
    error = language() + " runs no client's code";
    return nullptr;
  }
};

// Register `engine` on `app`, by its language, replacing any engine of that language there (and
// registering the language's .ari block on `app`). A host does it once its interpreter is up, and
// unregisters before the interpreter goes. Documents on another app don't see it.
void register_script_engine(cvc::app &app, std::shared_ptr<ScriptEngine> engine);
// Unregister `app`'s engine for `language`; its tokens stop holding. Runtimes that use it keep it.
void unregister_script_engine(cvc::app &app, const std::string &language);
// The engine `app` has for `language`, or null.
std::shared_ptr<ScriptEngine> find_script_engine(cvc::app &app, const std::string &language);

// ── activations ─────────────────────────────────────────────────────────────────────────────────

// One slice of an activation: what the slice may spend, what came back from what the last slice
// asked for, and how this one ends.
class ScriptSlice {
public:
  // The work the slice may do, in DSL steps: ariadne.limits.<language>_slice_steps (64), or the
  // activation's own.
  std::uint64_t budget() const { return budget_; }

  // What the last slice's call() or await() came back with: its value, or the exception it raised
  // (exception() is the exception value, error() "Class: message"). False on the first slice and
  // after a yield.
  bool has_reply() const { return replied_; }
  const cvc::state_exec::value_t &reply() const { return reply_; }
  bool failed() const { return !error_.empty(); }
  const std::string &error() const { return error_; }
  const cvc::state_exec::value_t &exception() const { return exception_; }

  // The work this slice did, in DSL steps: charged to the process, so the lane's step cap bounds
  // the activation. Adds up over a slice.
  void charge(std::uint64_t steps) { charged_ += steps; }

  // How the slice ends, at most one of these; with none, the activation has more to do and the
  // next slice runs at once (in the same drain, budgets allowing).
  //   finish: the activation is done, with `result`.
  //   yield_frame: give the frame back; the next slice runs in the next frame.
  //   await: park until `future` (an async call's, or a channel future) settles; the next slice
  //     gets its value or its exception.
  //   call: call `function` (any name the lane holds: a native, a host function, a document
  //     function) with `args`, as a program would; the next slice gets its value or its exception.
  //     Narrowed by ActivationOptions::may_call: a refused name comes back as a PermissionError.
  void finish(cvc::state_exec::value_t result = cvc::state_exec::value_t());
  void yield_frame();
  void await(cvc::state_exec::value_t future);
  void call(std::string function, std::vector<cvc::state_exec::value_t> args);

  // How the slice ended, as every slice-at-a-time runner says it (activation.h): finish is done,
  // yield_frame waiting on a frame, await waiting on a future, call waiting on a call, and none of
  // them sliced. Its steps are what the slice charged. A step() that throws is trapped: its runner
  // sees the throw, not this.
  cvc::state_exec::poll_result outcome() const {
    using cvc::state_exec::poll_state;
    using cvc::state_exec::poll_wait;
    switch (next_) {
    case Next::finish:
      return {poll_state::done, poll_wait::none, charged_};
    case Next::yield:
      return {poll_state::waiting, poll_wait::frame, charged_};
    case Next::await:
      return {poll_state::waiting, poll_wait::future, charged_};
    case Next::call:
      return {poll_state::waiting, poll_wait::call, charged_};
    case Next::more:
      break;
    }
    return {poll_state::sliced, poll_wait::none, charged_};
  }

  // A fast path beside call(), for a function that answers at once: the lane's state readers and
  // writers (state-get, state-set, state-cas ...). It calls `function` now, inside this slice,
  // which goes on. The function is the one call() would reach: the same environment, so the same
  // chroot and link: holes, and narrowed by may_call the same way. Its deep-data work (a list's
  // print, a copy) runs to its end here, counted to the process. Returns true when it called it,
  // and then has_reply() and the rest hold its value or the exception it raised, as a call()'s
  // reply would in the next slice; an interruption (a timeout) is thrown. Returns false when the
  // lane holds no native function by that name (a document function, or nothing), or may_call
  // refuses it: call() it, which calls or refuses it. Not for an async native, which can't wait
  // here.
  bool call_now(const std::string &function, std::span<const cvc::state_exec::value_t> args);

  // The context of the evaluator step the slice runs in (cvc::state_exec::exec_context): what an
  // allocation the slice makes is checked against (eval_alloc_check), and what call_now's
  // function gets. Null outside a step.
  cvc::state_exec::exec_context *context() const { return ctx_; }

  // Whether the activation may wait: give a frame back, park on a future, or wait its turn for
  // something another activation holds. False for a pure export called from the read lane
  // (ScriptLane::export_pure), which runs to its end inside the expression that called it: an
  // engine there refuses what would have to wait, rather than spin until the eval's time cap.
  bool may_wait() const { return !pure_; }

private:
  friend struct ActivationRunner;
  friend class SlicedCall;
  enum class Next { more, finish, yield, await, call };
  bool pure_ = false; // run by the read lane (may_wait)
  // What call() and call_now() reach, for the slice's activation: its process's environment (a
  // sliced call's, the calling program's), and its narrowing.
  cvc::state_exec::environment *env_ = nullptr;
  const std::function<bool(const std::string &)> *may_call_ = nullptr;
  cvc::state_exec::exec_context *ctx_ = nullptr;
  std::uint64_t budget_ = 0;
  bool replied_ = false;
  cvc::state_exec::value_t reply_;
  std::string error_;
  cvc::state_exec::value_t exception_;
  std::uint64_t charged_ = 0;
  Next next_ = Next::more;
  cvc::state_exec::value_t out_; // finish's result, or await's future
  std::string function_;
  std::vector<cvc::state_exec::value_t> args_;
};

// An activation (§8.5): one export call, one hook delivery, one guest's init. The core steps it,
// one slice per step() of its process.
class ScriptActivation {
public:
  virtual ~ScriptActivation() = default;
  // Do one slice of the work, within slice.budget(), and say how it ended (ScriptSlice). A throw
  // raises in the process: a se::dsl_error with its class (a built-in one, as PythonError is),
  // anything else as state_exec maps a C++ exception. Nothing catches it there, so the activation
  // fails with it.
  virtual void step(ScriptSlice &slice) = 0;
  // One slice, and how it ended: step(slice), then slice.outcome(). What step() throws goes on up,
  // as from step(): that slice is trapped. The runners here (the lane's loop, a sliced call, a
  // pure export) step activations through this.
  cvc::state_exec::poll_result poll(ScriptSlice &slice) {
    step(slice);
    return slice.outcome();
  }
  // Its process ended before it finished: killed (a cap, stop(), the document going) or failed.
  // No step() follows.
  virtual void cancel() {}
  // Whether its first step can do work now: false while what it needs is still being made off the
  // drain's thread (a client's guest whose module compiles on the app's pool). A caller that can
  // hold it (ServerDocument::run_client_guest) starts it once it is; one started earlier yields
  // its frames meanwhile. Any thread may ask.
  virtual bool ready() const { return true; }
};

// How an activation ended, for ActivationOptions::on_done.
struct ActivationOutcome {
  bool ok = false;                // it finished
  cvc::state_exec::value_t value; // what it finished with
  // When not ok, why: "failed: Class: message (at ...)", or "did not complete: max_steps_exceeded".
  std::string error;
  // The exception a step raised, when one did (else nil: a cap or a kill ended it).
  cvc::state_exec::value_t exception;
};

struct ActivationOptions {
  std::string name; // as (ps) shows it: "<language>/<subject>", say "wasm/scorer:score_route"
  ProgramLane lane = ProgramLane::action; // whose caps; a hook's kind decides it for a hook
  std::string scope;                      // its chroot: "" = the document's prefix
  // Caps of its own, which only ever lower the lane's: 0 leaves the lane's.
  std::uint64_t max_steps = 0;
  double max_time = 0.0;
  std::uint64_t max_memory = 0;
  int priority = 0;
  std::uint64_t slice_steps = 0; // 0: ariadne.limits.<language>_slice_steps
  // The names call() may reach (§8.6's imports:): null reaches all the lane holds.
  std::function<bool(const std::string &function)> may_call;
  // A lock the activation holds, exclusive, from before its first slice to its end: a with-lock
  // key relative to the document's prefix ('/' first: from the app's root), or "" for none. The
  // activations with the same lock run one at a time, and the others wait as a program waits in
  // with-lock (docs/STATE_EXEC_LOCKS.md): under their lane's lock timeout
  // (ariadne.exec.lock_timeout for an action, none for a resident), with priority inheritance,
  // and a wait that would close a cycle raises DeadlockError. A program's sliced call
  // (export_activation) takes it in the program's process, so a call made from inside one of the
  // activation's own calls is granted it again, as a process's locks are reentrant. What the
  // activations run on tells that case apart: a wasm guest raises RecursionError.
  std::string lock;
  // Once it has ended, on the drain's thread.
  std::function<void(const ActivationOutcome &)> on_done;
};

// What a hook makes of one event: the activation to deliver it to, or null to let it pass.
using ScriptHook =
    std::function<std::shared_ptr<ScriptActivation>(const cvc::state_exec::value_t &event)>;

// What an exported function makes of one call: the activation that answers it, given the call's
// arguments (private copies), or null to answer nil.
using ScriptCall = std::function<std::shared_ptr<ScriptActivation>(
    std::span<const cvc::state_exec::value_t> args)>;

// Run `activation` to its end as the calling program's own sliced work: what a native function
// does with it, called as `args` is, from a step of a program on `app`'s scheduler (the first way
// export_activation runs a call). A slice per data step of the process, charged to it, under
// ariadne.limits.<language>_slice_steps and the language's frame budget; its call()s and
// call_now()s reach the process's own environment, narrowed by `may_call` (null: all of it).
// Returns what it finished with, or raises what a step threw; RuntimeError where no program's step
// is running. `name` is for messages.
cvc::state_exec::value_t
run_as_program_work(cvc::app &app, cvc::state_exec::call_args args,
                    std::shared_ptr<ScriptActivation> activation, const std::string &language,
                    const std::string &name,
                    std::function<bool(const std::string &function)> may_call = nullptr);

// ── the lane ────────────────────────────────────────────────────────────────────────────────────

// A runtime's document as one engine reaches it: AppRuntime::use_script_engine makes one for each
// engine it runs, and it lives as long as the runtime.
class ScriptLane {
public:
  ScriptLane(AppRuntime &runtime, std::string language);
  ~ScriptLane();
  ScriptLane(const ScriptLane &) = delete;
  ScriptLane &operator=(const ScriptLane &) = delete;

  cvc::app &app() const;
  AppRuntime &runtime() const { return runtime_; }
  const std::string &language() const { return language_; }
  const std::string &prefix() const; // the document's state prefix

  // Functions (§8.2: one registry): (name a b ...) in any of the document's programs calls `fn`
  // (AppRuntime::register_function / register_async_function).
  void export_function(const std::string &name, cvc::state_exec::native_fn fn);
  void export_async_function(const std::string &name, cvc::state_exec::async_marshal marshal,
                             const std::string &done_channel = std::string());
  // A function whose every call is an activation (§8.5), `make`'s, run three ways:
  //   (name a b ...) from a program whose host parks (an action, a resident: on group 0, or on
  //     the document's isolated group) runs it as the program's own sliced native call (a data job,
  //     data_job.h): a slice per data step of the calling process, charged to it, so its caps are
  //     the activation's. The slice's call()s and await()s are the program's own, made in its
  //     process (its chroot, its functions), and a yield_frame() parks it for a frame. It returns
  //     what the activation finished with, or raises what a step threw, with its own class.
  //     options' caps, lane, scope and priority don't apply: the program's do. Its lock does: the
  //     program takes it around the activation, waiting for it as with-lock waits. A call it can't
  //     run there (none of the program's steps is running) raises RuntimeError.
  //   (name-async ...) returns a future: the activation runs as an action of the document, in a
  //     process of its own (start), under options; a cap or a kill raises RuntimeError at the
  //     await. When the calling process goes first, the activation stops at its next slice.
  //   Where the caller can't park (init:, which runs on a scheduler of its own), the call runs the
  //     activation to its end there (run), and raises RuntimeError where that would re-enter the
  //     app's scheduler.
  void export_activation(const std::string &name, ScriptCall make, ActivationOptions options = {});
  // A pure function (§8.6, the read lane): (name a b ...) in a reactive expression (visible_when, a
  // computed bind:) runs `make`'s activation to its end inside that expression's eval, under the
  // read lane's caps (Runtime::register_read_function), with no process and no lock.
  //   - Its call_now()s and call()s reach only the read lane's environment: the state readers
  //     (which note what the expression read, so its result is kept until one of those paths is
  //     written), the allowlisted pure functions and the other pure exports. A writer, a message,
  //     a host function or a document function there is a PermissionError.
  //   - It can't wait (ScriptSlice::may_wait() is false): a yield_frame() goes straight on, and an
  //     await() is a RuntimeError.
  //   - It must be pure, a function of its arguments and what it reads: the result is kept as an
  //     expression's is.
  // Only options.name and options.slice_steps apply. The name is still `make`'s to export to
  // programs too, with export_activation.
  void export_pure(const std::string &name, ScriptCall make, ActivationOptions options = {});

  // Start an activation now: the next pump runs its first slice (the drain's, when called before
  // the drain pumps: from an on: handler, or a hook). Returns its pid; throws when it can't start.
  int start(std::shared_ptr<ScriptActivation> activation, ActivationOptions options);
  // Run an activation to its end now: start it, then pump the document's scheduler (its isolated
  // group's, else the app's; Runtime::pump) until it ends, a frame per pump. For work that can't
  // wait for the frame loop: a guest's ari_init at load, a call from init:. Under options.lane's
  // caps (ProgramLane::init's for a load's work), and at most `max_seconds` of wall time, past
  // which it is stopped. Returns how it ended (options.on_done hears it too). Throws RuntimeError
  // from inside a step of either scheduler, or a frame's pump, which it would have to re-enter.
  ActivationOutcome run(std::shared_ptr<ScriptActivation> activation, ActivationOptions options,
                        double max_seconds = 30.0);
  // Stop one: its process is killed, and its on_done hears "did not complete: killed".
  void stop(int pid);
  // Whether its process is still running.
  bool running(int pid) const;

  // Hooks (§8.7), until the engine's next unload. Every delivery runs the activation its hook
  // makes, with `options` (the hook's kind sets options.lane):
  //   on_event: `event` fired (a button's or a menu item's on:), as an action, every time, with
  //     {"event": event}. It is the runtime's handler of that event (AppRuntime::on).
  //   on_frame: at the end of every drain, as a resident, with {"frame": exec_frame()}: one in
  //     flight, so a slow one coalesces the frames it spans.
  //   on_watch: `path` (under the document's prefix, as a program's state-watch is) changed, as a
  //     resident, with {"path": path, "value": its text}: read at the end of each drain, one in
  //     flight, and the next delivers the value as it is then.
  //   on_key, on_pointer, on_signal: the document's key or pointer events (Runtime::post_input) or
  //     its signals (post_signal), as a resident, with the dict an on_key:, on_pointer: or
  //     on_signal: program reads as `event`. Every one, in the order they came, none coalesced:
  //     one resident takes them, an activation at a time, and those that come meanwhile wait for
  //     it, so a burst is taken in the drain it came in. A signal hook takes the signal over, as
  //     on_signal: does: post_signal returns true, and the host skips its default action.
  //   on_message: a message on `channel`, as a resident, with {"channel": channel, "value": the
  //     message}, each in turn as a key is. A process of the lane waits on the channel as a
  //     program's (msg-recv channel) would, under the document's prefix and channel policy, so it
  //     takes the messages such a program would take. It holds no lock while it waits. One that
  //     stops is started again as a DSL resident is: at once, then after 1, 2, 4 ... 64 drains
  //     while it keeps stopping soon after starting, and never again after 8 such stops in a row.
  // A key, pointer, signal or message hook's options.on_done hears how each event's activation
  // ended; without one, an activation that failed is the runtime's warning, once per message, and
  // the next event goes on either way.
  void on_event(const std::string &event, ScriptHook hook, ActivationOptions options = {});
  void on_frame(ScriptHook hook, ActivationOptions options = {});
  void on_watch(const std::string &path, ScriptHook hook, ActivationOptions options = {});
  void on_key(ScriptHook hook, ActivationOptions options = {});
  void on_pointer(ScriptHook hook, ActivationOptions options = {});
  void on_signal(ScriptHook hook, ActivationOptions options = {});
  void on_message(const std::string &channel, ScriptHook hook, ActivationOptions options = {});

  // ── for AppRuntime ──
  // Drop the hooks (the engine unloads).
  void drop_hooks();
  // The end of a drain: the frame and watch hooks' deliveries.
  void frame();
  // Whether a hook of its runs with every frame (an on_frame one).
  bool runs_each_frame() const;
  // The kinds of event its hooks take (Runtime::tap_key | tap_pointer | tap_signal), and one of
  // them coming: "key", "pointer" or "signal" (Runtime::set_event_tap).
  unsigned event_kinds() const;
  void post_event(const std::string &kind, const cvc::state_exec::value_t &event);

private:
  struct Hook;
  void fire(const std::string &event);
  // Start the activation `hook` makes of `event`; a failure to is the runtime's warning.
  void deliver(Hook &hook, const cvc::state_exec::value_t &event);
  // A key, pointer, signal or message hook's: add it, and start its queue's delivery when none
  // runs.
  void add_queued(std::shared_ptr<Hook> hook);
  void take_queue(Hook &hook);
  // A message hook's process that waits on its channel: (re)started as a resident is.
  void receive(Hook &hook);
  AppRuntime &runtime_;
  std::string language_;
  std::vector<std::shared_ptr<Hook>> hooks_;
  std::uint64_t frames_ = 0;         // frame() calls: a message hook's restart clock
  std::vector<std::string> handled_; // the events it has an AppRuntime::on handler for
  // Shared with those handlers (installed once per event, never removed): they deliver through it
  // while the lane lives, and do nothing after.
  std::shared_ptr<ScriptLane *> self_;
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_SCRIPT_ENGINE_H

# pycvc ↔ C++ API parity for state_exec

Goal: pycvc's state_exec API is the C++ API, under the same names, so Python code reads like the
C++ it drives. pycvc already wraps libcvc this way: `pycvc.i` wraps the real types and adds no
facade layer. This doc records the audit of `inc/cvc/state/state_exec/*.h` against pycvc, the
approach agreed for closing the gap, and the plan.

## Approach

1. **Real types and functions, C++ names.** SWIG wraps the actual declarations:
   `cvc::state_exec::parse` is `pycvc.parse`, `symbol` is `pycvc.symbol`, and so on. Members
   that can't cross are listed below as exceptions, with the reason.
2. **Tree arguments are `State`s.** Where C++ takes a `cvc::state&`, Python passes a
   `pycvc.State` (`pycvc.State.instance(app)` is the root, `root.child("a.b")` a node). The
   older `state_set(app, …)` functions stay as a convenience layer.
3. **Values convert to native Python types**, with two small types for what Python lacks
   (`bindings/pycvc/pycvc_value.h`):

   | `value_t` | Python |
   |---|---|
   | nil, bool, int64, double | `None`, `bool`, `int`, `float` |
   | string | `str`. The text must be valid UTF-8, or `UnicodeDecodeError` is raised |
   | `bytes_value` | `bytes`; `bytes` or `bytearray` coming in |
   | list | `list`; a `list` or `tuple` coming in |
   | dict | `dict`; keys must be `str` coming in |
   | symbol | `pycvc.symbol`: the real struct, with `.name`, equality and hashing |
   | closure, native_fn, data_object, generator | `pycvc.value`: the real `value_t` as an opaque handle that converts back to the same value |

   Conversion is strict:
   - an int outside 64 bits raises `OverflowError`;
   - a non-`str` dict key or any other Python type raises `TypeError`;
   - a Python value that contains itself raises `ValueError`, since only the evaluator's own
     containers are tracked for cycle collection.

   It takes any depth: it walks with an explicit stack, not recursion (PR 4), as the parser and
   the evaluator do. A list or dict shared within a value converts to one object, both ways, so
   sharing survives the trip, and a DSL list that holds itself comes out as a Python list that
   holds itself. (PR 1's converter recursed and stopped at 1000 levels.)

   Before this, symbols became plain strings, closures became the text `"<closure>"`, and any
   object became its `str()`. The old converter could also pass a null object into a list when a
   string wasn't valid UTF-8, and it left an `OverflowError` pending on a big int.
4. **Errors keep their type.** `parse_error` is `pycvc.parse_error`, a `RuntimeError` subclass
   with `.line` and `.col`.
   - A DSL exception (`dsl_exception`, or a builtin's `dsl_error`) raises `pycvc.dsl_error`, a
     `RuntimeError` subclass whose type derives from `pycvc.dsl_class(name)` for each class in
     its chain (docs/STATE_EXEC_EXCEPTIONS.md 2.6).
   - A registered Python function's exception is a `PythonError` in the DSL. Uncaught, it comes
     back as the Python exception itself, with the `dsl_error` as its `__cause__`.
   - Other C++ exceptions stay `RuntimeError`.
5. **`Exec` stays** as the Python-integration layer on top of `async_scheduler`. It handles the
   GIL around Python callbacks, an asyncio loop for coroutines, and compute-pool offload. It uses
   the same value conversion as everything else. `Exec.run` raises `pycvc.parse_error` for a
   syntax error whether the script was parsed at submit or read inside the process.
   `Exec.scheduler()` returns its `async_scheduler`, which keeps the `Exec` alive. Its registered
   functions and the intrinsics live in a natives scope that the programs' environment extends;
   a spawned child extends the natives too, so it calls the registered functions (td 4.15).
   `Exec(app, policy=None, idle_timeout=60.0)` takes keywords (`%feature("kwargs")`; one
   constructor declaration, since SWIG takes keywords only where nothing is overloaded): `policy`
   is `None` (the tree's `state_exec.policy`, else `round_robin`), a `pycvc.scheduling_policy`
   member or its name, and `idle_timeout` replaces `run()`'s fixed 60 s; anything else raises
   `ValueError` (docs/STATE_EXEC_LOCKS.md 7.4). `Exec.set_priority(pid, p)` and
   `Exec.get_priority(pid)` (a dict `{base, effective, floor, policy}` or `None`) are the host's
   unchecked calls; they and `Exec.lock_query` (item 13) are the part of `Exec` any thread may
   call (item 12).
6. **Enums are `enum.IntEnum` classes** with the C++ names and values:
   `pycvc.process_status.killed` is `process_status::killed`. An enum argument must be a member
   of its enum, so a plain int stays a value: `to_string(process_status)` and `to_string(value_t)`
   keep their shared C++ name.
7. **Empty results.** Where C++ returns an empty `std::optional` or a null pointer, Python gets
   `None`, except for a value: `None` is nil, so `get_result`, `pop_pending_message` and
   `environment::lookup` raise `KeyError(pid / path / name)` instead.
8. **Callables cross as Python callables.** Where C++ takes a `native_fn` or a
   `std::function` (`builtins::register_fn`, the `on_complete` of `execute_options`, `process`
   and the evaluators), Python passes a callable. It runs on the thread stepping the scheduler
   or evaluator and takes the GIL for its call. A Python exception becomes the C++ error a
   throwing callback would be. An `on_complete` member reads back as the callable that was set.
9. **The GIL is released while programs run:** `scheduler.run`/`step`,
   `async_scheduler.sync_run`/`sync_step`, `stackless_evaluator.step`/`run`/`evaluate`/
   `evaluate_script` and `evaluator.evaluate`/`evaluate_script`. Other Python threads keep going,
   and can call an evaluator's thread-safe `interrupt`, `pause` and `resume`. The schedulers'
   thread safety is the C++ one: while a scheduler runs, another thread may call only
   `async_scheduler.post_message`.
10. **References keep their owner alive.** A member or call that hands out a reference into its
    object (`evaluator_state.stats`, `evaluator.stats()`, `process.state`, `Exec.scheduler()`)
    returns a Python object that holds the owner. Every other reference return, such as a
    struct's list or map member, comes back as a copy.
11. **Intrinsics keep their context alive.** C++'s `register_intrinsics(env, ctx)` requires the
    caller to keep `ctx` valid for as long as `env` is used. In Python, every function it adds
    holds the context, and the context holds the scheduler and channel policy assigned to it.
    The context's `root` is a tree node, which lives as long as its app, so keep the app alive
    as in C++. The `with-lock` form it binds (docs/STATE_EXEC_LOCKS.md) is not a function but a
    lock form object; pycvc's copy keeps the context alive too. The context's
    `lock_wait_allowed` (False: a busy request never waits) and `lock_default_timeout` (a
    float, or None: wait as long as it takes) set its lock rules.
12. **`Exec`'s priority calls from any thread** (docs/STATE_EXEC_LOCKS.md 7.4). The `Exec` keeps a
    control mutex that stands in for the pump token: its scheduler is touched only by the thread of
    the active `run()` or, with none active, by a holder of the mutex. With no `run()` active, or
    from inside it (a registered function, coroutine or callback), `set_priority`/`get_priority`
    act at once; from another thread while `run()` pumps they are posted to the scheduler
    (`post_control`, a query) and answered by `run()` between steps, the caller waiting with the
    GIL released. From a thread running another `Exec`'s `run()` they raise
    `RuntimeError("Exec.run is active on another thread")`. The GIL always comes before the mutex:
    `run()` takes the mutex holding the GIL (at entry, for its quiesce and both of its reaps); every
    other caller releases the GIL first and takes it back only once the mutex is unlocked, and the
    answer is plain C++ data until then. On every exit path, after its last step and any kill and
    before it waits for its kernels, `run()` stops taking calls and answers every one still
    waiting. A second `run()` of the same `Exec`, from any thread, still raises at once until the
    first returns.
13. **Locks: one namespace per app** (docs/STATE_EXEC_LOCKS.md 8.3, 8.4, 9.2). Every `Exec`
    attaches its scheduler to `app::lock_manager()`, so the `with-lock` keys of all an app's
    `Exec`s and of its exec scheduler are one namespace. It attaches with
    `threaded_host_attach()` (`lock_attach{threads_compiled_in}`), since its `run()` may be on any
    Python thread. pycvc calls
    `detail::note_threaded_host(app)` for each app it makes (`make_app`) or runs an `Exec` on, so
    `state_exec.locks.threading`'s `auto` makes that app's manager `shared` where the build has
    threads; with the setting at `single` the constructor
    raises `RuntimeError` naming it. `scheduler.set_lock_manager(app)` and
    `async_scheduler.set_lock_manager(app)` give a Python scheduler the same manager, attached the
    same way, as its first lock home only (`RuntimeError` when it already has one). `Exec.lock_query(prefix="")` is `(lock-query prefix)` from the host:
    `lock_manager::query` with the `Exec`'s home as the viewer and owner `""`, so every `Exec`'s
    holds are counted and only this one's pids shown. Any thread may call it: it releases the GIL
    and takes only the manager's mutex, never the control mutex, so it never waits for `run()`; the
    answer becomes Python objects once the GIL is back. `idle_timeout` counts a lock wait as pending
    only while a process it ultimately waits for (`blocking_sinks`, protocol 4.13) is on another
    home whose last progress, loaded under the manager's mutex, lies within the window, and the
    window then runs from that progress. A process on the `Exec`'s own home counts only through
    `run()`'s own test (`in_flight`, pending coroutines, `has_runnable`), and `run()` stores its
    home's progress whenever that test finds work pending. The kill names the key:
    `parked with no pending work (pid N, waiting for lock k)`.

## Inventory

The audit (2026-10-17) found 97 public items in the 20 headers. Counted individually, with the 38
`builtin_*` functions and the 7 `MIME_*` constants, it is 140. Items added to master since then
are listed too. Status after PR 4:

| Header | Item | Python | Status |
|---|---|---|---|
| parser.h | `parse_options` | `pycvc.parse_options` | wrapped (#653) |
| | `parse_options_from_state(state&, id, base)` | `pycvc.parse_options_from_state(State, …)` | wrapped (#653) |
| | `parse`, `parse_all` | `pycvc.parse`, `pycvc.parse_all` | wrapped (PR 1) |
| | `parse_error` (line, col) | `pycvc.parse_error` | wrapped (PR 1) |
| | `script_reader` | `pycvc.script_reader` | wrapped (PR 1). `forms()`, `source()` and `options()` return copies |
| | `parser` (`read`, `parse_expr`) | none | exception: it holds a `string_view` of its input, which Python can't keep alive. `script_reader` owns its source and gives the same slice-by-slice reading |
| data_job.h (#658) | `data_options`, `data_options_from_state(state&, id, base)` | `pycvc.data_options`, `pycvc.data_options_from_state(State, …)` | wrapped (#658) |
| | `data_job` (`step`, `result`, `nodes`), `make_equal_job`, `make_print_job`, `make_concat_job`, `make_copy_job`, `make_substitute_job`, `run_to_completion`, `run_data_job`, `call_function` (with or without #683's `then`), `make_generator_job` (#683; the generator is a `pycvc.value`), `is_compound`, `count_data_nodes`, `kDataNodeBytes`, `kMaxNativeNesting`, `kNativeStackReserve` (#682) (#658, #665); `make_json_parse_job`, `make_json_encode_job`, `kJsonMaxDepth`, `kJsonMaxIndent` (json-parse / json-encode); `make_parse_job` (parse, SDK-9) | the same names under `pycvc.` | wrapped (PR 4). A factory hands Python an owned job, which `run_data_job` takes over. `who` (C++ keeps the pointer for its errors) is kept for good. `run_data_job`'s `then` is a Python callable. From a Python function a program calls, given the call's `pycvc.call_context` (registered `with_context`), `run_data_job` and `call_function` work as for a C++ native: return what they return at once. `run_to_completion`, `run_data_job`, `call_function` and `count_data_nodes` take the context last (None: none, as outside a step) |
| | the call protocol (`data_job::call_request`, `take_call`, `pending_call`, `call_returned`, `own_inputs`), `detail::deferred_data_job`, `detail::data_step_scope`, `detail::native_nesting` (#682) | none | exception: for C++ job implementations and the evaluator's own bookkeeping; Python can't subclass a data job |
| types.h | `symbol` | `pycvc.symbol` | wrapped (PR 1) |
| | `value_t` | native types, or `pycvc.value` | wrapped (PR 1), see the table above |
| | `to_string`, `values_equal` | `pycvc.to_string`, `pycvc.values_equal` | wrapped (PR 1) |
| | `make_list`, `make_dict`, `make_bytes`, `nil_value()`, `true_value()`, `false_value()` | `list`, `dict`, `bytes`, `None`, `True`, `False` | exception: the native Python values are the equivalents |
| | `environment` (`bindings`, `outer`, `frozen`, `lookup`, `set`, `set_existing`, `extend`) | `pycvc.environment` | wrapped (PR 2), shared like `environment_ptr`. `bindings` reads and writes as a dict (a copy); `lookup` raises `KeyError` where C++ returns nullptr; `set` on a frozen scope (#660) raises `RuntimeError` |
| | `closure`, `data_object`, `generator` | `pycvc.value` (opaque) | wrapped as opaque handles; no member access |
| | `time_budget`, `eval_deadline_guard`, `eval_deadline_expired`, `eval_deadline_check`, `thread_cpu_seconds` | none | exception: thread-local evaluator internals |
| | `evaluation_interrupted`, `evaluation_timeout` (in types.h since 2026-10) | listed with evaluator.h below | |
| | `kDefaultMaxAllocBytes`, `eval_alloc_limit`, `eval_alloc_check`, `alloc_bytes` (#660) | the same names under `pycvc.` | wrapped (PR 3). A Python function a program calls, registered `with_context`, gets the call's `pycvc.call_context`, where the step's limit is armed, and passes it to `eval_alloc_limit` / `eval_alloc_check` / `eval_alloc_note` to check the limit as a builtin does (no context: `kDefaultMaxAllocBytes`). The handle holds the context only while the call runs (`active()`) |
| | `eval_alloc_guard` (#660) | none | exception: RAII that must nest last-in first-out, which a Python object's lifetime doesn't promise |
| | `detail::release_nested`, `detail::drop_owner` (#657) | none | exception: internals of `value_t`'s destructor |
| state_value_codec.h | `encode_value`, `decode_value` | `pycvc.encode_value(State, v)`, `pycvc.decode_value(State)` | wrapped (PR 1) |
| | `encode_environment`/`decode_environment`, `encode_evaluator_state`/`decode_evaluator_state` | `pycvc.encode_environment(State, env)`, ... | wrapped (PR 3) |
| scheduler_base.h | `execute_options`, `process_info`, `scheduler_stats` | `pycvc.execute_options`, `pycvc.process_info`, `pycvc.scheduler_stats` | wrapped (PR 2). `on_complete` is a Python callable, `signal_handlers` a dict, the `uint64_t` fields Python ints. `process_info` includes #658's steps and times by kind (`read_steps`, `eval_steps`, `data_steps`, `data_nodes`, `read_time`, `eval_time`, `data_time`) |
| | `fill_budget_usage` (#658) | none | exception: how the schedulers fill `process_info`, from the evaluator's stats |
| | `scheduling_policy` | `pycvc.scheduling_policy` | wrapped (PR 2), an `IntEnum` |
| scheduler_base.h (locks L2) | `execute_options::priority_floor`, `parent_pid`; `process_info::effective_priority`, `priority_floor`; `scheduler_stats::priority_clamped` | the same names | wrapped. `priority_floor` is an int or None |
| | `priority_info`; the schedulers' `get_priority`, `set_priority_checked`; `priority_change` | `get_priority` returns a dict `{base, effective, floor, policy}` or None (as `Exec.get_priority` does); `pycvc.priority_change`, an `IntEnum` | wrapped |
| | `get_priority_as`, `set_priority_floor`, `note_priority_clamped`, `policy_from_state`, `control_cmd`, the schedulers' `post_control` | none | not wrapped: the DSL's own check (`set-priority`/`get-priority` reach it), the spawn clamp's counter, and the settings reader `Exec(policy=None)` uses; `post_control` carries a C++ functor, and `Exec`'s priority calls are what Python posts with it (approach item 12) |
| | `scheduler_base` | `pycvc.scheduler_base` | wrapped (PR 3) as the common base of the two classes (what `intrinsics_context.sched` holds). Its members are on the concrete classes |
| scheduler.h | `scheduler` (about 45 members) | `pycvc.scheduler` | wrapped (PR 2). `run`/`step` release the GIL. `execute(str)` is the script overload, so a string can't be passed as a `value_t` expression (write it as the script `"\"text\""`). `id()`, `parser_settings()` and `data_settings()` (#658) return copies. `current_process()` (shares the process), `queue_watch_event()` and `max_alloc_bytes()` (#660) are wrapped in PR 3. Not wrapped: `mem_tracker()` (see memory_tracker.h) |
| | `max_alloc_bytes_from_state(state&, id, base)` (#660) | `pycvc.max_alloc_bytes_from_state(State, …)` | wrapped (PR 3) |
| scheduler.h, async_scheduler.h (locks L3) | `set_lock_manager(mgr, lock_attach)`; `lock_attach` and `threads_compiled_in` (lock_manager.h) | `scheduler.set_lock_manager(app)`, `async_scheduler.set_lock_manager(app)` | wrapped as the app's manager (approach item 13): the scheduler gets `app::lock_manager()`, attached with `threaded_host_attach()`. `RuntimeError` when the manager is `single` (naming `state_exec.locks.threading`) or when the scheduler already has a lock home (an `Exec`'s does; so does one whose `with-lock` made a private home): only a first home is attached, so one in use is never replaced. The C++ `has_lock_home()` it checks is not wrapped. `lock_manager` itself is not wrapped: Python reaches the app's through these and `Exec`, and reads it with `Exec.lock_query` |
| scheduler.h, async_scheduler.h (exceptions P2) | `get_exit_error` (the sync scheduler's is new), `get_exit_exception`, `raise_exit_exception`; `process_info::exit_error`, `process_info::exit_exception`, `scheduler_stats::failed` | the same names | wrapped. `get_exit_exception` returns the exception or None; `raise_exit_exception` raises `pycvc.dsl_error`, or a Python function's own exception |
| async_scheduler.h | `async_scheduler` (about 55 members) | `pycvc.async_scheduler` | wrapped (PR 2), with the same notes as `scheduler`; `sync_run`/`sync_step` release the GIL, and `parser_defaults()` returns a copy. #658's `set_data_defaults`/`data_defaults`/`data_settings`/`host_data_defaults` sit beside the parser ones. Coroutine `step()`/`run()` are an exception: Python gets `sync_step()`/`sync_run()` |
| process.h | `process_status`, `to_string(process_status)`, `parse_process_status` | `pycvc.process_status` (an `IntEnum`), `pycvc.to_string`, `pycvc.parse_process_status` | wrapped (PR 2); `failed` (exceptions P2) is a member |
| | `is_finished(process_status)` (exceptions P2) | `pycvc.is_finished` | wrapped (exceptions P4) |
| | `process::exit_original` (exceptions P2) | none | exception: an `std::exception_ptr`, which only C++ can rethrow; `raise_exit_exception` raises with it |
| | `process::exit_exception` (exceptions P2) | `process.exit_exception` | wrapped: the exception, or None |
| | `process`, `process::watch_event`, `process::watch_handler_entry`, `make_process` | `pycvc.process` (shared, as `process_ptr`), `pycvc.watch_event`, `pycvc.watch_handler_entry` (also `process.watch_event`, ...), `pycvc.make_process()` | wrapped (PR 3). `state` is a reference into the process; `inbox` reads as a list. The `steady_clock` time points (`create_time`, `last_run_start`, `wake_time`) are an exception: `elapsed_time()` and `accumulated_time` carry the same information |
| builtins.h | `builtins::make_default_environment`, `builtins::register_fn` | `pycvc.builtins.make_default_environment()`, `pycvc.builtins.register_fn(env, name, fn)` | wrapped (PR 2). `fn` is a Python callable, or a `pycvc.value` holding a native fn |
| | 43 `builtin_*` functions (38 at the audit; `json-parse`, `json-encode` and `parse` among those since) | none | exception: DSL builtins, called from DSL source. pycvc runs them in programs like any builtin (`test_pycvc_state_exec_data.py::test_json_in_a_program`) |
| | `percent_encode`, `percent_decode` | `pycvc.percent_encode`, `pycvc.percent_decode` | wrapped (PR 2) |
| stackless_evaluator.h, evaluator.h | `stackless_evaluator`, `evaluator`, `evaluator_state`, `eval_frame`, `eval_phase`, `evaluation_stats`, `step_kind` (#658), `evaluation_interrupted`, `evaluation_timeout` | the same names under `pycvc.` | wrapped (PR 3). `eval_phase` and `step_kind` are `IntEnum`s, and `evaluation_stats` has #658's counts by kind (`steps`, `step_time`, `data_nodes`, ...); the two exceptions are `RuntimeError` subclasses. `on_complete` is a Python callable. `evaluator.user_macros()` returns a copy, a dict of name -> (params, body). `restrict_special_forms` takes any iterable of str, or None. `eval_phase.and_next` and `or_next` (the `and`/`or` special forms) are the last members, so the others keep their numbers |
| | `evaluator_state.data_work`, `evaluator_state.backlog`, `pending_data_work` (#658), `waits_on_data_work` | none | exception: deep-data work in flight between steps, internal to the evaluator; `data_step_nodes` is wrapped |
| | `return_exception` | none | exception: the internal unwinding of `(return ...)`, never seen outside an evaluation |
| async_evaluator.h, async_stackless_evaluator.h | the async evaluators | none | exception: coroutine API |
| exceptions.h (exceptions P1, P2) | `dsl_error`, `dsl_exception` | `pycvc.dsl_error`, `pycvc.dsl_class(name)` | wrapped as Python exception types (approach item 4). `dsl_error`'s `origin` and fields carry pycvc's `PythonError` |
| | `exception_class`, `exception_class_names`, `register_exception_classes`, `make_exception`, `class_of_instance`, `class_of_constructor`, `is_instance`, `is_exception`, `class_name`, `class_chain`, `exception_message`, `exception_summary`, `kTracebackFrames`, `traceback_line` | the same names under `pycvc.` | wrapped (exceptions P4). Class dicts and exceptions cross as Python dicts, which are copies; a copied class still matches by its chain of names. Where C++ takes a class, Python passes a class dict, a class constructor or a built-in class's name. `exception_class` and the `class_of_*` functions return None for no class |
| | `field`, `set_field`, `same_exception`, `in_cause_chain` | none | exception: they read, change or compare a dict in place, and a Python dict is a copy: index the dict, or compare its fields |
| | `exception_from`, `is_uncatchable` | none | exception: they take a C++ exception; a Python caller gets the DSL exception as `pycvc.dsl_error` |
| | `try_form`, `parse_try`, `class_named`, `catch_matches`, `catch_handler` | none | exception: the evaluators' own handling of the try form |
| | `stackless_evaluator::raise` (exceptions P1) | `stackless_evaluator.raise_` | wrapped (exceptions P4); `raise` is a Python keyword. A non-exception raises `RuntimeError` (C++ throws `std::invalid_argument`) |
| | `evaluator_state::uncaught` (exceptions P1) | `evaluator_state.uncaught` | wrapped (exceptions P4), read-only: the exception or None |
| | `evaluator_state::converted`, `converted_original` (exceptions P1) | none | exception: the evaluator's record of the C++ exception it last converted, rethrown as a `dsl_exception`'s `original()` |
| async_host.h, async_call.h (exceptions P3) | `async_host`, `register_async_fn`, `async_options`, `executor` | `pycvc.async_host` (`()`, `(scheduler)`, `(async_scheduler, app)`; `shutdown`, `wait_idle`, `in_flight`), `Exec.async_host()`, `pycvc.builtins.register_async_fn(env, host, name, fn, executor, timeout, future_variant, with_call)` | wrapped. A Python kernel is the callable `fn`, called with copies of the arguments; `executor` is a string ("background", "inline" or "lane:<name>"); `shutdown`/`wait_idle` and the destructor release the GIL |
| | `async_call` (`function_name`, `cancelled`, `post`, `add_wait`, `begin_wait`, `end_wait`, `finished`) (exceptions P4b) | `pycvc.async_call`, passed to a kernel registered with `with_call` (also `Exec.register_async_fn(name, fn, with_call)`) before its arguments | wrapped (shared: the handle keeps the call's record alive). Call it only from the kernel, on its thread: `cancelled()` records that thread's CPU time |
| | `async_host::add_lane` (exceptions P4b), and `cvc::async_lane` (`cvc/core/async_lane.h`: the constructor, `stop`, `name`, `threaded`, `stopped`, `pending`, `in_flight`, `completed`, `failed`, `last_error`, `last_job_ms`) | `async_host.add_lane(name, lane)`, `pycvc.async_lane(name)` | wrapped. The host keeps a lane given to it alive; `stop()` and the destructor release the GIL, which a Python kernel on the lane needs to finish. The lane's job API (`submit`, the `*_lane_task` helpers, `lane_mode`) is an exception: lane jobs are C++ callables, and Python reaches a lane through an async function's `executor` |
| | `is_async_future` (exceptions P4b) | `pycvc.is_async_future(v)` | wrapped |
| | `async_kernel`/`async_marshal` as C++ callables, `async_host::call`, `begin_external`/`finish`, `make_async_future`, `async_call_of_future` | none | exception: a Python kernel is a callable (`register_async_fn`'s `fn`), not a marshal step returning a kernel. An external call's outcome is supplied by C++ host code (pycvc's own is `register_async_coro`), so `begin_external`/`finish` have no Python caller; a future is made by `(name-async ...)`, and `async_call_of_future` returns the evaluator's internal `detail::awaitable` |
| | `process_info`/`process` `async_calls`, `async_time`, `async_cpu_time`, `async_steps`, `process_info.heap_alloc_bytes`; `execute_options.async_steps_per_cpu_ms`; `step_kind.async`, `eval_phase.await_call`, `evaluation_stats.add_steps`; `async_steps_per_cpu_ms_from_state`, `publish_async_steps_per_cpu_ms`, `kDefaultAsyncStepsPerCpuMs`; the schedulers' `receive_message_until`, `async_steps_per_cpu_ms`, `snapshot`, `restore`, and the async scheduler's `set_id`/`id`/`async_calls_in_flight`; `encode_process`, `decode_process`, `rebind_natives` | the same names | wrapped. `execute_options.async_steps_per_cpu_ms` is a float or None |
| | `can_await`, `request_await`, `detail::await_request`, `detail::awaitable`, `park_forbidden_scope`, `parking_forbidden`, `deliver_await`, `expire_await`, `async_scheduler::track_async_call`/`post_async_completion` | none | exception: the evaluator's and schedulers' parking machinery, valid only inside a running native function or the scheduler's own drain |
| resource_policy.h | `resource_policy`, `process_limits`, `validate_limits` | `pycvc.resource_policy` (its `mode` is `pycvc.resource_policy.mode`, an `IntEnum`), `pycvc.process_limits`, `pycvc.validate_limits` | wrapped (PR 3); `priority_floor` (locks L2) is an int or None |
| cvc/core/thread_class.h (locks L2) | `thread_class`, `set_current_thread_class` | `pycvc.thread_class` (an `IntEnum`), `pycvc.set_thread_class(cls)` | wrapped: the calling thread's class, as far as the OS allows; returns whether it took |
| | `set_process_class`, `detail::apply_process_class_here` | none | not wrapped: the process class is the host's (`state_exec.process_class`, read when the app's exec scheduler is built) |
| intrinsics.h | `register_intrinsics`, `intrinsics_context`, `apply_chroot`, `channel_policy`, `resolve_channel_key`, `make_future`, `future_channel_of` | the same names under `pycvc.` | wrapped (PR 3). See approach item 11 for the context's lifetime. `channel_policy.global` is `global_` (a Python keyword). The context's `tracker`, `document` and `watches` aren't wrapped: `memory_tracker` is internal, `document_scope`'s slots are C++ templates, and `watches` is the intrinsics' own registry |
| state_inspect.h | `state_info`, `typed_value_text`, `state_set_typed` (SDK-8, the state inspector's `state-info` and `state-set-typed`) | the same names under `pycvc.` | wrapped. They take a `pycvc.State` (`pycvc.State.instance(app)` for the root); `state_info` is a dict, or None for no node; `std::invalid_argument` is `ValueError` and `read_only_error` `PermissionError` |
| | `document_scope`, `park_on_channel` | none | exception: Ariadne/runtime internals. `document_scope` is typed C++ template slots; `park_on_channel` takes raw process pointers and is valid only inside a running native function |
| stdlib.h | `stdlib_registry` (`standard`, `shared_scope`, `register_function`, `list_functions`, `list_modules`, `import_module`, `lookup_qualified`) | `pycvc.stdlib_registry` | wrapped (PR 4). `standard()` returns a copy, so Python can't add to the shared registry; `register_function` takes a Python callable or a `pycvc.value` native; `lookup_qualified` raises `KeyError` where C++ returns nullptr |
| heap.h (#667) | `heap_options`, `heap_options_from_state`, `measure_heap_share`, `make_heap_share_job`, `heap_remeasure_bytes`, `cycle_stats`, `collect_cycles`, `cycle_collection_due`, `note_process_exit`, `tracked_objects` | `pycvc.` for the first six; the rest as `stackless_evaluator` methods | wrapped (PR 4). Nothing is kept per thread: a bare evaluator tracks into a registry of its own, which `ev.collect_cycles()`, `ev.cycle_collection_due()`, `ev.note_process_exit()` and `ev.tracked_objects()` act on. An `Exec`'s programs track into the `Exec`'s own registry whichever thread runs them (`docs/STATE_EXEC_THREADED.md` 4.7): `Exec.collect_cycles()` and `Exec.tracked_objects()` act on it. `measure_heap_share`, `stackless_evaluator.collect_cycles` and `Exec.collect_cycles` release the GIL |
| | `heap_after_step`, `track_captured_env`, `track_mutated` | none | exception: the schedulers' per-step accounting, and tracking that only means something for the evaluator's own containers (a value from Python is a fresh copy) |
| | #667's fields: `process.heap_*`, `heap_measure_due`, `release_state`; `process_info.heap_memory`/`heap_measurements`; `evaluator_state.heap_measured`; `stackless_evaluator::global_env()`; `eval_alloc_note` | the same names | wrapped (PR 4). `heap_measured` is read-only (the result of a measurement in flight) |
| | `eval_alloc_guard::allocated()` (#667) | none | exception: the guard isn't wrapped (see types.h) |
| exec_coordinator.h | `exec_coordinator` and its result types | none | deferred: it needs the cluster shard, membership and message-bus objects, which pycvc doesn't wrap |
| memory_tracker.h | `memory_tracker` | none | exception: per-node byte accounting, internal to the schedulers |
| generator.h, task.h | `generator`, `generator_next`, `task<>` | none | exception: coroutine and evaluator internals; a generator crosses as a `pycvc.value` |
| utf8.h | `decode`, `count`, `byte_offset`, `encode`, `is_valid` | none | exception: Python's `str` already counts and indexes code points |

## Plan

Each PR is stacked on the previous one and includes pytest checks against the C++ behaviour.

1. **PR 1 (#661):** values, parsing and the value codec.
   - `pycvc_value.h`: the strict shared converter, used by `Exec` too.
   - `pycvc.symbol` and `pycvc.value`.
   - `parse`, `parse_all`, `parse_error` with position, `script_reader`, `to_string`,
     `values_equal`, `encode_value`, `decode_value`.
   - `bindings/pycvc/test_pycvc_state_exec.py`.
   - The pycvc README's outdated Status and Design sections are rewritten.
2. **PR 2 (#671):** `environment` and `builtins`; `execute_options`, `process_info`,
   `scheduler_stats` and the enums; `scheduler` and `async_scheduler` as real classes, with their
   non-coroutine methods. `Exec.scheduler()` returns its scheduler.
   `bindings/pycvc/test_pycvc_state_exec_sched.py` repeats the C++ scheduler tests on both
   classes.
3. **PR 3 (this):** the evaluators, `evaluator_state`, `eval_frame` and `evaluation_stats`; the
   `process` struct and the scheduler calls that take it; the environment and evaluator-state
   codec; `resource_policy`; `register_intrinsics` and `intrinsics_context`, so an environment
   built in Python can have the intrinsics `Exec.run` programs have; and master's
   `max_alloc_bytes` additions (#660). `bindings/pycvc/test_pycvc_state_exec_eval.py` repeats the
   C++ tests.
4. **PR 4 (this):** `stdlib_registry`, the deep-data jobs (#658, #665) and the heap (#667); and the value conversion without a depth limit (it walks with an explicit stack, as the parser and evaluator do, and keeps shared structure). `bindings/pycvc/test_pycvc_state_exec_data.py` covers them.

Known gaps:
- Invalid UTF-8 in a DSL string raises when it crosses to Python, but no Python test produces such
  a string. Python can't create one, and the stdlib's `bytes.decode` isn't reachable from DSL code
  yet.
- `Exec.run` finds a syntax error in a script read inside its process by parsing it again after
  the process is killed. That costs one extra parse, and only on failure.

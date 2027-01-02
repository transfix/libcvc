# state_exec: exceptions and long-running native calls

Status: P0 specification (2026-10-18); P1 (#706), P2 (#800) and P3 are implemented. The decisions below
are the recommended defaults, agreed before this was written. Section 7 records how the five questions
P0 left open were settled, and one decision added since: async calls are charged to the process
(2026-10-19).
Tracked in the `state-exec-exceptions` workstream.

Two related pieces of the state_exec DSL:

1. **Exceptions.** A program can raise an exception, define its own exception classes by
   deriving from the built-in ones, and catch them by class. Errors from native C++ functions,
   Python functions and asynchronous work arrive as exceptions too, with their origin, so the
   program can handle them. An exception that isn't caught leaves the program as a typed value
   that C++, Python and Ariadne can inspect and catch by class.
2. **Long-running native calls.** A native function (C++ or Python) that does slow work, such as
   a volume filter, a mesh build or a network request, runs on a host thread pool. The call
   site waits the way a `msg-recv` waits: the calling process parks, every other process keeps
   running, and the call resumes with the function's value or raises its error.

Async failures should arrive as exceptions, so exceptions come first.

## 1. What exists today

**Errors.**
- The DSL has no `raise`, `try`, `catch` or `finally`, and no builtin that raises.
- Every failure is a C++ exception that unwinds the whole process:
  - the async scheduler kills the process and keeps the message as `exit_error`, a string;
  - the sync scheduler throws it out of `run()` and leaves the process `running`;
  - `pycvc.Exec.run` raises `RuntimeError(message)`; only a syntax error has a type of its own,
    `pycvc.parse_error`;
  - Ariadne logs the message.
- Type information is lost at every boundary. A Python exception in a registered function
  becomes the text `python DSL fn 'f': division by zero`, without the Python type. A C++
  `std::out_of_range` becomes its `what()`.
- Asynchronous work reports failure as a value, `{"__async_error__": message}`, which the
  program has to check by hand.

**Classes.**
- `(defclass Name [Parent] (method (self args...) body...)...)` binds `Name` to a constructor
  and keeps the class dict at `Name.__cls_dict__`. The class dict has the methods, the
  inherited `init` and `finalize`, and `__super__` (the parent's dict) for single inheritance.
- An instance is a dict whose `__class__` is the class dict.
- Methods are closures taking `self`, called with `send`; `super` calls the parent's.
- A class dict doesn't record the class's name, and there's no `isinstance`.

**Long-running calls.** `cvc/core/async_task.h` has the substrate:
- `launch_pool_task`, `park_on_pool_task` and `future_pool_task` run a kernel on the app's
  compute pool and post its value to a reply channel the calling process is parked on;
- `cvc/core/async_lane.h` does the same on a dedicated thread;
- futures, with `await` and `msg-recv` on them;
- pycvc's `Exec.register_async_fn` and Ariadne's `http-*-async` verbs are built on it.

What it lacks:
- **Registration:** there's no one-line way to make a C++ function async; every host writes
  the plumbing.
- **Where it parks:** only `async_scheduler` can park. A call that is the whole program can't,
  because the park returns a nil placeholder that delivery writes into the enclosing frame.
- **Errors** come back as the `__async_error__` dict.
- **No cancellation or timeout:** killing a parked process doesn't cancel its kernel, which
  runs to completion while its result is dropped, and a call can't have a timeout.
- **Executors:** a kernel runs on the app's background task pool (`compute_async` starts it
  there), with no choice of priority or lane through the common helpers.

## 2. Exceptions

### 2.1 The forms

**`(raise exc)`** raises `exc`, which must be an exception (an instance of `Exception` or a
class derived from it). Anything else raises `TypeError`. `(raise)` with no argument, inside a
`catch` handler, re-raises the exception being handled; elsewhere it raises `RuntimeError`.

**`(error message [data])`** is `(raise (RuntimeError message data))`.

**`try`:**

```lisp
(try
  body...
  (catch (Type var) handler...)   ; zero or more, tried in order
  (catch (Other) handler...)      ; var is optional
  (catch (var) handler...)        ; no type: catches any Exception
  (finally cleanup...))           ; optional, last
```

- `body...` runs as a `begin`. If it finishes, the `try`'s value is the body's.
- If it raises, the catch clauses are tried in order. A clause matches when the exception is an
  instance of `Type` or of a class derived from it. The first match runs its handler, with
  `var` bound to the exception in a new scope, and the `try`'s value is the handler's.
- With no match, the exception keeps unwinding.
- `Type` is looked up when a catch is tried, not when the `try` starts. An undefined `Type` is
  an error raised at that point (`NameError`), which replaces the exception being matched.
- In `(catch (X) ...)` the lone symbol is a class when `X` names one where the `try` is, and
  otherwise the variable of a catch-all.
- The handler's scope is its own: a `set` in it binds there, as in a `let` body.
- At least one `catch` or a `finally` is required.

`finally`'s `cleanup...` runs whenever control leaves the `try`:

- when the body or a handler finishes;
- when an exception leaves the `try`, whether no clause matched or a handler raised;
- when a `return` or `break` unwinds through it.

Its value is discarded. If `cleanup` itself raises, or runs `return` or `break`, that replaces
whatever was leaving the `try` (Python's rule). `finally` doesn't run when the process is killed
(2.5).

**`(isinstance x Type)`** is `#t` when `x` is an instance of `Type` or of a class derived from
it. It works for any class, not only exceptions.

### 2.2 Exception values

An exception is an ordinary instance, a dict whose `__class__` is its class dict, with these
fields:

| Field | Meaning |
|---|---|
| `message` | a string |
| `data` | any value the raiser attached (nil by default) |
| `cause` | the exception being handled when this one was raised (nil otherwise), set automatically |
| `origin` | where it came from: `"dsl"`, `"builtin"`, `"native"`, `"python"` or `"async"` |
| `traceback` | a list of strings, innermost last: the expression of each frame being evaluated at the raise (a call's starts with the function's name), up to 64, each at most 120 characters |

Origin-specific fields:
- `native_type`: the C++ exception's type, demangled, for `origin` `native`;
- `python_type`: the Python exception's qualified class name, for `origin` `python`;
- `function`: the name of the native or async function that failed.

`(Exception message [data])` constructs one; so do the derived classes. A user class derives
from any of them and can add fields and methods in its `init`:

```lisp
(defclass VolumeError RuntimeError
  (init (self message volume)
    (super self init message)          ;; the method is a symbol, not evaluated
    (set-attr self "volume" volume)
    self))

(try (load-volume path)
  (catch (VolumeError e) (log (get-attr e "volume")))
  (catch (PythonError e) (log (get-attr e "python_type"))))
```

`defclass` adds `__name__`, the class's name, to every class dict, so an exception's class can
be named in messages and across boundaries.

### 2.3 The built-in classes

All 19 are bound in every default environment, and all are read-only (below).

| Class | Parent | Raised by |
|---|---|---|
| `Exception` | | the root; `catch` without a type catches it |
| `RuntimeError` | `Exception` | `error`; a native failure with no better class; `(fork)` in a generator's body or a native function's data job, with `reason` `"data-job"` (docs/STATE_EXEC_DEVELOPER_GUIDE.md, "Forking") |
| `TypeError` | `Exception` | a value of the wrong type; calling a non-function; the wrong number of arguments; a special form used with the wrong shape |
| `ValueError` | `Exception` | a well-typed but invalid value (`(int "abc")`), `std::invalid_argument` |
| `NameError` | `Exception` | an undefined symbol |
| `KeyError` | `Exception` | a missing dict key or attribute, where the operation requires one |
| `IndexError` | `Exception` | an index out of range, `std::out_of_range` |
| `ArithmeticError` | `Exception` | division by zero, overflow |
| `MemoryError` | `Exception` | a native call refused by the per-call allocation limit (`eval_alloc_check`); a WebAssembly guest that trapped with its memory at its limit (`origin` `"wasm"`) |
| `ParseError` | `Exception` | `eval` or `parse` of bad source; adds `line` and `col` |
| `TimeoutError` | `Exception` | an async call or `await` that ran past its timeout |
| `NativeError` | `RuntimeError` | a C++ exception of any other type; `native_type` names it |
| `PythonError` | `RuntimeError` | a Python exception from a registered Python function; `python_type` names it |
| `WasmError` | `RuntimeError` | a WebAssembly guest's trap (docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md §8.5); `trap` says which |
| `LockError` | `RuntimeError` | a `with-lock` refused: `reason` is `"upgrade"`, `"handler"`, `"generator"`, `"fork"`, `"no process"`, `"cannot wait here"` or `"restore"`; `key` and `mode` name the request (docs/STATE_EXEC_LOCKS.md 4.1) |
| `DeadlockError` | `LockError` | a `with-lock` whose wait would close a cycle; `cycle` lists its edges, `{pid key}` each |
| `PermissionError` | `Exception` | a `/` lock key (app-global) where the channel policy doesn't allow it; `set-priority` raising a process past its floor or the caller's; `pid` and `priority` name the request (docs/STATE_EXEC_LOCKS.md 7.2) |
| `AssertionError` | `Exception` | `(assert cond [message [data]])` when `cond` is false |
| `RecursionError` | `RuntimeError` | a call back into a script engine's instance from inside one of its own calls, which would wait on itself: a WebAssembly guest's (docs/roadmap/ARIADNE_SCRIPTING_HOSTS.md §8.5); `running` names the call in flight |

**The class rules.** Each built-in class dict is made once per OS process and shared by every
environment, so since threaded execution's Stage 0 (docs/STATE_EXEC_THREADED.md 5 item 1) no
program may change one:

- `set-attr` and `del-attr` on a built-in class dict raise `TypeError` `set-attr: built-in class
  is read-only: ValueError` (`del-attr: ...` likewise), whether it is reached as
  `ValueError.__cls_dict__`, as a caught exception's `__class__`, or as a class's `__super__`.
- The C++ `set_field` raises `TypeError` `built-in class is read-only: ValueError` on one. So
  does a class's `init` called on the class dict itself (`init` sets the instance's fields with
  `set_field`).
- A user class, including one derived from a built-in class, has its own dict and stays mutable.
  `(defclass ValueError ...)` binds a new class to the name in the program's environment and
  leaves the built-in one alone.
- Raising a class dict is unchanged: `(raise ValueError.__cls_dict__)` raises `TypeError`
  `raise: expected an exception, got dict`, since `raise` refuses anything that isn't an
  exception before it records where it was raised. A native function that throws a
  `dsl_exception` holding a built-in class dict has it raised as it is: the evaluators'
  `annotate` and `async_call::outcome()` add no traceback, cause, origin or function to it.
- A built-in exception's instance is an ordinary dict, so it is mutable, and its fields are set
  as before. `state-data-set` copies one and shares its class dict, and `state-data-get` returns
  a copy with the same shared class (docs/STATE_EXEC_DEVELOPER_GUIDE.md, "The data channel").
  An exception keeps its built-in class across a snapshot (2.7) and through Python (a Python
  function that returns one, alone or in a list, and `pycvc.make_exception`, given the class's
  name or its dict), so it can be stored after either: both relink a copy of exactly a built-in
  class's shape to the class itself (`builtin_class_of_copy`, `exceptions.h`).

Mapping a C++ exception thrown by a native function:
- `cvc::state_exec::dsl_exception` carries a class already;
- `std::invalid_argument`, `std::out_of_range` and `std::bad_alloc` become `ValueError`,
  `IndexError` and `MemoryError`;
- `cvc::state_exec::parse_error` becomes `ParseError`;
- everything else becomes `NativeError`.

The evaluator's and the builtins' own errors (an undefined symbol, a wrong argument count, a
type mismatch, an index or key error, division by zero) are thrown with their class (P1 changes
the throw sites). Their messages stay as they are.

### 2.4 Where an exception is caught

A raise unwinds the process's frame stack to the nearest `try` frame. That frame runs its
catches and `finally`, and if it doesn't handle the exception, the unwinding goes on. These
rules apply on the way:

- **Function calls:** a `try` in a caller catches what a callee raises. A `return` unwinding
  through a `try` with a `finally` runs it.
- **Native boundaries (`call_function`):** a DSL function that a native function (or a
  deep-data job) calls runs as frames above the native call. An exception it doesn't catch
  leaves the native call too: the job is abandoned and the native call raises the exception
  at its own call site, as if it had thrown it. A `try` below the native call catches it.
- **Generators:** an exception raised in a generator body ends the generator and raises at the
  `next`, `for` or job that advanced it.
- **Signal and watch handlers** run as if called at the point they interrupted. An exception a
  handler doesn't catch is raised in the interrupted program at that point, so the program's
  own `try` can catch it.
- **`eval` and macro expansion:** an exception raised while expanding or evaluating propagates
  like any other. `eval` of unparsable source raises `ParseError`.
- **Kills don't unwind** (2.5): no handler or `finally` runs.

### 2.5 What can't be caught

A process ended by its host or its budget is killed. It is not raised to:

- `max_steps`, `max_time`, `max_step_time`, `max_memory`, the message limits, including what
  the process's async calls are charged against them (3.8);
- `kill()`, `kill_owner()`, `SIGKILL`;
- `interrupt()` and an `evaluate()` timeout.

Nothing in the program runs after a kill, and its status is `killed` with `exit_error` naming
the reason, as today. Its `with-lock` sections are not unwound, but their locks are released
(docs/STATE_EXEC_LOCKS.md 5.6): the next exclusive section on such a key sees `abandoned: #t`. A program must not be able to catch its own budget or its host's
decision to stop it. The per-call allocation limit is different: it refuses one call, so it is
the catchable `MemoryError`.

### 2.6 Leaving the program

An exception no `try` catches ends the process, with a new status, **`failed`**. `killed` stays
for 2.5. The process keeps:

- `exit_exception`: the exception value;
- `exit_error`: `"Class: message"`, as now for anything that ends a process.

What each host sees:

- **C++:**
  - `process_info` gains `exit_exception`, and `get_exit_exception(pid)` returns it;
  - a new `cvc::state_exec::dsl_exception` (derived from `std::runtime_error`, `what()` is
    `"Class: message"`) carries the value and its class chain;
  - `stackless_evaluator::run`/`evaluate` and `evaluator::evaluate` throw it to their caller;
  - both schedulers end the process `failed`, and neither throws for a program's exception.
    Behaviour change: the sync scheduler's `run()`/`step()` used to throw and leave the process
    `running`.
- **Python (pycvc):**
  - `pycvc.dsl_error` (a `RuntimeError` subclass) is raised by `Exec.run`, the evaluators'
    `evaluate`/`run`/`step`, and `get_exit_exception`'s raise helper;
  - it has `.value` (the exception), `.dsl_class` (its class name), `.dsl_classes` (the chain,
    most derived first), `.origin` and `.traceback`;
  - `pycvc.dsl_class("Name")` returns the Python class for a DSL class name;
  - a raised exception's Python type derives from the class for every name in its chain, so
    `except pycvc.dsl_class("ValueError")` catches a DSL `(defclass MyError ValueError)`;
  - a `PythonError` that crosses back to Python unhandled re-raises the original Python
    exception, with the `pycvc.dsl_error` as its `__cause__`. That lets Python code catch its
    own exception types through a DSL program.
- **Ariadne:** a failed action or resident is reported with its class, message and traceback.

**As built in P2:**
- **Not covered:** a syntax error found while a process reads its script (parser.step_tokens)
  isn't an exception the program raised. It stays as before: the sync scheduler throws its
  `parse_error` from `run()`, and the async scheduler kills the process with the message.
- **The schedulers:**
  - both have `get_exit_error(pid)` (the sync scheduler is new), `get_exit_exception(pid)` and
    `raise_exit_exception(pid)`;
  - `raise_exit_exception(pid)` throws a failed process's `dsl_exception`, with the C++
    exception it was made from, if any, as its `original()`, and returns for any other process;
  - `process_info` has `exit_error` and `exit_exception`, and `scheduler_stats` has `failed`.
- **The DSL:** `(inspect pid)` adds `exit_error` and `exception` once a process has ended that
  way, and `(scheduler-stats)` counts `failed`.
- **Hosts:** `dsl_error` takes an `origin` and fields of the exception's own, so a host can raise
  a class with its own origin. pycvc's error for a Python function's exception derives from it
  as a `PythonError`:
  - its origin is `"python"`;
  - `python_type` is the type's `module.QualName`, or the bare name of a builtin;
  - its message is `python DSL fn 'name': <str(exception)>`, as the error text was before.
- **Unchanged:** an exception a Python `on_complete` raises is not the program's. It is still
  thrown from the scheduler call that finished the process (PY-6).

### 2.7 Snapshots

A `try` frame and an exception value encode like any frame or value (`state_value_codec`).
The new frame phases are added by name, so older snapshots still decode. A process snapshotted
mid-unwind resumes the unwinding.

The codec writes a dict once for each value that holds it, so after a restore an exception's
`__class__` is a copy of the class dict the program names. `catch` and `isinstance` match such
a copy by its chain of class names (P2). Without that, an exception made before the snapshot,
re-raised after it, wouldn't be caught by its own class. A built-in class is the exception:
since threaded execution's Stage 0 the restore relinks a decoded dict of exactly a built-in
class's shape (its keys in order, `__name__` naming the class, its `__super__` the parent's
built-in dict, `init` the built-in one or nil, as a snapshot restores it) to the built-in class
itself, so a restored exception's built-in class is the shared, read-only one (2.3). A user
class, which always has an `init` or `finalize` of its own, is never relinked. pycvc's
converter applies the same rule (`builtin_class_of_copy`, `exceptions.h`).

The data channel uses the same match. `state-data-set` stores a user-class instance (a user
exception included) as its fields and its class's chain of names, and `state-data-get` rebuilds
it with the reader's class of that name only when that class's chain of names is the stored one
(DI-2; docs/STATE_EXEC_DEVELOPER_GUIDE.md, "The data channel"). A rebuilt `MyErr < ValueError` is
raised and caught as the reader's own.

A process inside a `with-lock` section can't be snapshotted: the snapshot is refused, naming its
keys (docs/STATE_EXEC_LOCKS.md 5.8). A process waiting for a lock can: restored, it asks again, at
the back of the queue, with what was left of its timeout.

### 2.8 The recursive evaluator

`evaluator` (the reference evaluator) implements the same forms with C++ exceptions
(`dsl_exception` for a raise), so the two evaluators agree on every case in section 6 that
uses only forms it has. It records where an exception was raised in the first frame the
exception unwinds, rather than catching and rethrowing at each level: on MSVC a rethrow from a
handler runs on top of the throwing frame's stack, so that grew the stack with every level.

### 2.9 `return`

P1 also makes `return` leave only the function it is in on the stackless evaluator, as on the
recursive one. Before, `(+ (f) 1)` with `f` returning 5 was 5 there: the unwinding didn't stop
at the function's body and took the pending `+` with it. A function's body frame is marked
(`eval_frame::function_body`, kept in snapshots), and a `return` unwinds to it.

## 3. Long-running native calls

### 3.1 The model

An **async function** is a native function whose work runs on a host executor (a thread
pool), not in the evaluator step that called it:

1. **Before the work:** the call marshals its arguments on the scheduler's thread.
2. **While it runs:** the kernel runs on an executor thread. The calling process parks, and the
   scheduler goes on stepping every other process.
3. **After:** the kernel's value, or its exception, is posted back through the scheduler's
   thread-safe ingress. The process resumes at the call site with the value, or the exception
   raises there.

From the program's side, `(volume-blur v 3)` is an ordinary call that takes a while.

### 3.2 Registering

C++ (sketch; the names are settled in P3):

```cpp
// The kernel gets a handle to check for cancellation and post progress; it returns the value
// or throws.
using async_kernel = std::function<value_t(async_call &call)>;
// Runs on the scheduler thread with the call's arguments; returns the kernel to run.
using async_marshal = std::function<async_kernel(std::span<const value_t> args)>;

struct async_options {
  executor where = executor::background;     // the app's background task pool, or a named lane
  thread_priority priority = PRIORITY_NORMAL; // its place in the background pool's queue
  std::optional<double> timeout;             // seconds; past it the call raises TimeoutError
  bool future_variant = true;                // also register "<name>-async", which returns a future
};

void register_async_fn(environment_ptr env, async_host &host, const std::string &name,
                       async_marshal marshal, async_options opts = {});
```

`async_host` is what a host provides:
- the executors;
- the scheduler that drives the processes;
- in-flight tracking, so teardown waits for running kernels.

`app` builds one for its exec scheduler (Ariadne), and pycvc's `Exec` builds one for its
private scheduler.

Python: `pycvc.builtins.register_async_fn(env, host, name, callable, executor="compute",
timeout=None)`, with `Exec.async_host()`. `Exec.register_async_fn` keeps working, built on this.
The callable runs on an executor thread and takes the GIL for its call, as now.

### 3.3 Calling

- **Transparent:** `(name args...)` parks the calling process and resumes with the value. It
  works at any depth, including as the whole program (3.9 removes the top-level restriction),
  inside a `try`, and inside a function a native function called.
- **Futures:** `(name-async args...)` starts the work and returns a future at once.
  - `(await f)` parks until it finishes, then returns its value or raises its exception.
  - `(await f seconds)` raises `TimeoutError` if it hasn't finished by then; the work goes on,
    and the future can be awaited again.
  - `(await-all (list f1 f2 ...))` waits for every one and returns their values in order. If any
    failed, it raises the first failure in list order once all have finished.
  - A future that is never awaited still finishes; its result is dropped.
  - A future is finished, and charged, once (docs/STATE_EXEC_THREADED.md 4.9): awaited twice, or
    by a fork child beside its parent, every await gets the same value or exception, and the
    child is charged nothing.
- **Where it can't park:** a context that forbids parking raises `RuntimeError` naming the
  function. Ariadne's reactive and render lane is one; registering through the action seam
  only, as today, keeps async functions out of it.

### 3.4 Errors

A kernel that throws resumes the call by raising. The exception is mapped as in 2.3, with
`origin` `"async"` and `function` set:

- a C++ exception maps by its type;
- a Python exception becomes `PythonError` (keeping the Python exception);
- a timeout raises `TimeoutError`.

**Another scheduler's future** (threaded execution's Stage 1a; `docs/STATE_EXEC_THREADED.md` 4.9,
S1-Q2). A threaded call's future belongs to the scheduler its completion is posted to, which alone
may finish it. `await`, `await-all` and `msg-recv` on a future whose owner is another scheduler
raise `RuntimeError` "await: the future belongs to another scheduler", with `origin` `"async"`
(`kForeignFutureError`, `stackless_evaluator.h`), before they read, park on or wait for the call:
the call itself is untouched, and its own scheduler can still await it. Owners are compared by
serial (`scheduler_base::serial()`, never reused), not by address, so a future kept after its
scheduler is gone stays foreign to a new scheduler at the same address. An inline future (a call
run inline, settled before it returned) has no owner and is a plain value any scheduler may read,
so Ariadne's `init:` lane, which awaits the app host's inline futures, is unaffected. The futures
that reach the check are those a host hands from one scheduler to another, such as one carried
through Python from one pycvc `Exec` to another, which before raced the first `Exec`'s scheduler
or waited to the idle limit.

The `{"__async_error__": ...}` value is gone: P3 removes it from `Exec`, and the Ariadne
documentation is updated. A function whose result describes a failure, such as an HTTP reply
with `ok: #f`, still returns that as a value; only a thrown error is an exception.

### 3.5 Where the work runs

The app has two pools, and an async kernel uses the first:

- **The background task pool** (`app::submitPooled`, which async kernels, `compute_async` and
  `launch_pool_task` use):
  - a queue of whole tasks, with priorities (FIFO within one), run by at most
    `setThreadPoolSize` persistent worker threads (the core count by default); an async kernel
    is an anonymous task, so a call creates no thread and its task is destroyed on the worker
    once it ends;
  - every async kernel runs here, CPU-bound or blocking (`executor::background`, the default);
  - a blocking request holds one of its threads while it waits, and nothing else.
- **The fork-join compute pool** (`app::computePool()`):
  - render, simulation and nav fan-outs share it through `parallel_for`, and fan-outs from
    several threads (several kernels) run side by side on its workers;
  - a CPU-heavy kernel fans out through it the same way (a volume filter splitting its
    slabs), so a kernel's parallelism comes from the same workers as everyone else's;
  - a kernel never runs on its workers as a whole task, so a slow kernel can't stall a frame's
    `parallel_for`.

So blocking I/O doesn't get a pool of its own:
- the compute pool never sees it;
- in the background pool it only takes a thread out of the rotation.

The cost is that enough slow requests in flight at once can delay other async kernels until a
thread frees. If that shows up in practice, the fix is a cap on how many blocking kernels run at
once, in the same pool (a registration option), or a larger pool. A second pool isn't needed.

That holds while every execution group is pumped on its host's thread. Once the app's exec pool
has workers (`state_exec.threads` above 0), the background pool splits in two (settled question
4; `docs/STATE_EXEC_THREADED.md` 4.9):
- `background_cpu`, sized to the cores the exec workers leave (at least 1), runs every kernel
  but an I/O call's;
- the background task pool, now `background_io`, keeps its size and runs I/O calls' kernels
  (`async_options::io`) and `compute_async`'s jobs.

Other places a kernel can run:
- **A named `async_lane`:** for work that must stay on one thread.
- **No executor** (the sync scheduler, a bare evaluator, a unit test's inline executor): the
  kernel runs inline in the step. The value or exception is the same, and the step blocks.

### 3.6 Cancellation and lifetime

`async_call::cancelled()` turns true when:

- the process is killed or reaped, including by running out of `max_time` or `max_steps` while
  the call runs (3.8);
- the call times out;
- its owner group is reaped (`kill_owner`);
- the host is torn down.

A kernel checks it at convenient points and may stop early by throwing. A cancelled call's
result is dropped. A call cancelled before it settled is settled then, with `RuntimeError`
"`name`: cancelled: the process that made the call ended", and a result its kernel posts later
is dropped. Every way the future is awaited raises that error: an `await` by another process (a
fork child, when the parent that made the call is killed, is woken for it), `await-all`, an
`await` made after the cancel, and an await in a generator body, so nothing waits for such a call
for ever. Host teardown
(an `Exec`, an execution group, an Ariadne document, the app's scheduler) cancels every in-flight
kernel and waits for them before the scheduler goes, as `Exec` does today.

A kernel its executor never runs still ends its call. Once `~app` has stopped the app's
background pool, a kernel submitted to it (`app::submitPooled` returns false), or one still in
its queue (`~app` drops the queue), is destroyed unrun, and so is a kernel a stopped lane
refuses (a lane runs every kernel it accepted before it stopped). So is a kernel that no
background worker can be started for (thread resources exhausted before the pool's first worker:
`app::trySubmitPooled` hands it back rather than queue it), and one queued behind keyed threads
that held every slot of a pool with no worker, once a worker creation fails and leaves the pool
with no worker running or being created (the one asked for as one of those threads ends, say,
even while the others still hold their slots). The pool drops it then, on the thread whose
creation failed or, if a `trySubmitPooled` call was still deciding about its own task (waiting on
that creation, say), on that call's thread before it returns: another async call made on the
scheduler's thread, a `launch_pool_task` or a `compute_async` call can so end it. Its call then
raises `RuntimeError` at the call site with a message that names the cause: "`name`: not run: the app's
background pool has stopped" for the pool, "`name`: not run: no background worker could be
started" when no worker could be started, "`name`: lane '`lane`' is stopped" for a lane. The
pool's drops say why through the app's `poolDropReason()`, which the kernel's task reads as it is
destroyed. A pool that never got a worker can't run a kernel still queued (one queued behind
keyed threads that still hold every slot): `~app` then drops the queue before it shuts down its
host. While the pool has no worker running yet, a call made on the scheduler's thread waits for
the worker creations under way to succeed or fail (up to 5 s, normally the time a thread takes to
be created) before it parks or raises.
Its kernel's captures go, and it leaves the host's count of calls in flight, so the process isn't
left parked and `shutdown()` doesn't wait for it for good. That matters for a host bound to an
app that `~app` doesn't shut down itself (one driven from a keyed thread, say): `~app` shuts down
its own exec host before it stops the pool. `launch_pool_task` posts `on_error`'s value in the
same case, and `compute_async`'s `on_error` form calls `on_error`.

### 3.7 Data crossing threads

- **Arguments:** the marshal step copies what the kernel needs. DSL lists and dicts are copied,
  because the kernel must never touch a value the program can still change. A large copy runs
  as a deep-data job, so it counts against the process's budget like other deep-data work. A
  built-in class dict (an exception's `__class__`) is shared, not copied: it is read-only (2.3).
- **Large data:** a volume or mesh crosses as a `data_object` holding a `shared_ptr` the kernel
  treats as read-only. A kernel that modifies data works on its own copy.
- **The kernel must not touch:** the state tree, the evaluator, or any DSL value. The evaluators
  and the schedulers check it on every build (3.11). Its result is a fresh value.

### 3.8 Budgets

An async call is charged to the process that made it, as if the process had done the kernel's
work itself. A call can't be a way around a process's budget: a host that limits a process
limits what that process can make the app do for it.

**What a call is charged.**
- **Run time:** the kernel's wall time, from when it starts on its executor thread to when it
  returns or throws. Time waiting in the pool's queue for a thread isn't charged: that's the
  host's congestion, as a descheduled step's stall is.
- **CPU time:** the CPU seconds of the kernel's thread, plus the work it fans out through
  `computePool().parallel_for`. The compute pool carries the call's charge account into the
  chunks it runs for the kernel (a thread-local), and each chunk adds its thread's CPU time.
- **Steps:** the CPU time converted at `limits.async_steps_per_cpu_ms` steps per CPU
  millisecond, at least one step per call.
  - The rate is a state-tree setting, read live: a change applies to the next charge, including
    calls already running, with no `load_settings()` or resubmission (the schedulers read the
    tree again only once something under it changed, so a quiet tree isn't walked at each
    charge). The first of these that is set wins:
    1. the process's own override, `execute_options::async_steps_per_cpu_ms` (unset by
       default);
    2. `state_exec.schedulers.<id>.limits.async_steps_per_cpu_ms`;
    3. `state_exec.defaults.limits.async_steps_per_cpu_ms`;
    4. the built-in default, 8000. It is set from what a step costs: since the evaluator
       work of transfix/libcvc#844, about 0.09 to 0.13 CPU microseconds on the async scheduler
       (Ariadne's and `Exec`'s) and 0.08 to 0.1 on the sync one, on a loop of arithmetic, DSL
       function calls and list and dict work (MSVC Release, x64, 2026-10-28;
       `StepCostSetsTheDefaultRate` in `state_exec_async_calls_test`, which, in an optimized
       build, fails if the default drifts beyond a factor of four of either; a debug build's
       steps cost 20 to 40 times more). 8000 rounds the async scheduler's 7,700 to 11,400
       steps per CPU millisecond down; a macOS arm64 runner measured 8,100 to 8,700. (P3 set
       2000 from the 2,200 to 2,500 that steps cost before #844; the first draft's 1000 was
       provisional.)
  - The value is a non-negative decimal number; a fraction is allowed, `0.5` being a step every
    2 CPU ms. A node that isn't one falls through to the next level.
  - The scheduler publishes the effective value under its own subtree, as it does its other
    settings.
  - `0` converts no CPU time to steps; each call still counts its one step.
  - The steps are a new `step_kind::async`: they count in `step_count`, and so against
    `max_steps`, next to the eval, read and data steps.

**I/O calls.** A function registered with `async_options::io` (the Ariadne network verbs) is
charged its one step and nothing else: no run time and no CPU time. Its kernel waits on
something outside the program (a network round trip) and its CPU is the host's transport (a
TLS handshake, the CA store), as a system call's is. Charged like a computing kernel, one HTTPS
request (100-300 ms, about 16 ms of CPU) would overrun an Ariadne action's default budget of
5000 steps and 0.1 s many times over. The function's own bounds (a transport's timeouts and
size cap, `async_options::timeout`) limit it instead. Off by default.

**Measuring it.**
- **The thread CPU clock:** CPU time comes from `thread_cpu_seconds()`.
  - On Linux and macOS it reads `CLOCK_THREAD_CPUTIME_ID`.
  - On Windows it falls back to the steady clock today, so it reads wall time. A kernel that
    sleeps would then be charged its sleep as CPU time, and its steps.
  - P3 gives it a Windows implementation:
    - `QueryThreadCycleTime` for the thread's cycles, converted to seconds at the cycle
      counter's rate, measured once at startup;
    - `GetThreadTimes` (100 ns units, updated at the clock tick, about 15.6 ms) where the cycle
      counter can't be used.
  - That also corrects the CPU half of `max_time` for ordinary steps on Windows, which charges
    wall time today (section 5).
- **Python kernels:** the time a Python kernel waits to take the GIL isn't charged as run time.
  - It's the host's congestion, like time in the queue.
  - The host marks when the acquire begins and ends (`begin_wait`, `end_wait`) and takes the wait
    off the call's run time. That holds while it waits too: a charge made in the middle of a wait
    leaves it out, since a charge is never taken back.
  - Two waits are still charged. An inline call's is part of its step's time. A verb given to
    `AriRuntime.register_async_verb` takes the GIL in a kernel that can't mark it.
  - CPU time needs no adjustment: a thread waiting for the GIL uses none.

**How it meets each budget.**
- **`max_time`:** it is charged like a time budget, as now: running time for the first half,
  then CPU time for the second.
  - A call's run time adds to the first half (`accumulated_time`), and its CPU time to the
    second (`cpu_time_charged`). A call that crosses the halfway point charges the part of its
    run time past it as the same fraction of its CPU time.
  - A call's CPU time is charged in full. The per-step cap (`max_time / 32`) keeps a stalled
    step from running a process out of time, and CPU time doesn't count a stall.
- **`max_steps`:** its steps, as above.
- **`max_memory`:** the kernel runs under the process's allocation limit.
  - The host arms an `eval_alloc_guard` on the executor thread with the limit the calling step
    had: `max_alloc_bytes`, tightened to what is left of `max_memory`. The compute pool carries
    it into the kernel's fan-out chunks, as it carries the charge account.
  - An allocation the kernel reports through `eval_alloc_check`, or through the natives it
    uses, is refused past that limit. The call then raises `MemoryError` at its call site. That
    is a per-call refusal, which a program can catch (2.5), as for a step.
  - What the kernel reports allocating is added to the process's `heap_alloc_bytes`, so its
    next heap measurement comes due sooner. The measurement counts the result once it's back.
  - An allocation the kernel doesn't report (a plain `std::vector`) isn't seen.
    `register_async_fn`'s documentation tells kernel authors to report large allocations with
    `eval_alloc_check`.
  - A `data_object` passed in (3.7) is shared, not copied, so it isn't charged again.
- **`max_step_time`** doesn't apply. It protects the host's drain from a step that never ends,
  and an async call doesn't hold a step. A kernel's own limit is its `timeout` option.
- **Several calls in flight** (futures): each is charged its own run time, CPU time and steps,
  so a process can be charged more run time than the wall clock shows. It used that many
  threads' worth.
- **Inline** (no executor: the sync scheduler, a bare evaluator): the kernel is charged as an
  async call, its full CPU time and steps, and not as part of its step's capped charge.

**When it's charged, and what happens at the limit.**
- **While the call runs**, the host charges as it goes:
  - it advances the call's run time on the scheduler's clock;
  - `async_call::cancelled()` doubles as a meter: each call to it, on the kernel's thread,
    records the thread's CPU time so far;
  - fan-out chunks add their CPU time as they finish.
- **At a limit:** when the charges reach `max_time` or `max_steps`, the process is killed with
  `time_limit_exceeded` or `max_steps_exceeded`, as for a step. It's a kill (2.5): no handler or
  `finally` runs. The kernel sees `cancelled()`, and its result is dropped when it arrives.
- **A kernel that never checks `cancelled()`** is still stopped by its run time, which the host
  measures without it. Its CPU time is known when it ends, and is charged then.
- **When the call finishes**, the rest is charged before the process resumes, so a call that
  used up the budget kills the process instead of resuming it.

**Reporting.** `process_info` gains:
- `async_calls`: calls made;
- `async_time`: their run time;
- `async_cpu_time`: their CPU time;
- `async_steps`: the steps charged for them.

`elapsed_time` includes the run time.

**Snapshots.** The counters are saved and restored with the process, along with
`accumulated_time` and `cpu_time_charged`.
- A call in flight at a snapshot keeps what the host had charged it so far.
- After the restore, the call can't resume (3.9), so nothing more is charged for it.

Time a process spends parked for other reasons (`sleep`, `msg-recv`, awaiting a frame) is still
not charged.

### 3.9 The call's frame

The call's frame stays on the stack in a new `await_call` phase, holding the reply channel,
instead of returning a nil placeholder for delivery to write into the enclosing frame. Delivery
completes the frame, with the value or by raising.

That:
- makes a top-level call parkable;
- gives an exception a precise site;
- lets a snapshot record a pending call. A restored process whose call can't resume raises
  `RuntimeError`.

### 3.10 Progress

`async_call::post(value)` sends a progress value to the channel `<name>.progress` under the
process's root, which the program reads with `msg-recv` or a resident watches. Nothing waits on
it; a full queue drops progress values first.

### 3.11 As built in P3

The tests are `src/cvc/tests/state_exec_async_calls_test.cpp` (AS-1..33 in both evaluators and
on both schedulers where they apply), `bindings/pycvc/test_pycvc_state_exec_async.py` (the same
from Python, with AS-4, AS-16 and AS-32), and `AriadneAsyncFn` in `ariadne_runtime_test.cpp`
(AS-17 through a document). The gtest file also passes under MSVC's AddressSanitizer
(`/fsanitize=address`), so the teardown in AS-9 and AS-10 frees nothing a kernel still uses.

**The names (3.2).**
- `cvc/state/state_exec/async_call.h`: `async_kernel`, `async_marshal`, `async_call` (for kernels:
  `cancelled()`, `post(value)`, `add_wait(seconds)`, `begin_wait()`, `end_wait()`), `executor`
  (`background()`,
  `on_lane(name)`, `inline_call()`), `async_options` (`where`, `priority`, `timeout`,
  `future_variant`).
- `cvc/state/state_exec/async_host.h`: `async_host` (`async_host(scheduler_base *)` runs kernels
  inline; `async_host(async_scheduler &, app *)` parks; `add_lane`, `shutdown`, `wait_idle`,
  `in_flight`; `begin_external`/`finish` for a call whose outcome the host supplies),
  `register_async_fn(env, host, name, marshal, opts)`, `make_async_future`.
- `app::exec_async_host()` is the app's host for `exec_scheduler()`; `~app` shuts it down first.
- pycvc: `pycvc.async_host()` (inline, no scheduler), `pycvc.async_host(scheduler)`,
  `pycvc.async_host(async_scheduler, app)`, `Exec.async_host()`, and
  `pycvc.builtins.register_async_fn(env, host, name, fn, executor="background", timeout=None,
  future_variant=True, with_call=False)`. pycvc takes no keyword arguments, so these are
  positional. `executor` is `"background"` (`"compute"`, the sketch's name, means the same),
  `"inline"` or `"lane:<name>"`, a `pycvc.async_lane` given to `host.add_lane(name, lane)`.
  With `with_call` (also `Exec.register_async_fn(name, fn, with_call)`), `fn` gets the call's
  `pycvc.async_call` (`function_name()`, `cancelled()`, `post(value)`, `add_wait(seconds)`,
  `begin_wait()`, `end_wait()`, `finished()`) before the arguments. `pycvc.is_async_future(v)` too. `begin_external`/`finish`
  and `make_async_future` aren't bound: an external call's outcome comes from C++ host code
  (`register_async_coro` is pycvc's), and a future is made by `(name-async ...)`.

**Calling (3.3, 3.9).**
- A native the stackless evaluator applies at its own level, in the outermost evaluator step on
  the thread, may park (`can_await()`, `request_await()`); its frame takes the `await_call`
  phase. Elsewhere (a generator's body, a native function's own call, the recursive evaluator, a
  host with no parking scheduler) the kernel runs inline. A job's call of an async function parks
  too: its frame goes on top, as a DSL function the job called would.
- A future of an async call is `{"__future__": channel, "__async_call__": handle}`. `await` reads
  the call directly, so a future can be awaited more than once, and a completion is never queued
  as a message. `(msg-recv f)` on such a future awaits it. `await` on a channel future (a lane's,
  `future_pool_task`'s) parks in the `await_call` phase too, so it takes a timeout.
- `await-all` takes these futures, channel futures and plain values, and waits for one at a time.
  A channel future's message (one already queued on its channel, or the next) takes the future's
  place in the call's list, as `{"__awaited__": message}`, and the call is applied again; so a
  snapshot keeps the messages it has, and a restored process waits again for the rest. A message
  that is itself a future is the value, not waited for in turn. A channel future where it can't
  park raises `RuntimeError`.
- An `await_call` frame waiting on a channel that is stepped before its message comes (a process
  restored from a snapshot) applies its call again, and it waits again. One waiting on an async
  call raises `RuntimeError`, since the call is gone.
- The arguments are copied before the marshal step runs (`make_copy_job`), as deep-data work.

**Data crossing threads (3.7).** The host marks the threads running a kernel on the kernel's
scheduler (`scheduler_base::kernel_thread_scope`; nothing is kept per thread): its executor
thread, its fan-out's chunks, and the thread of the step an inline kernel runs in; and it marks the
context of that step (`in_async_kernel(ctx)`), where `stackless_evaluator::step` and
`evaluator::evaluate` refuse to run. On a marked thread both schedulers' `execute`,
`receive_message`, `deliver_to_receivers` and `kill`, `scheduler::step`, `scheduler::reap`,
`async_scheduler::drain_ingress` and `wait_for_work` throw `std::logic_error`, which raises at
the call (`scheduler_base::kernel_runs_here()` says whether one would). Another scheduler, an
app's or a group's, takes the call. The check is on in every build: the mesher defines `NDEBUG`
for every build type, so a debug-only assert would never fire. An inline kernel's `post()`
delivers as the host, not the kernel. A kernel may run an evaluator of its own: that touches
nothing the program holds. The state tree isn't checked: Ariadne's `fetch` of a `state://` URL
reads it on its kernel, by design, pinning the nodes it reads. A kernel and its chunks report what
they allocate to their call (`async_call::alloc_check`, `alloc_note`), under the calling step's
limit.

**Charging (3.8).**
- While a kernel runs, the run time since it last recorded its CPU time (`cancelled()`) counts as
  CPU time, so a kernel that never checks is stopped by its run time; its true CPU time replaces
  the estimate when it ends. Steps come from recorded CPU time only.
- An inline call's run time is inside its step's slice of `accumulated_time`; its CPU time and
  steps are charged as the call's, and the step's own (capped) CPU charge and time by kind leave
  them out. A call that runs out of the budget drops its outcome, and the scheduler kills the
  process when the step is over.
- `async_scheduler::drain_ingress()` takes completions, charges the calls still running, applies
  registration timeouts, kills at the limits, and wakes due sleepers and timed waits, so a driver
  that only drains while nothing is runnable (pycvc's `Exec`) keeps budgets and timeouts current.
  A driver that idles in `async_scheduler::wait_for_work()` between drains does too: the wait
  ends at a call's registration timeout, and every millisecond while a call runs for a process
  with a step or time limit, for the charge that may find it reached. Both count only for a
  process still running: a call whose process ended without awaiting it is neither timed out
  nor charged by a drain, so it doesn't end the wait.
- The effective rate is published at `state_exec.schedulers.<id>.effective.async_steps_per_cpu_ms`,
  not at the scheduler's `limits.` key: that one is an input with precedence over the defaults,
  so writing the effective value there would pin it and break the live reading. The async
  scheduler gains `set_id()` for this.
- `process_info` also gains `heap_alloc_bytes` (what natives and kernels reported allocating
  since the last heap measurement), and `(inspect pid)` and `(budget-usage)` add the four
  `async_*` counters.
- A Python kernel registered without `with_call` has no handle to the call, so it can't check
  `cancelled()` or `post()`; its run time stops it, as for any kernel that doesn't check. A
  coroutine (`register_async_coro`) is an external call: its run time isn't charged, only its
  one step.
- The Windows thread CPU clock calibrates the time-stamp counter's rate against the performance
  counter once, over 5 ms, where the processor reports an invariant TSC.

**Snapshots.** `encode_process`/`decode_process` (the codec) snapshot a process with its budget
so far; `snapshot(pid, node)` and `restore(node, natives)` on both schedulers wrap them, and
`rebind_natives` binds the native functions again (natives aren't serialized). A handle to an
async call decodes empty, so a restored call or future raises `RuntimeError`.

**Ariadne.** `http-get`, `http-request` and `fetch` (with their `-async` forms) are async functions
on `app::exec_async_host()`. A failed send is still a reply with `ok` `#f`, as they document. The
reactive lane arms `park_forbidden_scope`. `launch_pool_task` and the lane helpers stay for the
hosts that use them. After P3:
- `AppRuntime::register_async_verb` (and `AriRuntime`'s, and pycvc_gl's) registers an async
  function on the app's host, so a host verb parks at the call, raises there and is charged to the
  action; the done-channel form also posts its result. The nav_compute example's verb is
  `(nav-step)`, an async function.
- An action's step and time caps are the tree settings `ariadne.limits.action_max_steps` (5000)
  and `ariadne.limits.action_max_time` (0.1 s), read on every submission, `0` = no limit.

### 3.12 Work that runs by itself

Some work needs no executor thread: a browser's fetch runs in the page's event loop and reports
through a callback. In a build without threads that matters: there the background pool's jobs
run on the scheduler's own thread, so a kernel that waits (a request spinning on
`emscripten_sleep`) holds the frame loop for the whole wait. An async function whose work can
run by itself returns an `async_work` from its marshal step instead of a kernel:

```cpp
// Begins the work on the scheduler's thread, in the calling step, and returns; never blocks.
using async_start = std::function<void(const std::shared_ptr<async_call> &call)>;
struct async_work {
  async_kernel kernel; // the same work in one blocking call
  async_start start;   // or null
};
void register_async_fn(environment_ptr env, async_host &host, const std::string &name,
                       async_work_marshal marshal, async_options opts = {});
```

- Where a threaded call could park (a step of the parking scheduler, at a point that can park,
  or a `-async` form), `async_host::call(name, work, opts, future)` makes an external call
  (`begin_external`'s kind) with the registration's timeout and charging, parks the process on it
  (or returns its future), and runs `start`. Everywhere else the kernel runs as any kernel does
  (inline on the sync scheduler or a bare evaluator); a work with no kernel raises
  `RuntimeError` there.
- The work ends the call once, from whatever thread its completion runs on:
  `call->settle(value, error)`, then `finisher.finish(call)` through the host's finisher, which the
  `start` took while the host was up (`host.make_finisher()`) and keeps instead of the host. It
  posts the outcome under the host's lock, and only while the host has not begun to shut down (it
  returns false then: the shutdown cancelled the call), so a transport may answer after the host is
  gone (an isolated Ariadne document's group goes with its document). `host.finish(call)` still
  works where the host is known to outlive the work. A `start` that throws ends the call with its
  exception.
- The call waits like any other: transparent, `(await f)`, `(await f seconds)` (a slice that times
  out leaves the work going), `await-all`.
- Cancellation (3.6) reaches it through `async_call::on_cancel(stop)`: a kill or reap, the
  registration's timeout and the host's shutdown run `stop` on the cancelling thread, once (at
  once, for a call already cancelled). After that the work does not settle the call (it checks
  `cancel_requested()` first), and its finisher posts nothing once the host has stopped. The host's
  shutdown runs `stop` outside the lock the finisher takes, so `stop` may wait for the work's own
  thread even while that thread is in `finisher.finish` (it then posts nothing). The host counts
  these calls in the scheduler's `async_calls_in_flight()`, not in its own `in_flight()` (no kernel
  of its runs).
- An I/O work's call (`async_options::io`) is charged its one step, as a kernel's is.

Ariadne's network verbs use it for the browser's fetch in a build without threads
(docs/ARIADNE.md 10.2). The tests are the `AStartedCall...`, `...StartedCall` cases and
`AShutdownsCancelHookMayWaitForAThreadInTheFinisher` in `state_exec_async_calls_test.cpp`, and
`AriadneNetL4` in `ariadne_runtime_test.cpp`.

## 4. Phases

| Phase | Content | Done when |
|---|---|---|
| P0 | This spec and the test list (section 6) | merged |
| P1 | The forms (`raise`, `error`, `try`/`catch`/`finally`, `isinstance`), `__name__` on classes, the built-in classes, the evaluator's and builtins' errors thrown with their class, C++ exception mapping, `cause`/`origin`/`traceback`, all of 2.4 in the stackless evaluator, the same in the recursive evaluator, codec support | EX and UN cases pass in both evaluators |
| P2 | Leaving the program: `failed`, `exit_exception`, `dsl_exception`, both schedulers, Ariadne reporting; `PythonError` from registered Python functions, pycvc `dsl_error` and `dsl_class`, the round trip | CX and PY cases pass |
| P3 | Async: `async_host`, `register_async_fn` (C++ and pycvc), the `await_call` frame, futures with timeouts and `await-all`, errors as exceptions, executors (the background pool with priorities, lanes, inline), cancellation, progress, charging calls to the process's budgets (3.8), `Exec` and Ariadne moved onto it | AS cases pass (done: 3.11) |
| P4 | pycvc parity for the new API, `docs/STATE_EXEC_DEVELOPER_GUIDE.md` and `ARIADNE.md` | the parity doc lists every new item |

## 5. Compatibility

These are the behaviour changes, each covered by a case in section 6:

1. The sync scheduler no longer throws a program's error out of `run()`/`step()`. The process
   ends `failed` with `exit_exception`. Code that relied on the throw reads `get_exit_exception`
   or `process_info`.
2. A limit or an interrupt is a kill, not an exception, on both schedulers. A C++ test that
   expects `run()` to throw for a time limit is updated.
3. The `{"__async_error__": ...}` dict is replaced by a raise at the call site.
4. A process that fails ends `failed`, not `killed`. Hosts that check `killed` to mean "ended
   badly" check both.
5. `process_status` gains `failed`. The pycvc `IntEnum` and Ariadne's reporting follow.
6. **Async calls are charged to the process (3.8).** Today a parked process uses none of its
   budget.
   - A process whose calls block, such as a resident making slow HTTP requests, now uses
     `max_time` while it waits for them.
   - A process whose calls compute now uses `max_time` and `max_steps` for the work.
   - Hosts that set `max_time` or `max_steps` on such processes may need larger budgets.
7. **On Windows, the CPU half of `max_time` charges real CPU time** (3.8, the thread CPU clock),
   not wall time. A step that was descheduled is no longer charged for the stall there.

P1 also changed two things:
- On the sync scheduler, a process whose error nothing caught was killed, with the message as its
  `exit_error`, and `run()` still threw the error. Before, the process stayed `running`, and the
  next `run()` stepped it again. P2 replaced this with item 1.
- On the stackless evaluator, `return` leaves only the function it is in (2.9).

## 6. The test list

Each case runs in both evaluators and on both schedulers unless it says otherwise. P1 to P3 turn
them into gtest and pytest cases with these IDs.

### 6.1 Raising and catching (EX)

| ID | Program | Result |
|---|---|---|
| EX-1 | `(try (error "boom") (catch (e) (get-attr e "message")))` | `"boom"` |
| EX-2 | `(try (raise (ValueError "v")) (catch (TypeError e) 1) (catch (ValueError e) 2))` | `2` |
| EX-3 | `(begin (defclass MyError ValueError) (try (raise (MyError "m")) (catch (ValueError e) (get-attr (get-attr e "__class__") "__name__"))))` | `"MyError"` |
| EX-4 | `(try (raise (ValueError "v")) (catch (TypeError e) 1))` | uncaught `ValueError` |
| EX-5 | `(try 7 (catch (e) 1))` | `7` (no raise: the body's value) |
| EX-6 | `(begin (set log (list)) (try (error "x") (catch (e) (append log "c")) (finally (append log "f"))) log)` | `("c" "f")` (`append` adds to the list in place) |
| EX-7 | `(begin (set n 0) (try (try (error "in") (finally (set n 1))) (catch (e) n)))` | `1` (inner finally ran before the outer catch) |
| EX-8 | `(try (try (error "a") (catch (e) (raise))) (catch (e) (get-attr e "message")))` | `"a"` (bare raise re-raises) |
| EX-9 | `(try (try (error "a") (catch (e) (error "b"))) (catch (e) (get-attr (get-attr e "cause") "message")))` | `"a"` (cause chained) |
| EX-10 | `(try (error "a") (finally (error "b")))` | uncaught `RuntimeError "b"` (finally replaces) |
| EX-11 | `(begin (set box (dict "g" 0)) (defun f () (try (return 1) (finally (set-attr box "g" 2)))) (list (f) (get-attr box "g")))` | `(1 2)` (return runs finally; a `set` in `f` would bind in `f`'s scope) |
| EX-12 | `(begin (set g 0) (while #t (try (break 5) (finally (set g 9)))) g)` | `9` (not on the recursive evaluator, which has no `break`) |
| EX-13 | `(raise 5)` | uncaught `TypeError` |
| EX-14 | `(try (raise (Exception "m" (dict "k" 1))) (catch (e) (get-attr (get-attr e "data") "k")))` | `1` |
| EX-15 | `(isinstance (ValueError "v") Exception)`, `(isinstance 5 Exception)` | `#t`, `#f` |
| EX-16 | `(try (error "x") (catch (NoSuchClass e) 1))` | uncaught `NameError` (an undefined catch type replaces the exception) |
| EX-17 | `(try (error "x"))` | uncaught `TypeError` at the form: a `try` needs a `catch` or `finally` |
| EX-18 | `(raise)` outside a handler | uncaught `RuntimeError` |
| EX-19 | A `try` whose handler binds `e`, after the `try` | `e` is unbound (the handler's scope) |
| EX-20 | `(try (error "x") (catch (e) (get-attr e "traceback")))` | a list of strings, innermost last, at most 64 |

### 6.2 Errors from the evaluator, builtins and natives (UN)

| ID | Program | Caught as | Checks |
|---|---|---|---|
| UN-1 | `undefined-name` | `NameError` | `origin` `"builtin"` |
| UN-2 | `(begin (set f (lambda (x) x)) (f))`; `((lambda (x) x))` | `TypeError` | the arity message as today; a list in the head position is an invalid head |
| UN-3 | `(5 1)` | `TypeError` | not callable |
| UN-4 | `(int "abc")` | `ValueError` | |
| UN-5 | `(nth (list 1) 5)` | `IndexError` | |
| UN-6 | `(/ 1 0)`; `(/ 0)` | `ArithmeticError` | |
| UN-7 | `(eval "(+ 1")` | `ParseError` | `line`, `col` |
| UN-8 | a C++ native throwing `std::invalid_argument` | `ValueError` | `origin` `"native"`, `function` |
| UN-9 | a C++ native throwing a custom `std::exception` subclass | `NativeError` | `native_type` names it |
| UN-10 | `(collections.range 1000000000)` | `MemoryError` | the allocation limit, catchable |
| UN-11 | a lambda, called through `apply`, that raises | caught by a `try` around the `apply` | the native boundary (2.4); not on the recursive evaluator, whose natives can't call a lambda |
| UN-12 | the same through `collections.map` with deep-data slicing on | caught; the job abandoned | |
| UN-13 | a generator body that raises, advanced by `next` | caught at the `next`; the generator then finished | |
| UN-14 | a method raising inside `send`, and inside `super` | caught by the caller | |
| UN-15 | a signal handler raising | caught by the program's `try` around the interrupted point | |
| UN-16 | a macro expansion that raises | caught | |
| UN-17 | `(defclass Leaf NoSuchClass)`, or a parent bound to something that is not a class | `NameError` | a class with a real parent, built in or not, still has it |

### 6.3 Not catchable (KL)

| ID | Situation | Result |
|---|---|---|
| KL-1 | `(try (while #t 1) (catch (e) 1))` with `max_steps` 100 | `killed`, `exit_error` names the limit, the catch didn't run |
| KL-2 | the same with `max_time` | `killed` |
| KL-3 | `kill(pid)` while inside a `try` with a `finally` | `killed`; the finally didn't run |
| KL-4 | `max_memory` exceeded inside a `try` | `killed` |
| KL-5 | `evaluate(..., timeout)` and `interrupt()` on a bare evaluator | `evaluation_timeout` / `evaluation_interrupted` to the C++ caller; no DSL handler runs |

### 6.4 Leaving the program (CX)

| ID | Situation | Result |
|---|---|---|
| CX-1 | uncaught `ValueError` on the async scheduler | status `failed`, `get_exit_exception` is the value, `exit_error` is `"ValueError: ..."` |
| CX-2 | the same on the sync scheduler | `run()` returns; the same status and values (the compatibility change) |
| CX-3 | uncaught on a bare `stackless_evaluator::evaluate` | throws `dsl_exception` with the value and the class chain |
| CX-4 | a user class `MyError` derived from `ValueError` | the chain is `MyError, ValueError, Exception` |
| CX-5 | snapshot taken inside a `try`, restored, then the body raises | caught by the restored `try` |
| CX-6 | Ariadne action raising | warning names the class and message |
| CX-7 | `failed` vs `killed` in `get_stats()` and `list_processes()` | counted apart |

### 6.5 Python (PY)

| ID | Situation | Result |
|---|---|---|
| PY-1 | a registered Python function raising `ZeroDivisionError`, caught in the DSL | `PythonError`, `python_type` `"ZeroDivisionError"`, `origin` `"python"` |
| PY-2 | the same, uncaught, through `Exec.run` | the original `ZeroDivisionError` re-raised in Python, `__cause__` a `pycvc.dsl_error` |
| PY-3 | a Python exception class defined by the caller, raised in a registered function, uncaught | `except` on that class catches it from `Exec.run` |
| PY-4 | DSL `(raise (MyError "m"))` with `MyError` derived from `ValueError`, through `Exec.run` | `except pycvc.dsl_class("ValueError")` catches it; `.dsl_class` is `"MyError"` |
| PY-5 | `pycvc.dsl_error` fields | `.value`, `.dsl_classes`, `.origin`, `.traceback` |
| PY-6 | an exception raised in a Python `on_complete` | unchanged: raised from the step, as today |

### 6.6 Async calls (AS)

| ID | Situation | Result |
|---|---|---|
| AS-1 | two processes parked in calls that last until the test ends them, then a third process | the third runs to its end while both are parked; then both finish (from Python: 50 ms calls, and all three finish) |
| AS-2 | the call as the whole program | parks and returns the value (no top-level restriction) |
| AS-3 | a kernel throwing `std::invalid_argument`, call inside a `try` | caught as `ValueError`, `origin` `"async"`, `function` set |
| AS-4 | a Python async function raising | `PythonError`, `python_type` set |
| AS-5 | `(await (slow-op-async 2))`, `slow-op` a 50 ms kernel | the value |
| AS-6 | `(await (slow-op-async 2) 0.01)` on a 200 ms kernel | `TimeoutError`; awaiting again later returns the value |
| AS-7 | `(await-all (list (a-async) (b-async)))`, b failing | raises b's exception after both finish |
| AS-8 | registration timeout 0.05 s on a 1 s kernel | `TimeoutError` at the call site; the kernel sees `cancelled()` |
| AS-9 | the process killed while parked | `killed`; the kernel sees `cancelled()`; its result is dropped |
| AS-10 | host teardown with a kernel in flight | teardown waits; no use after free (run under the sanitizers) |
| AS-11 | a kernel blocked on a sleep while another thread runs `computePool().parallel_for` | the fan-out isn't delayed (kernels never occupy compute workers) |
| AS-12 | on the sync scheduler and a bare evaluator | the kernel runs inline; the same value and exceptions |
| AS-13 | progress posted by the kernel | `msg-recv` on `<name>.progress` receives it |
| AS-14 | a list argument changed by the program after the call starts | the kernel saw the copy |
| AS-15 | a snapshot of a process parked in a call, restored | raises `RuntimeError` at the call (the call can't resume) |
| AS-16 | `Exec.register_async_fn` raising | raises at the call site, no `__async_error__` dict (the compatibility change) |
| AS-17 | an async function called from Ariadne's reactive lane | not reachable (action seam only); if called, `RuntimeError` |
| AS-18 | a 200 ms CPU-bound kernel | `async_calls` 1, `async_time` and `async_cpu_time` about 0.2 s, `async_steps` about 1,600,000 at the default rate; `elapsed_time` includes the 0.2 s |
| AS-19 | `max_time` 0.1 s, a 1 s CPU-bound kernel that checks `cancelled()`, the call inside a `try` | `killed`, `time_limit_exceeded`, well before 1 s; the catch didn't run; the kernel sees `cancelled()` |
| AS-20 | `max_steps` 1000, a 50 ms CPU-bound kernel | `killed`, `max_steps_exceeded`; with `limits.async_steps_per_cpu_ms` 0, it finishes |
| AS-21 | a kernel that sleeps 200 ms (blocking, almost no CPU) | `async_time` about 0.2 s, charged to `max_time`; `async_cpu_time` near 0; a step or a few |
| AS-22 | a kernel fanning out 4 chunks of 100 ms CPU time on the compute pool, at least one on a worker | `async_cpu_time` at least the kernel thread's CPU time plus the workers' chunks' (0.4 s in all), whether or not the chunks overlapped |
| AS-23 | a background pool of one thread; a call waits 200 ms for it behind another process's call | its process's `async_time` is its own kernel's run time; the wait isn't charged |
| AS-24 | two futures in flight from one process, 100 ms each | `async_time` about 0.2 s, though about 0.1 s passed |
| AS-25 | a kernel that never checks `cancelled()`, past `max_time` | the process is killed when its run time reaches the limit; the late result is dropped |
| AS-26 | the AS-18 kernel inline (sync scheduler) | the same charges as AS-18, not the step's capped charge |
| AS-27 | two 50 ms kernels in a row; between them `state_exec.defaults.limits.async_steps_per_cpu_ms` is set to `0`, with no `load_settings()` | the first call is charged about 400,000 steps and the second one |
| AS-28 | the rate set to 10 in `state_exec.defaults.limits` and to 100 in `state_exec.schedulers.<id>.limits` | a 50 ms kernel is charged about 5,000 steps (the scheduler's node wins); with `execute_options::async_steps_per_cpu_ms` 1, about 50 |
| AS-29 | AS-21's sleeping kernel, on Windows | `async_cpu_time` near 0 and a step or a few, as on Linux and macOS (the thread CPU clock) |
| AS-30 | `max_memory` 1 MiB, a kernel that reports allocating 4 MiB through `eval_alloc_check`, the call inside a `try` | `MemoryError` at the call site, caught; `heap_alloc_bytes` grew by what the kernel reported before the refusal |
| AS-31 | a kernel fanning out whose chunk reports an allocation past the limit | the same `MemoryError` (the guard reaches the chunks) |
| AS-32 | a Python kernel that waits 200 ms for the GIL, held by another thread, then runs 50 ms | `async_time` about 0.05 s; the wait isn't charged, nor in C++ when the scheduler charges the call while it waits |
| AS-33 | a process snapshotted after a 100 ms call, then restored | `async_calls`, `async_time`, `async_cpu_time` and `async_steps` are as before the snapshot |

## 7. Settled questions

P0 opened with five open questions. They were settled on 2026-10-18 (1 to 5), and one decision
was added on 2026-10-19 (6):

1. **`failed` is a new `process_status`** (2.6).
   - Alternative: `killed` with an exception attached.
   - Why: an error in the program and a stop by the host or a budget are different outcomes.
     A host restarts or reports the first and accepts the second, and `get_stats` and
     `list_processes` should count them apart. One enum value is cheaper than every host
     checking whether `exit_exception` is set.
2. **A signal handler's uncaught exception is raised in the interrupted program** (2.4), at
   the point it was interrupted, as Python does with signals.
   - Alternative: end the process.
   - Why: a handler runs as if called at that point, so its errors belong there. It lets a
     program turn a signal into a catchable exception (an interrupt it cleans up after) instead
     of losing the process. Watch handlers follow the same rule.
3. **The sync scheduler no longer throws a program's error out of `run()`/`step()`** (5.1).
   The process ends `failed` with `exit_exception`, as on the async scheduler.
   - Why: today it throws and leaves the process `running`, so the next `run()` throws again.
     The two schedulers should agree.
   - C++ that wants an exception can call `evaluate`, which throws `dsl_exception`, or read
     `get_exit_exception`.
4. **A separate I/O pool once execution groups have workers** (3.5). The first answer was
   "there's no separate I/O pool". `docs/STATE_EXEC_THREADED.md` reversed it from its Stage 2 on
   (its Q9, decided 2026-10-26; built in S2a.6, S2-Q11).
   - The first answer: async kernels run on the app's background task pool, which is already
     separate from the fork-join compute pool frames use, bounded, and prioritized. A blocking
     request only takes a background thread out of the rotation; the compute pool never sees it.
   - Why it changed: once execution groups run on worker threads (`state_exec.threads` above 0),
     they compete with kernels for the cores. CPU-bound kernels should fill only the cores the
     exec workers leave, and blocking kernels shouldn't wait behind them.
   - What is built (`app::trySubmitKernel`): from the moment the app's exec pool has workers,
     - `background_cpu`, max(1, cores - exec workers) persistent workers of its own, runs every
       kernel but an I/O call's (`executor::background` keeps meaning this one);
     - `background_io` is the background task pool itself, its size and its other tasks
       unchanged. It runs I/O calls' kernels (`async_options::io`, set by the net and room
       calls) and `compute_async`'s blocking jobs.
   - At `state_exec.threads` 0, and before an exec pool with workers exists, there is one pool,
     as before: the same workers and the same order.
5. **`await-all` waits for every future, then raises the first failure in list order** (3.3).
   It doesn't cancel the rest or raise at the first failure in time.
   - Why: the error reported is then the same however the timing falls, which keeps programs
     and their tests deterministic, and no work is left running unseen.
   - A program that wants to stop early awaits the futures one by one.
6. **An async call is charged to the process that made it** (3.8; settled 2026-10-19). Its
   kernel's run time and CPU time count against `max_time`, and its CPU time, converted to
   steps, counts against `max_steps`.
   - This replaces the first draft, under which the executor's time was the host's and charged
     to no process.
   - Why: a call can't be a way around a process's budget. The kernel does work the program
     asked for, in a process the host bounded.
   - Also settled the same day:
     - the process's allocation limit follows a kernel onto its threads (`max_memory`);
     - a Python kernel's wait for the GIL isn't charged;
     - the charges survive a snapshot;
     - Windows gets a real thread CPU clock.

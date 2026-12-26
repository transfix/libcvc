# Ariadne — the libcvc UI DSL

*How an `.ari` document is authored, composed, and run: the backend-neutral
Runtime, its two evaluation lanes, the per-frame contract, document structure,
`include`/`import`/`load` composition, and state + channel scoping.*

This is the authoring and architecture guide. The normative specification is
[`ARIADNE_SPEC.md`](ARIADNE_SPEC.md), with the `.ari` schema (§14) as its structural half;
where this guide and the spec differ, the spec is right, and where libcvc does not yet do
what the spec says, the spec's §9 lists it. This guide cites `file:line` so you can confirm
what it says in the code. [`roadmap/CVCGL-UI-DSL-ROADMAP.md`](roadmap/CVCGL-UI-DSL-ROADMAP.md)
is the design history. Ariadne builds on `cvc::state` and the
`state_exec` DSL — read [`STATE_API.md`](STATE_API.md) and
[`STATE_EXEC_DEVELOPER_GUIDE.md`](STATE_EXEC_DEVELOPER_GUIDE.md) first if those are
unfamiliar; every binding, computed field, and handler in an `.ari` document is a
`state_exec` program over a `cvc::state` tree.

## Table of Contents

1. [The Runtime](#1-the-runtime)
2. [Two evaluation lanes](#2-two-evaluation-lanes)
3. [The per-frame (deferred-intent) contract](#3-the-per-frame-deferred-intent-contract)
4. [Backends](#4-backends)
5. [Documents and the `.ari` schema](#5-documents-and-the-ari-schema)
6. [Composition: include / import / load](#6-composition-include--import--load) (§6.8 `mounts:`)
7. [State prefix and mount scoping](#7-state-prefix-and-mount-scoping)
8. [Channel scoping](#8-channel-scoping)
9. [Running a document](#9-running-a-document)
10. [Async and networking](#10-async-and-networking)
11. [Caveats — what is not yet wired](#11-caveats--what-is-not-yet-wired)
12. [Golden-image tests](#12-golden-image-tests)
13. [Testing a document: `quit`, `assert` and `ari test`](#13-testing-a-document-quit-assert-and-ari-test)
14. [Validating a document: the `.ari` schema and `ari validate`](#14-validating-a-document-the-ari-schema-and-ari-validate)

---

## 1. The Runtime

`cvc::ariadne::Runtime` ([`inc/cvc/ariadne/ariadne.h`](../inc/cvc/ariadne/ariadne.h))
is the **backend-neutral** host for a single `.ari` document. It is pure libcvc: it
has no ImGui, VTK, or terminal knowledge. It owns exactly three things:

- the retained widget tree (built by the loader, reconciled each frame);
- the single per-frame reconcile/commit boundary (§3); and
- every `cvc::state` binding the document performs.

A Runtime is constructed with an app and a **state prefix**:

```cpp
cvc::ariadne::Runtime rt(app, "ui.docs.myapp");
```

The prefix roots every relative bind the document makes (§7). A leading `/` on a
bind escapes to app-root-absolute; an empty prefix leaves binds app-root-relative.
The Runtime holds a `Backend*` that it does **not** own — the backend must outlive
the Runtime (`set_backend`, [`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)). Widget
binds and scene-visibility binds share one resolver (`resolve_bind`, §7), so a widget
`bind:` and a scene `visible:` written against the same relative path deliberately
collide on one state key.

You rarely wire a Runtime by hand. Two things package it:

- **`ariadne_hello`** ([`examples/ariadne/hosts/ariadne_hello.cpp`](../examples/ariadne/hosts/ariadne_hello.cpp))
  — the native reference host: it constructs the Runtime, an `ImGuiBackend` over a
  VTK view, registers URI handlers, loads the document, and runs the SDL-driven frame
  loop. Read it as the canonical "how to host Ariadne" example.
- **`cvc::gl::ariadne::AriRuntime`**
  ([`inc/cvc/gl/ariadne/AriRuntime.h`](../inc/cvc/gl/ariadne/AriRuntime.h)) — bundles
  Runtime + `ImGuiBackend` + loader + scene realize + the frame loop behind one
  object. It is libpython-free (it takes `std::function`, never `PyObject*`), so
  native C++, static-wasm, and the `pycvc_gl` Python bindings all share it. This is
  what lets you drive a full `.ari` application from Python (§9).

---

## 2. Two evaluation lanes

Every executable field in a document runs in one of two lanes. **The lane is chosen
by the slot the program sits in, not by what the program does** — this is the central
safety property. You cannot make a "read" slot perform an action, or vice versa.

What steps each kind of program is fixed in code; no setting or flag changes it:

- the read lane: a long-lived stackless evaluator (`ReactiveEngine`) during the render walk, never
  a scheduler (§2.1);
- actions, residents and the children they spawn: the app-wide `async_scheduler`,
  `app.exec_scheduler()`, shared by every document the app hosts and pumped by `Runtime::drain()`
  (§2.2), or, for a document the app tree's `ariadne.exec.isolate_documents` puts in a group of its
  own, that group's scheduler (§2.5);
- `init:`: a private synchronous scheduler, run to completion on the loading thread (at most 10
  million steps and 5 s), always `round_robin`, locking on the app's lock manager without ever
  waiting ("Locks in the other lanes" below). It has an async host of its own, which runs an async
  verb's work inline and charges it to the script's process; a done channel it posts goes to the
  app scheduler.

The developer guide's "Which Scheduler Runs a Program"
([STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md#which-scheduler-runs-a-program))
has the same table for every host, with the settings that apply and when they are read.

### 2.1 The reactive READ lane

Reactive slots — `visible_when`, `enabled_when` / `disabled_when`, computed `bind` /
`text`, `tooltip`, `options`, `repeat.count`, a computed `color` (§5.26) — run in a long-lived
stackless evaluator
(`class ReactiveEngine`, [`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)) over a
**default-deny** environment:

- The value allowlist admits arithmetic, coercion, logic, and side-effect-free state
  *readers* only (`kAllowed`, in `ReactiveEngine`'s constructor,
  [`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)), plus `(has? "name")`, which asks what the
  host provides
  ([§5.7](#57-requires-and-has--what-a-document-needs-from-its-host)). `json-parse` and
  `json-encode` are on it ([§10.4](#104-json-replies)); `str-concat` is not, so a computed
  label joins its parts with `string.join`.
- `(time-now)`, the wall clock in seconds since the Unix epoch (a float), is on it too, so a
  computed text can say how long ago a timestamp was. It reads the clock each frame it is drawn.
  `(time-elapsed)` is different: it is the program's own budget clock, not the time of day.

  ```yaml
  - text: ""
    bind: (let ((s (- (time-now) (float (state-get "post.created_at")))))
            (if (< s 3600) "just now" (string.join (list (str (int (/ s 3600))) "h ago") "")))
  ```
- The special-form gate admits only `if / begin / let / while / for / lambda / defun /
  set / return / quote / yield / break / and / or` (`kAllowedForms`, in the same constructor,
  [`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)).

**`@path` in a field.** The DSL's `@ui.flag` is `(ref "ui.flag")`, a typed state read
([STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md#state-references)). YAML reserves `@` at the start
of a plain value, so `visible_when: @ui.flag` stops the YAML parser before the DSL sees it, and
the load fails with a parse error that says so. Quote the value (`visible_when: '@ui.flag'`), use a
block scalar, or write `(ref "ui.flag")`. A value that starts with `(` needs nothing:
`visible_when: (= @ui.mode "edit")` loads as it is.

Nothing that writes state, schedules, watches, sends messages, or does I/O is
reachable. That includes the atomic updates `state-incr`, `state-cas` and `state-swap`: they
write, so they are not on the allowlist (actions may use them). Nor is `with-lock`
(docs/STATE_EXEC_LOCKS.md): a reactive slot that names it fails safe like any other
off-allowlist symbol. An off-allowlist symbol does not error loudly — it **fails safe**: the slot
degrades to hidden / disabled / empty / last-good value and the frame records a
one-shot warning (`Runtime::take_reactive_warnings`,
[`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)). state_exec is always built (there is
no build option to drop it), so the engine is always present.

**Locks in the other lanes.** An action may use `with-lock`. One that names no `:timeout` gives up
after `ariadne.exec.lock_timeout` seconds (default 1.0, a tree setting beside the
`ariadne.limits.action_max_*` keys, read at each submission): a document never hangs on another's
lock. A resident's request has no such default: it waits as long as it takes. The `init:` lane
locks on the app's lock manager (`app::lock_manager()`), the one the residents and actions use, so
an init script's request meets their holds: its scheduler's lock home attaches when the script
starts and detaches when it ends. The lane never waits for a lock (docs/STATE_EXEC_LOCKS.md 5.5,
LW-9): the host thread that runs the script also steps the residents, so a holder could not
release meanwhile, and a busy request there is as `:timeout 0` (`TimeoutError`, or `:else` with
`:if-available`). An action's `(fork)` forks the action's process, and the child is reaped with
the document.

**Spawned children.** A child an action or a resident `spawn`s runs in the document's scope, as
its parent does: the intrinsics, the host's program-lane intrinsics and `(has? ...)`; its writes
and channel keys under its parent's prefix; the document's channel policy and resources; and its
parent's lock default, so an action's child gives up after `ariadne.exec.lock_timeout` too. Its
context is made from its parent's (`Runtime::Impl::spawn_child`), not looked up again by path: it
runs on its parent's scheduler (an isolated document's group, §2.5), and a child of a chroot that
was deleted meanwhile writes into the detached node its parent still holds, never a new node at the
old path. It keeps the document's owner, so it is reaped with the document. A
`(spawn-isolated ...)` child is made the same way, with its own copy of its arguments and no value
of its parent's, and for a spawn group when the document has them (§2.5, "Spawn groups"), where
it has no document resources (no streams). A child an `init:` script spawns runs under the
script's prefix with the same intrinsics and never waits for a lock either: it is stepped on the
host thread with the script, so a busy request is as `:timeout 0` there too.

**The read lane never parks.** It is bounded three ways (`ReactiveEngine`'s constants,
[`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)):

| bound | constant | value |
|-------|----------|-------|
| per-eval step cap | `kMaxSteps` | `100000` |
| per-eval wall-time cap | `kMaxSeconds` | `5 ms` |
| per-frame aggregate | `kFrameBudgetSeconds` | `30 ms` |

The frame budget resets at the top of each frame, so *N* widgets cannot jointly stall a
frame. Once the aggregate is spent, the rest are skipped for that frame only:

- Each skipped expression keeps the value it had last frame: a `visible_when`, an `enabled_when`,
  a computed `bind:` or text, a `tooltip`, combo `options`, a `repeat:` count or a `color:`.
- One that never ran yet takes its fail-safe value instead: hidden, disabled, empty or 0.
- A skip isn't the document's fault, so it is never a reactive warning (`take_reactive_warnings`,
  the web pages' `ariadneWarning`). A real 10-post feed decoding pictures in wasm can spend the
  budget on its first frames.
- `Runtime::reactive_skip_count()` counts the skips, for a host that wants to log them.

**The read lane keeps its results.** An expression that ran is kept with what it read: the state
paths its readers named (`state-get`, `state-exists`, `state-children`, `state-data-get`,
`state-json`) and the `(has? …)` answers it got. The next frame reuses it without running it,
until one of these happens:

- something is written to a path it read, or to an ancestor or a descendant of one (so a
  `state-set-tree` that replaces a subtree counts);
- a name it asked `has?` about answers otherwise (each name is asked once a frame).

What it builds on:

- The writes are seen through the state tree's own change signal, from any thread: an action, a
  host, a network reply.
- A write that leaves a value as it was signals nothing, so it changes nothing.
- A frame that wrote nothing runs no expression, and one that wrote a post's like count runs the
  expressions that read it.
- Results are kept per scope and per expression text, so each `{i}` row of a `repeat:` is its
  own.
- An expression that read `(time-now)`, an expiry (`state-is-expired`, `state-has-expiry`) or a
  node through a link is never kept: it runs every frame, as before.
- A kept result isn't run, so the frame budget never skips it. Only what runs counts against the
  30 ms.
- A result no frame used for 300 frames is dropped.
- `Runtime::reactive_eval_count()` counts the expressions that ran, for a host or a test.

> These are the as-built numbers. Roadmap §7.4 still cites an older `CAP=50000` / 2 ms;
> trust the code.

### 2.2 The action / drain lane

Fire-once handlers (`on:` on a button, a menu item's program, or a bound widget's `on:`, run
after each committed write: a checkbox or menu tick, a combo or radio pick, a slider's drag end
or key step, a text field's Enter, a colour edit) and the resident
handlers (`on_tick` / `on_key` / `on_pointer`) run in the action lane, on the
**app-wide scheduler** (`app.exec_scheduler()`, or an isolated document's own group and, for
fire-once handlers, its action groups, §2.5),
**off** the render walk, inside `Runtime::drain()`
([`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)): its first half, `drain_begin()`, submits
them, and its second, `drain_end()`, pumps the scheduler a slice and sweeps (§9.1).

That scheduler's policy is the app tree's `state_exec.policy` (`round_robin`, `priority` or
`priority_rr`), read once, when `app.exec_scheduler()` is first built, and fixed from then on; an
unknown value is logged and `round_robin` used. Ariadne sets none, so its default stays
`round_robin`: a program's `set-priority` is stored and reported but changes no pick (developer
guide, "Priorities").

`ari` and `arigl` build this scheduler while they set up, before any document loads.
`--exec-policy round_robin|priority|priority_rr` (one of the general flags, so `arix` and `ariglx`
take it too) sets `state_exec.policy` before that. Without it the policy is `round_robin`. A
document cannot set those keys, since its programs' writes are chrooted under its own prefix. The
app's lock manager is `single` unless pycvc is loaded in the same process (developer guide, "Single
and shared mode"). A host that embeds Ariadne sets them on the app tree before its first
`AppRuntime::load`, `register_quit`, `register_verb` or `enable_net`, each of which builds the
scheduler.

A fire-once handler is *submitted* (`Runtime::Impl::submit_action`,
[`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)) with the full default environment
plus host intrinsics, its writes chrooted to the action's mount prefix (§7), under
per-activation caps (`action_max_steps`, `action_max_time` and `action_max_memory`, read by
`submit_action`):

| bound | source | value |
|-------|--------|-------|
| step cap | tree setting `ariadne.limits.action_max_steps` | `5000` by default; `0` = no limit |
| time cap | tree setting `ariadne.limits.action_max_time` | `0.1 s` by default; `0` = no limit |
| memory budget | tree setting `ariadne.limits.action_max_memory` | `4 MiB` by default; `0` = no limit |

The settings are read on every submission, from the app's tree: they are the host's, outside any
document's prefix, so a document can't raise its own. A missing or unparsable value keeps the
default.

The step and time caps cover the action's async calls (§10.1; developer guide, "Async
Functions"): a call's run time and CPU time count against the time cap, and its CPU time as steps
at `limits.async_steps_per_cpu_ms` (8000 per CPU millisecond by default). At that rate the
5000-step cap is 0.625 ms of a kernel's CPU, so a host whose documents call CPU-heavy async verbs
raises the caps. An action that runs out is killed, and the kernel sees `cancelled()`.

The memory budget covers the action's state-tree writes and its
measured share of the values it holds (developer guide §7), and it bounds each native call's
allocations: state_exec's per-step allocation limit takes what is left of `max_memory`
(developer guide §11, "Allocation limit"). A finished action's process is reaped from its
scheduler when the drain sweeps it, and what it left in reference cycles (a function it defined,
say) is freed by the cycle collector.

A quick action completes within that drain. An action that `await`s, `sleep`s, or
`msg-recv`s **parks** and resumes on a later frame — this is what makes the async arc
(§10) possible without blocking the frame.

### 2.3 Resident handlers

`on_tick` / `on_key` / `on_pointer` / `on_signal` each become **one** long-lived, owner-tagged
process, wrapped by the runtime as `(while t (let ((event (msg-recv "chan"))) body))`
(`Runtime::Impl::ensure_resident`, [`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)):

- **tick** is woken once per drain (coalesced — you get one tick per frame, not a
  backlog).
- **key / pointer** are woken per event; the event is delivered as a dict you read with
  `(get-attr event "key")`, `(get-attr event "x")`, etc.
- **signal** is woken per signal the host routes through `Runtime::post_signal`, with
  `event` = `{kind: "signal", signal: "SIGINT", source: "terminal"}`. Signal names are
  POSIX: a terminal's Ctrl-C is `SIGINT`, Ctrl-\ is `SIGQUIT`.

Residents have no total budget (they run for the life of the document), but each *step* is
time-capped, so that one runaway step cannot hang the host's drain. The cap is the tree setting
`ariadne.limits.resident_max_step_time`, in seconds (`0` = no cap). It is read as each resident
starts, and a missing or unparsable value keeps the default. The default is `0.05 s`, or `1 s` in a
wasm build. The deadline is checked inside long builtin loops (`collect`, a generator, a big
`state-data-get`), not by a plain body. It is a `se::time_budget`: its first half is charged on the
steady clock, and its second half on the thread's CPU clock, with each gap between two checks
counted up to a sixteenth of that half. So a native step that the OS deschedules must still run for
half the cap itself before it is killed. Single-threaded wasm has no thread CPU clock: there,
`thread_cpu_seconds` is the steady clock, so on a loaded machine a step that checks often (a big
`collect`, decoding a large reply) is charged for its waits too, up to a sixteenth of the half per
check. That is why its default is higher. On teardown, residents are killed as a group by their
owner tag and reaped, with the document's actions and their children; a resident that a reload
stops (its program set again) is killed and reaped then.

**A resident that stops is restarted.** A killed one (its step cap, or a syntax error read inside
it) or a failed one (an exception it didn't catch) is reported once per message (§2.4). Then it
is started again on a later drain, with a fresh loop; what it wrote to state stays:

- the first time, at once;
- while it keeps stopping within 100 drains of starting, after 1, 2, 4 … up to 64 drains;
- after 8 such stops in a row, never again, with the warning `ari: <lane> resident [<channel>]
  stopped 8 times in a row soon after starting: not restarted again`. Setting its program again,
  which a reload does, starts it afresh.

This holds for every lane: `on_tick`, each module's `on_tick` (whether or not the mount is
drawn), `on_key`, `on_pointer` and `on_signal`. A dead input handler would leave the document
deaf to keys. A dead signal handler would swallow every Ctrl-C, since declaring one takes the
signal over (§5.3). A signal that arrives while its handler waits out a restart delay starts it
at once. A key or pointer event that arrives in that wait is dropped, as it is for a document
with no handler.

A game reads its clock and keys from state rather than counting frames. Before each tick the
reader writes `ariadne.frame.index`, `ariadne.frame.time` (seconds since the first tick) and
`ariadne.frame.dt` (since the last), so a ship moves at the same speed at any frame rate:

```yaml
on_tick: |
  (state-set "ship.x" (+ (float (state-get "ship.x"))
                         (* 120.0 (float (state-get "ariadne.frame.dt")))))
```

`ariadne.input.keys` is the keys held now, by `on_key:`'s names, as a JSON list that
`(json-parse (state-get "ariadne.input.keys"))` reads, so a tick can steer by what is held
without an `on_key:` of its own. It is emptied when the host says its window lost the focus, so a
key let go elsewhere does not stay held.

A `load:`ed module's own `on_tick:` is a tick resident too, one per mount (§6.3): chrooted to the
mount's sub-prefix, with the mount's functions (§6.6), on the channel
`<owner>#tick@<sub-prefix>`, and woken with the document's each drain. It starts the first frame
the mount is drawn, right after the module's `init:`, so a module in a tab that is not open starts
when the tab opens. From then on it runs whether or not the mount is drawn, until a reconcile
drops the mount (§7.4) or the document goes. A module has no input lanes of its own (§6.3).

### 2.4 Errors in actions and residents

Handlers raise and catch exceptions like any state_exec program, with `try`/`catch`/`finally`,
`raise` and `error` ([STATE_EXEC_EXCEPTIONS.md](STATE_EXEC_EXCEPTIONS.md)). A builtin's or a
host intrinsic's error is an exception of its class too. An allocation an action's memory budget
refuses is a `MemoryError`, for example, so a handler can catch it.

**What the drain reports.** An exception a handler doesn't catch ends its process `failed`. The
drain sweep warns once per message, through the warnings `take_reactive_warnings()` returns:

| What ended | Warning |
|---|---|
| an action, by an exception | `ari: on: action program failed: Class: message (at <where>) [<program>]` |
| a resident, by an exception | `ari: <lane> resident [<channel>] failed: Class: message (at <where>)` |
| an action, by a kill (its step or time cap, a syntax error found while reading it) | `ari: on: action program did not complete: <reason> [<program>]` |
| a resident, by a kill | `ari: <lane> resident [<channel>] stopped: <reason>` |

`<where>` is the innermost line of the exception's traceback. `<program>` is the action's text on
one line, cut at 80 characters, and `<lane>` is `on_tick:`, `on_key:`, `on_pointer:`,
`on_signal:`, or `on_tick: of mount '<sub-prefix>'` for a module's tick. An `init:` program that fails
reports `failed: Class: message (at <where>)` to its caller.

**Where a host shows them, while the document runs.** Each warning reaches the host as it is
produced, not only when the document exits. `AppRuntime::set_warning_listener` hears each one at the
drain that collects it, and `take_warnings()` still returns them all for a summary at exit. The
stock hosts hand them to a `LiveWarnings` ([`host_warnings.h`](../inc/cvc/ariadne/host_warnings.h)),
which sends each one to:

| Where | When |
|---|---|
| the bottom of the screen, wrapped, for 8 s, with how many there have been so far | `ari run` and `arigl run --terminal` with the FTXUI backend, or the status line on the tvision desktop |
| a log file, one line each, with the time: `2026-10-30 18:31:02 ari: warning: on_tick: resident [...] stopped: ...` | `--log FILE`, or the environment variable `ARIADNE_LOG=FILE`. Appended, and flushed per line. |
| stderr, as `ari: warning: ...` | when stderr is not the terminal: `ari run doc.ari 2>warnings.txt`, a pipe, or the browser page. On a terminal, a full-screen UI owns it, so they wait for the exit. |
| the browser page: `Module.ariadneWarning(text)` ([`web_document.h`](../inc/cvc/ariadne/web_document.h)) | ari.html shows the latest in its header. arigl-web shows it in the canvas's corner for 8 s. Both keep them in `window.ariadneWeb.warnings`. |

When `ari run` exits it lists every warning of the run on stderr. When they already went to stderr
as they came, it prints only how many there were. arigl's window prints each one to stderr at the
frame it comes, as it always has. A message is reported once per run (`warn_once`). So a resident
that stops the same way each time shows one `stopped:` warning, and then the give-up warning if it
gets that far. `snapshot`, `check` and `test` print their warnings when they finish, as before.

To watch the warnings of a running document from another terminal:

```sh
ari run --log /tmp/ari.log app.ari     # or: ARIADNE_LOG=/tmp/ari.log ari run app.ari
tail -f /tmp/ari.log                   # in another terminal
```

**What a program prints, while the screen is the UI's.** Under `ari run` standard output is the
screen, so a program's `(print ...)` never writes there. `AppRuntime::set_print_listener` takes
every program's print in place of stdout (`Runtime::set_print_capture`), and hears each line at the
drain, oldest first. Between two drains the runtime keeps the newest 1000 lines; a program that
prints more loses the oldest, and the drain says how many in a warning. `ari run` and
`arigl run --terminal` hand each line
to its `LiveWarnings`, which escapes its control characters (`\xNN`, as `print` does on a
terminal, [ARIADNE_SPEC.md](ARIADNE_SPEC.md) §11.3) and sends it where a warning goes: to the log
as `ari: print: ...`, and to stderr as it comes when stderr is not the terminal. Otherwise it keeps
the newest 200 lines and lists them when the screen closes. Either way it counts them at exit. An
`init:` program's lines go out before the screen starts, to stdout, escaped when that is a
terminal. `snapshot`, `check`, `test` and arigl's window, which does not own the terminal, print
to stdout as before.

**Keeping a resident running.** An exception a resident doesn't catch ends its process. The
runtime restarts it (§2.3), but the activation that raised is lost, and so is any request it had
in flight. One that raises every time is given up after 8 quick restarts. Catch inside the body to
keep it running:

```yaml
on_key: |
  (try (handle-key event)
    (catch (e) (state-set "ui.last_error" (get-attr e "message"))))
```

### 2.5 Documents in groups of their own (`isolate_documents`)

A host with several documents can run each in an execution group of its own, which the app's pool
may pump on a worker thread while the frame's thread pumps the others
([STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.12). It is the host's choice, not the
document's: the app tree's `ariadne.exec.isolate_documents` (`1` or `true`) turns it on, and the
app's pool needs workers (`state_exec.threads`, or the host's pool options) for a group to leave
the frame's thread at all. With it off, the default, every document's actions and residents run
on `app.exec_scheduler()`, as above.

**What keeps a document in group 0.** With the setting on, a document gets a group of its own only
when it passes every rule below, in this order. The first rule it fails is its reason: the host
reads it from `Runtime::isolation_reason()`, and the app's log shows it once
(`ari: the document at '<prefix>' runs in group 0: <reason>`).

1. Its prefix is not empty (it does not run at the app root).
2. It uses no oidc: no `oidc-*` call and no `"oidc#..."` channel, in any of its programs: the
   lanes, the key bindings, `functions:`, every widget's `on:`, `on_click`, `on_hover`, `on_drag*`
   and `on_top`, each module's `init:`, `on_tick:` and functions, and the document's own `init:`
   and `tests:`. A sign-in's end is posted on a `#` channel where the app's other programs run, and
   a `#` channel never leaves the group it is used in.
3. No writable `link:` hole of a module points outside the document's prefix (a read-only one, or
   one inside, is fine).

Its channels do not keep it there. A channel under its prefix, its own, lives in its group; any
other, an app-global `/` channel (`global: true`) among them, lives in group 0 or in the group of
the document whose prefix covers it, and a message sent on it from another group is passed there
([STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.6). So a document needs no `channels:` block to
get a group, and one with `global: true` channels or `/` references gets one too. Such a message
is passed on at the next pump of each group it goes through, so it may take a frame or two where
one inside a group arrives at once.

The host's posts follow the same homes. A post to `app.exec_scheduler()` on one of an isolated
document's channels (a done channel under its prefix, say) is passed on to the document's group by
the app's router, one hop more than a post to the group itself (`ictx.host->parking_scheduler()`,
which a provider uses: §9.1); a `#` channel is never passed on, so a post on one stays in the
scheduler it was posted to. Group 0 is pumped for what is posted to it as well as for its live
processes: the Runtime's drain and `app.exec_pump_frame()` pump it while anything posted waits
there (a message an isolated document sent on a `/` channel, a wait it subscribed there), so such
a message is delivered even when no program lives in group 0. Each takes group 0's token, and
while another thread holds it (pycvc's `ExecPool.run_all` drains group 0 on its own thread) it
leaves group 0 for that frame and pumps it at the next.

A document that passes runs in its group. Its group is pumped on the frame's thread all the same
when its host declared a thread-affine subscriber at, above or under its prefix (`arigl` declares
its scene prefix, which is the document's own, so every arigl document stays on the frame's
thread), or when its programs can call a host verb or function that must run on the host thread
(`AppRuntime::register_verb`, `register_function`, `register_async_function`, a Python host's
functions; §9.1). Otherwise the pool's workers may pump it.

**What changes for a document in its own group.**
- Its actions, residents and the children they spawn run in the group, and every message the
  runtime posts it (ticks, keys, pointer events, signals) goes there. Its streams post their events
  there, and its async calls complete there.
- It gets its own budget per frame (200000 steps and 0.1 s), not a share of the app's.
- `ps`, `inspect` and `kill` see only its own processes; pids stay unique across the app. A
  document in group 0 sees only its own too: every process a Runtime starts carries its owner tag,
  the documents it loads included, and a program with an owner lists, inspects, kills, pauses and
  resumes only its owner's processes ([STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.5). A
  `kill`, `pause` or `resume` of one of its own processes in another group (a sliced task in group
  0, for an isolated document) is passed there and returns `#t` for "requested", as is a
  `set-priority` of one (since threaded Stage 2's S2c; a raise past the floors raises
  `PermissionError` in the caller; the developer guide's "Priorities"), and a `get-priority` of
  one gives the row its group last published; another document's pid gives `#f` (`nil` for
  `get-priority`), as an unknown one does, and so does a sandboxed program's for any pid its own
  scheduler does not have (§10.3, "The sandbox").
- When a worker pumps it, an action that calls a verb the host must run itself (`quit`, the
  `data-*` verbs, `open-url`, the room and chat verbs) parks at the call and resumes at the next
  frame, so it completes a frame later. `(has? ...)` there answers from what the frame's start saw.

**When it moves.** Where a document runs is decided when it loads, and again after anything that
rule reads changes: a reload or a new tree, a lane's program, the key bindings, or a host's
declaration. If the answer changes, the document moves: its actions and the children
they spawned, and its residents, are killed where they ran (a host's `run_program` caller is told
"did not complete: the document moved to another group"), its residents start again in the new
place at the next frame, and the streams it opened follow it. The move does not wait for the old
group's async calls: that group is set aside and goes once they end. In group 0, an action survives
a reload; across a move it does not. What it wrote to state stays.

A host verb, function or provider the host registers after the load moves the document the first
time nothing of it runs: before its first frame, or at a frame with no resident, spawned child or
unfinished action left (a page of buttons is soon there), so the move kills nothing. While
something of it runs, the document stays where it is, at the latest until its next load: in a group
the pool's workers may pump, a host verb that must run on the host thread is unknown to its
programs (a `NameError`) meanwhile, and the app's log says so once. A host registers before
`load()`, or before the first frame, to avoid that.

**Parallel actions (`parallel_actions`).** The app tree's `ariadne.exec.parallel_actions: k` gives
an isolated document whose group is `any` k action groups beside its own, where its fire-once
programs run (`on:` handlers, key bindings' programs, a host's `Runtime::run_program`;
[STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.12; threaded Stage 3, S3d). It is read as
`isolate_documents` is, when the document is placed: a whole number from 1 to 64 (a larger one, of
any size, counts as 64); 0, the default, unset or anything else gives none, and the document runs as
above. A document in group 0 or in a `host` group gets none at any setting, so no arigl document
does. A changed value takes effect at the next placement decision ("When it moves", above) and
moves the document, as any placement change does. `Runtime::action_groups()` lists them.
- A fire-once program of the document's own scope or of a `load:`ed include goes to the action
  group with the fewest live actions (the first on a tie), so with the pool's workers one frame's
  actions step on several threads, even for a host with one document. Everything else stays in
  the document's group: a `mounts:` entry's actions, a sandboxed principal's, the residents, the
  mount ticks and the programs `Runtime::start_process` starts. A child an action spawns or forks
  runs in the action's group. What "What changes for a document in its own group" says holds in
  its action groups too. A host verb's body (`host_proxied`) runs on the frame's thread only while
  none of the document's groups is stepping, so it never runs beside the document's other actions:
  the document's group and its action groups are one host family (STATE_EXEC_THREADED.md 4.9).
- They are made and retired with the document's group. A move kills and reaps in each of them,
  the streams an action opened in one follow the document, and they are set aside with the old
  group until their async calls end. Teardown kills the Runtime's processes in every group first
  (the pool's `kill_owner`), then reaps each group, and destroys the action groups before the
  document's. That `kill_owner` reaches group 0 too: a process of the Runtime's there, such as a
  sliced job an action started (`(<op>-start ...)`), ends with the document when it has action
  groups, where without them it runs on.
- **What it costs.** One frame's state writes from different actions land in no fixed order
  ([STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 5 item 15). A message an action sends on one of
  the document's channels goes to the document's group, its home, and arrives at that group's next
  drain, possibly a frame later, and one between two actions (or from a fork to its parent) on
  such a channel takes two hops. `(msg-pending)` of a document channel in an action group gives
  the count the document's group published at the end of its last pump (since threaded Stage 2's
  S2c; 0 before). `(ps)` lists the group it runs in first, then the document's processes in its
  other groups as each group last published them, each part in pid order (since S2c), so a
  resident's `(ps)` (the `processes` component's, §6.5) lists the action groups' processes too,
  except one started since its group's last pump. `(set-priority pid p)` and `(get-priority pid)`
  of one of the document's processes in another group post the change there (`#t`, "requested")
  and read that group's published row (since S2c; a sandboxed program's give `#f` and nil).
  `(inspect pid)` of one of the document's processes in another group gives the row that group
  last published, with fewer fields than a local one, `elapsed_time` and `memory` among them
  (since S3b, those two since S2c; a sandboxed program's gives nil). Each idle action group costs
  one check per frame pump.

**Spawn groups (`spawn_groups`).** The app tree's `ariadne.exec.spawn_groups: k` gives an isolated
document whose group is `any` a spawn set of k groups beside its own, where its programs'
`(spawn-isolated script [name] [priority] [args])` children run
([STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.12, 4.15; threaded Stage 3, S3b). It is read
as `parallel_actions` is: a whole number from 1 to 64 (a larger one counts as 64); 0, the default,
unset or anything else gives none. A document in group 0 or in a `host` group gets none at any
setting, so no arigl document does. A changed value takes effect at the next placement decision
and moves the document. `Runtime::spawn_groups()` lists them.
- **Where the children run.** A child of an action or a resident goes to the spawn group with the
  fewest live processes (the first on a tie), chrooted where its parent is, with a copy of its
  `args` (a closure in it raises before anything starts) and an env of its own: its parent's
  context made again for the spawn group (the intrinsics, the providers, the host verbs, `has?`),
  so it shares no value with its parent and talks to it by messages on the document's channels and
  through the tree. A plain `(spawn)` or `(fork)` in such a child runs in that spawn group. Without
  spawn groups, `(spawn-isolated)` runs its child in the caller's own group, with the same copy and
  its own frame budget but beside its parent, the document's resources included, and the app's log
  notes once per group that it fell back.
- **Not a mount's budget.** A child has a frame account of its own: a `mounts:` entry's budget does
  not extend to the isolated children its programs spawn, and `measure_mounts` does not count
  them. A mount's other processes stay in the document's group, as before.
- **Quit, Restart and closing a mount.** An application's Quit (`quit_app`), its Restart, and
  closing its mount (`close_mount`, which quits it), kill its spawn-isolated children in the spawn
  groups too, a child the spawn groups have not made yet included: Quit first has each spawn group
  make the children queued for it, then kills by scope.
- **No streams.** A child in a spawn group has no document scope, so its `(stream-open)` and
  `(raster-open)` are refused ("no document scope"); a spawn group owns no stream, and a move has
  none of them to re-point. Open streams from an action or a resident.
- **Made, moved and torn down with the document.** The spawn groups are made with the document's
  group (after its action groups) and are one host family with them, so a host verb's body never
  runs beside a child's step. Each frame pumps them, idle or not, and `drain()`'s own pump lists
  them. A move kills the document's processes in every group (the pool's `kill_owner` first), and
  the spawn set is retired with the old group and destroyed once its async calls end; a new set is
  made if the new place is isolated and `any`. Teardown runs the pool's `kill_owner` first, then
  destroys the set, whose groups each kill and reap what is left, before the document's own
  groups. The sweep reaps finished children in each spawn group. `AppRuntime::idle()` counts their
  calls, runnable children and pending messages, and `wait_idle()` waits for their async calls.
- **What it costs.** Each idle spawn group costs one check per frame pump. A child's message to a
  document channel arrives at the document group's next drain, possibly a frame later, and `(ps)`
  lists the spawn groups' processes as each group last published them, so a child started since
  its group's last pump is not listed yet (since S2c; before, it missed them). A sandboxed
  program's `(spawn-isolated)` still raises (§10.3, "The sandbox"), whatever the setting.

**Limits.** An `AriApp` (or any Ariadne host) and a pycvc `ExecPool.run_all` on one app run on one
thread: both drive group 0, and the Runtime submits programs to group 0 and kills them there
between its pumps without taking its token, which a `run_all` on another thread would race (one
thread drives a scheduler at a time; nothing checks it). And a document that moves from group 0
into a group of its own leaves behind, in group 0, what was parked there for its channels: a
message another group sent on one of them that no program had received, and another group's
program waiting on one of them. Its own programs restart in its group and receive from then on.

---

## 3. The per-frame (deferred-intent) contract

`Runtime::Impl::render` ([`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)) is a **pure
reader**. This is the load-bearing discipline of the whole system:

1. **At frame top**, any pending tree swap (from `set_root`) is applied *before any node
   is emitted* — this is the single reconcile/commit boundary. Budgets reset here.
2. **The walk emits widgets and reads state.** Handlers never run mid-walk: a clicked
   button or menu item does `enqueue(w.on)` (`Runtime::Impl::emit_node`,
   [`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)); a widget `on_click` / `on_hover` /
   `on_drag` does `enqueue_event`
   ([`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)). `enqueue` captures the
   current mount prefix, so a mounted fragment's handler writes its own subtree.
3. **`drain()` runs the queued intents on the *next* frame**, then pumps the scheduler
   and residents: `drain_begin()` runs them and submits the programs, and `drain_end()`, or the
   host's one `app.exec_pump_frame()` for all its Runtimes between the two, pumps (§9.1).
   Render runs on the host thread between pumps, never inside one: a debug build asserts it.

The consequence — the **one-frame-latency** rule — is that the render walk *cannot cause
a state change that it then reacts to within the same frame*. A click enqueued this
frame is executed next frame; its state writes are visible to the reactive lane the
frame after. This is what makes reactive predicates stable to evaluate: nothing they
read is mutating underneath them mid-walk.

> **Footgun.** With a host-pumped backend you drive frames via the view's render
> (which fires `Runtime::render()` through the backend's draw callback). **Never call
> `Runtime::render()` directly**, and always run `frame()` before `render()`
> ([`AriRuntime.h`](../inc/cvc/gl/ariadne/AriRuntime.h)). Calling render directly
> bypasses the frame-top reconcile and the event pump.

---

## 4. Backends

`cvc::ariadne::Backend` ([`inc/cvc/ariadne/backend.h`](../inc/cvc/ariadne/backend.h))
is the surface abstraction. The division of labor is strict: **core owns the tree,
the reconcile, and all `cvc::state`; the Backend owns only the surface** — it draws the
value handed to it and reports the edit, and never touches `cvc::state` itself.

Each state-bound primitive returns `{changed, committed, value}`
([`backend.h`](../inc/cvc/ariadne/backend.h)). Core writes state on `committed`, and a
slider's on every `changed` too, so whatever it drives follows the drag. A slider with
`commit: release` writes once, when the drag ends, for a key whose change is too costly to
redo every frame (the forest controls' structural sliders, which regrow the whole forest).
A slider with `range: key` takes its range from the bound key's `min` and `max` properties (what a
parameter table writes, [`param_table.h`](../inc/cvc/core/param_table.h), or what a node keeps
there as its data changes: a `volume_grid`'s slice keys end at the volume's last plane), read every
frame, each falling back to `lo:` / `hi:` while the key has none.

A `progress:` widget is read-only: a bar showing the number at `bind` placed in [`lo`, `hi`]
(default 0..1; fe_controls uses `hi: 100` for `fe.progress`), with the text at `overlay` (a
state path or a computed expression) drawn over it, else the percent. ImGui draws a progress bar;
a backend with none gets a text value (`[########------------] 40%`).

A `plot:` widget is read-only too: a line graph of the comma-separated numbers at `bind` (a state
path or a computed expression), oldest first, between `lo` and `hi`. Leave them out (or give
`lo` >= `hi`) and the range is fitted to the numbers. The text at `overlay` is its caption, and
`height` its height in pixels (default 60). The host keeps the series (the conference's Avatar
window plots the history `avatar_panel` publishes). ImGui draws a line plot that reads out the
value under the mouse; a backend with none gets a text sparkline of the last 32 numbers with the
newest and the range (`[ _.-=+*#] 12.3 (1..30)`).

A `chart:` widget draws curves to read a run by: several series, each with its own x, bands, gaps,
markers, a log y axis and a play-head. It is read-only, beside `plot:` (which is unchanged), and a
document can check for it with `(has? "chart")`. The series come from a plot subtree at `bind`, as
`host.set_plot` (§9.3) writes one, and from a `series:` list:

```yaml
- chart: Loss
  bind: learn                  # learn.s.<i>.{label,x,y,lo,hi,style}, learn.m.<j>.{x,label,kind}
  series:                      # more series after the subtree's
    - {bind: lr, label: learning rate, style: "c2 dotted"}
    - val_acc                  # a bare path: comma text (host.set_series), or a series subtree
  log_y: true                  # or a state path / computed expression read each frame
  legend: top                  # top | right | none
  x_label: step
  x_time: utc                  # optional: x is Unix seconds, shown as times (utc | local)
  cursor: play.t               # a vertical play-head at this x
  pick: play.seek              # a click writes the nearest x here, then on: runs
  on: seek
  height: 160                  # px (the default)
```

- **A series** is a subtree with `y` and any of `x`, `lo` and `hi` (a band about the line, one value
  for each y), `label` and `style`, or a key holding comma-separated numbers (its y; its x is 0, 1,
  2, ...). Each series has its own x, so a loss logged every 10 steps and a held-out loss every 100
  share one axis. An empty or unreadable item (`nan`, `""`) is a gap: the line breaks there. A
  `series:` entry's `label` and `style` win over the subtree's own.
- **`style`** is space- or comma-separated: a line (`solid`, the default; `dashed`, `dotted`,
  `points`), a colour slot (`c0`..`c7`, so a train curve and its held-out twin can share one), or
  `#rrggbb`. Without a slot a series takes its place in the list. The slots are a fixed order of
  eight colour-blind-checked hues, stepped for light and dark windows, and a series past the eighth
  is drawn muted rather than cycling.
- **`log_y`**: a y <= 0 is dropped (a gap), and so is a band point whose `hi` is <= 0; a band `lo`
  <= 0 reaches the axis' bottom. The ticks are whole decades when the curves span one or more.
- **`x_time`** makes the x axis time: every x (the series', the markers', the cursor's and a
  pick's) is Unix seconds, shown in `utc` or the `local` zone. It is also a flag (`true` is
  `utc`), `none`, or a state path or computed expression read each frame whose value says which.
  Without it x is plain numbers, as before. The ticks fall on a nice step for the span (1, 5, 10,
  15 or 30 seconds or minutes; 1, 2, 3, 6 or 12 hours; a day; a week, from Monday; 1, 2, 3 or 6
  months; years) in the axis' zone. Under a day a tick reads `14:30` (`14:30:15` under a minute)
  and one at midnight its date (`Dec 08`); daily ticks read `Mon 08` over ten days or less, else
  `Dec 08`; a month `Dec 2026`, a year `2026`. Names are English whatever the locale. Hovering reads
  out the time under the pointer (`Dec 08 14:32 UTC`), and a terminal's heading prints the range:

```text
Requests a second (14:00..15:00 UTC)
all: [_               =              #] 3 (1..3)
cursor: Dec 08 14:45 UTC
```

  A range within one day is two times; over two days or less, dates and times
  (`Dec 07 15:00..Dec 08 15:00 UTC`); beyond, dates (`Nov 09..Dec 08 UTC`), with the years over
  180 days. The heading leaves `x_label` out (the times name the axis); ImGui still draws it under
  the axis. The local zone is named by its abbreviation (`CST`), or its offset (`UTC+05:30`)
  where the system has none.
- **Markers** (`<bind>.m.<j>`): an x, a label and a kind, `best`, `elbow`, `plateau` or `note`
  (the default; another kind warns). Each is a vertical rule (solid for best, dashed for elbow,
  dotted for the others) with its label at the top.
- **ImGui** draws the axes and their ticks, the bands under the lines, the markers and the cursor,
  and a legend for two or more series: clicking an entry hides or shows its series (the backend
  keeps which, per chart). Hovering shows a crosshair and each shown series at its point nearest
  the pointer, with its band. The canvas is the widget's item, so `tooltip:` and `on_click:` attach
  to it.
- **A terminal** (FTXUI, tvision; any backend without a chart of its own) prints a heading with the
  x range (the time range on a time axis), one 32-column sparkline for each series on the shared axes (a space where a column has
  no finite value), its newest value and its range, then a line for each marker and the cursor:

```text
Loss (log y; step 0..4000)
train:    [#       *       +       =      =] 0.08 (0.08..2)
held-out: [#                              +] 0.15 (0.15..2.1)
best: x=3000 held-out min
cursor: x=2500
```

The core parses a series only when its text changes, so a chart costs a string compare a frame
while its data is still.

A `heatmap:` widget draws a grid of cells: each one's value as a colour from a ramp, with an
optional text, corner mark and tooltip. Hovering and clicking report the cell. Use it for a
confusion matrix, an adjacency or quality matrix, or a schedule grid. A document can check for it
with `(has? "heatmap")`. The cells come from a subtree at `bind`:

```yaml
- heatmap: Link quality
  bind: links                  # the subtree (below)
  ramp: [[0, "#c0392b"], [12.5, "#e6a23c"], [25, "#27ae60"]]
  cell_size: 28                # px, each cell's side (the default)
  gap: 2                       # px between cells (the default)
  labels: {rows: true, cols: true}   # draw the subtree's labels (the default); `labels: false`
  legend: bottom               # none (the default) | bottom | right
  mark_color: "#ffffff"        # a marked cell's corner triangle (the default)
  tooltip: "{row_label} to {col_label}: {v}"   # else each cell's tip
  on_click: (state-set "view.pair" (get-attr event "row"))
  pick: sel                    # a click writes sel.row, sel.col, then sel = "row,col"
  on: (state-set "view.open" "1")              # after the pick's writes
```

- **The subtree** holds `rows` and `cols`, and `cells.<r>.<c>` with `v` (the value), `text` (drawn
  on the cell), `mark` (truthy: a small triangle in the cell's top-right corner) and `tip`. A cell
  with no children is its value alone (`cells.0.1: 12.5`). A cell with no value (empty, `nan`, or
  absent: a matrix's diagonal) is drawn empty, in the frame colour. `row_labels` and `col_labels`
  are optional: children `row_labels.<i>`, or comma-separated text (`a,b,c`). A side past 256
  cells draws its first 256 and warns.
- **`ramp:`** is a list of `[value, colour]` stops, sorted by value, each colour `"#rrggbb"`,
  `"#rgb"`, `c0` to `c7` or `[r, g, b]` (0 to 1), as §5.26 reads one. Between two stops the colour is mixed in proportion. Below the
  first and above the last it is that end stop's colour (clamped). With no ramp every value is one
  grey. The core colours the cells, so every backend shows the same colours.
- **The tooltip** for the hovered cell is the document's `tooltip:` with the cell's tokens filled
  in: `{row}`, `{col}`, `{v}` (six significant digits; empty with no value), `{text}`,
  `{row_label}`, `{col_label}` and `{mark}` (1 or 0). One that is an expression after that is
  computed on the read lane (`(state-get "links.detail.{row}.{col}")`). With no `tooltip:` it is
  the cell's `tip`, and a cell with neither has none.
- **`on_click:` and `on_hover:`** run per cell: a click on a cell, or each frame the pointer is
  over one. Their program gets the cell as `event`: `row` and `col` (numbers), `v` (a number, or
  nil with no value), `text`, `row_label`, `col_label` and `mark` (1 or 0), as
  `(get-attr event "row")`. A gap between cells is no cell. `on_hover_end:` is the widget's, with no
  `event`.
- **`pick:`** writes a clicked cell to `<pick>.row` and `<pick>.col`, then `"row,col"` to `<pick>`
  itself, so one key's watcher sees both. Then `on:` runs, with the cell as `event`. The cell
  `<pick>` names is outlined. Without `pick:`, `on:` never runs (the loader warns): use `on_click:`.
- **It reads the subtree only when something in it was written.** A write at or under `bind`, or
  to one of its ancestors' own values, moves the read lane's write generation for it. Until one
  does, a frame reads nothing but the pick's two keys. A subtree reached through a `link:` hole is
  read every frame, because a write to the link's target is signalled under the target's path.
  `HeatmapSpec::revision` moves with each read, so a backend can keep what it derives from the
  cells until then.
- **ImGui** draws the column labels centred above their columns (cut to a cell's width), the row
  labels right-aligned at the left, the cells and their text (black or white, whichever reads on
  the cell), the marks, an outline round the picked cell and a fainter one round the hovered cell,
  and the legend: the ramp as a bar with its stops' values, under the grid (as wide as it, at
  least 120 px) or at its right (as tall as it, the high values up). The whole widget is one item,
  so the tooltip attaches to it.
- **A terminal** (FTXUI, tvision) draws each cell as columns on the ramp's colour, as wide as the
  widest text (2 to 8), one column apart when `gap` > 0, and one row tall. A mark ends the cell in
  `◥` (`*` without block glyphs) in the mark's colour, a cell with no value is a dim `·`, and the
  picked cell's text is bold and underlined. The legend is a bar of colour under the grid with the
  stops' values below it (a terminal has no room beside it, so `right` draws there too). The
  pointer's cell is the hovered one, with its tooltip on the tooltip line. With a `pick:` or an
  `on_click:`, the heatmap takes focus (Tab, a click). The arrows move a cursor cell, drawn
  inverted, which is then the hovered one, and Enter or Space clicks it. Without its colours (the
  cells and the bar are coloured spaces, the bar drawn here as `█`), the test's 2 x 2 heatmap
  with a ramp from 0 to 20, a marked "ok" cell and a cell with no value is:

```text
Links
   x   y
a     ok◥
b      ·
  ████████████████
  0      10     20
```

- **Any other backend** prints the label, a line of column labels, then a line for each row: its
  label and each cell's text (else its value), `*` after a marked one and `.` for no value. With a
  legend, a last line lists the stops (`legend: 0 #c0392b, 12.5 #e6a23c, 25 #27ae60`).

A `settings:` widget edits every key under a state subtree, so a panel of settings needs no
widget per key. Each key's editor comes from its metadata: the comment and properties a binding
writes on its keys (`cvc/state/state_key_meta.h`'s `access`, `unit`, `min` and `max`, and
`cvc/core/param_table.h`'s `type`, `choices` and `default`). A document checks for it with
`(has? "settings")`.

```yaml
- settings: Tuning             # the label, drawn above it ("" or type: settings for none)
  root: sim                    # a state path, or a list of them
  filter: ["nav.*", "-nav.debug*"]   # optional: keys whose path under the root matches
  groups:                      # optional: the order and names of the branches
    - nav: Navigation
    - world: {title: The world, help: what it is made of, open: true}
    - plant                    # only its place in the order
  search: true                 # a search box (its text kept at tree.<id>.search)
  readouts: false              # leave out the read-only keys (default true)
  open: true                   # every group open at first (default false)
  commit: release              # sliders write once, at the release (default live)
  on: tuned                    # after each committed write and each reset
```

- **The editor a key gets**, in this order:
  - a read-out (its value and unit) for a read-only node or `access: telemetry`;
  - a combo for `choices` (comma-separated);
  - for a `type` (`param_table`'s):
    - a checkbox for `bool`;
    - an integer for `int`;
    - a number for `number`;
    - a text field for anything else.
  - Without a `type`, a key with a `unit`, or with a `min` and a `max`, is a number:
    - `state_key_meta` stores a unit of `""` (a count or a flag) as no unit, so with no unit it is
      a checkbox over 0..1 and an integer otherwise;
    - a unit of `tick` is an integer, shown as ticks;
    - any other unit is a number, its unit shown after it (a ratio, `1`, shows none).
  - A number whose value is not a number, and a key with neither a type nor a range, is a text
    field.
- **The editors**:
  - An integer or a number with a `min` and a `max` is a slider over that range. The range is a
    recommendation: ctrl+click an ImGui slider to type any value.
  - The slider moves by ratio when the key's `scale` property is `log`, or when the range is
    positive and spans 100x or more (`scale: linear` says not).
  - Without a range it is a drag field (ImGui) or a text field (a terminal).
  - A text field is applied on Enter; leaving it without one puts the value back.
  - A value the key's kind does not take (a word for a number) is not written, and warns once.
- **Groups.** Each branch under the root is a group:
  - in ImGui a collapsing header, and a tree node below that;
  - at each level the keys come first, in name order (a header has no end, so a key drawn after
    one would read as under it), then the branches;
  - `groups:` lists branches (`a.b` for a nested one) to put first among their siblings, in its
    order, with a `title`, a `help` (the header's tooltip; else the branch's comment) and `open`;
  - the rest follow in name order, under their names;
  - a branch with nothing shown under it is left out, and a hidden node with everything under it.
  - With several roots each root is a group of its own (a root that is one key is a row), and
    the paths below start with the root as written (`nav.vehicle.vmax`).
- **`filter:`** patterns match a key's path under the root:
  - a pattern with `*`, `?` or `[...]` is a glob (`*` crosses dots), any other a substring;
  - a key passes when it matches none of the patterns that start with `-` and, if there are
    others, one of them.
- **The search box** narrows the list by words in a key's path or description, in any case; a
  `-word` leaves out what has it.
- **While a search narrows the list**, or a filter with a pattern that picks keys (one not
  starting with `-`), every group is drawn open, so no match hides in a closed one. A filter of
  `-` patterns only leaves keys out: `open:` and `groups:` decide which groups start open, and
  each opens and closes by hand.
- **Reset.** A key whose value is not its default shows a reset, which writes the default back.
  - The default is the key's `default` property, else the value the editor first saw it hold.
  - A group with such keys shows a "reset all", which puts back each key under it.
  - A read-out has no reset.
- **The tooltip**, on a key's name and editor: its path, its description (the comment, else `doc`),
  its unit, the recommended range, its default, and when a change applies (from `access`:
  `knob` live, `build` when next built, `command` an input, `telemetry` read-only).
- **Writes** go through the path every bound widget's do: a slider writes as it moves (once at
  the release with `commit: release`), the other editors on their commit, and `on:` runs after
  the commit, so the key's watchers and `on:` handlers see the new value.
- **It reads its subtree again only when something under a root is written**: a value, a comment,
  a property, a key added or taken away (the tree root's change signal, counted per root), or the
  search changes. An editor at rest reads no state. A key reached through a link is read, but a
  write to the link's target is not seen until something under the root changes.
  - It lists at most 2000 keys and 32 levels, warning once when it cuts a subtree there.
- **ImGui** draws each key as a row: its name, its editor from 42% of the width to the reset's
  place, and the reset. A header's "reset all" sits at the right of its line.
- **A terminal** (FTXUI, tvision; any backend without its own) draws a flat list of its own
  widgets:
  - each group is a `[title]` line, a renamed one by its title and the rest by their paths, with
    a `reset all` button while a key under it can be reset;
  - each key is its editor, labelled with its path under the root, with a `reset` button beside a
    changed one.

```text
name: [alpha]
speed: 3 m/s
[Navigation]
[ reset all ]
nav.mode: < b >
[x] nav.on
nav.vmax ██████▏              12.5 m/s
[ reset ]
[world]
world.seed █▎                   7
```

Two keys from the C++ side, described the way a binding describes its own:

```cpp
const cvc::state_key_meta kSim[] = {
    {"vmax", "knob", "m/s", 0.5, 40.0, "the top speed"},
    {"gain", "knob", "1", 0.01, 10.0, "the steering gain"},   // 1000x: a slider by ratio
};
cvc::describe_state_keys(app, "sim", kSim);
// settings: with root: sim shows a slider for each, with its unit, range and description.
```

A `spinner:` widget says something is under way when there is no amount to show (a request, a
search). The host turns it by its own frame clock (`Runtime::frame_clock`), not by state, so it keeps
moving while the document's programs are parked: a program waiting on `http-get` still has a
turning spinner beside it, in every backend and in the single-threaded browser pages (§10.2).
Show it while the work runs with `visible_when`:

```yaml
- spinner: Signing in...
  visible_when: (= (state-get "ui.busy") "1")
- spinner:                                # the label from state, or a computed expression
  bind: (string.join (list "Loading" (state-get "feed.name")) " ")
- spinner: Working
  glyphs: ascii                           # | / - \ rather than braille dots
```

- The label is the widget's key, or `bind:` (a state path, or a computed expression, read-lane
  rules: `string.join`, not `str-concat`) when it has one; a bare `- spinner` has none.
- Disabled (`enabled_when` falsy, or `disabled_when` truthy), it stands still, greyed where the
  backend greys.
- The terminal backends (FTXUI, tvision) draw ten braille dots a second (`⠋⠙⠹⠸⠼⠴⠦⠧⠇⠏`), then
  the label. `glyphs: ascii` turns `| / - \` instead, as they do by themselves on the Linux console
  and on a `dumb` or `vt*` terminal, which have no braille (`Backend::unicode_glyphs`). ImGui draws
  a turning arc, a text line high, one turn a second, so it needs no glyph from the font (the browser
  build's is ASCII).
- A snapshot reads frame `f` at `f / fps` (`ari snapshot`: `--fps`, default 20; arigl's fixed
  clock: 1/30 s a frame), so `--frames 3` shows the spinner one step on from `--frames 1`.

A backend advertises `Capabilities{windows, menubar, mouse, keyboard, color, glsl,
view_embed, owns_loop, terminal, bitmap, kitty, sixel, item_groups, clipboard, fullscreen,
fullscreen_view}`
([`backend.h`](../inc/cvc/ariadne/backend.h)). A document's `requires:` and `(has? ...)`
read them through capability tokens ([§5.7](#57-requires-and-has--what-a-document-needs-from-its-host)).
`owns_loop` distinguishes a **host-pumped**
backend (the app runs the loop and calls in per frame) from a **framework-owned** one
(the backend runs its own loop).

Three backends ship:

- **`cvc::gl::ImGuiBackend`**
  ([`inc/cvc/gl/ariadne/ImGuiBackend.h`](../inc/cvc/gl/ariadne/ImGuiBackend.h)) — ImGui
  over a VTK view, the **only** place Ariadne touches ImGui or VTK. It is inert without
  `CVC_ENABLE_IMGUI`. Its caps are all-true except `owns_loop = false` (host-pumped).
  Its `install()` sets the VTK view's overlay draw callback to call `Runtime::render()`
  — that single line is the entire coupling between Ariadne and VTK's render pass, and
  it lives in the backend, not the core.
- **`cvc::ariadne::FtxuiBackend`**
  ([`inc/cvc/ariadne/ftxui_backend.h`](../inc/cvc/ariadne/ftxui_backend.h)) — the
  `owns_loop = true` counterpart that draws the same tree in a terminal, through FTXUI
  (optional: without FTXUI it is an inert stub and `available()` is false). It is
  immediate-mode over FTXUI's DOM, like ImGui: every walk rebuilds the Element tree, each
  leaf records its on-screen box, and the backend keeps only the interaction state (focus,
  pressed item, open menu or combo, in-progress text and slider edits, window placement).
  So the whole tree is interactive:
  - **keyboard** — Tab / Shift-Tab (or Up / Down) move focus; Enter / Space activate;
    Left / Right step a slider or cycle a combo or radio; text fields edit in place; Esc
    reverts an edit or closes a popup; F10 opens the menu bar. An `autofocus:` widget has focus
    when it appears, and Enter in a form's text field presses its `default: true` button
    (§5.10).
  - **mouse** — click to focus or activate, pick a radio's option, drag a slider, drag a
    window by its title bar, click `[x]` to close it or `[↑]` to maximize it (§5.9), click a menu
    title to open it.
  - **windows** (`caps.windows = true`) — free, z-ordered, raised on focus (and when picked in the
    Windows menu or maximized, §5.9), placed from
    `pos:`/`size:` or the persisted `tree.<id>.geometry`; a drag persists back (§11.4). A
    window stops at the screen's edge and scrolls what does not fit (§5.8).
  - **graphics** — `draw_image` paints a raster published with `set_image`, and
    `set_background` puts one behind everything. Where the terminal speaks a pixel protocol
    the picture is real pixels (see *Pixel graphics* below); everywhere else it is
    half-block cells (two pixels per cell, 24-bit colour; a luminance ramp on a colourless
    terminal).
  - **custom widgets** — `register_widget(type, fn)` draws a custom type with the
    backend's own primitives, as `ImGuiBackend::register_widget` does. `stream_view` is
    one: `register_stream_view_widget(backend, app)`
    ([`stream/stream_view.h`](../inc/cvc/ariadne/stream/stream_view.h)) shows a live
    video stream's frames through `set_image` / `draw_image`. It uses the same per-widget
    frame puller as the ImGui `stream_view`, which follows token switches and reopened
    streams. A compressed codec needs a decoder from the host; `arigl` adds cvcGL's JPEG
    one for `mjpeg`. `ari` and `arigl --terminal` both register it. With no live stream,
    it shows whatever still image is published under the stream's name (`--image`).
    Its `size:` is a width (`size: 320`, the height following each frame's aspect) or a box
    (`size: [320, 240]`). In a box each frame is fitted inside it with its shape kept, and
    ImGui fills the spare space with black bars, so a tile stays one size whatever a camera
    sends: a portrait phone shows whole, not squashed. A camera captured with `jpeg:#t`
    keeps its own aspect within the capture's `w` x `h`, a budget turned to the camera's
    orientation (a portrait phone at 320x240 sends 240x320).

  Commit edges match the ImGui backend: discrete widgets commit on the edit, a
  mouse-dragged slider reports each move and commits on release (arrow-key steps commit at
  once), a text field commits on Enter or when focus leaves it. Authored px convert to cells by a nominal cell
  size (`Options::cell_px_w/h`, 8 × 16), and reported geometry converts back, so a layout
  persisted under one backend holds under the other. Grid seams drag: a row split's
  panes and a `resizable` table's columns resize with the mouse (a `type: table`'s too,
  whose sortable headers are Tab stops: Enter or Space sorts); a row split persists
  its pane sizes to `tree.<id>.tracks` and a resizable table its column widths to
  `tree.<id>.columns` (§11.4; *Grid sizes* in §7.1). What a terminal cannot do it
  degrades: no GLSL, no `view_embed`, no scene (`AppRuntime` drops a `scene:` with a
  warning). `render_to_string` + `feed(TermEvent)` drive it headless (that is how
  `ariadne_ftxui_test` tests it); `run()` owns a real terminal.

  **Pixel graphics** ([`term_graphics.h`](../inc/cvc/ariadne/term_graphics.h)).
  `Options::image_color` is `Auto`, `Kitty`, `Sixel`, `Iterm`, `Color` (half-blocks) or
  `Mono`.
  `Auto` takes the best the terminal has, else half-blocks:
  - **Kitty** (kitty, Ghostty, WezTerm, Konsole). Each image is sent once, out of band,
    after the frame that first draws it (`a=T,U=1,f=24,q=2`, chunked base64), and is
    shown through **Unicode placeholder** cells (U+10EEEE with row and column diacritics,
    in a 24-bit foreground that names the image). The placeholders are ordinary cells, so
    a window or menu drawn over an image hides exactly the cells it covers, and FTXUI's
    full repaint redraws them for free. An image is sent again only when its pixels
    change (a republished identical frame is not), and deleted (`a=d,d=I`) once no frame
    draws it. A changed picture goes to a second image id, and the placeholders switch to
    it at the next frame, once it has fully arrived. Re-sending under the id the cells
    show makes the terminal drop that image for the whole transfer, so a scene that
    changes every frame would never appear. A placement addresses 297 rows and columns,
    so a bigger image goes as tiles.
  - **Sixel** (xterm -ti vt340, foot, mlterm, WezTerm, Windows Terminal). A bitmap is
    drawn after each repaint, because the repaint covers it, inside synchronized-output
    marks (`CSI ? 2026`). It is clipped to the cells nothing covers: the image node draws
    half-blocks underneath, and a pass after the whole frame keeps the cells still showing
    them, sent as one bitmap per rectangle. Colours go to a fixed 6 × 7 × 6 cube (fewer
    where the terminal reports fewer registers) with an ordered dither.
  - **Iterm** (iTerm2's inline images: WezTerm, iTerm2, mintty, xterm.js's image addon).
    Like Sixel, but each rectangle is a JPEG in an OSC 1337 escape that names its cells
    (`width=` / `height=`, `doNotMoveCursor=1`), and the terminal scales it to them, so the
    cell size need not be known. `Auto` picks it, after Kitty and Sixel, when
    `$TERM_PROGRAM` names such a terminal (`gfx::iterm_terminal`: WezTerm, iTerm2, mintty)
    and stdout is a tty, off Windows. A page with xterm.js's image addon asks for it
    (`--graphics iterm`), as arigl_term's does; `ari.html` has the addon, and its page config's
    flags ask (docs/CVCGL_WASM.md, "Pictures in pixels"). There `--graphics sixel` works too:
    the page measures the cell size and passes `--cell-size`.
  - **Detection.** `run()` asks the terminal before FTXUI takes it over, because FTXUI's
    input parser has no APC case and a late kitty reply would arrive as typed text: on
    `/dev/tty` in raw mode it sends a kitty query, `CSI 16 t` (the cell size in pixels)
    and DA1, whose reply ends the exchange. Sixel is DA1's feature 4 (FTXUI's own DA1
    exchange is merged in), and a Sixel terminal is asked its register count
    (XTSMGRAPHICS). The cell size comes from `TIOCGWINSZ` where the tty reports pixels,
    else `CSI 16 t`, and is re-read every frame, so a font-size change follows. A host
    that probed already, or a headless driver, calls `set_terminal_graphics`.
  - **Units.** `cell_px_w/h` (8 × 16) stays the layout unit, so persisted geometry stays
    portable. The real cell size only sets the raster: an image covering `c × r` cells is
    drawn from `c × cw` by `r × ch` pixels (`image_raster`), and its rows follow the real
    cell's shape. Kitty images over `max_image_pixels` (default 1 Mi) are sent scaled
    down, and the terminal scales them back up.
  - **Headless.** `render_to_string` lays out the placeholders or underlay, and
    `take_graphics()` returns the bytes `run()` would write after that frame
    (`release_graphics()`: the deletions it sends on exit).
  - **Limits.** Hosted mode (the tvision desktop) always draws half-blocks, because
    tvision owns the output. No probe runs on Windows or in the browser, so `Auto` there is
    half-blocks (`Kitty`, `Sixel` and `Iterm` can still be asked for). On Windows a console
    program reaches its terminal through ConPTY,
    which decides what gets through: Windows Terminal's (1.22 and later) passes Sixel on,
    and `arigl --terminal --graphics sixel --cell-size WxH` draws real pixels there. The
    ConPTY WezTerm 20240203 bundles, and the one in Windows itself, drop kitty's APC and
    Sixel's DCS; they forward an iTerm2 image as it comes but redraw cells later on their
    own, so a full-screen program's image lands at the wrong place and is painted over.
    So kitty graphics need a terminal on Linux or macOS. Inside tmux the probe
    gets no kitty reply, so it falls back too (tmux passthrough is not wired). A Sixel
    bitmap never covers the screen's last row (a terminal that moves the cursor below a
    bitmap would scroll), and where its last six-pixel band would reach a covered row it
    stops short, so up to five pixel rows show the half-blocks.
- **`cvc::ariadne::TvisionBackend`**
  ([`inc/cvc/ariadne/tvision_backend.h`](../inc/cvc/ariadne/tvision_backend.h)) — the
  native-desktop terminal backend (roadmap §16.5 row 5). Turbo Vision owns the terminal
  and draws the chrome itself: movable, resizable, overlapping windows with close and
  zoom boxes (a window's `closable:` and `resizable:` decide its close box and resize corner,
  §5.9), a pull-down menu bar, a status line, and its own keys (F10 for the menu bar, F6
  for the next window, Alt-X to quit, Ctrl-F5 to move or resize the window from the keyboard:
  the arrows move it, Shift and the arrows resize it, Return keeps it, Escape puts it back).
  The windows' *contents* are the FTXUI backend's: a `TvisionBackend` is an
  `FtxuiBackend` in hosted mode (`Options::hosted`), which lays each window body out
  offscreen for tvision to draw and takes that window's input in its own cells. So both
  terminal backends share one widget engine, focus and commit rule, and the hosted mode
  is open to any host with its own chrome. Built behind `CVC_ARIADNE_TVISION` (the flag
  the roadmap keeps for tvision's Borland-derived licensing) when tvision, ncursesw and
  FTXUI are found; `ari run --backend tvision` runs it. In a browser build it needs no
  ncurses: cvcpkg's wasm tvision carries a browser console (see *In the browser* below).

Because the core is backend-neutral, the same document renders through any backend. A
document that needs something only some hosts have says so in `requires:`, or asks with
`(has? ...)` and degrades itself
([§5.7](#57-requires-and-has--what-a-document-needs-from-its-host)); the core does not
substitute widgets on its own.

---

## 5. Documents and the `.ari` schema

An `.ari` file is a YAML document. `load_file` / `load_string` parse it via `load_node`
([`loader.cpp`](../src/cvc/ariadne/loader.cpp)) into a `LoadResult`
([`inc/cvc/ariadne/loader.h`](../inc/cvc/ariadne/loader.h)):

- a `Widget root` (a Group) — the retained tree;
- a parsed `Scene`, `Meta`, `customs`, and `channels` + `lint` config;
- and **verbatim-captured** script strings: `init_script`, `on_tick_script`,
  `on_key_script`, `on_pointer_script`, `on_signal_script`.

**The loader is state-free.** It captures structure and script *text*; it never touches
`cvc::state` and never runs the DSL. The host runs the scripts (§9). This separation is
why the same `LoadResult` can be driven by different hosts.

The structure a document may have, every key and the values it takes, is the `.ari` schema
([`src/cvc/ariadne/schema/ari.v1.schema.json`](../src/cvc/ariadne/schema/ari.v1.schema.json)).
The loader stays lenient, loading what it understands, but a build with the validator checks
every document against the schema as it loads and warns about each place that breaks it (§14).
What each block means, and when it acts, is [`ARIADNE_SPEC.md`](ARIADNE_SPEC.md) §8.

### 5.1 Top-level keys

The built-in top-level keys (`is_builtin_block`,
[`loader.cpp`](../src/cvc/ariadne/loader.cpp)) are:

```
meta  menubar  windows  overlays  root (alias: children)  scene  customs  requires
state  init  on_tick  on_key  on_pointer  on_signal  keys  units  import  channels  lint
args  windows_menu  tests  functions  data  assets  scenes  prototypes  clock  menu_collapse
notifications  context_menu  main_window  front  contributes  dsl
```

`dsl:` says how the document's program blocks are written: `sexp`, the default, or `clew`
([CLEW.md](CLEW.md#in-an-ari-document)). A text tagged `!clew` is clew in any document.
`ari fmt --to clew` or `--to sexp` converts a document's programs in place, and `ari fmt` alone
writes them again in their own dialect ([CLEW.md](CLEW.md#converting-a-file)).

`state:` is the document's starting values, written just before `init:` runs (§5.3).
`tests:` is read only by `ari test` and `arigl test` (§13). `clock:` is the tray's clock (§5.22).
`menu_collapse:` says when the menu bar's menus fold into one (§5.23). `notifications:` shows
the tray's bell or not (§5.24). `assets:` and
`scenes:` are §5.18's shared meshes and scenes of their own. `context_menu:` adds the document's
own items to the context menu over the main view (§5.30). `main_window:` says what the window
shows behind every window, `front:` names the application in the main view, and `contributes:`
adds a document's settings pages to the document that loads it (§5.31).

Any **other** top-level key is dispatched to a parser registered via
`register_ari_block`, or, if none is registered, ignored: a document authored for a newer build
still loads the parts an older build understands. It is not silent, though: the schema check
(§14) warns about a key that is neither the schema's nor a registered block, unless the
document declares the block in `customs:` (`- block: <name>`). The blocks the scripting hosts
and the relay read (`python:`, `wasm:`, `server:`, `relay:`, `world:`) are in the schema.

### 5.2 `meta:` and the `min_libcvc` gate

`parse_meta` ([`loader.cpp`](../src/cvc/ariadne/loader.cpp)) reads `name`,
`author`, `description`, `version`, and `min_libcvc`. The version gate is checked
**first**, before anything else in the document
(`load_node`, [`loader.cpp`](../src/cvc/ariadne/loader.cpp)): if the running libcvc is older
than `min_libcvc`, the load **fails with no tree** (major.minor.patch compare, ignoring
`-pre` / `+build` suffixes; `version_at_least`,
[`loader.cpp`](../src/cvc/ariadne/loader.cpp)). A missing `min_libcvc` only warns. A
fragment pulled in by `load:` carries its own `meta` and is gated independently
(`read_fragment`), as a document opened in a `mounts:` slot (§6.8) is: a `load:` fragment too
new for this build warns and is an empty group, and a `mounts:` entry is refused when it opens.
`schema` is the `.ari` schema version the document is written to (default 1,
`kAriSchemaVersion`); one this build does not have is refused at the same point, the same way
(§14.1). `test_only: true` marks a library only a test run imports (§6.2, §13).

```yaml
meta:
  name: convoy-console
  version: 1.4.0
  min_libcvc: 0.42.0      # refuse to load on an older runtime
```

### 5.3 `init:`, `state:` and the resident handlers

**`state:`** gives keys their starting values without a program. It is a map of state paths to
literal values, which the host writes under the document's prefix (`seed_state`) just before
`init:` runs. So `init:` reads them and may override them, and, like an `init:` seed, they win
over a widget's `def:`.

```yaml
state:
  run:
    world: data
    crop: 600
    paused: 0
  view.camera: follow        # a key may hold dots
  /app.theme: dark           # a leading / is the app root (§7.1)
```

writes what `init: (begin (state-set "run.world" "data") (state-set "run.crop" "600") ...)`
wrote, without the program:

- **Keys.** A map's keys are path segments, joined by dots, and a key may hold dots itself. Only a
  top-level key may start with `/`.
- **Values.** A value is written as it is spelled: `paused: 0` writes `0`, and `ready: true` writes
  `true`. A list of scalars is joined by commas (`[1, 2, 3]` writes `1,2,3`, as a position key
  holds it), and a key with nothing after it writes the empty string. Anything else, and a key
  that is not a path (`a..b`), is left out with a warning; a key given twice warns, and the later
  value is used.
- **When.** Like `init:`, it is written on every load and reload. A `load:`ed module's `state:` is
  written at its mount's sub-prefix just before the module's `init:` (§12), and again when the
  module is restarted (§5.25). A `mounts:` entry's is written the same way, as it opens (§6.8).

`init`, `on_tick`, `on_key`, `on_pointer`, and `on_signal` are scalar `state_exec` strings
the loader only *captures*. The host wires them:

- **`init_script`** runs **once** at load time, at the document prefix, via `run_init`.
  Because it runs first, an `init:` seed such as `(state-set "demo.n" 3)` wins over a
  widget's `def:` default for the same key.
- **`on_tick` / `on_key` / `on_pointer`** become the resident processes of §2.3, fed
  events through `Runtime::post_input`.
- **`on_signal`** becomes the signal resident (§2.3), fed through `Runtime::post_signal`.
  Declaring it **takes the signal over**, like a POSIX handler: `post_signal` returns true
  and the host skips the default action, so the program decides what an interrupt means.
  With no `on_signal`, Ctrl-C closes the app. The terminal loop also force-quits on three
  Ctrl-Cs within two seconds, so a handler that never quits cannot trap the user. Signals
  sent to the process reach it too (`source: "os"`) when the host collects them —
  `FtxuiBackend::RunOptions` has the hooks, and `ari` wires SIGTERM, SIGHUP, SIGINT,
  SIGQUIT and SIGUSR1/2 to them.

  ```yaml
  on_signal: |
    (if (= (state-get "app.quit_armed") "1")
        (quit)                                   # a host verb: `ari` registers it
        (begin (state-set "app.quit_armed" "1")
               (state-set "app.status" "Ctrl-C again to quit")))
  ```
- **`keys:`** names the document's **rebindable** key actions
  ([`keys.h`](../inc/cvc/ariadne/keys.h)): each has a label, its default key or keys, and an
  `on:` (a program, or a host event). A binding's keys live in a state key, `keys.<id>`
  (seeded from the defaults), and `Runtime::post_input` runs its `on:` on a key down that
  matches one of them, in the next drain, as a button's runs. Key names compare whoever
  spells them (`canonical_key`: SDL's `Left Shift` and VTK's `Shift_L` are one key). An
  `on_key:` still sees every key, besides.

  ```yaml
  keys:
    next:
      label: Next item
      key: [Right, PageDown]
      on: (state-set "item" (+ (int (state-get "item")) 1))
  ```

  `AppRuntime` lists every binding, the document's and the host's (`set_host_keys`), in a
  **Controls** window it puts in the document: closed until `tree.ariadne_keys.open` is set
  (arigl's *Settings > Controls...*, for a document with a scene), a row per binding with its keys
  and a **Change** button.
  Every key a host acts on is such a binding, in the state tree beside what reads it. arigl's:

  | binding | state key (under the scene prefix) | default |
  |---|---|---|
  | the camera's move keys, Orbit / fly, Free the mouse, Reset the view | `viewers.main.camera.keys.<action>` | W A S D (the arrows too), Space, Left Ctrl, Left Shift, Tab, Escape, H (Home too) |
  | the avatar's walk keys (conference mode) | `viewers.main.avatar.keys.<action>` | W or Up, S or Down, A or Left, D or Right |

  A host's pointer and camera settings (`set_host_mouse`, a `MouseControls`) go above the keys,
  bound where its camera reads them: arigl's are `viewers.main.camera.settings.mouse_look`
  (*Drag to look* or *Mouse look*), `primary_drag_steers` (in a room: *Drag the floor to face
  it*), `mouse_sensitivity`, `invert_pitch` and `invert_yaw`, and *Camera distance*, the
  camera's `orbit.distance` (the wheel changes it too), shown only in Orbit (Fly, Track and Map
  have no orbit distance; `MouseControls::distance_when`) and on a log scale from 0.5 m to 50 km
  (`distance_log`), since framing a world sets it in kilometres; a room keeps 1.5-40 m. Under
  mouse look a click on the scene
  captures the pointer and the mouse turns the view with no button held, until *Free the mouse*
  (Escape; in a browser, Escape always ends its pointer lock). In a browser the page takes its
  pointer lock inside that press itself (the cursor goes, and the view keeps turning past the
  screen's edge), asking for the mouse's raw motion where the browser has it: a press on a
  window is the UI's, judged by where the press lands against the windows the overlay drew
  last frame (`CameraController::setUiRegions`), so a quick move onto a window and a click
  there never takes the pointer. Fly (Tab) is a spectator camera, and it moves as a Quake
  spectator does (`CameraController.h`, reimplemented from a behavioural spec of ezQuake's
  spectator movement): the mouse turns the view at once with the pointer captured; W A S D move
  along it (pitch included; strafing level), Space and Left Ctrl along the world's up, Left Shift
  four times faster. The eye has a velocity: it reaches the move speed in about 0.15 s and glides
  to a stop in about 0.4 s when the keys come up (`settings.fly_accelerate`, 10 a second;
  `settings.fly_friction`, 6), a diagonal goes up to 1.25 times faster, and a key tapped between
  two frames still nudges it. Speeds are per second of wall time (arigl's camera moves by the
  time between frames, not its nominal 1 / 120 s step), stepped at no more than 1 / 77 s, so the
  flight is the same at any frame rate. Framing a scene sets the move speed to an eighth of its
  diagonal a second, at most 10 m/s (it was the eighth alone: 212 m/s over terrain_lab's world);
  the wheel scales it in Fly. Orbit's first-person mouse look moves the same way. In a browser the toggle key's own keydown takes the pointer
  lock, where the browser grants it; until it holds, a drag turns the view and a bare move of the
  cursor does not, and after Escape a click on the scene takes it again. In Orbit (and Map) the
  same keys and the arrows slide the view across the ground, the same share of the view a second
  at any zoom, and Space / Left Ctrl zoom out / in (`settings.orbit_keys`; off in a room, where
  they walk your avatar). H or Home resets the view to the one the scene opened with, framing
  what the scene draws now (`CameraController::resetView`; a write to the camera's `home` key
  does it from a button). The wheel's zoom glides
  to where its notches put it (`settings.zoom_tau`, 0.15 s; 0 zooms at once on each notch). In drag to look, a click on the floor turns your avatar to
  face it and a drag on the floor keeps it facing the point under the pointer, a mouse's or a
  finger's (`CameraController::setPrimaryDragSteers`); the right button, or two fingers, turns
  the view. In conference mode under mouse look the avatar faces where the camera aims,
  standing or walking, and walks that way. Either way it turns every frame on your screen, and
  the relay hears each turn (at most 20 intents a second, a key at once) and shows it to
  everyone else. The camera looks past the avatar's
  right shoulder at a point 4 m ahead of it (at most a third of the camera's distance), so the
  crosshair marks where you aim, downrange. In either look
  the ground is the camera's floor (`orbit.floor.*`): looking up slides the eye in along its line
  of sight rather than under the ground, and an eye that comes inside the avatar hides it.
  `$CVC_ARIGL_LOOK=mouse` (the browser page's `?look=mouse`) starts in mouse look. A touch
  screen keeps dragging. In a browser arigl draws a frame per display refresh (it yields to the
  page until the next animation frame; `$CVC_ARIGL_YIELD=timeout`, the page's `?yield=timeout`,
  yields on a 0 ms timer instead, which judders on a fast screen).

  A row's Change writes the binding's id to
  `tree.ariadne_keys.capture`; while the window is open the next key down becomes its key
  (Escape keeps the old one; the comma key is stored as `Comma`), and no handler sees that key.
  Closing the window drops a capture still waiting. In the terminal every key goes to the
  capture, Tab and Return included. A group with an `id`, like each of those rows, scopes its
  children's identities as a window does, so every row's Change is its own.

  **A menu item's key** (SH19c, ARIADNE_SHELL.md 4.7): `key: <id>` on an action item names one of
  its document's `keys:` bindings. The item shows the binding's key as it is now (after a change in
  Controls too) and, with no `on:` of its own, runs the binding's `on:` when picked. In a mounted
  application the key itself is live as a module's `keys:` are (§6.3): while that application has
  the focus and holds `delegate.keys`. A key the document that loads it binds (the shell's Ctrl+Q)
  or a backend keeps (F10, Shift+F10, Menu, Escape) never reaches it: the item shows it dimmed, in
  parentheses, and opening the application warns once ("its key 'Ctrl+Q' for 'stop' is the
  document's that loads it; it never reaches it"). Without `delegate.keys` every key of its shows
  that way.

  ```yaml
  keys:
    new_post: { label: New post, key: Ctrl+N, on: (state-set "ui.cmd" "compose") }
  menubar:
    - menu: Posts
      items:
        - menu_item: New post
          key: new_post            # shows Ctrl+N; picking it runs the binding's on:
  ```

  Documents a host loads in turn share its prefix, so a new document's `keys:` defaults replace
  what an earlier document left at the same `keys.<id>`; a reload of the same file keeps the
  keys the user chose. A new document also starts its layout afresh
  (`Runtime::forget_layout`, `Backend::reset_layout`): each window's first frame takes its own
  `pos:` and `size:`, not the last document's window of the same id. An authored `pos:` is
  measured from the work area, below a main menu bar.

A small, complete document (mirroring `nav_compute.ari`). A widget is a map whose
**first key is its type** and whose value is its label (`slider_int: "N"`), with the
widget's fields as sibling keys; copy the shipped components (§6.5) for the exact keys
each type takes:

```yaml
meta: { name: hello, version: 0.1.0, min_libcvc: 4.0.9 }
menubar:
  - menu: File
    items:
      - menu_item: Quit
        on: quit                          # a bare name: a host Runtime::on handler
windows:
  - window: Controls
    id: controls
    children:
      - slider_int: "N"
        bind: demo.n
        lo: 1
        hi: 100
      - text: "N x 2"                     # renders "N x 2: <value>"
        bind: (* 2 (int (state-get "demo.n")))   # a computed bind, read lane
      - button: Bump
        on: (state-set "demo.n" (+ (int (state-get "demo.n")) 1))   # a program, action lane
state: { demo: { n: 10, frames: 0 } }   # starting values (§5.3)
on_tick: (state-set "demo.frames" (+ (int (state-get "demo.frames")) 1))
```

A choice of a few values is a `combo:` (a drop-down) or a `radio:` (every option shown, stacked;
`radio_row:` side by side). Both take `options:` (a list, or a computed expression), an
optional parallel `values:` (the key then stores `values[i]`, not the label), `def:` and an
optional `on:` run after each pick:

```yaml
      - radio_row: Samples
        bind: volren.supersample
        options: [Off, 2x, 4x]
        values: [0, 2, 4]
        on: (state-set "demo.dirty" 1)
```

A backend with no radio buttons draws a radio as a combo.

**Tabs.** A `tabs:` widget is a tab bar bound to a key. Over its `children:` it is a tab container:
each child is one tab, titled by its `tab:` (else its `label:`, else its place), and only the
selected tab's subtree is drawn under the bar. Over `options:` alone (with `values:`, as a radio
takes them) it is a bar and nothing more, a switch. `bind:` holds the selected tab's title (or its
value); a write to the key from anywhere selects that tab, and `on:` runs after the user picks
one. Without `bind:` the selection is kept at `tree.<id>.tab`.

```yaml
      - type: tabs
        id: side_panel
        bind: grid.panel                  # Probe | Point classes | Segmentation
        children:
          - { type: group, tab: Probe, children: [ ... ] }
          - { type: group, tab: Point classes, children: [ ... ] }
          - { type: group, tab: Segmentation, children: [ ... ] }
      - tabs: View                        # VolumeGridRover's view switch
        bind: grid.view
        options: [XY, XZ, ZY]
        values: [xy, xz, zy]
```

**Lists.** A `list:` shows the rows of a state array, as `repeat:` counts it: the row count at
`bind:` and row `i`'s fields at `<bind>.<i>.<field>` (what `host.set_table` and
`state-from-json` write). Each row shows its `field:` (`name` by default); a click selects it,
writing its index to `current:` (default `<bind>.current`, `-1` for none) and running `on:`.
`add: true` gives an Add button that appends a row, its fields from `new_item:` (`{n}` in a value
is the row's number from 1), and selects it; `remove: true` gives a Remove button that deletes the
selected row, moving the rows after it up (their whole subtrees). `on_add:` and `on_remove:` run
after an edit, `rows:` (6) is how many rows show at once.

```yaml
      - list: Point classes
        bind: grid.classes
        add: true
        remove: true
        new_item: { name: "class {n}", color: "1,0,0", radius: 2 }
```

A backend with no tab bar draws `tabs:` as a row of radio buttons, and one with no list draws a
`list:` as stacked radio buttons with the two buttons under them, so a terminal host shows both.
(`tabs_list_test`, `cvcgl_imgui_tabs_list`.)

**Tables.** A `type: table` is one grid: a header row of `columns:` over `rows:` rows of `cells:`.
A click on a column's header sorts by that column, and the columns' seams drag. Every row is a
row of the same grid (one ImGui table, one FTXUI gridbox), so a column dragged on any row moves
in every row, the header's too, where a header grid over a `repeat:` of grid rows is a grid a
row, and a drag resizes one of them.

```yaml
      - type: table
        id: results                       # the table's id: its widths persist in tree.results.columns
        bind: search.sort                 # where the sort is kept; default tree.<id>.sort
        on: (state-set "req.search" "1")  # runs after the user changes the sort (not on load)
        rows: (state-get "search.count")  # how many rows: a count, as repeat: takes one
        resizable: true                   # the default: the columns' seams drag
        fill: true                        # optional: the rest of its window, both ways
        borders: { show: inner }          # optional, as a grid layout's borders:
        columns:                          # one entry per column
          - { label: "", width: 64 }                # no sort: key: its header does not sort
          - { label: name, width: 232, sort: name }
          - { label: version, width: 144, sort: version }
          - { label: size, width: 80, sort: size }
        cells:                            # the row template: one widget per column, {i} the row
          - type: button
            label: Open
            on: (state-set "nav.open" (state-get "search.res.packages.{i}.name"))
          - text: ""
            bind: search.res.packages.{i}.name
          - text: ""
            bind: search.res.packages.{i}.version
          - text: ""
            bind: search.res.packages.{i}.size_text
```

- **Columns.** `label:` is the header's text. `width:` takes what a `col_widths` entry takes:
  px, `"N%"` (a share of the spare width), or nothing for the width of the content. `sort:` is
  the key a click on the header sorts by; a column without one does not sort, and a click on its
  header does nothing. A column may be its label alone (`columns: [name, size]`).
- **Cells.** `cells:` has one widget per column, the template of every row: `{i}` in it is the
  row, from 0, as in a `repeat:`'s copies, and each row is drawn under its own id. A cell whose
  `visible_when:` is false is drawn empty and keeps its place, so the cells after it stay under
  their headers (a grid's hidden child takes no cell, and the cells after it move up one). With
  fewer cells than columns, the rest of each row is empty; extra cells are dropped. Both are a
  load warning. A cell has no `repeat:` of its own: `rows:` repeats them. A table's own
  `on_click:`, `on_hover:` and `tooltip:` do nothing: put them on its cells.
- **The sort** is a string at `bind:` (else at `tree.<id>.sort`, as tabs keep `tree.<id>.tab`):
  `""` for none, `"name"` for ascending by `name`, `"-name"` for descending. A click on a
  sortable header makes it that column ascending, or descending when it was already that column
  ascending. The click writes the key and then runs `on:`, so `on:` sees the new sort; a write
  from anywhere else changes what the header shows, and runs no `on:`. The sorted column's
  header shows ` ▲` (ascending) or ` ▼` (descending) after its label (` ^` / ` v` on a terminal
  with no such glyphs).
- **Where it sorts.** The format is the one cvcpkg's `/v1/search` takes as `sort=`, so a table
  over paged results passes the key straight through: `on:` asks for the first page again, and
  the request sends `sort=` + `(state-get "search.sort")`. A table over rows a document holds
  whole sorts them itself, with `collections.sort-by` (docs/STATE_EXEC_DEVELOPER_GUIDE.md, the
  stdlib), in `on:` and wherever the rows arrive:

  ```yaml
  - type: table
    id: builds
    bind: pkg.builds_sort
    rows: (state-get "pkg.view")          # the sorted rows' count
    on: (let ((s (state-get "pkg.builds_sort")))
          (let ((desc (string.starts-with s "-")))
            (state-set-tree "pkg.view"
              (collections.sort-by (json-parse (state-get "pkg.builds_json"))
                                   (if desc (string.substring s 1) s) desc))))
    columns: [{ label: version, sort: version }, { label: built, sort: built }]
    cells:
      - text: ""
        bind: pkg.view.{i}.version
      - text: ""
        bind: pkg.view.{i}.built
  ```

  With no sort (`""`) the key names no field, every key is missing, and the rows keep their
  order. A cell's `{i}` can't go in a YAML flow map (`{ text: "", bind: pkg.view.{i}.version }`
  is a parse error): write the cells as block maps.
- **Paged, cached, with a pager.** The shipped `paged_table` component (§6.5,
  `cvc://components/paged_table.ari`) does the rest for any document. Its functions sort rows
  the document holds by the table's sort and page them into `T.rows.<i>` (`table-set-rows`,
  `table-show`; `table-resort` is a header's `on:`), and keep a server's pages in an LRU page
  cache with a time to live (`table-cache-get`, `table-cache-put`, `table-cache-drop`). Its
  `paged_table` unit is
  the document's own `type: table` (its `table` slot) over a Prev / Next pager. A header click or
  a page turn of 10 rows costs about 400 to 600 steps of an `on:` action's 5000, whatever the
  total: the sort, the JSON and the state writes are native, and each row shown adds about 10.
- **Filling its window.** `fill: true` makes a table take the rest of its window, as a
  viewport's `fill:` does, so a window the user makes bigger (or maximizes) shows more of it:
  - *Across*, its px columns are their widths at the least and share the width past those out in
    proportion to them, so a wider window widens every column. A table with `"N%"` columns gives
    the spare width to those instead, as it always does, and a column with no width keeps its
    content's. A seam's drag moves the columns on either side of it, and what persists is their
    widths at the least, so the table is as wide as before in a window that fits it.
  - *Down*, in a window with a height of its own (a `size:`, one the user gave it, or maximized),
    its rows' area runs down to what the window draws after the table, blank past the last row,
    so a pager under it stays at the window's bottom. It is measured on the frame before, as a
    text view's `height: 0` is, and settles in a frame.
  - **The rows that fit** are written to `tree.<id>.fit` after each frame (an int, observed only
    when it changes): how many rows of the table's cells fit under its header. A window that fits
    its content has no more room than the table takes, and there it is 0. A document's page can
    follow it, so the rows fill the window: `paged_table`'s `(table-fit T FIT DEFAULT)` sets
    `T.page_size` to `FIT`, or to `DEFAULT` where it is 0 (§6.5).
  - In a window that fits its content, a filling table is the size it is without `fill:`.
  (`ariadne_runtime_test` `AriadneTable.FillWritesTheRowsThatFit`, `ariadne_ftxui_test`
  `ATableFillsItsWindow`.)
- **Its id.** A table's widths persist as a resizable grid's do (*Grid sizes* in §7.1), under
  its id: its `id:`, else its label (`table: Results`), else one made from where it sits in the
  document, which moves when the document above it changes. Give a table an `id:`.
- **Inside a `repeat:`**, the outer index reaches the table's own keys (`id:`, `bind:`, `rows:`,
  its headers), not its cells: their `{i}` is the row.
- **Rows don't resize.** Only the columns have seams. ImGui's tables size a row to its tallest
  cell and have no drag for a row's height, and a terminal's rows are lines of text, one cell
  high, so a row's height is what its cells need on every backend. (A row split,
  `layout: { row_heights, resizable }`, is a stack of panes, not a table's rows.)
- **Backends.** The ImGui backend draws the header as ImGui's own header row (`TableHeader`:
  lit under the pointer). The FTXUI and tvision backends draw a header in bold; a sortable one
  is a stop in Tab order, and a click on it, or Enter or Space while it has focus, sorts by it.
  Any other backend draws each header as a line of text (`Backend::table_header`'s default).
  (`ariadne_runtime_test` `AriadneTable.*`, `ariadne_ftxui_test` `*Table*`.)

**Columns from state.** A table whose columns are known only at run time (a run collection's
world parameters and metrics, a query's fields) takes them from state: `columns: {bind: <key>}`
and `cells: {bind: <key>}`. The document names the keys; whatever fills them (a view class, a
program, a data decoder) writes the columns and the cells, and the table follows them each frame.

```yaml
      - type: table
        id: runs
        rows: (state-get "runs.table.count")
        columns: { bind: runs.table.columns }   # column j: runs.table.columns.<j>
        cells: { bind: runs.table.cells }       # row i, column j: runs.table.cells.<i>.<j>
        select: single
        row_key: runs.table.keys.{i}
        on_activate: (open-run (get-attr event "key"))
```

```text
runs.table.columns.0.label = world      runs.table.cells.0.0 = 3f2a91
runs.table.columns.0.width = 96         runs.table.cells.0.1 = 0.82
runs.table.columns.1.label = success    runs.table.cells.1.0 = 77c0de
runs.table.columns.1.sort  = success    runs.table.cells.1.1 = 0.64
```

- **The columns** are `<key>.0`, `<key>.1`, ... up to the first index that is not there. Each has
  a `label`, a `width` (what a `col_widths` entry takes: px, `"N%"`, `auto`) and a `sort`, as a
  column in the document has; a column with no `label` child is labelled with its own value, so
  `(state-set "cols.0" "name")` makes a column. With no `<key>.0` the table draws nothing (the
  collection is not read yet), and says nothing.
- **The cells** are text: row `i`, column `j` is the text at `<key>.<i>.<j>`, as a `text: ""`
  with that `bind:` draws it, and a cell with nothing there is empty. A cell that needs a widget
  (a button, a colour) belongs in a table whose columns the document knows.
- **Everything else is as it is.** `rows:`, the sort (`bind:`, `tree.<id>.sort`, and a click on a
  header with a `sort` writing it), `select:`, `selection:`, `row_key:`, `on_select:`,
  `on_activate:`, `context_menu:`, `fill:` and the widths at `tree.<id>.columns` work as they do
  for a table the document spells out.
- **When the columns change** (another count, a label, a width), the next frame draws the new
  columns as a new grid: no backend applies the widths it kept for the old ones. The widths that
  persist at `tree.<id>.columns` are kept with the labels they were drawn for, at
  `tree.<id>.column_labels` (one a line); widths drawn for other labels are dropped, and the new
  columns start at their own `width`. So a collection with other parameters never gets the last
  one's widths, and the same collection opened again gets the widths the user gave it.
- **Mixed** (`columns: {bind}` with a `cells:` list, or a `columns:` list with `cells: {bind}`)
  is a load warning, and draws what it can: column `j` with the list's cell `j` (empty past the
  list's end), or the document's columns with the cells from state.
- **Inside a `repeat:`**, the outer `{i}` reaches both keys (`columns: {bind: views.{i}.cols}`).

(`ariadne_runtime_test` `AriadneTableFromState.*`, `ariadne_ftxui_test`
`ATableTakesItsColumnsAndCellsFromState`, `ariadne_loader_test` `TableFromState`.)

**Selecting rows.** A table's rows select when it has a `select:`, and take a double-click and a
menu of their own (the data browser's datasets, a process table's processes):

```yaml
      - type: table
        id: datasets
        rows: (state-get "app.data.count")
        select: multi                     # none (the default), single or multi
        selection: app.current            # where it is kept; default tree.<id>.selected
        row_key: app.data.{i}.name        # what names row {i} there; default its index
        on_select: (show-dataset (get-attr event "key"))
        on_activate: (open-dataset (get-attr event "key"))   # a double-click, or Enter
        context_menu:
          - { menu_item: Close, on: (close-dataset (get-attr event "key")) }
        columns: [name, kind]
        cells:
          - text: ""
            bind: app.data.{i}.name
          - text: ""
            bind: app.data.{i}.kind
```

- **The selection** is text at `selection:`: the selected row's key, or with `multi` each
  selected row's key on a line of its own (`""` for none), so `(state-get "app.current")` is the
  dataset's name with one row selected, and `(string.split (state-get "app.current") "\n")` the
  list. A row's key is its `row_key:`, read as a cell's `bind:` is with `{i}` the row; give one,
  or a re-sort leaves the selection on the row that moved into the old index. A `selection:`
  alone makes the table `single`. A write to the key from anywhere is what the rows show, and
  runs no `on_select:`.
- **A click** on a row, anywhere a cell's widget does not take the click itself (its text, its
  empty space, not a button), selects that row alone. With `multi`, Ctrl+click toggles one row and
  Shift+click takes the rows from the last one clicked (Ctrl+Shift adds them); with `single`,
  Ctrl+click on the selected row clears the selection. A change writes the key, then queues
  `on_select:`. A double-click, or Enter on the row with the focus, queues `on_activate:`, which a
  table may have with `select: none` too.
- **Its menu**, a `context_menu:` (§5.30), is over the whole table. Asked for on a row that is not
  selected, it selects that row alone first, so its items act on what is selected.
- **`event`**: `on_select:`, `on_activate:` and the menu's items get the row: `row` (its index;
  `-1` for none) and `key`. The menu's row is the one it was asked for on, else the first
  selected one shown.
- **Backends.** ImGui draws a selected row lit across every column (one `Selectable` spanning the
  columns, under the row's cells, as tall as its tallest cell). FTXUI and tvision draw it
  inverted; each row is a stop in Tab order, marked in a gutter column while it has the focus, and
  Up and Down move the focus and the selection a row (Shift extends it), Space selects, and a
  second click within half a second is a double-click. Any other backend draws a checkbox ahead of
  each row's first cell (`Backend::begin_table_row`'s default). (`ariadne_runtime_test`
  `AriadneTableSelect.*`, `ariadne_ftxui_test` `*Row*`, `cvcgl_imgui_tree_table`.)

**Trees.** A `type: tree` shows the children of a state key as nodes, each opening onto its own
children: the data browser's datasets and their items, the dev tools' state inspector.

```yaml
      - type: tree
        id: browser
        bind: app.data                    # the root: its children are the top nodes
        field: name                       # what a node shows: its child `name`, else its name
        depth: 2                          # datasets and their items, no deeper (0: all)
        rows: 12                          # a scrolling box 12 lines tall (0: as tall as it is)
        empty: No datasets
        selection: app.current            # default tree.<id>.selected; select: single by default
        on_select: (show-dataset (get-attr event "path"))
        on_activate: (open-dataset (get-attr event "path"))
        on_expand: (list-items (get-attr event "path"))   # a node opened: fill it in
        context_menu:
          - { menu_item: Close, on: (close-dataset (get-attr event "path")) }
```

- **Nodes.** The root's children, and each node's, in name order, as `repeat: {children: key}`
  enumerates them. A node's key is its path under the root (`volumes.head`); `field:`'s child is
  no node of the tree. `bind: /` is the app's root, the whole state.
- **Lazy.** Only an open node's children are listed; a closed node's are counted, to know whether
  it opens, and never read. The open nodes' keys are at `tree.<id>.expanded`, one a line (a
  document may seed it to open some). Opening a node writes it there and then runs
  `on_expand:`, before the next frame lists the node's children, so a document can fill a node in
  when it opens (a directory's listing): give the node a placeholder child (`loading: 1`) so that
  it shows as one that opens, and replace it.
- **Selection** is a table's: `select:` (`single` by default, `multi`, `none`), the keys one a
  line at `selection:`, else `tree.<id>.selected`; Shift's range is the nodes shown between. A
  click on a branch's mark opens or closes it, a click on its text selects it.
- **`event`**: `on_expand:`, `on_select:`, `on_activate:` and the menu's items get the node:
  `key`, `path` (its state path as the document names it, the bind and the key: `state-get`
  takes it), `name` and `depth` (0 for a child of the root; `-1` for none).
- **Backends.** ImGui draws its tree nodes (an arrow opening a branch, the selected nodes lit, its
  keyboard navigation moving the selection). FTXUI and tvision draw a line a node, a branch marked
  ▸ or ▾ (`+` / `-` without the glyphs), the selected nodes inverted: Up and Down move the focus
  and the selection, Right opens a node or goes to its first child, Left closes it or goes to its
  parent, Space selects (Ctrl toggles), Enter activates. Any other backend draws a button a node
  (`Backend::tree`'s default): a click selects it, and on a branch already selected opens or
  closes it. At most 10000 nodes show. (`ariadne_runtime_test` `AriadneTree.*`,
  `ariadne_ftxui_test` `*Tree*`, `cvcgl_imgui_tree_table`;
  [`examples/ariadne/documents/data_browser.ari`](../examples/ariadne/documents/data_browser.ari).)

### 5.4 `scene:` sources and custom node types

A `scene:` node's `type:` is a built-in (`geometry`, `volume`, `volren`, `volslice`,
`group`) or a custom type a host registered with `register_scene_node_type`
([`scene_realize.h`](../inc/cvc/gl/ariadne/scene_realize.h)). cvcGL bundles its custom
types behind one call, `register_cvcgl_extensions`
([`extensions.h`](../inc/cvc/gl/ariadne/extensions.h)), which both `ariadne_hello` and
`AriRuntime` (so pycvc hosts) make: `forest_trees`, `wave_sea`, `cloud_sky`,
`generated_world` (terrain_lab's world, [`world_nodes.h`](../inc/cvc/gl/ariadne/world_nodes.h)),
`volume_slice` (one axis-aligned plane of a volume, below), `volume_grid` (VolumeGridRover: three
such planes with point classes, below), `contour_lab` (planar contours and the surfaces the contour
tiler builds through them, below), `molecule` (a molecule drawn as ball-and-stick, spheres, sticks
or a cartoon, below), `water` (its sea, lakes and ponds as the
GPU FFT ocean, below), `weather` (the scene's storms, below), `ribbon` and `draped_link` (lines
drawn from data, below), `nav_swarm` and `swarm_layer` (a swarm of navigating vehicles and
what of it is drawn, below), and — on a libcvc built with `CVC_ENABLE_LIBIGL` — `mesh_lab` and
`fe_lab`. Keys the built-in parser
does not know land in the node's `props`, which a custom realizer reads. So does a `source:` the
built-ins have no field for, `{ state: <key> }` or `{ stream: <token> }`, as written. A
`source: { data }` node is drawn as a data node (§5.17) unless its type was registered with
`NodeTypeOptions::reads_data`, which hands the node to its realizer instead. Most realizers
**seed** state keys from them (`forest.*` for `forest_trees`, the node's own subtree for
`mesh_lab` / `fe_lab`), so a document's prop is the starting value a bound component then
edits live. A document that cannot run without a custom type says so
in `customs:` (`- node: mesh_lab` with `required: true`), and a host that checks
(`verify_scene_customs`, as `ariadne_hello` does) refuses it up front on a build that
lacks the type. Each of these types has its entry in the `.ari` schema, `n_<type>`, which lists
its own keys, so a misspelt key on a `water` node is found as on a built-in one; a host's own
type can have one too (§14.5).

**Primitives.** Besides `source: { plane: { size } }` and `source: { heightfield: {...} }`,
a geometry node can draw `source: { box: { size: [x, y, z] } }` (or `{ box: <edge> }`), a
box centred on the origin, and `source: { sphere: { radius } }` (or `{ sphere: <radius> }`).
A heightfield is the world's own `cvc::height_field`: the node draws its mesh (each cell split
south-west to north-east), a body on it collides with the same triangles, and a custom node
standing on it (`ground:` in `forest_trees`, `wave_sea`, `cloud_sky`) samples the triangle under
each point.

**Transforms.** A node's `transform: { position, rotation, scale }` places it in its parent's
frame (the scene's, for a top-level node). Each key is optional:

```yaml
- node: crate
  source: { box: 1 }
  transform: { position: [4, 0, 0.5], rotation: [0, 0, 30], scale: 2 }
```

- `position` is `[x, y, z]`, in the parent's units.
- `rotation` is `[rx, ry, rz]` in degrees, about the parent's axes and applied in that order: x
  first, then y, then z. As a matrix on column vectors it is R = Rz(rz) Ry(ry) Rx(rx). Read the
  other way, it is a turn of rz about z, then ry about the turned y, then rx about the twice-turned
  x: the heading, pitch and roll of a vehicle's `pose` (below), in degrees here rather than
  radians. A positive angle turns counter-clockwise seen from the axis's positive end, so
  `rotation: [0, 0, 90]` takes +x to +y.
- `scale` is one number (uniform) or `[sx, sy, sz]`, along the node's own axes, before the
  rotation: a point p of the node lands at position + R S p, so `scale: [4, 1, 1]` with
  `rotation: [0, 0, 30]` is a shape stretched along its own x and then turned. This is how glTF,
  USD and X3D compose a node, how a view entry's `transform:` (§5.18) does, and how the physics
  world shapes a body.

A running scene keeps each node's pose in keys under its path (`graphics.root.children.<node>`
for a top-level one): `position`, `rotation` and `scale` as comma-separated numbers, in the units
and order above, and `matrix`, the whole transform as 16 numbers, row-major. A program, a script
or a host moves a node by writing them, and each keeps the others: a new `rotation` keeps the
scale (0, or below 0, included) and a new `scale` keeps the rotation. Writing `matrix` sets the
pose exactly, so an outside simulation or an importer can give any orientation without Euler
angles (a vehicle's `pose` takes the same `matrix`). A `rotation` or `scale` written after it
keeps the rest of that matrix: its columns' lengths as the scale (the last negative when it
mirrors) and what is left as the rotation. A `position`, `rotation` or `scale` that is not three
numbers joined by commas, or a `matrix` that is not 16, is ignored.

**Repeated nodes.** `repeat:` on a node makes it a template, drawn as copies beside one another,
as a widget's `repeat:` draws its instances (§6.5). A pool of markers sized by a list in state is
one node:

```yaml
scene:
  nodes:
    - node: marker_{i}
      repeat: markers            # the count: a key holding it (a list's node holds its length)
      source: { sphere: 0.5 }
      tags: [markers]
      visible: markers.{i}.on
      casts_shadow: false
      children:
        - node: ring
          source: { box: 0.2 }
```

- **The count** is a whole number (`repeat: 4`), a state key holding one (`repeat: markers`,
  resolved as `visible:` is), or a read-lane expression (`repeat: (length (state-get "l"))`),
  counted as a widget's is. A key that holds no number counts 0. The most is 4096.
- **Each copy** is the template with `{i}`, its 0-based index, filled in: in its id (`marker_0`,
  `marker_1`, ...), its `visible:` bind, its tags, its `source:` (a file, an asset, a dataset and
  its item), its `material: { texture }` (an image, or a live texture's `stream:`), its clips'
  bound offsets, its `on_pick:`, every string in its props (a custom type's keys), and its children's. An id without `{i}` gets `_{i}`. A copy keeps the
  template's `transform:`, `tags:`, `visible:`, material, `shader:` and children.
- **The count is live.** At each frame `tick_scene` counts every repeated node again and adds or
  removes copies to match, the last copies going first, without a reload. A copy that goes takes
  with it what it brought: its node, its view tags (§5.18), its `visible:` and clip bindings and
  a custom type's per-frame ticks.
- **Placing copies.** A copy is a node like any other, so a program, a script or a host moves it
  through its own keys: `graphics.root.children.marker_3.position` holds `x,y,z`, and `rotation`
  (degrees) and `scale` sit beside it. A copy made when the count grows starts at the pose those
  keys hold when they hold one, so a program may write a new marker's count and its position in
  the same step. Otherwise it starts at the template's `transform:`.
- **Nesting.** Copies of a node under a group are the group's children. A repeated node inside a
  repeated node counts its own copies in each copy of the outer, but `{i}` there is its own index,
  not the outer's (the loader warns, as for widgets).
- **Not on copies:** `body:` and `world:`. The scene's physics world and its worlds are built once,
  from the nodes the document declares, so the loader drops them from a repeated node and its
  children, with a warning.

A host that runs the document (`AriRuntime`, so `arigl`, `arigl-web`, `ariglx` and pycvc's hosts,
and `TerminalScene`) counts an expression on the document's read lane
(`SceneAdapter::set_count_fn`, `Runtime::eval_count`). A host calling `realize_scene` itself passes
`RealizeOptions::count`. Without one a number or a key still counts, and an expression draws no
copies and warns.

**Animations.** `animations:` in a scene moves its nodes, or writes state keys, along keyframes over
the scene clock:

```yaml
scene:
  animations:
    - animation: door_open        # its keys: animations.door_open.time / .playing / .speed
      tracks:
        - node: door
          key: rotation
          interpolation: smooth
          keys: [[0, [0, 0, 0]], [1.5, [0, 0, 95]], [2, [0, 0, 90]]]
    - animation: beacon
      loop: true                  # false (the default) | true | pingpong
      tracks:
        - { node: beacon, key: color, keys: [[0, [1, 0.2, 0]], [0.5, [1, 0.8, 0]], [1, [1, 0.2, 0]]] }
        - { state: beacon.level, keys: [[0, 0], [0.5, 1], [1, 0]] }
    - animation: wave
      loop: pingpong
      autoplay: false             # waits for animations.wave.playing
      speed: 0.5
      tracks:
        - { node: flag, key: position, keys: [[0, [0, 0, 0]], [1, [0, 0, 0.4]]] }
        - { node: post_3/flag, key: scale, keys: [[0, [1, 1, 1]], [1, [1.5, 1.5, 1.5]]] }
```

- **A track** moves one thing along its `keys:`, a list of `[seconds, value]`:
  - `node: <id>` with `key: position`, `rotation` (degrees about x, then y, then z), `scale` or
    `color` (each three numbers), `opacity` (0..1) or `visible` (shown above 0.5). The id names
    every node with it, so `flag` moves each `repeat:` copy's flag and each prototype instance's;
    a path, `post_3/flag`, names the flag under `post_3` alone.
  - `state: <path>`, resolved as a bind is: the value written there, a number or numbers joined by
    commas, for a widget, a program or a node's `visible:` to read.
  - `interpolation:` `linear` (the default), `step` (each key's value until the next) or `smooth`
    (a curve through every key, easing in and out at the first and last). Rotation interpolates
    each angle on its own, so `[0, 0, 0]` to `[0, 0, 360]` is a whole turn.
  - Before its first key a track holds the first value, after its last the last.
- **A model's own clip.** `{ node: robot, clip: walk }` plays a clip of the model the node
  draws, the glTF, FBX or Collada file its `source:` names: at the animation's time `t` the node
  draws the model posed `t` seconds into the clip. That is the file's own animation: its nodes'
  translation, rotation and scale keys, its skins (each vertex following its bones) and its morph
  targets' weights.
  - `clip:` is the clip's name, or its number (`"0"` the first).
  - An animation with no `duration:` lasts as long as its longest clip. `loop:`, `speed:`, the
    keys and a script's seek and pause work as for any track.
  - The model is posed on the CPU each frame and its points are written into the node's mesh in
    place, the node's `fit:` kept. Normals follow, from the file's own.
  - A clip the model does not have, or a node with no model file, warns at realize, naming the
    clips the model has.
  - The node's mesh must be its file's: a node drawn as an LOD ladder, or with a `model:` in place
    of its own geometry, is left as it is, with a note in the log.
- **An animation** runs as long as its latest key (`duration:` sets it longer), then stops
  (`loop: false`), starts over (`true`) or turns back (`pingpong`). `speed:` is seconds of
  animation a second of the clock; below 0 it plays backwards. `autoplay: false` waits.
- **Its keys** under the scene's prefix: `animations.<id>.time` (seconds into it), `.playing`
  (`1` or `0`) and `.speed`. The animation writes them as it plays and reads them every frame, so a
  program seeks with `(state-set "animations.door_open.time" "0")`, plays and pauses with
  `.playing`, and changes `.speed`. An animation that stopped at its end and is played again starts
  over.
- **The clock.** A scene with an animation runs on the scene clock, as `clock: {}` would make it,
  so `sim_transport.ari`'s Paused and Speed pause and slow its animations with everything else. At
  realize every animation sets what it moves to where it starts, playing or not.
- **One writer a key.** Physics poses a body's node every step and a `visible:` bind writes its
  node's visibility every frame, so an animation of either is overwritten: animate a node without
  a body, and the visibility of one without a `visible:`.

**Picking a node.** `on_pick:` on a node is an action, a program or a bare name for a host
handler, that runs when a press in an `input: pick` viewport lands on the node, or on a
descendant without an `on_pick:` of its own. It gets the pick's fields in `event`, as the
viewport's `on_pick:` does, and runs in the document's scope. The press's drags and release run
it too, wherever they land (§5.18, Picking):

```yaml
scene:
  nodes:
    - node: crate_{i}
      repeat: 4
      source: { box: 1 }
      on_pick: (if (= (get-attr event "phase") "down") (state-set "selected" "crate_{i}"))
```

**Textures.** `material: { texture: <uri> }` drapes an image over a geometry node through its
mesh's UVs. UV (0, 0) is the image's bottom-left corner. A `source: { data }` city's terrain wears
its bundle's `satellite.png` this way, north up (§5.17). A `plane` spans its image once, UV (0, 0)
at its -x, -y corner, as a heightfield does.

**Live textures.** `material: { texture: { stream: <name> } }` is a texture fed by a stream while
the scene runs. A sim on a worker, a Python host or a relay's server paints a raster, and the
node shows each part it repaints:

```yaml
scene:
  nodes:
    - node: city
      source: { data: austin }
      material: { texture: { stream: fog.tint } }   # a mirror path, here a relay's namespace
    - node: board
      source: { plane: { size: 4 } }
      material: { texture: { stream: streams.board } }   # a stream token
```

- **What wears it.** Any node that draws a mesh with UVs: a geometry node (a file, an asset, a
  primitive, a heightfield or a generated terrain), a custom type whose realizer returns a
  `GeometryNode`, and a `source: { data }` node's terrain, with UVs over the terrain's extent as
  its aerial image has. A group, which draws no mesh, warns. `material: { uv }` orients it.
- **The name** is a stream token (`streams.board`), or a state path holding a raster mirror
  (below). Each is looked for as written and resolved against the document's prefix, as a bind
  is. The node looks for it every frame until it is live, so the producer may start before or
  after the scene, and again after the stream closes.
- **Rasters, a part at a time.** A raster stream's frames (codec `rgba8.patch`) are the
  rectangles that changed and their pixels, with a key frame (the whole raster) now and then. The
  texture aliases a canvas the frames draw into:
  - the first frame, and one after a gap, uploads the texture whole;
  - every other frame uploads only its rectangles (`glTexSubImage2D`), and a frame with nothing
    new uploads nothing;
  - a consumer that subscribes late, or misses a frame, catches up from the frames the raster keeps
    in state (below).
- **Other streams.** A raw video stream (`rgba8`, a camera's) shows each new frame whole.

**Producing a raster.** `cvc::ariadne::stream::raster_stream`
([`stream/raster.h`](../inc/cvc/ariadne/stream/raster.h)) holds an RGBA8 raster:
- Paint it with `fill(rect, rgba)`, `paint(image, x, y)`,
  `paint_grid(values, gw, gh, x, y, colormap, lo, hi, alpha)`, or by writing `pixels()` and then
  calling `mark(rect)`.
  - `paint_grid` colours a float grid, one pixel a value, through mesh_ops' colour maps
    (`viridis`, `magma`, `plasma`, `inferno`, `turbo`, `jet`, `parula`, `gray`). A NaN is
    transparent.
- `publish()` sends what was painted since the last one, as one frame, and `publish_key()` sends
  the whole raster.
- A key frame goes out:
  - on the first publish;
  - every `key_every` frames (30);
  - on the first publish after a subscriber joins.
- Its frames are kept in state at its token: `.w`, `.h`, `.codec`, the last key frame in
  `.key`, the last 8 frames in `.ring.<n % 8>`, and their number in `.frame`, written last.
  `mirror:` names a second path to keep them under.

The same producer, three ways:
- **C++:** `raster_stream::open(app, { id, root_path, w, h, key_every, mirror })`.
- **Python:**
  - `pycvc.raster_open(app, id, w, h[, key_every, mirror])` (positional; `key_every` 30, no
    mirror by default) returns a `RasterStream`. It
    has `fill`, `paint_grid(array2d, x, y, colormap, lo, hi, alpha)`, `pixels()` (a writable
    (h, w, 4) view), `mark`, `publish`, `publish_key`, `subscribe` and `token`.
  - On a host, `host.open_raster(id, w, h, mirror=None)`.
- **A document:** the stream verbs carry the raster verbs too (action and resident lanes):

  | Verb | Does |
  |---|---|
  | `(raster-open (dict "id" "tint" "w" 256 "h" 256 "mirror" "fog.tint" "key_every" 30))` | opens it, or hands back the one already open under that token; the mirror path resolves as a bind does, through the document's holes |
  | `(raster-fill R (list x y w h) (list r g b a))` | paints a rectangle one colour (0–255) |
  | `(raster-grid R (list x y w h) values (dict "colormap" "turbo" "lo" 0 "hi" 1 "alpha" 160))` | paints `w × h` numbers through a colour map |
  | `(raster-paint R picture (list x y) (dict "over" #t))` | paints a picture from its encoded bytes (below) with its top-left at x y; returns `{ok w h}`, its size |
  | `(raster-publish R)` | sends what was painted, as a frame; returns its number (0: nothing) |
  | `(raster-key R)` | sends a key frame now |
  | `(raster-close R)` | closes it |

- **A picture's bytes.** `raster-paint` takes the bytes of a PNG or a JPEG, as a reply's `body`
  brings them: `(http-get URL)` of a map server's picture, for one. The format comes from the
  bytes' signature, not a name, so a URL with no picture's extension
  (`.../wms.cgi?...&FORMAT=image/png`) is no different; only these two, as a sandboxed
  document's pictures are. A picture is refused before it is decoded past 8192 pixels a side, 40
  million in all or 64 MiB (`cvc::decode_image`), and a refused or corrupt one paints nothing:
  the reply is `{ok #f error}`.
  - Left out, x y is 0 0. A picture that runs past the raster's edge is clipped to it.
  - Without `over` the picture's pixels replace the raster's, alpha and all. With `"over" #t` each
    goes over the raster's by its alpha: an opaque one replaces it and a transparent one leaves
    it, so two pictures painted in turn give the newer one's pixels where it has any, the older
    one's elsewhere.
  - It decodes on the thread that runs the verb, as the other raster verbs paint there: a large
    picture takes a frame's time or more, once.
- **In a sandboxed application's own process** (a shell's `processes: { own }`), the raster verbs
  run there, and the shell shows the raster at the same token, where a texture finds it as before.
  Its frames cross the pipe and the shell checks each one. Such a raster keeps nothing in state,
  and its `mirror` is refused ("keeps no mirror"). (`docs/roadmap/ARIADNE_SHELL_SH17.md` 5.5,
  SH17d-5.)

**Across a relay.** A server document mirrors its raster into a namespace it publishes
(`server: publish: [fog]`, §9.7). The relay sends the frames there to every client, and a client
document that subscribes (`relay: { subscribe: [fog] }`, §9.8.3) names the mirror:
`material: { texture: { stream: fog.tint } }`.
- The client turns the mirror into a stream of its own (`raster_follower`). A node that subscribes
  to that stream gets a key frame of the picture as it is, then each frame in order.
- A client too far behind for the ring of 8 starts again at the next key frame, so `key_every`
  bounds how long it can show a stale part.
- Each frame is one state write, and a key frame is the whole raster: a 1024 × 1024 key frame is
  4 MiB, well inside the transports' 64 MiB message cap.
  - Bandwidth, not the cap, is the limit. The WebSocket relay skips a client whose send queue
    passes 2 MiB until it drains, and its periodic broadcast then re-sends the mirror's current
    values. The follower catches up from those, through the ring or the last key frame.
  - So size the raster and `key_every` to the slowest client's link. A raster that changes a
    little at a time costs little between its key frames.
- The same mirror works on one machine, with no relay.

Stock hosts have all of this:
- `AriRuntime` (so `arigl`, `arigl-web`, `ariglx` and `pycvc_gl`'s Host) registers the stream
  and raster verbs and `type: stream` nodes.
- `arisrv` registers the stream and raster verbs for its server document.
- A node's live texture needs nothing registered.

**See-through nodes.** `material: { opacity: <0..1> }` draws a node's meshes see-through: 1 is
solid (the default) and 0 is invisible. A see-through mesh is drawn in the translucent pass even
with `opaque: true` beside it (the opacity wins, as a viewport `override:`'s does, §5.18), and it
casts no shadow into the scene's maps. `opacity:` may instead name a state key, as
`opacity: zone.alpha` or `{ bind: zone.alpha, default: 0.4 }`, and the node follows that key each
frame as `visible:` follows its own: the key is read, never seeded, and clamped to 0..1, and
`default` (1 when left out) holds while the key is unset or is not a number. The opacity reaches
whatever the node draws: its mesh, every rung of its LOD ladder, the meshes a `source: { data }`
node draws (each redraw included), and the mesh a custom node type returns. A volume node ignores
it, because its transfer function holds its opacity.

```yaml
scene:
  nodes:
    - node: reach
      source: { sphere: 40 }
      transform: { position: [120, -60, 0] }
      material: { color: [1.0, 0.35, 0.2], opacity: 0.25 }       # a see-through dome
    - node: zone
      source: { box: { size: [50, 30, 10] } }
      material: { color: [0.2, 0.8, 0.3], opacity: { bind: zone.alpha, default: 0.4 } }
```

**Level of detail.** `lod: true` on a geometry node draws its mesh as a LOD ladder
(`cvc::gl::LodGraphicsNode`): the mesh itself at once, then coarser rungs, built off the frame
thread, that it switches to as the camera backs away. On screen the error a rung makes is kept
under a couple of pixels (`cvc::lod`'s `balanced` preset; `aggressive` in a browser), so a far
mesh draws a fraction of its triangles and a near one draws them all ([LOD_API.md](LOD_API.md)):

```yaml
scene:
  nodes:
    - node: globe
      source: { file: earth/sphere.ply }
      lod: true
      material: { texture: earth/atlas.jpg, uv: { scale: [1, 0.5], offset: [0, 0.5] } }
      shader: { fragment: [ { at: "//VTK::TCoord::Impl", code: "..." } ] }
      clip: { planes: [ { normal: [0, 0, 1] } ] }
```

- **What every rung wears.** Each rung is styled as the node's own mesh would be: its material,
  its texture through the UVs the ladder keeps (the decimation opens no seams and moves no UV off
  its point), its `uv:` block, its `shader:` splices or preset, its opacity (bound or not) and
  `opaque:`, and its `casts_shadow`. The texture is read once; the rungs share one GPU copy of
  it. The node's `clip:` clips every rung. Its id, transform, `visible:`, `tags:` and `label:`
  are the ladder's.
- **What can be one.** A mesh file, a URI or an `assets:` entry. `lod: true` on a primitive, a
  heightfield, a node with a live texture stream (`texture: { stream }`), a `body:`, a `model:`
  or `children:` warns and draws it whole, as does one of fewer than 64 triangles.
- **Where it switches.** By the node's distance from the camera of the view that draws it: the
  main view, a `scenes:` entry's viewport or a mounted document's. The ladder's errors are
  scaled by the node's world scale, so a node its transform enlarges stays fine further out.
  Each ladder says what it draws in its node's keys: `lod.rung` (0 is the full mesh) and
  `lod.rungs` (`graphics.root.children.globe.lod.rung`).
- **Who does it.** `arigl` in a window, `arigl --terminal` and the browser build ladder only the
  nodes that say `lod: true`; `CVC_ARIGL_LOD=0` draws them whole. A relay room (`room_view`)
  ladders every mesh of 4096 triangles or more that does not say `lod: false`. `ari` draws no
  scene. LOD is a render proxy: physics, navigation and picking see the full mesh.
- **Ladders of subtrees.** `lod: { rungs: [...] }` on a `group` (or a geometry node with no
  source of its own) makes it a ladder whose rungs are groups of nodes, finest first: a quadtree,
  where a tile's finer rung is its four quarters, each of which may be a ladder too.

  ```yaml
  - node: tile
    type: group
    lod:
      bounds: [-1, -1, -1, 1, 1, 1]   # optional: its extent in its own frame, for the distance
      rungs:
        - error_m: 0                  # near: its quarters, made the first time they are wanted
          nodes:
            - { node: q0, use: quarter, transform: { position: [-0.5, -0.5, 0] } }
            - ...
        - error_m: 900                # further: the tile itself, at a quarter of the detail
          nodes:
            - { node: whole, source: { file: tile.ply }, material: { texture: tile.jpg } }
        - error_m: 40000              # past this: nothing (the coarser globe under it shows)
  ```

  - One rung's nodes are drawn at a time, chosen as a mesh's rung is: by `error_m` (the rung's
    world error in the node's units, scaled by its world scale) against its distance. The distance
    is from the eye to its `bounds:` box (else to what it draws) in its own frame, so a tile turned
    with a globe is as near as its own patch, not as its turned box's corners.
  - A ladder that cannot be seen (hidden by its own `visible:` or an ancestor's, or inside a rung
    that is put away) is not chosen for: it keeps its rung, and makes and fetches nothing.
  - The coarsest rung with nodes is made at realize and drawn until a view chooses; a host that
    does not choose draws it always. A finer rung's nodes are made, their meshes and textures
    read, the first time it is chosen: a frame's work, as a `repeat:` copy made later.
  - A rung that is not drawn has its nodes put away, not destroyed. They keep their own
    `visible:`, transforms and state, and come back as they were. A rung with no `nodes:` draws
    nothing.
  - The node's `children:` belong to no rung and are always drawn. Its `transform:`, `visible:`
    and `clip:` are the ladder's. A rung's nodes have no `body:` or `world:` (the loader drops
    them, with a warning).
  - Its `lod.rung` and `lod.rungs` keys say what it draws, as a mesh's do.
- **Files in packages.** A node's `source: { file }` or `material: { texture }` may be
  `cvcpkg://ORG/NAME[@VERSION]/PATH`: the file at PATH in a cvcpkg data package's archive
  (`share/...`), so a ladder's finer tiers can ship as packages and come only when wanted.
  - The package is fetched as a `data:` entry's is (§5.17): from the registry, its size and
    sha256 checked, its archive cached by that hash. The file is written once under the data
    cache, by that hash, for the renderer to open. Its other files come from the same fetch.
  - A `contour_lab`'s contour file reads the files its format reads with it (a Reconstruct
    series' section files, a Tiling configuration's slices) from the same package.
  - A rung waits for its packages: the rung it is replacing draws until they are in, and no frame
    waits for a fetch. A package that fails (the registry has no such build, a bad sum) stays failed
    for the run, fetched once, not every frame. Its rung is not drawn, with one warning. The ladder
    draws the finest coarser rung that is made or whose packages are in. Elsewhere, at realize, a native host waits for the package as it waits for
    an `https://` file. A browser cannot wait in a frame, so a node there whose package is still
    being fetched is drawn without it, with a warning. Put such files in a rung.
  - It needs the host's network for the registry (`--net-allow https://cvcpkg.org`), and the
    document lists `net` in `requires:`. A PATH that climbs out of the archive is refused.
- **Not yet:** coarser rungs of the texture itself (mip levels are the GPU's), and letting go of
  rungs not drawn for a while.

**Physically based materials.** `material: { pbr: ... }` shades a geometry node physically, with
VTK's PBR, in place of the Phong keys. The scene's `environment:` is the light that reaches it
from all round:

```yaml
scene:
  environment:                    # optional: the light from all round
    sky: [0.55, 0.62, 0.75]       # straight up
    horizon: [0.45, 0.45, 0.45]
    ground: [0.18, 0.16, 0.14]    # straight down
  nodes:
    - node: body
      source: { file: car.glb }
      material:
        color: [0.75, 0.05, 0.05] # the base colour
        pbr: { metallic: 0.6, roughness: 0.35, coat: { strength: 1, roughness: 0.05 } }
    - node: lamp
      source: { sphere: 0.2 }
      material: { color: [0, 0, 0], pbr: { emissive: [1.0, 0.85, 0.5] } }
    - node: rail
      source: { box: 1 }
      material: { pbr: { metallic: 1, roughness: 0.1 } }
```

- **The keys.** `pbr: true` takes the defaults. Each value is 0..1, clamped with a warning.
  - `metallic`: 0 (the default) a dielectric, such as paint, plastic or stone; 1 a metal.
  - `roughness`: 0 a mirror, 1 matte; 0.5 by default.
  - `emissive: [r, g, b]`: the colour the node glows with, lit or not. None by default.
  - `coat`: a clear coat over the surface, such as car paint's or varnish. Either its strength,
    or `{ strength, roughness }` (strength 1 and roughness 0 when left out).
- **The base colour** is what the node shows when Phong-shaded: its `color`, its `texture` or its
  mesh's own colours, read as sRGB.
- **The lights** light it face on as brightly as a Phong surface with `diffuse: 1`. VTK's BRDF
  divides a light by π; libcvc multiplies it back, as three.js's legacy light units did.
- **The Phong keys** (`ambient`, `diffuse`, `specular`, `specular_power`) do not apply, and warn
  beside `pbr:`.
- **The environment** is image-based lighting from a gradient: `sky` straight up, through
  `horizon`, to `ground` straight down, about +z. It lights every side of a `pbr:` node and is
  what a metal reflects. Phong nodes ignore it.
  - A scene with a `pbr:` node and no `environment:` gets the default: sky
    `[0.50, 0.53, 0.60]`, horizon `[0.42, 0.42, 0.42]`, ground `[0.20, 0.19, 0.18]`, about as
    bright as Phong's `ambient: 0.2`.
  - `environment: false` (or `none`) leaves the lights alone, and a side they miss is black.
  - The first frame after it is set filters it on the GPU, once per view.
- **Where it applies.** The main view and every `viewport` widget are lit by the environment.
  The material reaches whatever the node draws: its mesh, its `model:`, every rung of an LOD
  ladder, and a dataset's meshes.
- **Not yet:** metallic, roughness, normal and emissive textures; an image as the environment;
  the materials a glTF model carries.

**Lights.** A scene's `lights:` (spec §9.7) are directional lights, spots and fills, or a rig. A
directional light is a sun: `azimuth` and `elevation` in degrees, `pos` and `target` unused. Seen
from above, the light sits toward (sin a, -cos a): azimuth 0 puts it toward -y, so it shines
toward +y, 90 toward +x, and it grows counter-clockwise; elevation is above the horizon. A rig's
`key: { azimuth }`, a cloud deck's `sun_az` and its `wind_az` (the way the wind blows) count the
same way ([`SceneGraph.cpp`](../src/cvcGL/SceneGraph.cpp)'s `sunPosition`). A camera's `azimuth`
and a vehicle's `heading` count from +x instead, so a light at azimuth a sits where an orbit
camera at a - 90 does.

**Volumes and shadows.** A volume node (`volume`, `volren`, `volslice`) casts nothing into the
scene's shadow maps (`shadows:`): its picture is no surface the maps can hold. A `volren` node's
raycaster has
shadows of its own instead: with `volren: { shadows: true }` (or
`{ shadows: { enabled: true, strength: 0.8 } }`) its `lights:` cast through the volume onto itself.
The Volumetric shadows box in `volren_controls` turns them on and off. `volren_bunny.ari` and
`transfer_function.ari` have them on.

`material: { uv: { rotate, flip_u, flip_v, scale, offset } }` orients the image in texture space,
for an image that sits otherwise. The steps apply in this order:
1. `flip_u` and `flip_v` mirror it.
2. `rotate` turns it 0, 90, 180 or 270 degrees counter-clockwise on the surface.
3. `scale` and `offset` (a number, or `[u, v]`) map the result: `uv * scale + offset`.

A textured node casts its shadow by its shape. Its image's alpha still cuts a cut-out's shadow,
but its colours do not.

**Clouds.** `cloud_sky` draws a deck of drifting, slowly changing L-system cumulus over its
`ground:` node's extent (followed live): the clouds nearest the camera as volumes (`near:`), the
rest as one coarse volume drawn by a `VolSliceNode` (the `volslice` renderer): planes facing the
camera, cut to the deck and blended back to front, spaced wider with distance (at most 64), with the
clouds' own lighting as its sample shader (docs/VOLSLICE_API.md, "Distance slicing").
The near volumes go to the clouds nearest the camera that it can see (the deck's pattern repeats
out to `far_reach`, so past the ground's edge they are the copies beside the camera), and they draw
after the far ones, farthest first, so a nearer cloud always covers a farther one. The weather
evolves on the world clock: a cellular automaton over the deck's cells (`cvc::world::cloud_layer`)
grows clouds in patches and dissipates them, always holding the `coverage` share of the cells. A
cloud fades in or out over `fade` seconds (20), and its volume, far slices and shade fade together.
Orographic coupling reads the ground's heights. The cells over a
windward flank (the slope along `wind_az`, the heading the wind blows toward, 90 = +x) gather cloud,
and the cells in the lee lose theirs, so a cloud forms as the wind brings it to a mountain and dies
past the crest. `orographic` (default 1; 0 turns the coupling off) sets how strongly. Their shade falls on the ground and on the nodes in `receivers:` (and their
children, LOD rungs included) through those meshes' shaders: it dims the sun's light and leaves
their textures and colours alone. The clouds are lit by the same sun: each volume's colour is the
sunlight left after its own cloud's depth toward the sun, and each far cloud's after the whole
deck's, so the tops are white and the undersides and down-sun flanks grey. Far clouds also shade one
another; the near volumes shade only themselves. `light_k` sets how strongly (optical depth per
metre of opacity; by default twice the volumes' own, about 0.3 on terrain_lab's deck; 0 lights them
evenly). Its other keys: `extent` (a cloud's half-width), `base` / `top`,
`coverage`, `spacing`, `seed`, `variants`, `sun_az` / `sun_el` (the key light's, which the shade
is cast along and the clouds are lit from), `shade_k` / `shade_floor`, `horizon` (how far past the ground the volumes draw
clouds), `far_reach` (how far the far clouds reach toward the horizon; out of the camera's bounds),
`evolve` (the weather's speed: 1 is a step every 5 s, a cloud lasting some 8 minutes; 0 holds the
clouds) and `shadow` (0 starts the shade off). Live keys under the node's root (`sky.` unless
`keys:`): `drift`, `morph`, `evolve`, `orographic`, `shadow`, `coverage` (the cells' targets are
ranked again at once, and the clouds fade in or out to them), `wind_az` and `darkness`, all on
`sky_controls.ari`, and `base`, `top` and `storms` (below). In a scene with a wind (`wind:`,
below) the deck drifts with it instead: its
heading is the wind's and its speed the wind's at the deck's `base` (the height profile) times the
gusts' mean, times `drift`; `wind_az` and the fixed 3 m/s are then unused. The deck publishes what
it drifts with as `sky.drift_az` (degrees) and `sky.drift_speed` (m/s).

The sun is the light rig's key once the scene has one (`lighting.key_azimuth` /
`key_elevation`, the Stage lighting panel), followed live: a new sun relights the cloud maps and
re-composites the shade and the far clouds. `sun_az` / `sun_el` are used only without a rig. On a
turned deck or a tangent plane the sun is the scene's light instead (below, "The sea and the
clouds in another frame"). A `water` node listed in `receivers:` takes the shade too: its sunlight
and glints dim under a cloud. A receiver need not share the deck's frame: it reads the shade, the
rain and the fog at its own fragments' places on the deck's plane, the fog over the metres from
the eye.

Storms (OCEAN-AND-WEATHER-ROADMAP.md §9 F2, O18). `sky.storms` holds storm discs, `"x y r
intensity"` entries split by `;` in metres on the deck's plane (the world's, on an untransformed
deck: "The sea and the clouds in another frame", below), as a `weather` node writes them. Each cell takes
the discs' field over it: a stormy cell gathers cloud, is held besides the `coverage` (which is the
fair weather's), and its shade and far opacity deepen (up to 2.5 and 1.8 times). Its near volume
thickens and darkens with it. The far clouds and the receivers read up to four discs as uniforms:
the far clouds darken over a storm, and a receiver's ambient light drops by up to 0.55 under one. No
sampler joins the receivers. `sky.darkness` (0..1, `darkness:`) moves the clouds' colour ramp toward
a storm's dark grey, and a storm cell's own share darkens it further. Where a cloud is darkened, its
light also dims as the cloud above it hides the sky (ABYSSAL's dark bases), so a tower's base goes
dark and a cumulus's stays light. `sky.base` and `sky.top` are live. A deck deeper than the props'
is a storm deck: its maps are cumulonimbus (the cumulus at the bottom, a tower from its core, an
anvil under the top) on up to 64 layers and 24 far slices, and their self-shade marches the sun
through the tower. The new maps are built as a sliced task (`cvc/core/sliced_task.h`, as
`generated_world` rebuilds), off the frame, and swapped in when done: natively on the background
pool, and in single-threaded wasm a few milliseconds a frame on the scheduler thread.
`deck_threading: cooperative` builds them that way natively too (or `threaded`; `automatic` by
default, which `CVC_SLICED_THREADING=cooperative` also turns cooperative). A build takes about 150 ms
for terrain_lab's 3 km deck. The cumulus the maps grow from is kept, so the way back is about 30 ms.
The near volumes then take the new box, their opacity corrected so a metre of cloud is as opaque as
before.

**Weather.** `weather` holds the scene's weather model (`cvc::world::weather`,
[`weather.h`](../inc/cvc/world/weather.h)): storm cells on a hashed schedule, and the storms people
start. It is a pure function of its props, the world clock's time and the events in
`weather.events`, so every client holding those keys sees the same storms (decision D5). A cell is
born upwind of the `ground:` node's extent (or `area` around `cx`, `cy`), timed to cross it in the
middle of its maturity. It grows to its peak, holds it and decays over a life of `life_min` to
`life_max` weather seconds (1200 to 3600), its centre riding the steering wind. Its phase is the
weather's state: `clear`, `building`, `storm`, `clearing`. Weather time is cut into slots of
`interval` seconds (3600); a `chance` share of them (0.5) holds a storm, none before `quiet` (600).
Other props: `seed`, `growth` / `decay` (the shares of a life spent on each), `radius_min` /
`radius_max`, `peak_min` / `peak_max`, `miss` (how far to the side of the centre a storm passes, in
half-widths), `rain_onset` / `rain_max` (mm/h), `calm` (a calm's fade, seconds) and `time_scale`.
The node drives the `cloud_sky` whose key root `sky:` names (default `sky`; `""` drives none). It
writes the storms to `sky.storms`. It raises `sky.top` toward `storm_top` (3200) in four steps while
a storm is within `reach` metres (4000) of the ground, so the cumulonimbus maps are built a few times
a storm and only while one is about. It raises `sky.darkness` toward `darkness` (0.6), and
`storm_base` lowers the base too. The steering wind is the scene's wind (`wind:`, as authored: a
storm is not carried by its own gust front), its heading at its speed at the deck's base times
`sky.drift`, which is how the deck drifts; without a scene wind it is the sky's, `sky.wind_az` at the
deck's drift speed. Either way the storms keep to the clouds drawn. A change of it is logged as a
`steer` event once it has held for ten frames. Live keys under
the node's root (`weather.` unless `keys:`): `events` (the authored events, `storm`, `steer`, `rate`
and `calm`, as text), `time_scale` (weather seconds per world second; a change is a `rate` event),
`request` (`upwind`, `overhead` or `calm`, emptied once read), `gust_front` (the storm wind's peak,
m/s; below), and what it publishes: `state`,
`storminess`, `cells`, `storms` (the cells as discs), `rain` (mm/h at the ground's centre) and
`deck`. The panel is `weather_controls.ari`. Its storm wind, rain, lightning and wet-ground friction
are below.

**Storm wind** (§9 F4, F6's gusts; O20). In a scene with a wind (`wind:`), each storm cell blows a
gust front: the wind out of its downdraft, added to the scene's wind
(`cvc::world::weather::gust_front`). It blows out of the cell's centre, from nothing there to
`gust_front` m/s (12, a full cell's; the live key `weather.gust_front`, the Weather panel's Storm wind
slider, 0 to 30; 0: no fronts) at the front's edge, `front_ahead` radii (1.5) ahead of the
cell along its motion and `front_behind` (0.9) behind it, weaker behind by their ratio, and dies away
over the next `front_width` (0.6) of that distance; past that there is none. It grows with the
cell's intensity from `rain_onset`, as the downdraft comes with the rain. Ahead of a storm it blows
with the steering wind, so the wind rises (a 9 m/s wind is 21 m/s at a full cell's front); beside
it, across, so the wind veers; behind the cell's centre it blows against the wind. The scene's world
owns it, drawn or headless ([`scene_weather.h`](../inc/cvc/ariadne/scene_weather.h)):

- **Physics.** The world's air is then a `StormWindFlow`: the scene's wind with every front in it,
  a function of the point and the time that each body reads at its centre of mass at the step's own
  time. A front sweeps over the bodies as its storm walks, the same at every frame rate and
  headless, and a light body under it is pushed harder and turned (a 1 kg beach ball ahead of a
  storm, where the air is 18 m/s and the wind 6, goes at 16.6 m/s). A body asleep where a front
  blows is woken on the first step of each half second of the clock. The world's vehicles read the
  same air; arisrv's avatars keep the room rules' plain wind (no storms). `SceneWorld::wind()` hands
  the air to a body outside the world, such as a MuJoCo robot (`mujoco_robot::set_wind(wind(),
  world().field_time())`).
- **The water and the trees** read one wind for all they draw, so they take the front where the
  weather's storms are centred (its `ground:`'s centre, or `cx`, `cy`): before anything reads the
  wind each frame, the world writes it to `wind.front` ("x y" m/s, empty with none), and
  `scene_wind_now` adds it. It is the front at the start of each half second of the clock, so it
  changes on the clock, never with a frame. The sea grows toward it through its `sea_lag` (so it
  builds after the front and settles after the storm), its whitecaps with it. While the scene has
  storms the physics sea steps once each half second of the clock (its crossfade at least 1 s), and a
  keyframe's field goes in at the step after the next half second's start, so the bodies float the
  same at every frame rate (given a sync each half second: a frame that runs the clock further warns).
  The trees bend harder and turn. Their
  gusts still drift with the wind as authored, so a front changes how hard and which way the wind
  blows, not where the gusts have got to.
- **The rain's slant** is the wind where the camera is, the front there in it.
- **The clouds** drift, and the storms steer, by the wind as authored.

A change of `weather.gust_front` reaches the physics (the air, `wind.front`, the woken bodies) at the
start of the next half second of the clock after the scene's world reads it, so at the same step at
every frame rate; the drawn rain's slant takes it at once.

Decision: the fronts ride on the scene's wind, so a scene with storms but no `wind:` has none. A
scene without a `weather` node steps as before, bit for bit, and never writes `wind.front`.

**Rain** (OCEAN-AND-WEATHER-ROADMAP.md §9 F3, O19). Under a storm it rains where the field passes
`rain_onset`, at up to `rain_max` mm/h. Everything below is uniforms or a fixed mesh, so no sampler
joins the ground, the buildings, the roads, the trees or the water.

- **Streaks.** The weather node's mesh `<id>_rain` holds `rain_count` drops (12000). Each drop is
  a quad placed and moved in the vertex shader as a closed form of time, a port of ABYSSAL's `Rain`:
  in a box around the camera, slanted by the scene wind, as many as the rain at the camera calls
  for times `weather.rain_quality`, and none above the cloud base. List the mesh among the sky's
  `receivers:` so the deck lights and fogs it and it draws after the clouds, and put the weather
  node after the sky in the document.
- **Rain shafts.** The sky's far shells draw grey curtains below the cloud base while a storm rains.
- **Wet ground.** The receivers go darker and glossy where a storm's rain has lain, along the tracks
  of the last few storms, and dry after. `soak` (300) weather seconds of rain soak the ground, and it
  dries by 1/e every `dry` (900), as `weather::wetness` computes it on the CPU.
- **Rings.** The water gets raindrop rings in its normal, procedural, within 70 m of the camera.
- **Fog.** It thickens with the rain at the camera, and the scene's background goes toward its grey.
- **The weather node's keys.**
  - `weather.streaks`, `weather.rings`, `weather.fog` and `weather.wet` (0..2, default 1) scale each
    effect. `weather.rain_quality` (0..1) is the share of the streaks a downpour draws.
    `weather.rain_here` publishes the rain at the camera in mm/h.
  - The props `rain_count`, `rain_quality`, `soak` and `dry` set the same at load.
- **The sky's keys.**
  - The weather node writes `sky.rain` (the recent storms' tracks: "x y rain_radius vx vy age left",
    split by `;`) and `sky.rain_k` (the rain's constants: "onset rain_max soak dry rings fog wet").
  - `sky.fog` (`fog:`, default 0) is a haze of the scene's own, its density per kilometre.

**Lightning** (OCEAN-AND-WEATHER-ROADMAP.md §9 F5, O20). A storm past `flash_onset` (0.55) of its
peak strikes, more often as it grows, up to `flash_rate` (0.05) a weather second, within its rain;
`ground_share` (0.6) of the strikes reach the ground, the rest stay in the cloud. The strikes are
the weather's (`weather::strikes(t, window)`), a function of its seed, the time and the events, so
every client sees the same strike at the same moment. Each has one to four strokes.

- **The bolt.** The weather node's mesh `<id>_bolt` draws the brightest strike of the moment, a port
  of ABYSSAL's `Lightning`: a channel from the cloud base to the ground, forking, and crawlers in the
  cloud, grown from the strike's id, as camera-facing ribbons with a hot core and a blue-white glow.
  List it among the sky's `receivers:` with the rain's mesh, so it draws after the clouds.
- **The flash.** The weather node writes `sky.flash` ("x y z intensity": the strike under the cloud
  base). The sky hands it to its receivers, the water and its far clouds as a uniform: the ground,
  the buildings, the roads, the trees and the water light up within a kilometre or so, the far
  clouds round it glow, and the background goes toward a blue white. No sampler is added.
- **Keys.** `weather.lightning` (0..2, `lightning:`, default 1) scales the bolt and the flash;
  `weather.flash` publishes the brightest flash now.

**Wet friction** (§9 F6, O20). When the scene has a physics world, the weather sets the friction of
its surface materials (the ones `add_world_geometry` names after a surface class) to their friction
at the weather's wetness where the vehicles are (their mean; the ground's centre with none):
`cvc::physics::apply_wetness`, from each class's dry `mu` toward its `mu_wet` (wet asphalt 0.55,
wet grass 0.3; indoor floors keep theirs). The scene's world sets it
([`scene_weather.h`](../inc/cvc/ariadne/scene_weather.h), `WeatherFriction`), inside the physics
step: on the first step of each half second of world time, counted in the world clock's ticks,
and only when the wetness has moved by 1/64. So it changes at the same physics step whatever the
frame rate, offscreen or in a window, and a headless host (ari, a test) applies it too. Every
plant reads the one material table, so tires and boxes both feel it, and it dries back with the
ground. `weather.friction` (`friction:`, default 1; 0 restores the dry friction at the next step)
turns it off, and `weather.wetness` publishes the wetness it last applied.

**Water.** `water` draws everything below `level` on a ground (`ground:` a `generated_world` or
any height-field node; `world:` is the scene world the water is in, as on any node, not its
ground), or with no `ground:` the open sea (below, "The sea and the clouds in another frame"), as
the GPU FFT sea of OCEAN-AND-WEATHER-ROADMAP.md (§11.2, O15):
three wave cascades for the wind (`wind_speed`, `wind_dir`, `fetch`), and a swell
(`swell_height` m, 0 for none; `swell_period`, `swell_dir`) carried by the shore layer, which
refracts it over the bottom, shoals it, and breaks it on the beaches that face it; a quarter of it
reaches a lee shore, as diffraction carries it round an island, so no beach the swell can reach
is dead calm. Both follow the
coast: a shore grid over the ground (still-water depth, distance to the shore, normal). Each cascade
fades out as the water shoals, over half its peak wavelength and at most `shore_fade` metres of
depth, and no point moves sideways more than 0.8 of the way to the shore. A grid `near` metres each
way from the camera (`cells` vertices a side) is displaced by the cascades and the swell, and moves
with the camera by whole cells. A flat grid over the ground (`far_cells` a side) draws the rest
and gives way inside the near one; its normal is the long waves' and the swell's, per fragment,
fading out by ten times `near`. Both shade as a Fresnel sea with shallows tinted by depth and
whitecaps where the waves fold. The long waves' folds leave foam that thins over `foam_decay`
seconds (2.5; 0: the whitecaps alone), carved into streaks downwind as it ages; the whitecaps and
this foam together cover Monahan's share of the sea for the wind (`whitecaps` scales it;
`foam_bias` at 0 or above fixes the whitecaps' threshold), both thresholds found off the frame.
The shading near the camera (O5) is a GGX sun on the roughness the waves the mesh cannot carry give
it (from the wind), with Fresnel softening as it roughens, light through backlit crests and the
bubbles a breaker leaves; past `lod_shade` metres (1500) it gives way to the plain Fresnel sea.
The foam keeps its detail within `lod_foam` metres (150) on the near grid; past it, and on the far
grid, the water takes the foam's mean cover. The near grid is three rings, its vertices twice as
far apart past a third of the way out and four times past two thirds, and the short cascade's
metre-long waves fade out by `lod_waves` metres (150). Then the swell's breakers and
a foam band at the waterline (`shore_foam`), faint where no swell reaches. Both stay out of the
scene's bounds, so the ground frames the view. When the ground's whole rim is under water (a
`generated_world` with `edge: shore`, an island) the sea goes on `outer` metres past it (6000);
otherwise it stops at the ground's edge. A `generated_world` under a water node wants `water: 0`,
so its own flat water rungs do not draw over it. The cascades need float render targets; without
them the water is flat blue. Live keys under the node's root (`water.` unless `keys:`):
`wind_speed`, `wind_dir`, `gustiness`, `fetch`, `lee`, `sea_lag`, `sea_fade`, `current`, `chop`,
`wave_amp`, `whitecaps`, `foam_bias`, `foam_ramp`, `foam_fray`, `foam_decay`, `shore_fade`,
`swell_height`, `swell_period`, `swell_dir`, `shore_foam`, `wake`, `wake_foam`, `wake_push`, `lod_foam`,
`lod_shade`, `lod_waves`, `quality` and `profile`, most on `water_controls.ari`. `quality` (-1)
follows the scene's adaptive quality (below); 0 to 4 holds the water at that tier. `profile` 1 times
the node's work each frame, section by section, into `water.stats.<section>_ms` (2 also waits for
the GPU after each, slowing the frame). A change to the swell rebuilds the shore layer once the keys
have held for ten frames (12 ms for a 401² grid). The wind (OCEAN-AND-WEATHER-ROADMAP.md O13) is
read through one place, [`scene_wind.h`](../inc/cvc/ariadne/scene_wind.h): the scene's wind
(`wind.*`, below) when it has one, else the node's own `wind_speed`, `wind_dir` and `gustiness`,
which a scene wind leaves alone and unused (they come back if `wind.speed` is cleared). The sea lags
it: its wind follows with a `sea_lag`
seconds' time constant (20; a compressed scale), and each new state of it crossfades in over
`sea_fade` seconds (4), so a wind change never pops. With `lee` (1) the water downwind of land is
calm: each wave band is scaled by the square root of its fetch, the distance the wind has blown
over water, up to where the band is fully grown, from a coarse fetch map built when the wind turns.
The gusts (`gustiness`, 0.25) ripple and roughen racing patches of water (cat's paws), and
`current` (m/s, 0) is a slowly varying flow that carries the short waves and floating bodies
alike. In a strong wind the breaking crests throw spray (OCEAN-AND-WEATHER-ROADMAP.md §10.5): drops
torn off the crests where the cascades fold as the whitecaps are drawn, flying downwind and
falling back, none where a particle's wind (the mean wind times the gust where and when it rose)
is below 9 m/s and all of it from 20 m/s. It is off by default until it has been checked in a
browser: `spray: 1` (or the `spray` key, the Water panel's Spray slider) turns it on. On, the mesh
is drawn whenever the mean wind times the strongest gust a particle can have (1 + 1.28 x the
gustiness) passes 9 m/s: at 0.25 gustiness, from a mean wind of about 6.8 m/s. It is drawing
only: a mesh of its own, `<id>_spray`, whose particles are worked out in its vertex
shader from the time alone (no state), reading the cascades' atlas the water reads and uniforms,
the land, the shallows and the lee kept out by a weight on a 16 x 16 grid round the camera (a cell
of 25 m at the default reach, so near a shore its edge is out by up to that). Keys: `spray` (0
by default; 1 is all of it) and `lod_spray` (160 m: how far from the camera it
reaches); the prop `spray_count` (8000) is its particles. It draws in the volume layer, after the
cloud deck when a cloud_sky lists the water (or the spray) among its receivers, and takes the
deck's shade then. With `body: {}` the water is in the scene's
physics world, with or without a renderer ([`scene_water.h`](../inc/cvc/ariadne/scene_water.h)).
It is one fluid field over the water's extent, its surface the same sea computed on the CPU (the
cascades fading at the same coast, the same swell), so a body lighter than water floats on the
waves the picture shows and a heavier one sinks: calm in the lee, crossfading with the drawn sea, and
drifting on the current. The field is rebuilt when the sea takes a new state of its wind, the chop,
wave height, swell, gusts or current change, or the ground regenerates, and the scene's world swaps it as it swaps a
generated world's bodies. The bodies make waves: an eWave window of 128 m of 0.5 m cells around the
camera's target takes each moving body's immersed columns as its source, so a dropped crate makes a
ring and a bobbing one keeps radiating. Its waves move the near grid and shade both grids, foaming
where they are sharp or fast (`wake_foam`). Beaches absorb them and steep shores reflect them
(`wake: 0` turns the window off). Those are drawn only. With `wake_push: 1` (off by default;
`water_controls.ari`'s "Wakes push bodies") the waves push the bodies too
(OCEAN-AND-WEATHER-ROADMAP.md C5, D6; `cvc::physics::field_wake`): the field keeps a physics wake,
a window of `wake_push_cells` cells of `wake_push_cell` metres (64 of 1 m; `wake_push_depth` m deep,
0 for deep water) where it holds the most floating bodies (a boat counting as four), stepped inside
the physics step. Every awake body's immersed columns make waves in a state of its own, and every body
is pushed by the others' waves (their height under its cells and hull, their orbital velocity and
their acceleration), never its own, so the launches rock in each other's wakes and a crate's
splash rocks the boat beside it while a body alone floats exactly as it did. It is physics: the
same on every host and at every frame rate, saved and restored with the world and in its state
hash; with it off the world is bit for bit as before. It is masked from the node's coast as the
drawn window is (C6; `cvc::physics::shore_grid_mask`): its waves reflect off steep shores, soak
into beaches and never run over land, and a lake or pond reflects them off all its banks. Their
motion decays with depth, so a body deep down feels less of them than one afloat, and a boat's
propeller and rudder read the others' waves in the water they turn in, never the boat's own.
Bodies outside its window (a group farther away than the window is wide) make and feel none.
With a
swell, the swash runs up the beach on the ground itself. The node adds it to the fragment shader
of every mesh under its ground node (the `ground:` node, found by id at the top of the
scene, its LOD rungs and regenerated chunks included), as the cloud deck adds its shade to its
receivers. Each wave's front runs up to the shore layer's runup and drains back, a film of water
with a lace of foam under it, the sand dark and glossy behind it until it dries. The physics sea
carries the same swash, so a body on the sand is lifted by the film drawn there. `swash: 0` leaves
it out of both.

**The sea and the clouds in another frame.** `water` and `cloud_sky` work in metres on a flat
plane, z up: the waves' tiles, the clouds' cells, the wind, the fog and every distance they read
are metres. Where that plane is in the scene is the node's ([`node_frame.h`](../src/cvcGL/ariadne/node_frame.h)),
so a scene whose frame and units are not theirs can still have them: a globe in units of its
radius, a map in kilometres, a deck of a ship that rolls.

```yaml
- node: earth                      # a WGS 84 globe at the origin, z up the pole, its unit the
  type: group                      #   equatorial radius (turned by the date, as its parents say)
  children:
    - node: sea
      type: water                  # no ground: the open sea
      metres_per_unit: 6378137
      anchor: tangent              # the plane tangent to the globe under the camera
      radii: [1, 1, 0.99664718933525]
    - node: sky
      type: cloud_sky
      metres_per_unit: 6378137
      anchor: tangent
      radii: [1, 1, 0.99664718933525]
      area: 6000                   # m of deck round the camera's sub-point
      base: 2500
      top: 3100
      receivers: [sea]
```

- **The node's frame.** Each draws under its group, which takes the node's `transform:` (and its
  parents') as any node does: moved, turned so that its z is not the world's, scaled. Its meshes,
  volumes and slices are under the group's `frame` child, in the plane's metres. Every frame the
  camera's eye and focal point, the view (the receivers' view-to-plane matrix, the swash's), the
  sun, the wake's window and the spray's grid are taken into those metres. The group carries the
  node's id, so a `visible:` or a live transform reaches all of it (a cloud_sky's near volumes are
  `<id>_near0` ... under it, its far slices `<id>_far`).
- **`metres_per_unit`** (1): the metres in one of the node's units. The plane's metres are drawn at
  1 / `metres_per_unit` of them, so a scene in kilometres says 1000 and a globe whose unit is its
  radius says 6378137. The props stay in metres (`level`, `near`, `outer`, `depth`, `base`, `top`,
  `area`, `extent`, `far_reach`), as do the live keys, so a `metres_per_unit` scales every one of
  them and no clamp is in the node's units. A near cloud's volume keeps its opacity a metre at any
  scale (VolumeNode's `setOpacityUnitScale`).
- **`anchor`** says where the plane's origin is:
  - `none` (the default): at the node's origin, the plane its z = 0.
  - `camera`: on that plane, following the camera's foot on it. It moves once the foot is
    `anchor_step` metres (500) from it, so the patch stays under the camera and its coordinates
    stay small enough for the GPU's float precision anywhere on a large plane.
  - `tangent`: the node's origin is a body's centre and `radii` its ellipsoid, in the node's units
    (one number is a sphere; a WGS 84 globe in units of its equatorial radius is
    `[1, 1, 0.99664718933525]`). The plane is the one tangent to it at the camera's sub-point (the
    nearest point of the ellipsoid, so its normal points at the camera), x east and y north of the
    node's +z pole, and moves as `camera` does. The sea bends down away from that point as the body
    does (by the square of the distance over twice its radius of curvature there), so the patch's
    edge meets the globe's own sea rather than standing over it.
- **The pattern stays on the plane.** The waves' tiles, their noise, the foam and the clouds' cells
  are drawn at the plane's own coordinate, which the anchor carries: on `camera` it is the node's
  plane itself; on `tangent` the camera's ground track, east and north carried from each anchor to
  the next. So nothing swims as the anchor moves. The cascades' offsets are wrapped into their tiles
  and the noise's every 65 km (in double precision, so the GPU keeps 4 mm at worst); the noise is
  the unanchored sea's within 32 km of the plane's origin and changes once in each 65 km past it.
- **The sun.** The water's is the scene's first directional light, taken into the plane. The deck's
  is the rig's key (`lighting.key_azimuth` / `key_elevation`), else `sun_az` / `sun_el`, while the
  node's axes are the world's; on a turned node or a tangent plane it is the scene's first
  directional light (else that world sun) in the plane, and its maps are lit again once it has
  moved half a degree there, as the camera crosses a globe or the day goes by.
- **The open sea.** A `water` with no `ground:` is still water `depth` metres deep everywhere (1000:
  deep, the waves unfaded), its far grid `outer` metres (6000) each way round the camera, moving
  with it. There is no coast: no shore layer, swash or lee, and the spray's weights are the deep
  sea's. `anchor:` is for the open sea: a water on a ground keeps its coast where the ground is (so
  give the ground and the water the same transform), and an anchor there warns and is dropped.
- **What stays in the world's metres.** `body:` (the physics sea, the wake and the hulls) wants a
  water in the world's metres: on a ground, untransformed, unanchored and `metres_per_unit: 1`; on
  any other it warns and the sea is drawn without them. A deck's `sky.storms`, `sky.rain` and
  `sky.flash` are metres on its plane (with `anchor: tangent`, along the ground track from the first
  anchor). An anchored deck covers `area` round the camera's foot, not its `ground:`'s extent, and
  does not read the ground's relief (`orographic`); the ground still takes its shade.
- `sea_frame.ari` is a tilted plane in kilometres with an open sea and a deck, both `anchor:
  camera`. `cvcgl_ariadne_node_frame` checks the anchors by their numbers, then draws each case
  against its twin in its own frame (turned, moved and in kilometres; anchored and not; a WGS 84
  tangent plane against a flat one) under both poly-data mappers, VTK's and WebGL2's low-memory
  one, and requires the pictures to match.

**Boats.** `type: boat` is a boat on the water: a hull, a propeller and a rudder or an outboard in
the scene's physics world, afloat on a `water` node's sea (OCEAN-AND-WEATHER-ROADMAP.md D6;
[`scene_boat.h`](../inc/cvc/ariadne/scene_boat.h)). `preset:` is `launch` (a 4 m box hull of 900
kg with a shaft propeller and a rudder), `jonboat` (a 3.6 m flat box of 350 kg with an outboard
that steers) or `tactical` (a 7.8 m patrol boat of 2800 kg on its own V hull, baked from its
model, its outboards one 8 kN thrust that steers: 10.5 m/s, a 32.5 m circle), with `mass:` and
`max_speed:` over it; `water:` names the water node it floats on (the
scene's first by default); the transform gives its x, y and heading, and it floats at its draft on
the water there, the sea's height its z. It goes in once the water's grid is ready, and runs with or
without a renderer, stepping with the world. Its keys, under its id (or its `keys:`): `drive` (`keys`
or `nav`), `throttle` and `rudder` (each -1 to 1; a + rudder turns it left) under `drive: keys`, and
`goal` (`"x,y"`, world metres; seeded from `goal: [x, y]`) under `drive: nav`, where the navigator
takes it there over the water deep enough for it; and its telemetry `x`, `y`, `z`, `heading`
(degrees), `speed` (m/s through the water), `thrust` (N), `reached`, `placed` and `status`.
`boat_controls.ari` is its helm. Drawn, it is its hull at its boat's pose: an open boat, white
topsides over a blue stripe at the waterline and a dark wet bottom, with a teak sole. With a
`model:` (a file, or a name found where the vehicle models are, as `Humvee.glb` is; `.glb` is
tried after a bare name; `none` draws the hull), it is that model instead, fitted as a vehicle's
file look is (`fit_vehicle_geometry`: the axis a file stands on, Y-up or Z-up, is up, its length
fitted to the boat's length overall, its keel on the hull's bottom). `model: { data: NAME, file:
FILE }` takes FILE out of the package of the document's `data:` entry NAME (cvcGL's
`node_model_look`; the same as a vehicle's `look: { data, file }`): the boat shows its hull while
the package loads and the model goes in in its place once it has (`vehicle_model_state`); when the
package cannot load (no network, no such package) a local install of the file by its name is used,
else the hull stays. `terrain_lab.ari`'s launch pulls `TacticalBoat.glb` from
`cvcpkg://cy-pca/vehicle-tactical-boat` this way (a lazy `data:` entry, path
`share/cvc-scenes/shared`), so the web gallery fetches it from cvcpkg.org at run time rather than
shipping it (its arigl may reach `https://cvcpkg.org`, `--net-allow`). With no `model:`, the
`tactical` preset's model is `TacticalBoat` when the `vehicle-tactical-boat` package is installed
locally, and its hull when it is not; a `model:` that is not found warns. The water
node keeps its water out of the boats nearest the camera (at most four, each the largest box inside
its hull at its waterline, `BoatRuntime::cutout`, between its bottom and its sheer, passed to the
water's shaders as uniforms, not a texture), its boats
and the world's boat vehicles alike, and the boats make waves in its wake window. `terrain_lab.ari` has a tactical boat on the
lake beside the crates (Settings > Launch).

**Wind.** A scene's `wind:` is its one wind (OCEAN-AND-WEATHER-ROADMAP.md E5, O14;
[`scene_wind.h`](../inc/cvc/ariadne/scene_wind.h)). The water, the cloud deck, the trees and the
physics all read it, so one key turns them together:

```yaml
scene:
  wind: { speed: 9, dir: 30, gustiness: 0.25, base: 0 }
```

- **Keys.** It seeds three live keys under the document's prefix, drawn or headless:
  `wind.speed` (m/s, the mean wind 10 m up), `wind.dir` (degrees, the way it blows, from +x toward
  +y, as the water's `wind_dir`) and `wind.gustiness` (0 for steady). `base` (m, 0) is the level
  the wind is measured over, the ground's or the sea's; it is read once. `wind_controls.ari` is
  the panel for the three keys.
- **While `wind.speed` is set** the scene has a wind, and every reader follows it:
  - the `water`'s sea and its physics sea, through its `sea_lag` (its own `wind_speed`,
    `wind_dir` and `gustiness` keys are left alone and unused);
  - the `cloud_sky` deck's drift and its orographic slopes, which take the wind's heading in
    place of `wind_az`, and its speed at the deck's base (`sky.drift_az`, `sky.drift_speed`);
  - the `forest_trees`' sway: each tree leans downwind as well as swaying, by the wind's speed
    over 9 m/s times `forest.wind`, in the gusts at the tree (`forest.lean_dir` is the way they
    lean);
  - a `generated_world`'s own trees (its prop meshes: the wood, the leaves and the needles, on
    every LOD rung): they lean downwind and sway in the vertex shader, from uniforms alone. A
    vertex moves as the square of its height above the ground, so a trunk's foot stays put and a
    rock barely stirs. Each sways at a phase set by its position, scaled by the gusts there. At
    9 m/s a tree 12 m tall leans about 0.4 m at its top and sways about 0.3 m either side; the lean
    grows as the wind's square. `world.sway` (from the node's `sway` prop, 1) scales it, and 0
    holds the trees ("Tree sway" on `world_controls.ari`). `world.lean_dir` publishes the way they
    lean. The sway fades out 300–450 m from the camera, where it is about a pixel. Their shadows
    stay at rest, and a swaying tree is shaded as it would be at rest, so it never shadows itself
    where it has moved. Without a scene wind the trees stand still, as before;
  - the scene's physics world, when it has one: a flow field of air everywhere, the same gusts
    times a height profile (`cvc::physics::wind_flow`, PHYSICS_API.md "The wind"), so every
    dynamic body feels drag against it. A beach ball dropped from 40 m in a 12 m/s wind rides it
    some 50 m in 4 s as it falls, and the world's vehicles and avatars feel it (below). Its field follows the keys from the next step, and `sim.restart` keeps it.
  Clearing `wind.speed` puts every node back on its own wind.
- **Vehicles.** A `jolt` vehicle's aero drag reads the wind at its centre of mass in physics. The
  other plants (`dynamic`, `dynamic4w`, `kinematic`) take the wind's share of the drag, the drag in
  the moving air less the drag in still air, ½ ρ C_d A from the vehicle's description, as a push on
  their drive each navigator tick. `WorldVehicles::info(id)` gives it as `wind_fx`, `wind_fy` (N).
  A Humvee at 25 m/s in a 15 m/s crosswind is pushed about 400 N aside, 0.15 m/s².
- **Avatars on arisrv.** The document's `wind:` (as loaded) is the room's: the rules' `physics`
  section carries `wind.{speed, dir, gustiness, base}`, replicated to every client. A dynamic
  avatar (the server's, and a client's own) stands in a flow field of that wind in its avatar
  world, and its walker (840 N) holds against a breeze: in 9 m/s it moves 5 mm in 2 s, in
  75 m/s 13.6 m. A kinematic avatar holds while the wind's drag on it is within what its
  walker grips and slides downwind past it: still in 9 m/s, 23.1 m in 1 s in 90 m/s. The drift is
  folded into its intent, so the server, a client's prediction and a replay agree bit for bit.
- **A floating body** feels the wind on its part above the water and drifts downwind through it.
  The `water` node's field is inertial (PHYSICS_API.md, "Floating bodies"): its damping holds a
  body's heave only, and sideways the water's acceleration carries the body on the waves while its
  drag holds it, so it drifts at the speed where the air's drag on its freeboard balances the
  water's on its hull, plus the current. A 1 × 1 × 0.5 m crate in a 10 m/s wind drifts about
  0.15 m/s.
- **Storms** add their gust fronts to it (Storm wind, above): the physics feel each front where it
  is, the water and the trees the front at the weather's centre (`wind.front`), the rain's slant the
  front at the camera. The weather's storms steer by the wind as authored.
- **Not yet.** Spray.

**Adaptive quality.** A host that knows each frame's wall time (cvcGL's `AriRuntime`: `arigl run`,
the browser, pycvc_gl) runs a closed loop on it ([`scene_quality.h`](../inc/cvc/ariadne/scene_quality.h),
OCEAN-AND-WEATHER-ROADMAP.md §10.10, O21) and steps down how much the scene draws until it holds
`quality.target_fps` (30): a GPU that cannot keep up is back at the frame rate in seconds. Keys
under the scene's prefix: `quality.adaptive` (1; 0 holds the tier and scale, which can then be set
by hand), `quality.target_fps`, and what the loop writes: `quality.tier` (0, everything, to 4, the
least), `quality.scale` (0.5 to 1: how far out each tier's detail is drawn) and `quality.frame_ms`
(the last window's mean frame time). A tier comes back after a calm spell. Only drawing changes,
never the physics, so a run is the same at every tier. On a fixed clock (`arigl snapshot`, a test)
the loop does not run and everything draws at tier 0. The water reads them (its `quality` key
overrides): tier 1 draws the full shading and the persistent foam to half their distance and the
wake's window at half its reach (64 m), and half the spray to half its reach; 2 also the shading to
a quarter, the short cascade and the far grid's waves to half, and no persistent foam (the
whitecaps alone take Monahan's share) and no spray; 3 the
plain Fresnel sea and two cascades; 4 the far grid's waves to a quarter. The wake is drawn at every
tier, on the 64 m window below tier 0, in 1/30 s substeps at 3 and 4 (half the passes).

**Swarms.** A `nav_swarm` node is a swarm of navigating vehicles: libcvc's navigator
(`cvc::nav::sim_world`) driving hundreds of them across a city toward colour-coded rally points with no
global plan, the published trained CoefMLP steering each one. Each part of it that is drawn is a
`swarm_layer` node under it, a node like any other, with its own `visible:`, `tags:` and
`material: { opacity }`. `examples/ariadne/documents/nav_city_swarm.ari` (800 vehicles, 16 targets) and
`nav_city_drive.ari` (60 Humvees on Jolt, 6 convoys) are the retired C++ nav demos `nav_city_swarm`
and `nav_city_drive` as documents. The simulation is core libcvc
([`scene_swarm.h`](../inc/cvc/ariadne/scene_swarm.h)), the drawing cvcGL's
([`swarm_nodes.h`](../inc/cvc/gl/ariadne/swarm_nodes.h)).

```yaml
scene:
  clock: { scale: 3.6 }                 # 60 navigator steps a wall second
  main_view: { hide: [minimap] }        # the map markers are a minimap's alone
  nodes:
    - { node: city, source: { data: city }, tint: satellite }
    - node: swarm
      type: nav_swarm
      city: city                        # a data: entry: the city bundle it crosses
      agents: 800
      belief: grouped                   # shared | grouped | private
      fog: true
      targets: 16
      plant: kinematic                  # or humvee, roboracer, ... (plant_host's names)
      children:
        - { node: swarm_agents, type: swarm_layer, layer: agents, look: humvee }
        - { node: swarm_flags, type: swarm_layer, layer: flags, visible: show.flags }
        - { node: swarm_trails, type: swarm_layer, layer: trails, width: { bind: view.path_width, default: 1.5 } }
        - { node: swarm_belief, type: swarm_layer, layer: belief, material: { opacity: 0.55 } }
        - { node: swarm_dots, type: swarm_layer, layer: dots, tags: [minimap] }
        - { node: chase, type: swarm_layer, layer: follow }   # a track camera's target
```

- **The city.** `city:` names a `data:` entry; once its dataset is ready its world is rasterized onto
  `grid` x `grid` cells (96) over the terrain's extent, at the trained metric (0.05 navigator units a
  metre), and walled at its edge. With no `city:`, or a dataset that fails to load (no network),
  the swarm crosses the synthetic city the trainer learns on, which the `city` layer draws, or the
  node's `arena:`: an open field in metres that the document draws up (`size: 200`, or
  `size: [w, h]` about the origin, or `bounds: [x0, y0, x1, y1]`), on square cells (`grid` along its
  longer side), with `walls:` and `phantoms:` as lists of `[x0, y0, x1, y1]` boxes and a
  `wall_height` (6). A phantom is a wall of a stale map: it is in the map the vehicles set out with
  and not in the field, so it stands in their belief until their sensors' rays clear it. The
  `city` layer draws an arena's walls, and its vehicles are a Humvee long.
- **The swarm.** Its props: `agents`, `belief` (planes: shared one, grouped one a group of 64 and at
  least 2, private one each), `fog` (sensing; off, every plane is the known map), `seed`, `spawn`
  (`opposed`: one edge to the other; `scattered`), `targets` (1 to 64), `reach`, `separate`,
  `sep_radius` and `sep_gain` (in vehicle radii), `plant`, `policy` (a `.cvcnav`; empty: the published
  trained weights, else the built-in net; `default`: the built-in net), `grid`, `sense_every`, and
  `noun` / `groups` for its status line. Each agent is sent to the target of its goal's latitude
  band and wears its colour. Or `vehicles:` lists them, each `{start: [x, y], goal: [x, y], color,
  name}` in world units, in place of the scatter and the targets: each is its own target, in its
  own colour (unset: the targets' hsv colours), and `agents` is how many of the list (all of it
  by default). `route: belief` drives each on an 8-connected A* route over its own belief plane,
  its walls grown by the vehicle's radius: its waypoints are its goals in turn, and it is planned
  again from where the vehicle is whenever a belief flip changes some plane's map, so a believed
  wall bends it until sensing clears the wall (GRL-SNAM's belief route). `range` is the sensor's,
  in world units (60), and `sense_ticks` the navigator steps between senses (4). It steps on the app's world clock, one navigator step every 0.06 s of
  world time, on a worker thread (a browser without threads steps it on the frame's thread).
- **Its keys,** under `keys:` (`swarm`), seeded from the props: `agents`, `belief`, `fog`, `plant`,
  `seed`, `range` and `phantoms` (1: the vehicles set out with the arena's stale map, 0: with the
  field as it is) are what the next build makes (`request: restart`, or `reseed` for one more seed;
  and every `sim.restart`); `separate`, `sep_gain` and `follow` (the agent the `path` and `follow` layers
  follow, -1 none) are live; `follow_at: "x,y"` follows the agent nearest a point;
  `targets.<t>.x`/`.y` move a rally point, and its agents drive to it; `lockstep` 1 makes each frame
  wait for the steps due (a capture). It publishes `stats.*` (`agents`, `planes`, `arrived`, `tick`,
  `fps`, `driving`, `policy`, `city`, `ready`, `status` (a line saying all of it), `vehicle_length`,
  `span`, `wall_height`, `bounds` as a camera `frame` request, `center.*`, `time` (world seconds
  since the build), `range`, `ghosts` (the cells some plane's map blocks that the field does not)
  and `ghosts0` (as built), `replans`), `targets.count` and each target's `color`, and
  `follow_pose.*`. `bench` 1 prints the frame rate on stderr every 120 frames.
- **The layers** (`layer:`): `agents` (a vehicle model, `look: humvee`, a model's name or a mesh
  file, else arrows: the look a world vehicle would have, `vehicle_look_named` and
  `vehicle_look_mesh_of`, so `humvee` is the Humvee in parts, its wheels at rest in a tyre's dark,
  where vehicle-humvee has them, else `Humvee.glb`; with `lod:` on, four quadric-decimated rungs of
  it, each colour role decimated on its own, picked per vehicle by its size on screen: a rung
  takes vehicles at least `lod_px: [24, 8, 3]` pixels in radius, the finest at most `near_cap` (10),
  and off-screen vehicles are culled), `flags`, `goals` (a beacon over each goal, sunk once it is
  reached), `trails` (`segments`, `every` navigator frames, `width`), `path` (the followed
  vehicle's trail; `segments` up to 1024, its whole track; `every` too), `belief` (the walls the fleet has sensed, in the colours
  of the belief planes that saw them), `dots` and `targets` (markers over everything, for a map
  view), `city` (the synthetic city or the arena; with `belief: true` its ground also shows the
  fleet's map, a light per cell it blocks, red where the field has a wall and amber where it has
  none), `ghosts` (those amber cells standing as a see-through wall, worn away as they are sensed
  clear), `plan` (each vehicle to its carrot, what the drive steers at, and on to its route's
  waypoint or its goal), `route` (each route ahead), `sensor` (a ring of the sensor's range round
  each vehicle; `plan`, `route` and `sensor` take `width`, `color` and `tubes`), and `follow` (an
  empty node at the followed vehicle, heading its way, which a track camera names).
- **The panels.** `swarm_controls.ari` and `swarm_minimap.ari` (§6.5) drive the keys; a document's
  `on_tick` points the main camera at the followed vehicle (`viewers.main.camera.track.*`).
- **The ghost story.** `examples/ariadne/documents/nav_fog_ghost.ari` is the fog-of-war ghost
  (libcvc's C++ `nav_fog_ghost`) as a document, on a 2-D map: a 200 m `arena:` whose stale map
  has a phantom wall across the middle, one listed vehicle on `route: belief` with a 35 m sensor,
  and the `city` (`belief: true`), `ghosts`, `plan`, `route`, `path` and `sensor` layers. Its
  route bends round the wall's end until the sensor clears it, then goes straight through; the
  four-beat caption is its `on_tick` reading `stats.time` and `stats.ghosts`. Its other scenario,
  `dynamic`, turns `phantoms` off and lists a second vehicle crossing the first one's path.

**Generated terrain.** `source: { terrain: { generator, size, resolution, seed, amp, file,
preset } }` draws a `cvc::world` terrain generator's ground as such a heightfield: `fbm` (the
analytic relief the terrain lab stands on; the default), `dem` (an elevation `.npy` at `file`, a URI
or a path relative to the document, stretched to `amp`), or one the host registered on its app
(`cvc::world::register_terrain_generator`). Sea level is 0 m: every generator lays its ground with
0 m as the shoreline, its floor `world_sea_share` (34/90) of the relief below it (the island preset
stands its dome in the sea), so `water_level` raises or lowers the sea from there and a lower or
higher relief never floods or drains the world. The size defaults to 1200 and the resolution to one
vertex per 5 m (at most 2049). A `heightfield:` source takes the same `generator:` keys, its
layers adding on top. The `generated_world` node type uses the same generators (its `terrain:`,
`city:` and `terrain_file:` props; `world_controls.ari` switches them live). Its first world is
made while the document loads.

**Themes and model assets.** The node's `theme:` (`world.theme` live; `generated_world_params::theme`)
names a world theme ([`world_theme.h`](../inc/cvc/world/world_theme.h)): data that says which
textured model assets the city builds and which trees it plants where. A theme lists building
archetypes (an asset, a weight, the urbanity band it suits, a scale range, and how many street lots
it may span) and tree archetypes (an asset, a weight, a scale range and a biome rule: the ground's
height over the water, its slope, the distance to the nearest water). The city tries a building
archetype on a share of its lots, the one that fits the lot (or the lot and its neighbour) at its
real size, its front on the setback line, and builds the procedural massing elsewhere; the scatter's
trees become tree archetypes where their biome holds, and stay L-system trees elsewhere. The
built-ins are `temperate_town` (brick shops, brownstones and offices; oaks inland), `coastal_town`
(the same streets; palms along the coast, oaks inland), `tropical` (palms everywhere but steep
ground) and `port_town` (container yards on the lots within 80 m of the sea or a lake: shipping
containers in rows, stacked up to three high, on a concrete pad; the coastal town behind); a host
adds its own with `register_world_theme`, or reads one from JSON (`world_theme_from_json`). A
building archetype may keep to the water's edge (`max_water_m`, to the sea or a lake, not a pond)
and fill its lot as a `yard` of its model (`layout`, `max_stack`). `theme: none` (the Terrain Lab panel's first Theme) is no theme. Every draw is keyed
on its spot, so the same params, theme and available assets make the same world.

An asset is a glb and its coarser LODs beside it, described by `<name>.asset.json` (schema
`cvc-model-asset/1`, [`model_assets.h`](../inc/cvc/world/model_assets.h)), as the cy-pca
`building-*`, `tree-*` and `prop-*` cvcpkg packages install them to `share/cvc-scenes/shared/`. The
app's catalog (`model_catalog_of`) finds them there under the cvcpkg prefix (`CVCPKG_PREFIX`,
`CVC_PREFIX`), the nav bundle's `shared/`, and `CVC_MODEL_PATH`. Each archetype also names the
package its asset ships in (`package`); the GL host fetches a theme's packages that are not
installed through the data store ([`world_model_packages.h`](../inc/cvc/ariadne/world_model_packages.h)),
as a `cvcpkg://` data entry is fetched: natively the full package (with the network on,
`--net-allow https://cvcpkg.org`), in a browser its `-web` edition (the coarser LODs only). The
first world is made from what is installed while the fetch runs, and the world regenerates once
when any arrive; an asset that is neither installed nor fetched is left out, as if the theme did
not name it. The renderer draws each placed copy as a LOD ladder
of the asset's rungs (their switch distances from each rung's `world_error_m`), all copies sharing
one set of buffers and textures, so only the copies near the camera draw at full resolution. The
model buildings and a yard's containers collide as boxes; the trees are drawn only. A world's bundle carries its models in
`models.json`. An edit to a `world.*` key then waits (`world.pending` is 1) until
Regenerate (`world.request: regenerate`) or Randomize, so several settings change in one rebuild;
`world.auto` (the node's `auto_regenerate`) rebuilds after every edit instead. Every rebuild and
every repaint (`world.color`, at once) is a sliced task on the app's scheduler
([`sliced_task.h`](../inc/cvc/core/sliced_task.h), as `fe_lab`'s jobs are): `cvc::world::world_builder`
and `surface_painter` step it a few rows at a time, on the background pool natively and a few
milliseconds a frame on single-threaded wasm, so the old world stays on screen until the new one is
swapped in. `world.busy`, `world.progress` (0–100) and `world.phase` (the stage and its percent)
follow it, and `world.request: stop` ends it, keeping the world shown. `world.request: save` (the
panel's Save) writes the world shown as a bundle to `world.save.file` (the node's `save_as`, else
its dataset's name): a directory beside the document, or a zip when it ends in `.zip`, in a browser
a zip download; `world.save.exports` adds `export/` for other software (the terrain as
`terrain.glb`, a 16-bit `heightmap.png` and `heightmap.json`), and `world.save.status` says where it
went or why not. The saved world loads again as a `data:` entry (`uri:` it, `as: city_bundle`), the
same world: the same hash. Joined to a relay whose document runs the same node (its
`conf.rooms.<room>.world_on` lists it; `GeneratedWorldRelay`), the node makes the world the relay
has, and its Regenerate, Randomize and `world.auto` edits go to the relay as
`(room-call "server.regenerate" NODE PARAMS)` instead of being made here: the relay makes them for
a connection `server.rcon` made an admin and refuses anyone else, and the world it makes comes back
to every client through `world_on`. `world.request: rcon` sends `world.server.password` as
`server.rcon` (and clears it), and `world.server.status` says what the relay did. Its trees and rocks draw
with level of detail: a `LodGraphicsNode` ladder per 128 m ground cell (under `<id>_props`,
`<id>_foliage` and `<id>_needles`), chosen each frame by screen error. Every rung is the same
full-maturity tree, coarser further off: rung 1 from 260 m (three-sided tubes, none under 5 cm, the
leaves as solids), rung 2 from 700 m (a trunk and a crown with the tree's colour and coverage), the
radii scaled by the quality preset (the wasm build coarsens sooner). The ground does too: the node
draws nothing itself but holds the texture, and its children are a ladder per chunk of 64 terrain
cells (doubled until at most 16 chunks span the world). Rung k keeps every 2^k-th sample, down to 4
cells a chunk, so every rung is the terrain's own surface, points, normals and UVs, with fewer
triangles. A chunk coarsens once its largest height error falls under the preset's pixel budget,
and stays within one rung of each neighbour; skirts hung from the edges two chunks share hide the
seam. The chunks share the node's one texture and take its `casts_shadow`, `shader:` and
`material:` keys. Physics, nav and `ground:` read the full terrain. The roads shape that terrain
rather than lie on it (`cvc::world::road_grade`): each is level across, climbs at most 12% (5% into
a junction), changes grade gradually and stays above the water, keeping to a gentle hill and cutting
through a steep one, with the ground cut or banked to it, so a vehicle drives them without
bouncing; every street is two Humvee lanes wide, drawn as smooth strips with a dark yellow centre
stripe. The water is a surface per terrain chunk with any
under it (`<id>_water`), level at the water line on its chunk's LOD rung, coloured by the depth
under it (`cvc::world::water_colour`: the bed absorbed red first, so the shallows read sandy, then
green, then deep blue) from one texture over the world (`cvc::world::paint_water`) that is clear
wherever the full terrain mesh is dry, so the water ends at the mesh's own shoreline at every rung;
the ground's texture paints the water's colour where the mesh is under it, so a coarse rung's
ground that rises over a lake still reads as lake. `water: 0` leaves it out.

**The fast render path.** A big static world draws fast when it is a few merged meshes and its
shadow maps are re-baked rarely and spent where the camera looks. These keys say so
(`examples/ariadne/documents/terrain_lab.ari` uses all of them but `casts_shadow: false`: its
ground casts, so its ridges shade its valleys):

```yaml
scene:
  shadows:
    enabled: true
    resolution: 4096
    update_interval: 4
    softness: 2                 # the edge filter's radius in map texels (0: one hard tap)
    focus: camera               # or { follow: camera, min_radius: 150, max_radius: 600,
                                #      per_distance: 3, lead: 0.5, lift: 20, ground: <node> }
                                # or { center: [x, y, z], radius: r }: a fixed sphere
  lights:
    - light: sun
      rig: three_point
      sun: true                 # the key a directional sun over the whole world, not a spot whose
                                #   cone ends in a circle on a large ground (aimed by the focus)
      back: 0
      wash: 0                   # or { intensity, count, height }; 0 drops the downlight ring
  nodes:
    - node: ground
      casts_shadow: false       # receives shadows, casts none, never forces a re-bake (no
                                #   self-shading: a valley is not shaded by its ridge)
      material: { opaque: true }  # drawn opaque: no per-texel alpha scan of its texture
```

A camera focus spends the maps on a sphere `lead` radii ahead of the focal point, of radius
`min_radius + per_distance × (eye-to-focal distance)` clamped to `max_radius`, `lift` over the
`ground` node's heightfield; `tick_scene` re-aims it every frame, and the maps re-bake once it has
moved a fiftieth of its radius. Past it the scene is lit unshadowed.

Between bakes (`update_interval` over 1) the maps hold every caster where it stood at the last bake.
A caster that has moved since, such as a body on the water or a vehicle, is shaded as it stood
then. So it never shadows itself where it has moved behind its baked surface; before, a bobbing
crate flashed at the bake cadence. The shadows it throws, and the shade it receives, catch up at
the next bake.

**Physics.** A scene-level `physics:` block declares a rigid-body world
(`cvc::physics::world`), and a geometry node's `body:` gives it a body there:

```yaml
scene:
  physics:                      # all optional; physics: {} takes the defaults
    gravity: [0, 0, -9.80665]
    fixed_dt: 0.0083333         # a whole number of the clock's quanta (1/120 s); 0 = one quantum
    backend: auto               # auto (Jolt when built) | jolt | null (bodies placed, never moved)
    materials: { ice: { friction: 0.05, restitution: 0.0 } }
  nodes:
    - node: terrain
      source: { heightfield: { size: 20, resolution: 41, layers: [{ kind: dome, amplitude: 1, radius: 6 }] } }
      body: static              # the motion alone; a heightfield is always static
    - node: crate
      source: { box: { size: [1, 1, 1] } }
      transform: { position: [2, -1.5, 4] }
      body:
        motion: dynamic         # dynamic (default) | kinematic | static
        shape: auto             # auto | box | sphere | hull | mesh | terrain
        mass: 10                # kg; 0 = density (default 1000 kg/m^3) x volume
        material: ice
        velocity: [0, 0, 0]     # world m/s at the start; angular_velocity in rad/s
        linear_damping: 0.05    # and angular_damping
```

- **Shapes.** `shape: auto` collides with what the node draws:
  - a heightfield as terrain;
  - a box or sphere primitive as itself;
  - a plane as a thin slab under it;
  - any other mesh as its convex hull (moving), or itself (static).

  `box` and `sphere` on another mesh fit its bounds, and the node's scale is baked into the shape.
- **Drawn as a model.** A geometry node's `model:` draws a model in place of what it draws, fitted
  into the box its own geometry spans: stood upright (a `.glb`/`.gltf` file's +Y up turned to +Z;
  any other file is taken as +Z up) and scaled on each axis to fill the box, its base colour
  texture on it untinted. Its body keeps the node's own shape: the model goes in from a scene tick
  after the bodies are made, so terrain_lab's crates float as their boxes and are drawn as the
  crate. `model:` is `{ data: NAME, file: FILE }`, FILE in the package of the document's `data:`
  entry NAME (loaded when the scene is realized; the node draws its own geometry until the model
  is ready, and keeps it when the package cannot load and no local install of the file is found);
  or a file; or a model's name found where the vehicle models are installed (`cvc-scenes/shared`,
  `<name>.glb` too). A model that cannot be had warns and leaves the node as it was. In
  terrain_lab: `data: { crate: { uri: cvcpkg://cy-pca/prop-wooden-crate, path:
  share/cvc-scenes/shared, load: lazy } }` and, on each crate, `model: { data: crate, file:
  WoodenCrate.glb }` (cvcGL's `node_model_look`, `boxed_model_state`, `set_boxed_model`,
  [`vehicle_view.h`](../inc/cvc/gl/ariadne/vehicle_view.h)).
- **A kinematic body** moves at its `velocity` and `angular_velocity` from the start: forces and
  contacts never change them, and it pushes the dynamic bodies it meets. A document cannot pose
  one yet; a pose entity's chassis (below) is a kinematic body the world poses.
- **Placement.** Each body starts at its node's world pose, composed from the scene's transforms
  (a nested node's included).
- **Stepping.** The world runs on `app.world_clock()`, driven as `clock: {}` would drive it, and
  steps by the quanta due. With a renderer, `tick_scene` does that and draws each moving body's
  node at the body's pose, between the last two steps, wherever the node sits in the hierarchy.
  Each step runs on Jolt's own workers beside the stepping thread wherever there are threads: up
  to three natively, two in a browser built with threads, none without. Its vehicles' wheels,
  its collisions and its islands are shared among them, and a run is the same on any number. 40
  Jolt vehicles step in about 1.8 ms on three workers against 3 ms on none, 120 in 5 against 12.
- **Headless.** The world is core libcvc's (`cvc::ariadne::SceneWorld`,
  [`scene_world.h`](../inc/cvc/ariadne/scene_world.h)), so it runs with no renderer too. An
  `AppRuntime` with no `SceneAdapter` (`ari`, `ari test`, pycvc's headless `AriApp`, `arix`)
  builds the world from the scene alone and steps it on the clock in `drain()`, on real time; a
  paused clock with step requests, or lockstep, makes that deterministic. Nothing is drawn, and a
  scene with no world still loads with "scene ignored" (unless `requires:` lists `gl.scene` as
  optional, §5.7). The same document reaches the same world
  state drawn or not, bit for bit (`cvcgl_ariadne_physics`). A geometry node's body, a
  `generated_world` node's and a data node's run headless; another custom node's needs a
  renderer. `AppRuntime::scene_world()` is the world it runs.
- **Step and restart.** Every `AppRuntime` handles `sim.step` and `sim.restart`, the bare-name
  events `sim_transport.ari`'s Step and Restart buttons raise; a host's own `on("sim.step", ...)`
  replaces them.
  - `sim.step` (`AppRuntime::step_world(n)`) adds one to the scene clock's step key
    (`<prefix>.sim.step` by default), and the clock runs that many more quanta, paused or not.
  - `sim.restart` (`AppRuntime::restart_world()`) puts `app.world_clock()` back to tick 0 and
    rebuilds the scene's world as the document built it (`SceneWorld::restart`, headless or
    drawn): the same world object, with every body back where its node put it and at rest unless
    it declared a velocity. A generated world keeps the world it has now, and the drawn bodies are
    bound to their nodes again. Stepping a restarted world gives the same state as stepping a world
    loaded fresh (`ariadne_scene_world_test`, `cvcgl_ariadne_physics`). It then adds one to
    `<prefix>.sim.restarts`, so a program or a host can reset state of its own.
  - pycvc's `AriApp` has `step_world(n)` and `restart_world()`.
- **A generated world's body.** `body: {}` on a `generated_world` node is the world's colliders:
  its terrain and its buildings, each a static body (`shape:` and `motion:` do not apply), and
  invisible walls just outside the terrain's edge, so nothing leaves the world over it; a vehicle
  touching one has hit an obstacle. That is the node's `edge: wall`, the default; `edge: shore`
  lines the world with a beach instead, the ground falling under the sea over a band at the rim
  (20 % of `half`, 50-300 m), its corners rounded and its coastline wandering, with the sea drawn
  on past the world, and no walls; `edge: none` leaves the edge open. The shore's band is a
  beach's profile: the sea floor shelves up to a 1 in 12 surf zone, so a water node's swell
  shoals and breaks across it, then a 1 in 10 beach face rises to a sand berm 1.5 m up, so its
  swash runs well up the beach on every side (to windward most); the streets keep behind it.
  A world with walls or none hangs over a rock: under its rim a cliff falls into a ragged cone
  about half of `half` deep (`world::world_underside`, drawing only), so seen from beneath it is
  a chunk of ground floating in the air. It is live too: `world.edge`
  (0 wall, 1 shore, 2 none), the World panel's Edge, which Regenerate applies. A data node's world
  always has the walls. The
  world is made in core libcvc ([`scene_generated_world.h`](../inc/cvc/ariadne/scene_generated_world.h)),
  so headless the scene's world runs the node itself: it seeds the `world.*` keys, makes the
  world as the document says, publishes `world.stats.*`, and makes a new world at once on
  Regenerate (or on an edit while `world.auto` is on). Drawn, cvcGL's node makes it as a sliced
  task. Either way each world is the node's dataset `data.<id>` (§5.17, made datasets): the
  world written as a version 2 city bundle and read back, so the body is that dataset's world, as
  a data node's is, and a new world replaces it in place. `SceneWorld::generated_world(id)` is
  the world as made, headless or drawn: its raster, roads, buildings and water.
- **A data node's body.** `body: {}` on a `source: { data }` node collides with its dataset's
  world, terrain or geometry once the dataset is ready, and again each time it changes. The
  scene's world takes them, headless or drawn, and it needs the scene's `physics:` block.
- **Made colliders stay put.** A generated world's and a dataset's colliders sit where they were
  made: the node's transform does not move them (it warns).
- **Telemetry.** Each frame that steps publishes `physics.stats.{tick, time, step_ms, bodies,
  active_bodies, contact_events, saturated}` under the document's prefix, drawn or not (a
  `scenes:` entry's under `scenes.<id>.physics.stats`), and also, at the telemetry rate:
  - `step_ms_history`: the last 120 step times, comma-separated, which a `plot:` draws;
  - `nodes`: a line per node with bodies, giving its bodies and the ones awake;
  - `vehicles`: a line per vehicle (below), with the world's entities' keys (`entities.*`).
- **The telemetry rate.** `physics.telemetry_hz` (seeded `10`) is how many
  times a second of world time those are written. A period is `round(1 / (rate × fixed_dt))`
  steps, counted from tick 0, and the frame whose steps cross into a new one writes them, so they
  are written at the same ticks at any frame rate, drawn or not. `0` writes them every frame that
  steps. A world that stops (physics off, or the clock held) writes them once more, so they show
  where it stopped.
  - **A change:** libcvc used to write them every frame. A panel reads them at 10 Hz,
    and a document or host that reads an entity's pose or the lines every frame now sees them
    change at that rate: it sets the rate it needs, or `0`.
  - **Why:** written every frame as text, two dozen vehicles' keys cost a browser's frame more than
    drawing them did.
- **Physics on and off.** `physics.enabled` (seeded 1) turns the stepping off and on. While it is
  off, the world holds still and the clock runs on, so the steps due are dropped. Turned back on,
  the world carries on from where it stopped without catching up. `world_physics.ari` is the
  panel for it: physics on, pause, speed, step and restart, and the telemetry.
- **Worlds.** A scene can have several worlds and switch between them. `world: <name>` on a node
  makes it part of the world called `<name>`, such as a `generated_world` node, a data node (a
  city bundle), a terrain or a flat ground. One world is on at a time, and the others' nodes are
  out of the physics world and not drawn:

  ```yaml
  scene:
    physics: {}
    world: { source: generated, cell: 2 }   # the world on at the start; the grid's cell (m)
    nodes:
      - { node: land, type: generated_world, world: generated, body: {} }
      - { node: city, source: { data: city }, world: data, body: {} }
      - { node: square, source: { box: { size: [200, 200, 1] } }, world: flat, body: static }
  ```

  - **Its own thread.** `world: { thread: true }` steps the world on a thread of its own where the
    host can: arigl in a window, natively or in a browser built with threads, runs its local holon
    on a worker (`world_worker.h`), as `--world-thread` asks for any document. Elsewhere (a
    browser without threads, a snapshot's fixed clock, a headless host) the world steps on the
    frame's thread as always. A navigator for hundreds of vehicles at a fast clock wants it.
  - **Switching.** `<prefix>.scene.world.source` names the world on. It starts as the block's
    `source:`, else the first node's world. Writing another name switches at the next step,
    headless or drawn (`SceneWorld::bind_worlds` / `set_world`).
  - **What the runtime publishes.** Under `scene.world`:
    - `sources`: the worlds' names, one per line;
    - `node` and `kind`: the world's nodes, and whether it is generated, data, terrain or flat;
    - `ready`: 1 once the world has its world (a generated world made, a dataset loaded);
    - `rev`: goes up each time the world on changes, on a switch, a Regenerate or a reload;
    - `status`: a line saying where it stands;
    - `on.<node>`: 1 for each node of the world on, 0 for the others'.
  - **Drawing.** A world node with no `visible:` of its own follows `scene.world.on.<node>`, so
    only the world on is drawn.
  - **The grid.** With `cell:` the runtime also publishes the navigator's grid of the world on
    (`scene.world.grid.{rows, cols, cell, occupied, summary}`, `SceneWorld::grid`):
    - a generated or data world's grid comes from its world;
    - a terrain's from its height field;
    - a flat ground's is an open walled grid over its footprint, with the world's other static
      nodes that stand 0.5 m or more over it blocked under their footprints (a city of boxes).
  - **The panel.** `world_source.ari` picks the world, and shows its settings and readiness:
    - for a generated world, `world_controls`' widgets;
    - for a data world, its loading progress, plus loading another bundle into the same dataset.
    Its `world:` arg is the key root (default `scene.world`), so it can drive another world
    runtime's keys by their absolute path, as `world_physics`' `physics:` arg can.
  - **Restart.** `sim.restart` rebuilds only the world on.
- **Vehicles.** The document's top-level `world:` block lists the vehicles it offers
  ([`world_rules.h`](../inc/cvc/ariadne/world_rules.h)), and the scene's world runtime spawns
  them into the scene's own physics world, headless or drawn
  ([`world_vehicles.h`](../inc/cvc/ariadne/world_vehicles.h)). They collide with the scene's
  bodies, step on the world clock with them, and drive on the world that is on:

  ```yaml
  world:
    vehicles:
      archetypes:
        humvee:
          vehicle: humvee                                    # a preset: humvee, roboracer
          ranges: { mass: [2000, 3500], max_speed: [5, 20] } # what a spawn may set
          controllers: [nav@1, none, external]               # the first is a spawn's default
        racer:
          vehicle: { preset: roboracer, max_speed: 6 }       # a preset with overrides
          look: { file: racer.glb, scale: 1, yaw: 90, z: 0 } # default: the chassis box
        truck:
          plant: dynamic4w:humvee                            # the four-wheel model, a Humvee
        boat:
          plant: dynamicboat:launch                          # a boat: launch or jonboat
        scout:
          plant: kinematic
          nav: { goal_radius: 12, rays: 40, range: 30, fov: 180, sense_every: 2 } # its navigator's
  ```

  - **Archetypes.** Each names its plant, its body (a preset, with `mass`, `max_speed`,
    `max_accel`, `max_decel` or `max_steer` over it), its look, the ranges a spawn's settings are
    held to, and its controllers: `nav@1`, the navigator, `none`, `external` (its intent
    alone drives it), or `pose` (an outside simulation places it; below).
  - **An archetype's navigator.** `nav:` gives its vehicles navigators of their own, set as the
    world's but for what it names: `goal_radius`, how near its goal (m) nav@1 has arrived (the
    world's 3 m; an entity's `reach` is it plus half its length); and what the navigator senses
    under fog: `rays` rays out to `range` m over `fov` degrees, every `sense_every` navigator
    ticks (the world's 120 rays out to 60 m a Humvee's length, all round, every 4). One per vehicle
    type, as the demos keep them.
  - **Plants.** Every plant runs in the scene's world, on its clock, and meets its bodies (the
    buildings, the props, the other vehicles):

    | `plant:` | The vehicle | Its body in the world |
    |---|---|---|
    | `jolt` (the default) | a Jolt vehicle: wheels, suspension, engine and gearbox | the vehicle's chassis: its body box, a Humvee's cabin up to its roof (1.88 m), so it rests on its roof or side at its outline, and its underbody down to its 0.43 m ground clearance, so another's bumper meets it rather than running in under the box; swept (Jolt's linear cast), so two closing fast stop on each other |
    | `dynamic` (`dynamic:<preset>`) | the dynamic single-track model: tires, load transfer, actuator lag, with its energy books | its chassis box, which the world's contacts push back into the model |
    | `dynamic4w` (`dynamic4w:<preset>`) | the four-wheel model with suspension: each wheel on the ground under it | as `dynamic`'s |
    | `kinematic` | nav's bicycle | a kinematic box: it pushes what it meets, and nothing stops it (the navigator keeps it off the buildings) |
    | `dynamicboat` (`dynamicboat:<preset>`, `launch` or `jonboat`) | a boat (`dyn_boat_plant`): a hull, a propeller and a rudder or outboard, on the world's water (a `water` node's field, or still water at the world's water level the runtime adds without one); its navigator plans on the water deep enough for it, the land blocked. `vehicle:` overrides only `mass` and `max_speed` | its hull, afloat |

    `dynamic:<preset>` names the vehicle as `vehicle: <preset>` does. The dynamic models take one
    substep of each world step, so they step with everything else; each plant's entities have a
    navigator of their own on the world's grid. The kinematic bicycle steers each of its
    substeps, so it has no one command to blend with: there a `blend` intent replaces.

    A spawn may name a plant other than its archetype's (`vehicles.spawn.plant`,
    `entity_spec::plant`), as a gym's agents do. A kinematic box meets no building in the
    physics world, so its obstacle contacts are its footprint on the grid's blocked cells, and
    two kinematic boxes touch when they overlap.
  - **Looks.** With no `look:`, a humvee is the real Humvee from the vehicle-humvee package, with
    its texture, when it is installed (`find_vehicle_model`: beside `$CVC_NAV_BUNDLE`, else in
    `share/cvc-scenes/shared` or `share/cvc-scenes/*/` under `$CVC_PREFIX`, `$CVCPKG_PREFIX`,
    `$CONDA_PREFIX` or the program's prefix). It is the Humvee in parts, its wheels rolling and
    its front pair steering (a parted look, below: the package's `humvee/chassis.glb`,
    `humvee/wheel.glb` and `humvee/rig.json`, from 1.0.0+cvc.5), when the three are installed
    together; else the one-piece `Humvee.glb`, oriented and scaled to the chassis as the nav demos
    do it, its wheels still. Either stands on the ground under the chassis. Anything else, or a
    humvee without the package, is its chassis box in the entity's two colours, with a cabin and
    wheels. `look: { model: humvee }` names a model, `file:` a mesh beside the document and
    `asset:` a document asset; `fit: true` orients and scales a file as a model is; `scale:`,
    `yaw:` and `z:` place it. `model: humvee` is the Humvee in parts too, unless it has `scale:`,
    `yaw:` or `z:`, which only the one-piece model takes; `file: Humvee.glb` is the
    one piece always. `look: { data: NAME, file: FILE }` takes FILE out of the package of the
    document's `data:` entry NAME (§5.17), so a model comes from cvcpkg rather than with the
    document, e.g. `data: { humvee: { uri: cvcpkg://cy-pca/vehicle-humvee, path:
    share/cvc-scenes/shared, load: lazy } }` with `look: { data: humvee, file: Humvee.glb }` (the
    one piece) or `look: { data: humvee, chassis: humvee/chassis.glb, wheel: humvee/wheel.glb,
    rig: humvee/rig.json }` (in parts, as `world_lab.ari` draws it). It is fitted unless
    `fit: false`. The resolved look carries the entry's source and path (`uri`,
    `subpath`), so it is whole without the document: a client fetches the same package. The view
    asks the app's data store for the package (`vehicle_model_state`, `vehicle_view.h`) and draws
    the box while it loads, then the model. When the package cannot load (the host's network is
    off: `--net-allow https://cvcpkg.org`; no such package), a local install of the file by its
    name is used (`find_vehicle_model`), else the box. `texture: false` draws a model (one-piece or
    parted) in the entity's colours instead of its texture, so a fleet's teams read at any
    distance (an entity layer's coarse rungs are in them already).
  - **A model in parts.** A one-piece model is one mesh: its wheels are in it and cannot turn. A
    parted look is the chassis without its wheels, one wheel, and a rig that says where the
    wheels go, so each wheel is drawn on its own and rolls and steers as the vehicle drives:

    ```yaml
    world:
      vehicles:
        archetypes:
          rover:
            vehicle: humvee
            controllers: [pose]
            look: { chassis: rover/chassis.glb, wheel: rover/wheel.glb, rig: rover/rig.json }
          inline:
            look:
              chassis: rover/chassis.glb
              wheel: rover/wheel.glb
              rig:
                radius: 0.47       # the wheel mesh's; none: half its size across its axle
                hubs: [[1.6, 0.94, 0.48], [1.6, -0.94, 0.48], [-1.6, 0.94, 0.48], [-1.6, -0.94, 0.48]]
                steer: [0, 1]      # the hubs that steer; none given: the front axle's
                mirror: turn       # the right wheels: turn (the default), reflect or none
          packaged:              # the three in a data: entry's package
            look: { data: parts, chassis: chassis.glb, wheel: wheel.glb, rig: rig.json }
    ```

    - **The parts.** All three in one frame: metres, x forward, y left, z up (`up: y` in the rig
      for glTF's own: +y up, +z forward, +x left). The wheel mesh is the left wheel, its axle along
      y and its outside toward +y; it is taken about its middle (its bounds' centre), wherever its
      file has it. Files sit beside the document, else where the vehicle models are installed
      (`find_vehicle_model`: `rover/chassis.glb` under `share/cvc-scenes/*/`), so a package can
      ship them; with `data:`, they are files in that entry's package, loaded as a one-piece data
      look is (the box until it loads).
    - **The Humvee in parts.** vehicle-humvee (1.0.0+cvc.5 on) ships its Humvee so beside
      `Humvee.glb`: `share/cvc-scenes/shared/humvee/chassis.glb` (the chassis without its wheels),
      `humvee/wheel.glb` (the front left wheel about its hub) and `humvee/rig.json` (its four hubs
      and radius; it steers the front pair, `mirror: turn`), all in the rig's frame, z up, made by
      graphics-assets' `tools/split_wheels.py`. A humvee with no `look:`, or `look: { model:
      humvee }`, is drawn so when the three are installed in one directory (`resolve_vehicle_looks`;
      an older package has no `humvee/`, so it is the one piece). Its resolved look keeps the
      one-piece model's file as well (`vehicle_look::path`): a relay passes an entity's look on as
      its kind and file alone (`room_entities.h`), so a room's clients draw the one piece.
    - **The rig** (`cvc::ariadne::vehicle_rig`), inline or a file of a map, YAML or JSON:
      `radius:` (or `wheel: { radius: }`), `hubs:` (a list of `[x, y, z]`, or a map whose `xyz:`
      lists them and whose `order:` names them, so `steer:` may name them), `steer:` (by index or
      name), `mirror:` and `up:`. Any other key is ignored, so a rig file keeps its provenance
      beside it (`source:`, `frame:`, `size:`). How the right wheels (y < 0) are drawn: `turn`, the
      mesh turned half a turn about its upright; `reflect`, the mesh mirrored across its xz plane
      (for a tread that must run the same way); `none`, as the mesh is.
    - **The fit.** The rig is fitted to the vehicle on each axis on its own: along x its axles on
      the vehicle's (its wheelbase over the rig's), across y its track, up z its wheels the
      vehicle's size (the vehicle's wheel radius over the rig's); its ground, its hubs' mean
      height less its radius, on the ground under the chassis. Each wheel is the mesh scaled to the
      vehicle's wheel radius, alike on every axis, at its hub. `scale:`, `yaw:` and `z:` do not
      apply to a parted look.
    - **The wheels' motion.** Each frame each wheel is posed from its vehicle's wheels as its
      plant or its poses have them (`WorldVehicles::wheels`, `parted_wheel_poses` in
      `vehicle_view.h`): at its hub; at the height of the plant's wheel nearest it on its side (a
      Jolt wheel on its suspension, a dynamic4w's on the ground under it, a pose entity's on the
      ground under it); rolled by that wheel's spin; and, when the rig steers it, turned by the
      steer of the plant's steered wheel nearest it: a Jolt vehicle's and a dynamic4w's own angle
      for each wheel, a pose entity's its pose's steer. A wheel's spin is the way its chassis has
      gone over its radius, integrated each physics step, on every plant and for a pose entity
      (its pose's speed); a Jolt wheel's is its own rotation, slip and all. So a `pose` entity's
      wheels turn as fast as its host's `speed` says, and steer as its `steer` says: a host
      passes both with each pose (`entity_pose`, the pose keys or the packed poses).
    - **Nodes.** The entity's group `vehicle_<id>` holds `vehicle_<id>_chassis` and
      `vehicle_<id>_wheel<k>` (a group posed each frame, its mesh `vehicle_<id>_wheel<k>_mesh`
      under it), the wheels in the rig's order. The wheels cast no shadow: the chassis's is the
      vehicle's, and each turning wheel would be a moving caster the shadow cache redraws on its
      own. The catalog publishes the parts too:
      `<vehicles>.archetypes.<id>.look.chassis`, `.look.wheel` and `.look.rig` (the rig's file, or
      an inline rig's text, `vehicle_rig_text`), so a `vehicle_preview` draws them, at rest.
    - **Later.** Each wheel's own suspension travel for a `pose` entity: today its wheels stand on
      the ground under them, so on uneven ground the hubs follow the ground, not a simulated
      suspension. That needs per-wheel state in `entity_pose` (and the packed poses).
  - **Entities.** A spawn (`WorldVehicles::spawn`, or the keys below) is an entity with an id,
    an identity (a name, a team, two colours, key/value metadata), a controller and its
    settings. `nav@1` drives it from goal to goal across the world's grid (the scene's
    `world: { cell }`, 2 m by default), with the default policy or a trained `.cvcnav` (loaded
    once per runtime per content hash). `none` parks it where it starts. A switch to another
    world, a Regenerate or a reload places every entity again on the new ground; `sim.restart`
    puts each back where it started, at rest.
  - **What the runtime publishes.** Under `vehicles`: the catalog (`archetypes.names`, and for each
    archetype its size, mass, power, top speed, wheelbase, plant, controllers, look and ranges),
    `selected` and `selection.*` (the selected archetype as a spawn would make it now), and
    `status`. Under `entities`: `ids`, `count`, `rev`, `summary`, and for each entity its
    identity, pose (`x`, `y`, `z`, `yaw`), `speed`, `power_kw`, `energy_wh`, `wh_per_km`,
    `distance`, `wheel_load`, `aero_force` and `gear` (the dynamic models give their books'
    power and energy, and an odometer), and `command.steer` / `command.accel`
    (what its plant took on the last navigator tick) with `command.by` (its controller, `intent`,
    `blend`, `hold`, or `pose`). `physics.stats.vehicles` has a line per vehicle, its plant named
    (a summary fleet's one line for the vehicles that have no keys, as in `entities.summary`).
    An entity's keys are all written when it is listed, and again whenever the entities change
    (`rev`: a spawn, a placing, a removal). Between those, its pose, speed, books and command, the
    summary and the fleets' keys are written at the world's telemetry rate (`physics.telemetry_hz`,
    above). The identity, `ids`, `count` and `rev` are never late, nor is what a fleet says
    (`status`, `drives`, `planes`, `plans`): a change to one writes that fleet's keys at once.
  - **Intents.** Any entity can be steered from outside. A document, a script or a server writes
    its keys, and a C++ or Python host calls `WorldVehicles::set_intent` (`pycvc.WorldEntities`,
    below). Each navigator tick (0.06 s by default, `cvc::kSimTick`) reads them, and a change
    replaces the intent it had:

    | Key, under `entities.<id>` | What it is |
    |---|---|
    | `intent.mode` | `replace`: the intent's command in place of the controller's; `blend`: `weight` of it and `1 - weight` of the controller's; `off`: the controller's alone. Empty: `replace` when a steer or an acceleration is given |
    | `intent.steer` | the bicycle angle, rad, + left, held to the vehicle's lock |
    | `intent.accel` | m/s² along its heading (from rest a negative one backs it up), held to its top speed as the navigator's command is |
    | `intent.weight` | the blend's share, 0 to 1 (default 0.5) |
    | `force.x`, `force.y` | m/s², world frame: a push added to the drive's force (the goal's pull and the walls' push), as `cvc::nav::ext_force` adds one. It works under any command but `replace` |
    | `force.steer` | `0` keeps the force out of the drive's steering (default `1`). Each plant's drive has one such switch, on while any of its entities' force asks for it |

    An `external` entity has no command of its own: `replace` and `blend` both drive it, and with
    no intent (or `off`) it brakes to a stop and holds there. `world: vehicles: intents: <path>`
    names a second table, read the same way, by id or by name: `<path>.<id>.intent.*` or
    `<path>.<name>.intent.*` (for a name that is a state name). The path resolves as a bind does,
    so `/drive` is outside the document's prefix. That is how a server document steers: it
    publishes the namespace (`server: publish: [drive]`), the relay replicates it, and its program
    writes `(state-set "drive.lead.intent.accel" "2")`. The C++ setter, `set_intent`,
    `clear_intent` and `intent`, may be called from any thread.
  - **Poses: entities an outside simulation runs.** An entity with the `pose` controller is not
    driven at all: no plant integrates it, and no navigator plans for it. Something outside says
    where it is (a simulation of its own in the host, a server, a recorded track), and the world
    takes it at the next physics step. Its chassis is a kinematic box in the scene's physics
    world, moved to each pose, so it is still a part of the scene: it is drawn with its
    archetype's look (the Humvee model or the box look) and its `entity_labels:` label, it casts
    shadows and is picked, it pushes the dynamic bodies it meets, and the other vehicles steer
    around it (it is one of their navigators' foreign agents). It needs no grid: it goes in at its
    first pose (a spawn's `at:` is one) and waits, unplaced, until it has one.

    | Key, under `entities.<id>.pose` | What it is |
    |---|---|
    | `x`, `y` | world metres: its chassis's centre (as `entities.<id>.x`), or with `ref: rear` its rear axle (as a spawn's `at:`). Both are needed |
    | `z` | its chassis's centre; not given: standing on the ground under it, as a kinematic box stands (`stand_height`: half its box's height plus its wheel radius). Its model is drawn that stand height below its chassis wherever its `z` puts it, so an outside simulation's poses keep its wheels on that simulation's terrain, whatever the grid's ground |
    | `heading`, `pitch`, `roll` | rad: its rotation is Rz(heading) Ry(pitch) Rx(roll); pitch + nose down, roll + right side down |
    | `matrix` | 16 numbers, row-major (as a node's `matrix` key): its translation and rotation, in place of the six above |
    | `speed` | m/s along its heading: listed as its speed, and its wheels roll at it |
    | `steer` | rad, + left: its steered wheels' angle |
    | `t` | s on the outside simulation's clock; given, the pose is drawn between the last two (below) |
    | `ref` | `rear` (or `rear_axle`): `x`, `y` are its rear axle |

    A change of any key is a new pose. Without `t` the entity is there at the end of the next
    step. With `t` it is drawn between its last two timed poses: from the step the newer one is
    taken at, it moves from where it is toward it, reaching it `t1 - t0` world seconds later (its
    angles the short way round, its speed and steer between the two), and holds there if the next
    is late. Poses that arrive one tick of the outside simulation apart are drawn smoothly, one
    tick behind. A pose farther than 20 m from the last
    (`WorldVehicles::set_pose_jump`) is a respawn, taken at once, and so is the first timed one
    and one whose time went back; the same time again changes nothing. A pose entity that holds
    still is exactly where its pose says, at rest.

    For many at once there is a packed value: `entities.poses` holds a record a line, `id x y z
    heading pitch roll speed steer t`, numbers as text (`nan` for no `z` or no `t`), and `rear`
    last for a rear axle's point (`pack_poses` writes one, `parse_poses` reads one). Text, so a
    relay carries it. A host calls `WorldVehicles::set_pose(id, entity_pose)` or
    `set_poses(span<entity_pose_update>)` from any thread instead (taken at the next step, after
    the keys); `pose(id)` is the last one given.

    `world: vehicles: poses: <path>` names a table of poses, read as the entity's own keys are: by
    id, or by name, `<path>.<id or name>.pose.*`, and its packed `<path>.poses` keyed the same way.
    An entry that names an archetype (`<path>.<key>.archetype`, with `name`, `team`, `color` and
    `color2` beside it) spawns a pose entity of it, named `name` (else the key), and the entry's
    key places it whatever its name; emptying the archetype (or removing the entry) removes it,
    and changing the archetype or the identity spawns it again. That is how a server simulates and
    stock clients draw: a server document (or arisrvx's Python) publishes the table (`server:
    publish: [fleet]`) and writes it each step, the relay replicates it, and each client's world
    document, with `poses: /fleet` and the archetypes, spawns and places the entities where the
    server has them. Over a relay, take an entity out either way: emptying its archetype is a
    value, and removing the entry is a delete, which replicates as a write does (a client that
    missed it loses the entry at the relay's next broadcast, or when it rejoins).

    ```yaml
    world:
      vehicles:
        poses: /fleet
        archetypes:
          humvee: { vehicle: humvee, controllers: [pose] }
    ```

    ```lisp
    (state-set "fleet.lead.archetype" "humvee")   ; the server's program, once
    (state-set "fleet.lead.name" "Lead")
    (state-set "fleet.poses" "lead 12.5 4 nan 0.3 0 0 6 0.05 2.0167")   ; each step
    ```

    The world's state does not depend on frames: a pose entity's run reaches the same state hash
    headless and drawn, and `physics.hash` set to `1` publishes it (`physics.stats.hash`, 16 hex
    digits; it saves the whole world, so only a check asks for it).
  - **Around each other.** Vehicles steer around each other, on one plant and across plants
    (`WorldVehicles::set_avoid`, the `vehicles.avoid` key, on by default): each navigator's
    separation pushes its carrot away from every vehicle near it (the other plants' vehicles
    are its foreign agents, `cvc::nav::sim_world::set_foreign_agents`), and a vehicle ahead and
    near its line turns it right (`sep_side`), so two meeting head on both swing right and pass.
    It is reactive: they do not plan routes around each other.
  - **What the navigators know.** `vehicles.sense` (`WorldVehicles::set_sense`): `known`, the
    world's grid whole (the default), or `fog`, nothing at first and what their vehicles' rays
    find (each plant's navigator builds a belief and plans on it, as libcvc's fog demos do).
    Changing it makes the navigators again, and every vehicle goes back to its start.
    `WorldVehicles::belief(plant, ...)` reads the occupancy a plant's navigator plans on.
  - **The vehicles a world starts with.** `world: vehicles: start:` lists them, spawned when the
    world's vehicles are made, before anything asks: each entry is `archetype:` (required),
    `count:` (1 to 256), and the spawn's `name:` (numbered " 1", " 2", ... when the count is more
    than one), `team:`, `controller:`, `plant:` and `policy:`, plus `at: [x, y]` (its rear axle)
    and `heading:`
    (degrees) for a fixed start; without `at:` each takes a free point or a spawn point. A
    document's `init:` runs before the world is made, and the runtime ignores a spawn request
    already set when it starts (a reload would spawn again), so this is how a document, a server
    document included, populates its world. A gym's reset clears them and spawns its own agents.
  - **Fleets.** A `start:` entry with `fleet:` (a state name) is a fleet: up to 4096 vehicles,
    named `<fleet> 1`, `<fleet> 2`, ... (or after `name:`), laid out together once the world's
    grid exists, the way libcvc's nav swarms are
    ([`nav_fleet_swarm.ari`](../examples/ariadne/documents/nav_fleet_swarm.ari): 240 Humvees in six
    teams over a small terrain lab world or a city of blocks, their rally points moved by the
    document):

    ```yaml
    start:
      - { fleet: city, archetype: humvee, plant: kinematic, count: 800,
          spawn: opposed, seed: 7, rally: { count: 16, assign: latitude } }
    ```

    - `spawn:` `opposed` starts them in the grid's west 30 % with goals in its east 30 %;
      `scattered` (the default) draws both anywhere free; `points` starts them at the world's
      spawn points. `seed:` (0 by default) makes the layout, the same on every platform.
    - `rally: { count: T }` (or `rally: T`, at most 64) makes T teams by their goals' latitude.
      Each team's rally point is the goal nearest its band's centre, and its vehicles' goal is
      held there (they stop at it; they do not wander). Their team is the rally point's index
      (plus the entry's `team:`), their colour hsv(t / T, 0.74, 0.98) (`colors: hsv`, the default
      with rally points; `colors: spawn` keeps the spawn's). Without rally points each vehicle's
      goal is its own, held as well.
    - Its keys are `vehicles.fleets.<fleet>.*`: `count`, `placed`, `arrived`, `teams`, `seed` and
      `status`; `ids`, its vehicles' entity ids in member order joined by `,` (a vehicle's node is
      `vehicle_<id>`, and an id is not its place once the fleet has shrunk and grown again); and
      `rally.count` with `rally.<t>.x`, `.y` and `.color`. Writing a rally point's
      `x` and `y` moves its team (held to the grid). A change of `restart.request` lays the fleet
      out again from its seed, every vehicle back at its start; `reseed.request` from the next
      seed. `size` (the entry's `count:` to start) is how many it has: writing it adds vehicles
      or takes its last ones off (1 to 256), and the fleet is laid out again from its seed.
      `vehicles.fleets.names` lists the fleets.
    - **A pick.** Writing `vehicles.pick.at` (`"x,y"`, world metres; anything after a second
      comma is ignored, so the same point picks again) answers in `vehicles.pick.id` with the
      placed vehicle nearest it (of `vehicles.pick.fleet`'s fleet when that names one; `""` none),
      and `vehicles.pick.rev` counts the answers. A map view's click follows a vehicle with it:
      the camera's `track.target` set to `vehicle_<id>`.
    - `keys: summary` (a fleet's default) writes no per-entity keys for its vehicles but for those
      `vehicles.watch` names (entity ids joined by `,`: the one a camera follows, the one a panel
      shows) and those with an intent; `entities.ids` lists the entities with keys, and
      `entities.count` counts them all. The others share a line in `entities.summary` and in
      `physics.stats.vehicles`. `keys: all` writes every vehicle's.
    - `collide: true` keeps its vehicles from passing through each other on nav's own plant
      (kinematic): after each navigator step, any two closer than nine tenths of the vehicle's
      length are pushed apart (never into what blocks the grid). A Jolt plant's vehicles collide as
      bodies anyway. `vehicles.fleets.<fleet>.collide` (`1` or `0`) switches it live. Collide or
      not, a vehicle on a plant brakes for another of its navigator's in its lane ahead, as for a
      wall, and backing up for one behind it; one held at rest by another at rest for a second
      backs off with its wheels the other way and passes it (two meeting head on both on their
      right). One that meets another at rest on its goal waits: a crowd at a rally point does not
      circle it.
    - Its navigator is its own (one per plant, `<plant>/<fleet>` to `WorldVehicles::belief`).
      `sense:` `known` or `fog` is what it knows (the world's `vehicles.sense` by default).
      `belief:` is how its vehicles share what they sense: `shared` (the default, one map),
      `grouped` (max(2, n / 64) maps, teammates together) or `private` (one each).
      `vehicles.fleets.<fleet>.sense` and `.belief` make it again, its vehicles at rest where
      they are, and `.planes` counts its maps.
    - `policy:` is what drives it.
      - `trained` (the default) is the published CoefMLP, found in this order:
        `$CVC_NAV_WEIGHTS`, an installed copy, else downloaded from
        `cvcpkg://cvc/grl-snam-weights` through the data store (cached by hash).
      - `builtin` is the built-in net.
      - A `.cvcnav`'s path, `{ uri:, path:, sha256: }` (a file, an https URL or a cvcpkg://
        package, the `.cvcnav` inside it, and its hash), or `{ data: <entry> }` (the document's
        `data:` entry).

      `vehicles.fleets.<fleet>.policy` switches it live, and `.drives` says what drives:
      `trained (<where>, sha256:...)`, `weights (...)`, `builtin`, `builtin: loading <uri>` while
      the weights are on their way, or `builtin: no trained weights (<why>)`. Without the
      weights it drives on the built-in net, and the host's log says why once.
    - `metric:` is what it plans with. `trained` is the trainer's vehicle (a 3 m disc and 18 m/s,
      the bicycle the weights learned on; its kinematic and dynamic plants plan with it too, but a
      Jolt vehicle plans with its own size and limits on either metric: the trainer's accelerates
      at 30 m/s^2, corners at 2 g and misses a Humvee's nose). `vehicle` is each plant's own size
      and limits. `policy` (the default) follows the policy: `trained` while weights
      drive it or are on their way, `vehicle` on the built-in net, its own or a fallback's.
      `vehicles.fleets.<fleet>.metric` switches it, and `.plans` says which it plans with now.
      A change makes its navigators again, its vehicles at rest where they are.
    - `plant:` is one plant, a list its vehicles cycle over (`[jolt, kinematic]`), or each team's
      (`{ 0: jolt, 2: jolt }`; a team not named is on the archetype's plant). Each plant is a
      navigator of the fleet's own, and its plants all float (`dynamicboat`) or none do.
      `vehicles.fleets.<fleet>.plant` switches them live, written as `jolt`, `jolt, kinematic`,
      `0: jolt, 2: jolt` or `kinematic, 0: jolt` (team 0 on Jolt, the rest kinematic): the
      vehicles start at rest where they are on the new plants. A plant or team that is not one is
      said in `vehicles.status` and changes nothing.
    - `righting:` sets one of its Jolt vehicles that has lain on its side or roof, slow, back on
      its wheels where it lies: its heading kept, upright on the ground and at rest
      (`nav_plant_options::right_after`). It is off by default: a vehicle that rolls stays down
      until the fleet is laid out again (its `.restart.request`, `.reseed.request` or another
      world), which puts every vehicle back on its wheels at its start. `righting: true` rights it
      after 2 s there, `righting: <seconds>` after that long (`0` is off).
      `vehicles.fleets.<fleet>.righting` (`1` or `0`, as a checkbox writes it) switches it live,
      and `.righting_after` (seconds) sets how long. A Jolt vehicle in no fleet is never righted.
    - A view draws a fleet from `WorldVehicles::poses(fleet)`, not from state: a snapshot of its
      placed vehicles as the last step left them (ids, chassis centres, headings, speeds, teams,
      the box they lie in and the tick), made each step and read from any thread without a lock.
      The keys `.tick` (the physics step they are of) and `.bounds` (`min_x,min_y,max_x,max_y`)
      say the same in state.
    - In C++: `WorldVehicles::fleets()`, `rally()`, `move_rally()`, `restart_fleet()`, `poses()`
      and `starts()`, and `entity_info::fleet` and `rally`.
  - **Spawning from keys.** Set `vehicles.selected` and `vehicles.spawn.*` (`name`, `team`,
    `color`, `color2` as `r,g,b`, `metadata` as `key=value, ...`, `controller`, `policy`,
    `policy_sha256`, `mass` or `mass_t` (a fraction of the range), `max_speed` or `max_speed_t`,
    and `at` as `x,y[,heading in degrees]`; empty: a free point. A start, and a spawn point,
    names the vehicle's rear axle, the navigator's reference point on every plant; the entities'
    table gives its chassis's centre, ahead of it along the heading), then change
    `vehicles.spawn.request`. `vehicles.spawn.count` spawns that many at once (1 when empty; at
    most 256), each at a free point of its own unless `at` names one. The result is in
    `vehicles.spawn.status`. `vehicles.remove.id`
    with `remove.request` removes one, and `clear.request` removes them all.
  - **Drawing.** cvcGL draws each entity on its chassis, posed between steps as the other moving
    bodies are. The box look poses each wheel where its plant has it
    (`WorldVehicles::wheels`): a Jolt wheel on its suspension, a dynamic4w wheel on the ground
    under it, the front ones steered (Ackermann's on a dynamic4w); a pose entity's on the ground
    under it, steered by its pose's steer; every one rolled at its speed (a Jolt wheel by its own
    rotation). A parted look's wheels move the same way (above); a one-piece model's wheels are
    the mesh's and do not move. A `type: vehicle_preview` node (props `vehicles:`, the catalog's root, and
    `spin:` in degrees a second) draws the selected archetype in the spawn's colours.
  - **At scale: entity layers.** Past 32 entities the world's vehicles are drawn as one mesh per
    archetype and level of detail, and only the nearest 8 to the camera (and the one it follows)
    as their own nodes, with their wheels and labels as above (the others' wheels stand still: a
    parted look's in a tyre's dark)
    ([`entity_view.h`](../inc/cvc/gl/ariadne/entity_view.h); the fleets roadmap's FL2). A
    `type: entity_layer` node says how:

    ```yaml
    - node: city_bodies
      type: entity_layer
      of: { fleet: city }                     # or { archetype: humvee } | { team: 3 } | all
      layer: bodies                           # bodies (the default), or one of the marks below
      lod: { near_cap: 10, px: [24, 8, 3] }   # or lod: false
      promote: 8                              # their own nodes: the followed, then the nearest
      threshold: 32                           # a layer of at most this many: each its own node
    - { node: city_flags, type: entity_layer, layer: flags, of: { fleet: city } }
    - { node: city_trails, type: entity_layer, layer: trails, visible: show.trails,
        width: { bind: view.path_width, default: 1.5 } }
    - { node: city_dots, type: entity_layer, layer: dots, tags: [minimap] }
    - { node: city_goals, type: entity_layer, layer: goals }
    ```

    - **The marks.** The other layers draw over the entities the bodies layers take (their
      `of:` picks among those), each as one mesh posed from where its entities are, each frame:
      - `flags`: a pole and a flag in each entity's colour on its top, so a fleet reads from far
        above (`size:` the pole's height; 1.5 times the vehicle's length).
      - `trails`: each entity's last `segments:` (12) moves, sampled every `every:` (3) frames,
        dimmed in its colour; a move of over three lengths is a jump, and the trail starts again.
        `width:` (px, 1.5) is a number or `{ bind: KEY, default: N }`, read each frame.
      - `path`: the followed entity's trail (the camera's track target, else the first
        `vehicles.watch` names), yellow (`width:` 3, `segments:` 1024).
      - `dots`: a pentagon in each entity's colour `lift:` (200 m) over it, for a map view
        (`size:` its radius; 6 lengths).
      - `goals`: a beacon on each rally point of the scene's fleets, in its team's colour, its
        apex on the ground there (`size:` its half-width, 2 lengths; `height:`, 20). A rally point
        moved (dragged, its keys written) moves its beacon at once.
      - `targets`: a disc on a dark ring over each rally point, `lift:` (200 m) up, for a map
        view (`size:` its radius, 7 lengths).

      An overlay casts no shadow unless its node says `casts_shadow: true`, takes a material's
      `opacity`, and `visible:` and `tags:` as any node does (a minimap's marks are `tags:
      [minimap]`, which the main view hides). A document that declares only marks still gets
      the implicit bodies layer.

    - A fitted model look (a file with `fit`, a data look) has four rungs: the model, textured,
      and three quadric-decimated copies in each entity's colour. An entity on screen takes the
      finest rung its size there allows (a radius of at least `px` pixels; at most `near_cap` on
      the finest, 28 and 72 on the next two), and one off screen is drawn by none. A box look is
      one mesh.
    - The promoted are the vehicles a camera follows (`viewers.main.camera.track.target` naming
      `vehicle_<id>`), those `vehicles.watch` names, then the nearest. One keeps its node until
      another is a fifth nearer, so a moving camera does not swap them frame by frame.
    - An entity goes to the first layer whose `of:` takes it, a boat as a car does. One no layer
      takes, or a mesh file look without `fit`, has its own node. With no `entity_layer` the scene
      has one over all of them (node `entities`, the defaults above), so a world of up to 32 is
      drawn as before.
    - A boat (a `dynamicboat` vehicle) is drawn as the `boat` node draws one, about its hull
      body: its model fitted to its length overall with its keel on its hull's bottom, and a box
      look's mesh its hull, flat-shaded, topsides and stripe in its colours and the wet bottom dark
      red (a box hull open, with its teak sole), on a model's four rungs. The water keeps out of
      the nearest boats' hulls however they are drawn. A relay's client has no hull to draw, so a
      box-look boat is its box there.
    - The meshes are posed from the physics binding's poses, between steps, whether the frame
      steps the world or `--world-thread`'s local holon does. A rung whose entities have not moved
      (a parked fleet, a paused world) is not sent again. A client of a relay draws the room's
      entities the same way (`room_view`, from its entity playout, under node `room_entities`),
      the vehicle it drives among the promoted.
    - On arigl, 200 kinematic vehicles at 3.6x take 8 ms a frame against 61 with each its own
      node, and 800 take 8 ms of drawing, where they took seconds.
  - **The panel.** `vehicle_selector.ari`: the vehicle, its stats, a preview viewport onto a
    `scenes:` entry holding a `vehicle_preview` node (its header shows one), the settings, the
    controller and policy, the identity, Spawn, and the spawned vehicles with Remove and Clear.
  - **From Python.** `pycvc.AriApp.entities()`, `pycvc.world_entities(app, runtime_capsule)`
    over a GL host's runtime (`pycvc_gl.AriRuntime.app_runtime_capsule()`), or
    `pycvc.ari.Host.entities`, is a `pycvc.WorldEntities` over the running world (the runtime's
    own, or its adapter's): `list()` (a dict per entity: identity, pose, speed, energy, the
    command and the intent), `spawn(archetype, name=, controller=, team=, at=(x, y[, yaw°]),
    mass=, max_speed=)` (0 and `why()` when refused), `despawn(id)`, and `set_intent(id, steer=,
    accel=, mode=, weight=, force=(fx, fy), force_steers=)`, `intent(id)`, `clear_intent(id)`,
    `set_goal(id, x, y)`, `set_wander(on)` and `grid()` (the navigator's grid, as
    `pycvc.WorldGym.grid` gives it). Each `list()` entry also carries the entity's velocity,
    steering, goal, `reached`, `collided` and its body (length, width, wheelbase, its limits),
    and `posed` with its `pose` (a dict) for a pose entity. A pose entity takes
    `set_pose(id, x, y, z=None, heading=, pitch=, roll=, speed=, steer=, t=None,
    rear_axle=False)`, or many at once `set_poses(ids, poses, rear_axle=False)` with `poses` N rows
    of 2 to 9 numbers (`x y z heading pitch roll speed steer t`, NaN for no `z` or `t`; a numpy
    array or nested lists), and `pose(id)` and `set_pose_jump(metres)`. `list`, `spawn` and
    `despawn` run on the thread that runs frames; the intents and the poses from any thread.
    What a run log reads per entity per tick: `set_policy(id, policy, sha256=)` and `policy(id)`,
    `drive_telemetry()` (each nav@1 entity's drive on the last tick, while
    `set_drive_telemetry(True)`), `rays(count=, range=, fov=, ids=)`, and a leg of nav_stats:
    `begin_nav_stats(id, ...)` (`pycvc.nav_sim_world_begin_nav_stats`' arguments) arms one on the
    entity's navigator, every entity on it starting with it (a collision group's entities have a
    navigator of their own), and `nav_stats(id)` is the leg's JSON with `per_vehicle` the entity's
    own record. `pycvc_gl.cars.HostCars` drives a host's world's vehicles with the cars template's
    interface.
  - **One runtime per world.** Each `SceneWorld` has its own physics world, vehicles, policies
    and keys, with nothing process-wide, so a host that runs several worlds runs one each.
- **Spawn points.** Where a vehicle spawned without a start of its own begins
  ([`world_spawns.h`](../inc/cvc/ariadne/world_spawns.h)). The document declares points and a
  policy in its `world:` block, and a minimap adds more:

  ```yaml
  world:
    spawns:
      policy: round_robin      # fixed | random | round_robin | nearest_free
      scope: team              # the draw and the turn kept per team, per archetype, or for all
      ford_depth: 0.3          # m of water a land vehicle may start in
      keel_clearance: 0.3      # m of water a boat needs under its draft
      shore_clearance: 0       # m of open water a boat needs past half its length
      near: true               # a joiner from this document's world may start where it stood
      points:
        - { at: [-60, -60], heading: 45, team: 0, world: flat }   # heading: degrees from +x
        - { at: [60, 60], heading: -135, team: 1, archetype: humvee }
  ```

  - **Points.** Each has a position, a heading, and tags a spawn is matched on: a team (-1 any)
    and an archetype (empty any). It belongs to one of the scene's worlds (`world:`, empty for
    every world), so the table follows the world on. A point off the world, on anything blocked
    in the world's grid, or within 6 m of another is refused; one the grid blocks after a
    Regenerate is shown blocked and not taken.
  - **The medium.** Each archetype starts on its plant's medium (`vehicle_plant::medium()`): a
    car, on land, where the grid is free and the still water (the grid's water layer: a `water`
    node's level, or a generated world's, less the ground) is no deeper than `ford_depth`; a boat
    (`plant: dynamicboat`), on water, where it is at least the boat's draft and `keel_clearance`
    deep and open for half its length and `shore_clearance` round it. An untagged point serves
    only the archetypes whose medium it is on, and a tagged one off its archetype's medium serves
    nothing. A start a spawn gives (`at`) off its medium, a car's in a lake or a boat's ashore,
    moves to a free point of its medium, as a blocked one does.
  - **The policy.** A spawn takes a point from the free points whose tags match it: `fixed` the
    first, `random` any (the same draw on every platform), `round_robin` each in turn,
    `nearest_free` the first no vehicle is near. A point a vehicle sits on moves the new vehicle
    aside along the point's normal. With no point to take, a vehicle starts at a free point of
    the grid, on its medium.
  - **Avatars** (ARISRV_SCENES SC1). `archetype: avatar`, or an avatar archetype's id, makes a
    point an avatar's only, and an untagged point serves avatars too; a point tagged with a
    vehicle is never an avatar's. The relay's holon (`holon::set_avatar_spawns`, which arisrv
    calls with the document's spawns: the room itself carries none) starts each joiner at one by
    the same policies (`nearest_free`: no other avatar within 1.5 m), facing its heading. A world
    with none for it (a captured city such as Austin, most generated worlds) gets eight read off
    its ground (`open_ground_spawn_points` over the world's navigation grid, made again when the
    ground changes): the open, dry, gentle spots nearest the middle (the origin, or the grid's
    centre when the origin is off it), 2 m clear of buildings, 4 m apart, each where a ray down
    lands on a ground body (a terrain, not a roof or a tree), taken first free, nearest first.
    A joiner handed over from this same document's world (a world link, §9.8.10) asks to start
    where it stood (`participants.<pid>.spawn_near`: x, y, heading and the document's SHA-256);
    the relay starts it there when its own world comes from the same document and `near:` is
    true (the default), and otherwise at a point as anyone.
    Only before there is any ground (a city still loading) does the 4 m ring round the origin
    serve. Either way its feet go on the first static surface
    straight down (`holon::ground_at`: a terrain, a building, a floor, never something that
    moves), so a joiner on a generated world or a city stands on it. One with no ground beneath
    it comes back once `respawn_depth` (10 m) below where it last stood, or below
    `respawn_below_z` (-10 m): at a spawn point, or where it joined when the world has none. One
    over ground never respawns, however low the ground. When the ground of the world on changes
    (a switch, a Regenerate, a dataset loaded: `SceneWorld::ground_rev`), everyone respawns at the
    next step: drives end, and each avatar goes to a spawn point by the policy, on the new ground.
  - **Suggestions.** `spawns.suggest.request` samples points along the world's roads (a generated
    world's road mesh; a terrain or a flat ground has none): one per `suggest.spacing` metres
    square, at most `suggest.count`, free in the grid and out of water deeper than a ford, each
    heading along its road. When `tag.archetype` is a boat, it samples the water deep and open
    enough for it instead, each body of water with room taking points in turn, each heading
    along its shore.
    `accept.request` adds them, tagged with `tag.team` and `tag.archetype`.
  - **Editing from keys.** A viewport with `input: pick` and `pick: spawns.pick` is a minimap:
    each press that hits runs `spawns.tool` at the point. `add` makes a point facing
    `spawns.heading`, tagged `tag.team` and `tag.archetype`; `remove` takes the nearest away;
    `tag` retags it. `clear.request` removes the world on's points. From C++:
    `WorldVehicles::spawns()` (`add`, `remove`, `tag`, `choose`, `suggest`, `accept`).
  - **What the runtime publishes.** Under `spawns`: `ids`, `count`, `summary`,
    `points.<id>.{x, y, z, heading, team, archetype, world, free, medium}` (`medium`: land,
    water, both, or empty for neither), `suggestions.{count,
    summary}`, `world`, `policy`, `scope`, `status` and `rev`.
  - **Drawing.** cvcGL draws each point as a pad in its team's colour (white for any team, dark
    when blocked) with a pointer along its heading, and each suggestion grey, all tagged
    `spawns`, so a view's `show:` or `hide:` picks them.
  - **The panel.** `spawn_points.ari`: the minimap, the tool, heading and tags, the policy and
    scope, Suggest along roads and Accept, and the points.
  - **The demo.** `examples/ariadne/documents/world_lab.ari` has the three worlds, a Humvee and a
    RoboRacer, a studio scene, four team points on the flat square, and every panel.
- **The gym.** A world document driven one control tick at a time: `reset`, `step`, `observe`, a
  reward and an episode log, headless ([`world_gym.h`](../inc/cvc/ariadne/world_gym.h),
  `pycvc.WorldGym`). Each gym loads its document on an app of its own and pauses its clock, so
  one process runs many side by side and nothing steps the world but `step()`:

  ```python
  gym = pycvc.WorldGym("world_gym.ari", world="flat", count=4, max_steps=1200)
  obs = gym.reset(seed=7)               # a dict of numpy arrays, one entry per agent
  while True:
      steer, accel = my_policy(obs)     # (n,) each, rad and m/s^2; NaN: nav@1 drives that agent
      obs, reward, terminated, truncated, info = gym.step(steer, accel)
      if terminated or truncated:
          break
  gym.save_log("episode.csv")           # or gym.log(), a dict of numpy arrays
  ```

  - **Agents.** Each reset makes the world afresh as the document built it (the clock at tick 0),
    seeds every draw with the reset's seed (starts, goals, the spawn policy's), and spawns the
    agents: `count` of the first archetype with `nav@1`, or `agents=[{archetype, plant, name,
    team, controller, x, y, yaw, ...}]` (any of the four plants). Starts come from the
    document's spawn points when it has them. A seed and a list of commands give the same
    episode every time, in any gym.
  - **Fleets.** `fleets=["city"]` (`gym_options::fleets`) names the document's fleets (its
    `start:` entries with `fleet:`) that each reset lays out after the agents, from the fleet's
    `seed:` plus the reset's seed: each seed a layout of its own, the same seed the same one.
    Their vehicles are agents in the fleets' order, their goals held (a team's at its rally
    point); with fleets and no `agents`, they are the only agents. A name the document does not
    declare is refused when the gym is made.
  - **A world per episode.** With `regenerate=True` each reset makes a generated world on again
    from its seed (the node's `world.seed`): another seed, another world; the same seed, the same
    world.
  - **A step** is one navigator tick: `tick=` (`gym_options::tick`), by default libcvc's one
    simulation tick, 7/120 s (`cvc::kSimTick`, `pycvc.SIM_TICK`; cvc/core/sim_tick.h). It is a
    whole number of physics steps: a world with vehicles runs its clock at the 1/120 s simulation
    quantum, so physics steps at 120 Hz and a tick is 7 of them. An agent takes
    its command for that tick in place of its controller's (`WorldVehicles::command`, held to its
    envelope); a NaN leaves it to its controller, so NaN everywhere is the navigator's baseline.
    Goals are held for the episode (`wander=False`); `set_goal(id, x, y)` moves one.
  - **Contacts.** A world's terrain is its ground; its buildings are not, so touching one is
    `hit_obstacle`.
  - **The observation**, per agent: `id`, the chassis's `x`, `y`, `z`, `yaw`, `speed`, `vx`,
    `vy`, `steer`; `goal_x`, `goal_y`, `goal_dist`, `reach`, `reached`; `hit_obstacle` (the
    world's bodies other than its ground), `hit_vehicle` and `collided` over the tick; `out` (off
    the grid, or 5 m below its ground); `plant`; `ranges` (n x rays) to anything blocked in the grid, at
    `ray_angles` off the heading, up to `range_m`; and the body and envelope (`length`, `width`,
    `wheelbase`, `max_steer`, `max_accel`, `max_decel`, `max_speed`).
  - **The end.** `terminated` when every agent with a goal (`nav@1`; `none` parks at its start)
    is at it, or one is out; `truncated` at `max_steps`.
  - **The reward** is yours: `set_reward(fn(before, steer, accel, after) -> (n,))`. The default
    pays each agent its progress toward its goal (m), less 1 for a tick it collided, plus 10 when
    it arrives.
  - **The log**: a row per agent at each reset and step (episode, step, id, time, pose, speed,
    the commands, the goal distance, the reward, the flags), as numpy arrays or CSV.
  - **Keys.** Under `gym`: `episode`, `step`, `time`, `return`, `done`, `agents`, `status`.
  - **The example.** `examples/ariadne/python/world_gym.ari` holds world_lab's worlds, vehicles
    and spawn points and requires only `scene.physics`; `world_gym.py` drives it with a policy of
    its own or `--navigator`. Open the document in arigl to watch the same world drawn.
  - **`pycvc_gl.cars` on it.** `GymCars` runs the cars template's controllers in a world
    document (docs/CARS.md, "In a world document").
  - **A differentiable twin** reads the world from the gym (ARIADNE_WORLDS.md §14, "As built
    (L4's twin)"). Neither Jolt nor a physics world is differentiated, so a trainer steps a
    model of the gym instead, as P8 did for the Jolt vehicle (NAV-VEHICLE-PHYSICS-ROADMAP), and
    the gym judges the result.
    - `fields()` gives the navigator's grid (`occupancy`), its `height`, the ground's grip `mu`,
      the navigator's signed distance `sdf` with its gradient `sdf_dx` and `sdf_dy`, the
      `bounds` and `cell`, and the navigator's own settings (`navigator`: nav's scale, its tick,
      the arrival radius, its vehicle in normalized units).
    - `plants()` gives each agent's plant as a model, in the observation's order, in SI
      (`entity_plant`, `WorldVehicles::plants`):
      - `dynamic4w`: the plant's own four-wheel model (`diff::dyn4_plant`), with its parameters,
        step limits, substeps, ground reference and state. It also gives what the model took of the
        last command in each substep, after the driver (`applied_accel`). Away from a
        collision, replaying the model from the state before a tick with that command gives the
        state after it, to the last bit.
      - `dynamic`: the single-track model, the same way, with each step's grade.
      - `jolt`: the four-wheel model with the vehicle's own numbers (`nav_plant::dyn4_si_of`).
        Its state is read back from the chassis, so `exact` is false.
      - `kinematic`: nav's bicycle, its rear axle, heading and speed, and its limits in metres.
      - On every plant, `drive`: what the navigator's drive did on the last tick
        (`entity_drive`): its policy's coefficients (`alpha`, `beta`, `gamma`), the point it
        steered for (`goal_x`, `goal_y`: its carrot, world m) and the external force it summed
        (`force_x`, `force_y`: an intent's, m/s², world frame). `known` is false until a tick
        has run. The gym keeps the drive's telemetry for it (`drive_telemetry=True`, the
        default; `WorldVehicles::set_drive_telemetry`), which changes nothing the drive does.
        With these a twin replays the gym's own controller on a tick, a force included.
      - On every plant but the bicycle, `plan`: the limits the drive plans each command with on
        the plant (`entity_plan`; `sim_world::plant_plan`, the plant arm's `plant_drive`), in
        SI. They are the vehicle's envelope (`a_max`, `vmax`, the cornering `a_lat`) and its
        `wheelbase`; the steering lock `max_steer` (the fleet's tightest), the actuator's slew
        `steer_rate` (rad/s) and its angle now `steer_now`; the `latency` (s) and the braking it
        achieves `a_brake`; and its body as footprint discs (`body_rr`, `body_offsets` from the
        rear axle, with `footprint`). `parked` says the next tick parks it: it brakes to a stop
        at `a_brake`. `modulated` says the plant's measured state scales the drive
        (`plant_modulation`), which these do not carry. With these a twin gives the command the
        plant took from the control law's, not only the control law's.
    - `set_intent(id, steer=, accel=, mode=, weight=, force=(fx, fy), force_steers=)`,
      `intent(id)` and `clear_intent(id)` are an agent's intent, as `pycvc.WorldEntities` sets
      one: from the next step until changed, so a force (m/s², world frame) acts on the drive
      while the navigator drives (a step's finite command still takes that step in its place).
      A reset clears every agent's.
    - GRL-SNAM's `grl_snam.gym_twin` is the torch twin built on them.
- **Terrain transforms.** A terrain follows its node's position but not its rotation or scale.
  Draw a ground you collide with unrotated and unscaled.
- **Reading physics.** `RealizedScene::physics` is the world (`RealizedScene::world` the
  `SceneWorld` holding it), `RealizedScene::body(id)` a node's body (the first, for a node with
  colliders; `world->bodies_of(id)` has them all), and `RealizedScene::height_fields` the
  heightfield nodes' fields.
- **Problems** (an unknown material, a body on a group, a fixed_dt between quanta) warn and never
  throw.

**Volume from a mesh.** `source: { sdf: { mesh: <uri>, dim: N, algorithm: v1 | v2 | igl } }`
computes an N³ signed distance field (negative inside) framed to the mesh, after the
node's `fit:`. `algorithm` picks the `cvc::sdf` implementation: `v2` (the default), `v1`,
or `igl` (exact AABB distance signed by the fast winding number, robust to holes); `igl`
needs a `CVC_ENABLE_LIBIGL` build and falls back to `v2` with a warning without one.

**`fit:`** stands a loaded mesh on the ground: `fit: { height: H, up: x | y | z, flip: true }`
turns the dataset's own up axis to +z (`up: y` is a +90° turn about x, `up: x` the cyclic
x→z), then with `flip` turns it upside down (a half turn about x, for a scan stored head
down), centres it in x and y, sits it on z = 0 and scales its largest extent to H.

**`type: mesh_lab`** ([`mesh_nodes.h`](../inc/cvc/gl/ariadne/mesh_nodes.h)) reads its
`source:`/`fit:`/`material:` like a `geometry` node and processes the mesh with
`cvc::mesh_ops`. Its keys live under the node's own state, `<node>.mesh_ops.*`:

| key | meaning | seeded from prop |
|---|---|---|
| `request` | `smooth`, `decimate`, `repair`, `orient`, `curvature`, `reset`, `load`, `reload`, `skeleton`, `pocket_tunnel`, `secondary_structures`, `curation`, `super_secondary`, `stop` (§5.5); several separated by spaces run in order, as in `load smooth` or `decimate skeleton` | — |
| `busy`, `status`, `stats.vertices`, `stats.faces` | published | — |
| `stats.work_ms` | published: the wall time of the last run of commands, from the first to idle | — |
| `source.file` | the mesh `load` reads: a path or URI, a relative path resolved against the document's directory (`stanford.bunny` is built in). A molecule file (`.pdb`, `.ent`, `.cif`, `.mmcif`, `.pqr`, `.xyzr`; `cvc::mol`) is read as atoms, and its surface is the isosurface of its blur map, as the next row says | `source: { file }` |
| `source.blobbiness`, `source.resolution`, `source.isovalue`, `source.hydrogens` | a molecule file's surface: its atoms blurred (`cvc::mol::blur`, TexMol's GOABlur: each atom adds exp(B (r²/R² − 1)), B the blobbiness, negative) on a grid of this spacing in Å, then the isosurface at `isovalue`; hydrogens left out unless `source.hydrogens`. The defaults (−2.3442, 1, 1) are TexMol's, a surface near the atoms' van der Waals spheres; a blobbiness nearer 0 and a higher isovalue give a low-resolution map's surface, where a helix reads as a rod (the skeleton lab uses −0.2, 2 Å, 10) | `blobbiness`, `resolution`, `isovalue`, `hydrogens` |
| `source.up`, `source.flip`, `source.height` | the `fit:` `load` applies: up axis `x`/`y`/`z`, upside down, height (0 = no fit) | `fit:` |
| `smooth.method` | `cotan` (implicit) / `uniform` / `taubin` | `smooth_method` |
| `smooth.iterations`, `smooth.lambda`, `smooth.fix_boundary` | `cvc::smooth_params` | `smooth_iterations`, `smooth_lambda`, `fix_boundary` |
| `decimate.target_faces` | triangle target for `cvc::simplify` | `target_faces` |
| `repair.weld`, `repair.remove_degenerate`, `repair.remove_unreferenced`, `repair.orient` | `cvc::repair_params` | `weld`, `remove_degenerate`, `remove_unreferenced`, `orient` |
| `color.mode` | `none`, `mean`, `gaussian`, `k1`, `k2`, `geodesic`, `modes` — followed live | `color_mode` |
| `color.colormap` | `viridis`, `magma`, `plasma`, `inferno`, `turbo`, `jet`, `parula`, `gray`: resets the field colours (below) to that ramp | `colormap` |
| `geodesic.source` | source vertex for `geodesic` (clamped to #V-1; -1 is the highest vertex) | `geodesic_source` |
| `modes.index` | the Laplace–Beltrami eigenfunction `modes` shows (`fem::laplacian_eigenmodes` on the surface; 1 is the first non-constant, up to 50) | `mode` |
| `color.min`, `color.max` | the colour range used: the field colours' explicit domain, else the values' (2-98% percentiles for curvature) | — |
| `skeleton.<field>` | `cvc::skeleton_params`' table ([`skeleton_params.h`](../inc/cvc/geometry/skeleton_params.h)): `robust`, `big_ball_ratio`, `theta_if`, `theta_ff`, `cocone_phi`, `sharp_phi`, `flat_phi`, `flatness_ratio`, `medial_theta`, `medial_ratio`, `discard_small`, `threshold`, `sheet_count`, `helix_window` ([PORT_PARAMETERS.md](PORT_PARAMETERS.md)); each key carries its `doc`, `unit`, `min`, `max` and `default` properties. Read when a `skeleton` run starts | `skeleton: { <field>: <value>, ... }` (else the defaults) |
| `skeleton.busy`, `.stoppable`, `.status`, `.progress`, `.phase`, `.stats.work_ms`, `.pid` | published by the run, as fe_lab's job keys | — |
| `skeleton.info.points`, `.info.strands`, `.info.sheets`, `.info.clusters`, `.info.lines`, `.info.triangles`, `skeleton.warnings` | published: the input's vertices; the strands (polylines), the sheets, the planar clusters found, the strands' segments and the sheets' triangles; the warnings, one per line. The `info.*` keys are `-` before a skeleton, and `warnings` is empty | — |
| `skeleton.view.strands`, `skeleton.view.sheets` | 1 shows that part of the skeleton — followed live | — |
| `pocket_tunnel.<field>` | `cvc::pocket_tunnel_params`' table ([`pocket_tunnel_params.h`](../inc/cvc/geometry/pocket_tunnel_params.h)): `pockets`, `tunnels`, `cocone_phi`, `sharp_phi`, `flat_phi`, `flatness_ratio`, with their properties. Read when a `pocket_tunnel` run starts | `pocket_tunnel: { <field>: <value>, ... }` |
| `pocket_tunnel.busy`, `.stoppable`, `.status`, `.progress`, `.phase`, `.pid`; `pocket_tunnel.info.points`, `.tunnels`, `.pockets`, `.voids`, `.shown`, `.triangles`, `pocket_tunnel.warnings` | published by the run, as the skeleton's | — |
| `pocket_tunnel.view.show` | 1 shows the features' facets — followed live | — |
| `secondary_structures.<field>` | `cvc::secondary_params`' table ([`secondary_structures_params.h`](../inc/cvc/geometry/secondary_structures_params.h)): the Tight Cocone and medial-axis fields, then `helix_*` and `sheet_*`, with their properties. Read when a `secondary_structures` run starts | `secondary_structures: { <field>: <value>, ... }` |
| `secondary_structures.busy`, `.stoppable`, `.status`, `.progress`, `.phase`, `.pid`; `secondary_structures.info.points`, `.helices`, `.sheets`, `.helix_candidates`, `.sheet_candidates`, `.helix_lengths` (longest first), `.sheet_areas`, `secondary_structures.warnings` | published by the run, as the skeleton's | — |
| `secondary_structures.view.helices`, `.view.sheets` | 1 shows that part — followed live | — |
| `curation.<field>` | `cvc::surface_curation_params`' table ([`surface_curation_params.h`](../inc/cvc/geometry/surface_curation_params.h)): `merge_ratio`, `pockets`, `tunnels`, `cocone_phi`, `sharp_phi`, `flat_phi`, `flatness_ratio`, with their properties. Read when a `curation` run starts | `curation: { <field>: <value>, ... }` |
| `curation.busy`, `.stoppable`, `.status`, `.progress`, `.phase`, `.pid`; `curation.info.points`, `.tunnels`, `.pockets`, `.voids`, `.filled`, `.kept`, `.triangles`, `curation.warnings` | published by the run, as the skeleton's | — |
| `curation.view.show` | 1 shows the curated surface — followed live | — |
| `super_secondary.<field>` | `cvc::super_secondary_params`' table ([`super_secondary_params.h`](../inc/cvc/geometry/super_secondary_params.h)): Robust and Tight Cocone's fields, `merge_ratio`, `segments`, with their properties. Read when a `super_secondary` run starts | `super_secondary: { <field>: <value>, ... }` |
| `super_secondary.busy`, `.stoppable`, `.status`, `.progress`, `.phase`, `.pid`; `super_secondary.info.points`, `.segments`, `.shown`, `.segmented_cells`, `.inside_cells`, `super_secondary.warnings` | published by the run, as the skeleton's | — |
| `super_secondary.view.show` | 1 shows the segments — followed live | — |

**Field colours (both node types).** The values a node shows are coloured through a transfer
function at `<node>.field_colors` (a `cvc::tf::model` string, outside `mesh_ops.*` / `fe.*`), so
a `tf_editor` edits the ramp and the opacity curve: mesh_tools and fe_controls each hold one
(`show_isocontours: false`). The values draw see-through where the opacity curve is below 1 (times
fe_lab's surface opacity); the isocontours are not used. The colormap key (`color.colormap`,
`view.colormap`) seeds it and resets it to that colormap's ramp, opaque, whenever it changes, so a
document stepping through colormaps still works; an edit stands until the next change. An
explicit domain in the model is the range the values are coloured over (in fe_lab it wins over
`view.fixed_range`). Beside it the node publishes `field_colors.range` (the colours' span under
an `auto` domain) and `field_colors.histogram` (128 bins of the values over it; fe_lab's is the
whole solution in the field view, the shown elements' size or quality in the elements view): the
editor's axis and histogram. When an editor shows the contour spectrum or contour tree, the node
computes them on the values' own mesh (fe_lab's tetrahedra, mesh_lab's surface) in an overlay task
on the state_exec scheduler and publishes `field_colors.contour_spectrum` / `.contour_tree`; fe_lab's
elements view has neither (one value per element), which `field_colors.overlay_status` says. See
[`TRANSFER_FUNCTIONS.md`](TRANSFER_FUNCTIONS.md) §5-6.

`curvature` switches a non-curvature `color.mode` to `mean` (or recomputes the one shown).
A geodesic solver is cached per mesh version, so moving the source is two
back-substitutions; so are the eigenpairs (at least ten are computed), so stepping
`modes.index` through the first few reuses one eigensolve. `load` reads the file again only
when a `source.*` key changed since the last load; otherwise it goes back to the loaded mesh
(undoing a smooth or a decimate), and keeps those caches when that mesh is still the one
shown. `reload` always reads it. A failed load says why in `status` and keeps the mesh.

**The skeleton.** `skeleton` runs `cvc::skeletonize` ([`skeleton.h`](../inc/cvc/geometry/skeleton.h),
the VolumeRover Skeletonization port) on the shown mesh's vertices as a sliced task on the app's
scheduler: a few milliseconds a frame on single-threaded wasm, pool chunks where there are
threads, so the frame never waits on it. It reads the `skeleton.*` parameters when it starts; one
that does not parse or is out of range is reported in `skeleton.status`, and nothing runs, and one
changed while it runs applies to the next run (its status says so). While it runs `busy` and
`skeleton.busy` are 1 and the other requests wait in the key, so the mesh it reads stays the one
shown; `stop` ends it at its next step and keeps the last skeleton. The result is drawn in two
children of the node, `<id>_strands` (lines: the polylines green, the stars of small planar
clusters blue) and `<id>_sheets` (a colour per sheet), which hide with the node, and is put on the
data channel at `<node>.skeleton.strands`, `.sheets` and `.helix` (`cvc::geometry`, which
`(skeleton.compute ...)` and `state-data-get` read). A new mesh (an operation, a load, a reset)
clears it. The children are tagged `skeleton` and the node's own surface `surface`, beside the
node's own tags (below, Tags), so a viewport with `show: [skeleton]` shows the skeleton alone and
one with `hide: [surface]` shows a mesh_lab without its surface. The skeleton needs Shewchuk's
predicates (`CVC_WITH_SHEWCHUK`); without them `skeleton.status` reports skeletonize's error.
[`skeleton_lab.ari`](../examples/ariadne/documents/skeleton_lab.ari) is the demo: the skeleton
of a protein's surface, PDB entry 1GRL (a GroEL subunit) read and blurred into a low-resolution
map (`source.blobbiness` -0.2, 2 Å, isovalue 10), whose strands run along its helices
(`cvcgl_mesh_skeleton`, `cvcgl_ariadne_views`, the `skeleton` golden on a bunny and the
`molecule_skeleton` golden on 1GRL).

**Pockets, tunnels, helices and sheets.** `pocket_tunnel` runs `cvc::pocket_tunnel`
([`pocket_tunnel.h`](../inc/cvc/geometry/pocket_tunnel.h), the PocketTunnel port) and
`secondary_structures` runs `cvc::find_secondary_structures`
([`secondary_structures.h`](../inc/cvc/geometry/secondary_structures.h), the SecondaryStructures
port) on the shown mesh, each as the skeleton runs: a sliced task, its parameters read when it
starts, one request at a time (a skeleton included; the others wait in the key), `stop` keeping the
last result, a new mesh clearing it. PocketTunnel's result is the boundary facets of the largest
features (`pockets` and `tunnels` say how many), in the legacy colours (a tunnel's facets on the
surface yellow and its mouths red, a pocket's green and its mouth purple, a void's purple and blue),
drawn in the child `<id>_pockets` (tagged `pockets`) and put on the data channel at
`<node>.pocket_tunnel.surface`. SecondaryStructures' helices (magenta cylinders) and sheets (a
colour per sheet) are drawn in `<id>_helices` and `<id>_beta_sheets` (tagged `secondary`) and put at
`<node>.secondary_structures.helices`, `.sheets` and `.skeleton` (the skeleton graph's edges as
lines). Lengths are the mesh's: Å for a molecule's surface. `curation` runs
`cvc::surface_curation` ([`surface_curation.h`](../inc/cvc/geometry/surface_curation.h), the
Curation port) the same way: every pocket but the largest `pockets` and every tunnel and void but
the largest `tunnels` filled, the curated surface a new mesh drawn in the child `<id>_curated`
(tagged `curated`) beside the node's, which stays, and put at `<node>.curation.surface`.
`super_secondary` runs `cvc::super_secondary_structures`
([`super_secondary.h`](../inc/cvc/geometry/super_secondary.h), the SuperSecondaryStructures port):
the mesh's inside split into the stable manifolds of the distance function's maxima, the largest
`segments` drawn in one geometry, a colour each, in the child `<id>_segments` (tagged `segments`)
and put at `<node>.super_secondary.segments` with Tight Cocone's watertight surface at `.surface`.
mesh_tools has a section for each (`cvcgl_mesh_features`). The same cores run over a dataset the
app holds through the `pocket_tunnel`, `secondary_structures`, `curation` and `super_secondary`
components (§6.5).

**`type: fe_lab`** reads a volume like a `volren` node (`source: { file }` or `{ sdf }`) and
meshes it with the in-tree LBIE mesher (`CVC_ENABLE_MESHER`): tetrahedra
(`cvc::tetrahedralize`, or `tetrahedralize_interval` for the shell between two isovalues) or
hexahedra (`cvc::hexahedralize`). It solves linear (P1) finite-element problems on the
tetrahedra with `cvc::fem`. It has two views:

- **field** (the default): the node shows the field on the boundary, translucent while its
  child `<id>_slice` shows the field on an axis-aligned cut. The boundary is the smooth surface
  the elements approximate (`view.boundary: input`): an `sdf` source's own mesh, or a volume's
  isosurface (`cvc::iso`), the field sampled onto it from the elements' boundary. With
  `view.boundary: mesh`, or for an interval mesh, it is the elements' own boundary.
- **elements**: the node shows the elements on one side of the cut plane (the slice axis and
  offset; all of them with the slice off). Each is kept whole and flat-coloured by its size
  (log2 of its edge length, one band per octree level) or its quality (a tetrahedron's minimum
  dihedral angle in degrees, a hexahedron's scaled Jacobian). The child `<id>_edges` outlines
  each exposed face, and `<id>_ghost` draws the whole outer surface at `view.ghost` opacity.

Loading, meshing and solving run as sliced tasks on the app's state_exec scheduler
([`cvc/core/sliced_task.h`](../inc/cvc/core/sliced_task.h)): a few milliseconds a frame on the
scheduler thread where there are no threads (single-threaded wasm), in chunks on the app's
background pool where there are. Each stage steps (the SDF of an `sdf` source, a `volume`
source's resample to `dim`, the LBIE meshing with its own resample to (2^n+1)^3, the boundary and
the smooth surface the field shows on, the solve's assembly, factorization and solves; the
elements view's cut-away and the field view's cut too), so the page stays live and `progress` /
`phase` move while a job runs. The mesh's boundary and a solve's boundary vertices step too
(`cvc::tet_boundary_stepper`). Only reading a file and a few whole-mesh passes (orienting the
tetrahedra, their quality, libigl's search trees, a solve's AMD ordering) are one step each. Something must pump the scheduler: every
Ariadne Runtime does. `CVC_SLICED_THREADING=cooperative` in the environment runs every such task
cooperatively on a native build, the way a single-threaded wasm page runs them.

Keys under `<node>.fe.*`:

| key | meaning | seeded from prop |
|---|---|---|
| `request` | `load`, `reload`, `mesh`, `solve`, `stop` (`stop` ends the running job at its next step: a heat solve keeps its field so far, a load, mesh or other solve keeps nothing and the node keeps what it had); several separated by spaces run in order, so `stop load` drops the running job and loads | `auto_mesh: true` seeds `mesh` |
| `busy`, `status`, `progress` (0-100), `stats.vertices`, `field.min`, `field.max` | published | — |
| `phase` | published while a job runs: its stage and percent (`x lines 40%`, `factoring 62%`), `""` when idle; fe_controls' progress bar shows it | — |
| `stats.tets`, `stats.hexes` | published: the element count (the other is 0) | — |
| `stats.quality_min`, `stats.quality_mean` | published: minimum dihedral angle (tetrahedra, degrees) or scaled Jacobian (hexahedra) | — |
| `stats.work_ms` | published: the wall time of the last run of commands, from the first to idle | — |
| `stoppable` | published: 1 while a job runs (the Stop button's `enabled_when`), else 0 | — |
| `last_mesh` | published: the region and bounds the last mesh job started with (`solid <isovalue>` or `interval <lo> <hi>`), `""` before the first | — |
| `source.type` | `sdf` (the signed distance field of a mesh) or `volume` (a volume file) | `source:` |
| `source.file` | the mesh or the volume: a path or URI, a relative path resolved against the document's directory (`stanford.bunny` is built in) | `source.sdf.mesh` / `source.file` |
| `source.dim` | `sdf`: the grid's N; `volume`: resampled to N³ (0 = as stored) | `source.sdf.dim` / `resample` |
| `source.algorithm` | `v1`, `v2` or `igl` for an `sdf` source | `source.sdf.algorithm` |
| `source.up`, `source.flip`, `source.height` | the `fit:` applied to the elements: up axis, upside down, height (0 = none) | `fit:` |
| `auto.mesh`, `auto.solve` | mesh after a load; solve after a mesh (or after a load that keeps the mesh) | `auto_mesh`, `auto_solve` |
| `mesh.region` | `solid` (one side of `mesh.isovalue`) or `interval` (the shell between `mesh.isovalue` and `mesh.isovalue2`, in either order, whatever `mesh.inside` says; tetrahedra only) | `region` (default `solid`); `interval: [a, b]` is shorthand for `region: interval`, `isovalue: a`, `isovalue2: b` (`interval: true`: the region alone), and an explicit `region` / `isovalue` / `isovalue2` beside it wins |
| `mesh.isovalue` | the bounding level, in the volume's units (an `sdf` source's are the mesh file's own) | `isovalue` |
| `mesh.isovalue2` | an interval's second bound | `isovalue2`; absent, a tenth of the value range from `isovalue` on the side `mesh.inside` fills (an SDF's inner skin), at most half way to that end of the range, else on the other side (for an `sdf` source, set when its field has been computed) |
| `mesh.inside` | `below` (an SDF: mesh where v < isovalue) or `above` (a density); a solid mesh's side | `inside` (default `below` for an `sdf` source, else `above`) |
| `mesh.elements` | `tet` or `hex` (hexahedra show in the elements view; a solve refuses them) | `elements` |
| `mesh.improve`, `mesh.improve_iterations` | `cvc::improvement_method` (0-5; 5 is optimization) and its passes | `improve`, `improve_iterations` |
| `problem` | `poisson` (-Δu = f, u = 0 on the boundary), `heat` (hot floor) or `modes` (free-vibration eigenmodes of the solid) | `problem` |
| `poisson.f` | the constant source | `poisson_f` |
| `heat.kappa`, `heat.dt`, `heat.steps` | backward-Euler heat; κ is relative: the diffusivity used is κ·extent² | `heat_kappa`, `heat_dt`, `heat_steps` |
| `modes.index` | the eigenmode `modes` solves for (1 is the first non-constant, up to 50) | `mode` |
| `view.mode` | `field` or `elements` | `view` |
| `view.boundary` | `input` (the smooth surface, when there is one) or `mesh` | `boundary` |
| `view.colormap`, `view.show_surface`, `view.show_slice` | display; `view.colormap` resets the field colours (above) to that ramp | `colormap`, `show_surface`, `show_slice` |
| `view.slice_axis`, `view.slice_offset` | 0/1/2 and -1..1 across the mesh bounds: the cut, in both views | `slice_axis`, `slice_offset` |
| `view.surface_opacity` | the boundary's opacity while a slice shows | `surface_opacity` |
| `view.color_by` | the elements' colour: `size` or `quality` | `color_by` |
| `view.cut_side` | the side of the cut the elements view keeps: 1 (+) or -1 (−) | `cut_side` |
| `view.ghost` | the outer surface's opacity in the elements view (0 = off) | `ghost` |
| `view.fixed_range`, `view.range_min`, `view.range_max` | colour over a fixed range instead of the data's (both views; an explicit field-colours domain wins) | `fixed_range`, `range_min`, `range_max` |

The heat problem holds the boundary vertices in the lowest 5% of the height at 1 and
insulates the rest; the body starts at 0. `auto.solve` solves after every mesh,
unless a request written during the mesh job is already waiting: that request runs instead
(a waiting re-mesh auto-solves in its turn). Eigenpairs are cached per mesh (at least four),
so stepping `modes.index` through the first few re-solves nothing.
Until the first mesh the node shows the volume's bounds as lines.

An interval mesh's boundary has two sheets, an outer and an inner one round the cavity, each
wound (and lit) out of the shell; Poisson holds u = 0 on both, and the heat problem's hot
floor is the lowest 5% of either (on a shell, the outer sheet's bottom cap). The interval is
inclusive — a voxel exactly on a bound is inside: such a bound is meshed half way to the next
value beyond it, so `[1, 3]` on integer labels meshes as `[0.5, 3.5]` — and a bound on or past an end of the volume's
range bounds nothing (`[0.5, 2]` on a 0/1 mask meshes `{v ≥ 0.5}`). An interval that
holds no voxel leaves the last mesh and says so in `status` ("error: no tets: the interval
[lo, hi] does not cut the volume (its values span [min, max])"). The node's
`<node>.transfer_function` holds the bounds as isocontours, so a `tf_editor` drives both (see
[TRANSFER_FUNCTIONS.md](TRANSFER_FUNCTIONS.md) §6, "Meshing an interval from two isocontours").

**Switching sources.** The node's `source:` and `fit:` seed the `source.*` keys. A volume file
is read when the scene is realized; for an `sdf` source only the mesh is, so the scene frames
its box at once, and the first tick computes the field on the lane (`status` says
`loading ...`; requests wait for it). A `load` request reads the keys again on the lane, but only
when one changed; then, with `auto.mesh`, it meshes when the source or a `mesh.*` key changed,
and otherwise solves (`auto.solve`). So a document can step one node through several datasets
and problems, re-reading, re-meshing and re-solving only what changed, as
[`fem_gallery.ari`](../examples/ariadne/documents/fem_gallery.ari) does. `reload` always reads
the source. `fit:` places an `sdf` source's elements after its SDF is taken in the mesh file's
own units, as it places a volume's: LBIE refines its octree by an error in the volume's value
units, so an SDF scaled to the fit height would refine a small model everywhere.

**Relative paths** in the `source.*` keys of both node types resolve against the directory of
the document that declared the node (`SceneNode::base_dir`); a path found only relative to the
working directory is read from there. A built-in node's `source: { file }`, `material:` texture
and `sdf:` mesh resolve the same way.

Both node types run their kernels on one `cvc::async_lane` per node — off the render
thread, or deferred onto it in a single-threaded wasm build — and apply results in their
per-frame tick. A job captures only its own hand-off struct, never the node's runtime
(which owns the lane), and teardown cancels it; tearing a scene down still waits for a
running tet-mesh or Poisson solve to finish.

**`type: volume_slice`** ([`volume_slice_nodes.h`](../inc/cvc/gl/ariadne/volume_slice_nodes.h),
[`VolumeSliceNode.h`](../inc/cvc/gl/VolumeSliceNode.h)) is one axis-aligned plane of a volume: a
textured quad coloured through the node's transfer function, as VolumeGridRover's slice views and
the classic three-plane orthoslicer show a volume. It cuts the volume the app holds
(`source: { data: NAME }`, `{ state: KEY }` or `{ node: ID }`), its voxels shared, and follows it,
as a `volren` does (§5.17, Scene nodes); it publishes that volume as `<node>.volume` (empty while
the volume is read plane by plane). It still reads `source: { file }` or `{ sdf }` (with `fit:`)
itself, until those become `data:` entries (docs/roadmap/DATA_FROM_STATE_TREE.md, D6); a node that
reads its own volume, and a `volume_of:` plane (below), publish no `<node>.volume`.

```yaml
- node: ct_z
  type: volume_slice
  source: { data: head }           # a data: entry the app loads (head: head.rawiv)
  axis: z                          # x | y | z, or a view's name: xy (z), xz (y), zy (x)
  index: 40                        # the plane along the axis; -1 (the default) the middle one
  transfer_function: { preset: grayscale }
  children:                        # overlays: drawn on top of the plane
    - { node: mark, source: { plane: { size: 2 } }, transform: { position: [10, 12, 0] } }
```

The plane's axes, right then up, are VolumeGridRover's: looking down z, x right and y up (its XY
view); down y, x right and z up (XZ); down x, z right and y up (ZY). Each voxel draws as a square
centred on it (the quad reaches half a voxel past the outer ones), unlit: the texture is the
colour. Its keys live under the node's own state:

| key | meaning | seeded from prop |
|---|---|---|
| `slice.axis` | the axis the plane looks down: `x`, `y` or `z` | `axis` |
| `slice.index` | the plane's number along the axis, from 0. `-1` is the middle one, written back as its number; an index past the last plane draws the last and is written back. Its `max` property is the last plane's number, so a slider takes its range from it | `index` |
| `slice.filter` | `nearest` (each voxel a sharp square, the default) or `linear` | `filter` |
| `slice.opaque` | `1` (the default): every voxel in its colour at full opacity; `0`: the transfer function's opacity, so the plane blends | `opaque` |
| `slice.overlay_offset` | how far back in depth the plane draws (polygon-offset units, 2 by default), so the overlays in its plane stay on top | `overlay_offset` |
| `slice.count`, `slice.position` | published: how many planes the axis has, and where this one lies along it | — |
| `slice.status` | published: `""`, or what is wrong (a key that does not parse, a transfer function that does not parse, a failed read) | — |
| `source.volume`, `source.status` | with a `data:`, `state:` or `node:` source: the key the node follows (editing it follows the new key) and what it waits for (§5.17) | `source:` |
| `info.dims`, `info.min`, `info.max`, `info.span`, `info.box`, `info.file` | published: the volume's dimensions, data range, voxel spacing, bounding box and file | — |
| `transfer_function` | the `cvc::tf::model` the voxels are coloured through, over the volume's data range unless its domain is explicit; a `tf_editor` edits it and shows the volume's histogram | `transfer_function:` — `preset:` (grayscale by default) and the model's own keys (`color`, `alpha`, `isocontours`, `domain`, `opacity_cubed`, `resolution`), each replacing the preset's |

The keys carry `cvc::volume_slice_params`' parameter table
([`volume_slice.h`](../inc/cvc/volume/volume_slice.h), [PORT_PARAMETERS.md](PORT_PARAMETERS.md)): `doc`, `unit`, `min`, `max` and `choices`
as properties. Each change of plane, axis or transfer function colours the plane on the CPU and
uploads one 2D texture; a new plane the same size as the last is written into the same texture.
So stepping through a large volume never puts the volume on the GPU. With `source: { file }`,
`region_reads: auto` (the default) reads a file of more than 64 Mi voxels one plane at a time
(`cvc::slice_source`, the last eight planes kept), so a volume larger than memory can be scrubbed;
`true` always reads that way, `false` never. Other sources ignore `region_reads:` (a `data:`,
`state:` or `node:` source warns): a host gives a large volume read plane by plane as a
`slice_source` on the volume's key instead. Read plane by plane, the editor's histogram is one
plane's (the starting index's, or the middle one), over the file's range. **Overlays** are the node's children: point glyphs, polylines, crosshairs. The plane
is pushed back by `slice.overlay_offset`, so anything drawn in its plane shows on top of it in
every view. `VolumeSliceNode::pickRay` meets a world ray with the plane exactly and names the
voxel and its value (`cvcgl_volume_slice`, and `volume_slice_test` for the slicing itself).

`volume_of: <id>` in place of `source:` makes the node another plane of the volume that the
`volume_slice` node `<id>` (realized before it) draws, coloured through `<id>.transfer_function`:
the volume is read or computed once, and one editor colours every plane. The classic three-plane
orthoslicer is one node with a source and two with `volume_of:`.
`examples/ariadne/documents/orthoslicer.ari` puts them beside a `volren` of the same volume, with
a slice view down the axis a switch picks (§5.18) and the transfer-function editor on the first
plane.

**`type: volume_grid`** ([`volume_grid_nodes.h`](../inc/cvc/gl/ariadne/volume_grid_nodes.h),
`cvc::gl::VolumeGridNode`) is VolumeGridRover rebuilt as a node
([VOLROVER-LIBRARY-PORTS-ROADMAP.md](roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md) §4): three
`volume_slice` planes of one volume, one down each axis, with the point classes drawn on them and
the editing VolumeGridRover's slice canvases did, all driven by state keys. The `volume_grid.ari`
component (§6.5) lays out its views and panel.

The node reads no file. It shows data the app holds on the state tree (§5.17) and follows them as
they change: the volume it cuts is the dataset's own, its voxels shared, so a grid and anything
else showing that dataset show one volume, and when the dataset loads again (or a program writes a
new volume to the key) the planes redraw on it.

```yaml
data:                                    # the app loads the data
  head: head.rawiv                       # a volume (as: volume, by the extension)
  seeds: seeds.vgr                       # point classes (as: point_classes)
```

```yaml
- node: grid
  type: volume_grid
  source: { data: head }                 # or { state: <key> } (a program's, a filter's), or
                                         # { node: <id>, key: <key> } (another grid's grid.volume)
  var: 0                                 # the variable and timestep the volume holds
  time: 0
  view: xy                               # the switch: xy | xz | zy
  tool: points                           # navigate | points | probe | contours
  slice: { z: 40 }                       # the planes (-1, the default, the middle one)
  display: { point_scale: 1, show_points: true, crosshairs: true, grey: false }
  classes:                               # the classes it starts with
    - { name: membrane, color: [1, 0.2, 0.2], radius: 2 }
  points: { data: seeds }                # point classes (item: classes), or { state: <key> }
  session: { data: last }                # a session to apply (item: session), or { state: <key> }
  segment:                               # the Segmentation tab's keys (grid.segment.*)
    t_low: 72                            # cvc::seeded_segmentation_params' fields
    automatic: none
    opacity: 0.6                         # cvc::volume_grid_segment_view_params' fields
    mesh: { smoothing: 8 }               # cvc::class_surface_params' fields
  request: segment                       # one request, run once the volume is there
  objects:                               # the contour objects it starts with
    - { name: axon, color: [0.2, 0.8, 0.3], interpolation: spline, samples: 5 }
  contours: { data: traced }             # contours the app holds (item: contours), or { state }
  contour: { point_size: 0.6, auto_tile: true }   # how they draw and edit: grid.contour.*
  tile: { curation_delta: 0.01 }         # the tiler's parameters: grid.tile.*
  transfer_function: { preset: grayscale }
```

A `source: { file }` or `{ sdf }` is not read: the node warns, naming the `data:` entry to write
instead (`generate: sdf` for a mesh's distance field).

Its keys are under `<node>.grid` ([`VolumeGridNode.h`](../inc/cvc/gl/VolumeGridNode.h)); a prop
seeds its key only while the key is empty:

| key | meaning |
|---|---|
| `view`, `tool`, `slice.{x,y,z}` | `cvc::volume_grid_params`: the switch's view, what a click in a slice view does, the planes. A slice key's `min` and `max` properties are 0 and its last plane, so a slider with `range: key` (§4) spans the volume |
| `display.*`, `source.*` | `cvc::volume_grid_display_params` (`point_scale`, `show_points`, `crosshairs`, `grey`, and `render`: what draws the volume in the 3D view) and `cvc::volume_grid_source_params`: `volume`, `points` and `session`, the state keys the node follows (relative to the document; seeded from `source:`, `points:` and `session:`, and editing one follows the new key), and `var` and `time` |
| `volumes` | published: the volumes `source.volume` may name, one per line, as it names them: each output of the document's `data:` entries that holds a volume (`data.<name>.<output>`), then the key `source.volume` names when it is not one of them; empty while it names none (a host that calls `setSource`). The component's Source combo picks from it, writing `source.volume` |
| `classes`, `classes.<i>.{name,color,radius,variable,timestep,points}`, `classes.current` | the point classes as rows a `list:` binds (`color` is `r,g,b`; `points` is written). Editing, adding or removing a row edits the classes; `current` is the class a click marks |
| `pick.*`, `pointer.*` | written by slice views (a viewport's `pick:` and `pointer:`, §5.18): each new pick is a step of a gesture under `tool`, the pointer fills the probe |
| `cursor.{i,j,k,x,y,z,value,inside}`, `selection.count`, `status`, `info.*` | published: the probe, the selection's size, what the last request or gesture did (or that it waits for a volume), the volume's dims, range, spacing and `source` (the key it is at) |
| `request` | one command, consumed: `delete_selected`, `select_all`, `select_none`, `undo`, `step <n>` (the shown view's plane), `segment` (the Segmentation tab's run, below), `stop` (ends what runs: a segmentation, keeping the last result, and a tile); the contours': `tile`, `stop_tile`, `close_curve`, `new_curve`, `delete_curve`, `clear_object`, `trace <iso> [first last [step]]`. With the `contours` tool the first four act on the contours |
| `busy`, `stoppable`, `progress`, `phase`, `status`, `stats.work_ms`, `pid` | the job keys ([`job_keys.h`](../inc/cvc/core/job_keys.h); [VOLROVER-LIBRARY-PORTS-ROADMAP.md](roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md) §1.9), while a `segment` runs (a tile's are under `tile.*`) |
| `segment.*`, `segment.mesh.*` | the Segmentation tab's parameters: `cvc::seeded_segmentation_params` (`t_low`, `t_high`, `gamma`, `automatic`, ...; `variable` and `timestep` written as `source.var` and `time` when a run starts), `cvc::volume_grid_segment_view_params` (`show`, `opacity`, `show_surfaces`, `surface_opacity`, `make_surfaces`, `live`) and `cvc::class_surface_params` under `mesh` (`smoothing`, `close`, ...); every field in [PORT_PARAMETERS.md](PORT_PARAMETERS.md). `t_low`'s and `t_high`'s `min` and `max` properties are the volume's range, or 0 and 255 with `normalized_thresholds` |
| `segment.rows`, `segment.rows.<i>.{name,color,visible,voxels,triangles}`, `segment.info.*`, `segment.warnings` | the last result's classes as rows (editing `color` or `visible` recolours or hides that class's labels and surface), and what it labelled |
| `files.segments` | seeded `segments.rawv`: the file the Segmentation tab's Save classes writes (the component keeps its other file names, `files.classes`, `files.session` and `files.contours`, beside it) |
| `objects`, `objects.<i>.{name,color,interpolation,samples,visible,curves,points,triangles}`, `objects.current` | the contour objects as rows a `list:` binds (`interpolation` is `linear` or `spline`, `samples` a spline's points per span; `curves`, `points` and `triangles` are written); `current` is the object a click draws |
| `contour.*`, `contour.{selected,info,active}` | `cvc::volume_grid_contour_params`: `show`, `control_points`, `point_size` (voxels), `line_width`, `snap`, `show_3d`, `show_surfaces`, `surface_opacity`, `auto_tile` and `source` (a key whose data channel holds a `contour_stack` or a `grid_contours`, followed); published: how many control points are selected, a summary, the curve being drawn |
| `tile.*` | `cvc::tile_params` (lengths in object units) and the tile job's keys (`busy`, `stoppable`, `status`, `progress`, `phase`, `stats.work_ms`, `pid`, `label`, `warnings`): under `tile`, so a tile runs beside the segmentation's job |

The point classes, the selection, the session and the volume are on the data channel at
`grid.points`, `grid.selection` (`std::shared_ptr<const cvc::point_classes>`), `grid.session`
(`std::shared_ptr<const cvc::volume_grid_session>`, kept current) and `grid.volume` (the very
`std::shared_ptr<const cvc::volume>` its source holds, while the volume is in memory). A
`point_classes` written to `grid.points` from outside (a program's `state-data-set`, pycvc)
replaces the classes. The app saves them: `(data-save "graphics.root.children.grid.grid.points"
"seeds.vgr")`, and `grid.session` the same way. The component's Save and Load buttons do this, and
load with `(data-load ...)`, pointing `source.points` or `source.session` at what they loaded.
`<node>.transfer_function` colours all three planes, with the volume's histogram; `display.grey`
draws them through `<node>.grey_transfer_function` (a grayscale model the node seeds) instead. A
`region_reads:` prop is ignored with a warning: the node reads no file.

In a slice view with the `points` tool, a click marks a point of the current class (or unmarks the
one under the pointer), a click with Shift, Ctrl or Alt selects or deselects the point under the
pointer, a drag selects with a rubber band (Shift adds, Ctrl or Alt takes away), and Shift+Ctrl or
Shift+Alt drags the selection; with `navigate`, a click or a drag moves the other two planes to the
voxel. Every edit is one undo step. The planes are the node's children `slice_xy`, `slice_xz` and
`slice_zy`, realized as `<id>_slice_xy` ... and tagged with the node's id and their names, so a
view with `show: [<id>]` shows this grid alone and a slice view its own plane; each plane's
overlays draw its points as disks of their radius in voxels, the selection's rings, the crosshairs
where the other planes cross it (each in the colour of the axis it runs along) and a rubber band
being dragged. `<id>_surfaces` (tags `<id>`, `surfaces`) is the group for what the 3D view shows
beyond the planes, which the slice views hide: the volume itself, drawn by the renderer
`display.render` picks (`none` by default; `vtk`, `volren` or `volslice`, a
[`VolumeRenderNode`](../inc/cvc/gl/VolumeRenderNode.h) as `volume_render` below has, through the
grid's transfer function, so one `tf_editor` colours the planes and the volume; the component's
Transfer function tab picks it), the contours' curves and tiled surfaces, and the segmented
classes. Until the first volume arrives the planes and that group are hidden,
so a view frames once there is something to show, and the scene has work pending while a dataset
the node follows is loading. The editing itself is core libcvc
([`volume_grid.h`](../inc/cvc/volume/volume_grid.h): `cvc::point_class_editor`,
`cvc::point_class_gestures`, the rows and the session format), the same natively, in wasm and from
pycvc (`volume_grid_test`, `cvcgl_volume_grid`, `cvcgl_ariadne_volume_grid`,
`test_pycvc_volume_grid.py`). `examples/ariadne/documents/volume_grid.ari` is the demo.

**Segmentation** ([`VolumeGridSegmentation.h`](../inc/cvc/gl/VolumeGridSegmentation.h), the
component's Segmentation tab, roadmap §5). `request: segment` segments the grid's volume, seeded by
its point classes of the shown variable and timestep (`cvc::segment_seeded`, GenSeg's fast
marching), then (with `segment.make_surfaces`) makes each class's surface (`cvc::class_surfaces`), as one sliced task on the app's
scheduler: the views stay live, the job keys show its progress, and `stop` ends it keeping the last
result. The labels draw on each plane as a see-through `labels` layer in the classes' colours (the
point classes' at the run), while the fronts advance (`segment.live`) and then for good; each
class's surface draws in a `segments` group under `<id>_surfaces`, so a view with
`show: [surfaces]` shows the classes, beside whatever else that group holds (the volume's renderer,
the contours' curves and surfaces); `segments` has no tag of its own. The result is on the data
channel: `grid.segment.labels` (a `std::shared_ptr<const cvc::volume>`, UChar, 255 none),
`grid.segment.classes` (a `std::shared_ptr<const std::vector<cvc::volume>>`, each class's voxels
named after it), `grid.segment.border` (a `std::shared_ptr<const cvc::point_classes>` with one
class, `border`) and `grid.segment.surfaces.<n>` (class n's `cvc::geometry`). The app saves them: `(data-save "graphics.root.children.grid.grid.segment.classes"
"segments.rawv" "volume")` writes the classes as one file's variables (VolumeGridRover's
`SegTmp.rawv`), as the tab's Save classes does. A new volume clears the result. The data side is
core libcvc ([`volume_grid_segment.h`](../inc/cvc/volume/volume_grid_segment.h),
[`class_surfaces.h`](../inc/cvc/volume/class_surfaces.h)) with pycvc and `segment.surfaces` in the
DSL (`volume_grid_segment_test`, `class_surfaces_test`, `cvcgl_volume_grid_segment`,
`test_pycvc_volume_grid_segment.py`). `examples/ariadne/documents/volume_grid_segment.ari` segments
the bones of VolRover's Visible Human CT.

**Contours** ([`VolumeGridContours.h`](../inc/cvc/gl/VolumeGridContours.h), P10). With the
`contours` tool a click adds a point to the current object's curve on that plane: at the end being
drawn, else at the nearer end of its open curve there, else as a new curve (Shift+click away from a
control point always starts one); a click past the volume's edge adds nothing. A click on the other
end of the curve being drawn closes it (at three points or more). A click on any other control
point selects it and makes its object current, and at an open curve's end makes that the end being
drawn; with Shift, Ctrl or Alt it selects or deselects the point instead. A drag from a control
point moves it (the selection, when the point is in it); a drag elsewhere selects control points
with a rubber band (Shift adds, Ctrl or Alt takes away). Every edit is one undo step. Each object draws its curves straight or as a
spline through the points (a centripetal Catmull-Rom, `samples` points per span). The curves are
on the data channel at `grid.curves` (`std::shared_ptr<const cvc::grid_contours>`, every curve as
drawn; a write from outside replaces them), and the closed ones as contour stacks at
`grid.contours` (the z planes', splines drawn: what `contour_lab`'s `source: { node: <grid> }`,
`tiler.tile` and the contour formats take), `grid.contours.xz` and `grid.contours.zy`. `trace`
adds the curves where the shown view's planes cross an isovalue (VolumeGridRover's isocontouring:
marching squares, simplified to half a voxel). `tile` runs the contour tiler on every object's
closed curves as a sliced task (each plane orientation a stack, in units of the volume's smallest
voxel spacing so its tolerances hold for any volume) and puts a surface per object in the 3D view
in the object's colour (or `tile.color`, one colour for all), at `grid.surfaces.<object>` on the
data channel (a `.` or white space in the name is `_` in the key); `contour.auto_tile` tiles
whenever the contours are replaced or traced. Each plane's overlays draw its curves, the
selection's rings, the drawn end's amber ring and a rubber band being dragged (`contours`), and the
control points as disks (`contour_points`); the `surfaces` group holds
every plane's curves (`contours`) and the surfaces (`tiles`). The session keeps the contours. The
editing is core libcvc ([`volume_grid_contours.h`](../inc/cvc/volume/volume_grid_contours.h):
`cvc::grid_contour_editor`, `cvc::grid_contour_gestures`, `cvc::trace_slice`,
`cvc::tile_grid_contours` and its stepper), in the DSL as `grid-contours.*`
([`volume_grid_contour_intrinsics.h`](../inc/cvc/volume/volume_grid_contour_intrinsics.h)) and in
pycvc (`volume_grid_contours_test`, `volume_grid_contour_intrinsics_test`,
`cvcgl_volume_grid_contours`, `test_pycvc_volume_grid_contours.py`).
`examples/ariadne/documents/volume_grid_contours.ari` is the demo.

**`type: contour_lab`** ([`contour_lab_nodes.h`](../inc/cvc/gl/ariadne/contour_lab_nodes.h),
roadmap P4) is a stack of planar contours on parallel slices, drawn as polylines, and the surfaces
the contour tiler (`cvc::tile_contours`, [`tiler.h`](../inc/cvc/geometry/tiler.h), VolumeRover's
ContourTiler) builds through them, one per component:

```yaml
- node: axons
  type: contour_lab
  source: { file: series.ser }       # any contour format the app reads (.ser, .config, .contour, .cvcc)
  # source: { node: grid }           # or another node's contour_stack: a volume_grid's grid.contours,
  #                                  #   another contour_lab's tiler.contours (key: names another)
  # source: { state: demo.stack }    # or the contour_stack on a state key's data channel
  read: { first: 1, last: 40 }       # how a file is read (cvc::contour_read_params' fields)
  tiler: { curation_delta: 0.005 }   # the tiler's parameters (cvc::tile_params' fields)
  auto_tile: true                    # tile once the contours load, and after every load
  components:                        # per component: its colour, shown, tiled
    ax010: { color: [0.4, 0.6, 1.0], visible: true, tile: true }
  line_width: 1                      # the contours' polylines (show_contours: false hides them)
  opacity: 0.55                      # the surfaces' (show_tiles: false hides them)
```

The node reads a file itself, whole, when the scene is realized and at each `load`; a relative path
resolves against the document's directory, else the working directory. A node source names a
top-level scene node realized before this one (or a state path, with a `.`) and takes its
`grid.contours` or else its `tiler.contours`, unless `key:` names another; node and state sources
are followed, so new contours there load again (and tile, with `auto_tile`). Its keys live under
`<node>.tiler`:

| key | meaning | seeded from prop |
|---|---|---|
| `request` | `load`, `tile` or `stop` (§5.5); several separated by spaces run in turn. `load` reads the `source.*` keys again; `tile` starts the tiler as a sliced task on the app's scheduler; `stop` ends it at its next step and keeps the surfaces the node had | — |
| `auto` | 1: tile after every load | `auto_tile` |
| `source.file`, `source.node`, `source.key`, `source.state` | the source; a change applies at the next `load` | `source:` |
| `read.*` | `cvc::contour_read_params` (`first`, `last`, `include`, `exclude`, `min_points`, `z_spacing`, `apply_transforms`, `keep_open`; [PORT_SHARED_TYPES.md](PORT_SHARED_TYPES.md)), for a file | `read:` |
| `<field>` of `cvc::tile_params` | `collinear_epsilon`, `curation_delta`, `remove_intersections`, `correspondence_overlap`, `include`, `exclude`, `z_first`, `z_last`, `cap_ends`, `color` ([PORT_PARAMETERS.md](PORT_PARAMETERS.md)); read when a tile starts. A `color` of three values draws every surface in it | `tiler:` |
| `components`, `components.<i>.{name,color,visible,tile,triangles}` | the stack's components as rows a `list:` binds (`color` is `r,g,b` in [0, 1]; `triangles` is written, `-` before a tile). Unticking `tile` leaves the component out of the next tile. A name already listed keeps its row across a load; a new one takes its `components:` entry, else the stack's colour | `components:` |
| `view.contours`, `view.tiles`, `view.opacity`, `view.line_width` | the polylines and the surfaces shown, the surfaces' opacity, the polylines' width (0.5 to 20) — followed live | `show_contours`, `show_tiles`, `opacity`, `line_width` |
| `info.slices`, `.first`, `.last`, `.contours`, `.vertices`, `.components`, `.z_spacing`, `.surfaces`, `.triangles` | published: the stack's slices, its first and last slice index, its polygons, vertices and components, the slice spacing; the last tile's surfaces and triangles | — |
| `warnings`, `warnings.<i>` | published: how many warnings the last tile gave, and each one | — |
| `label` | published: the slice pair being tiled (`slices 3 - 4`), `""` otherwise | — |
| `busy`, `stoppable`, `status`, `progress`, `phase`, `stats.work_ms`, `pid` | the job keys ([`job_keys.h`](../inc/cvc/core/job_keys.h)); `phase` names the slice pair while it tiles (`tiling slices 3 - 4 42%`), and `status` says what a load read or why it failed | — |

Every parameter key carries its table's `doc`, `unit`, `min`, `max` and `default` properties. A
parameter that does not parse is reported in `status` and the tile does not start; a failed load
says why and keeps what the node had, and so does a failed or stopped tile. The stack is on the
data channel at `<node>.tiler.contours` (a `std::shared_ptr<const cvc::contour_stack>`, which
another `contour_lab`, `tiler.tile` or a program reads) and each surface at
`<node>.tiler.surfaces.<component>` (a `cvc::geometry`; a `.` or white space in the name is `_` in
the key). The node's children are `<id>_contours` (tag `contours`, a polyline node per component)
and `<id>_tiles` (tag `tiles`, a surface per component tiled), so a viewport's `show:` or `hide:`
picks either. Without `cvc::planar` (`CVC_WITH_PLANAR`) the tiler throws and `status` reports it.
The `contour_tiler` component (§6.5) is its panel; the scene has work pending while a tile runs or
a request waits. `examples/ariadne/documents/contour_tiler.ari` is the demo: two axons, a branching
third and two mitochondria traced through 72 sections of a Reconstruct series of mouse hippocampus
(`examples/data/contours/kuwajima2019`, CC0), tiled into see-through surfaces (`cvcgl_contour_lab`,
and the `contour_tiler` golden).

**`type: molecule`** ([`molecule_nodes.h`](../inc/cvc/gl/ariadne/molecule_nodes.h),
[`MoleculeNode.h`](../inc/cvc/gl/MoleculeNode.h)) is a molecule the app holds (a `data:` entry the
`molecule` decoder read, §5.17, or a key a program wrote), drawn as the view
[`cvc/mol/view.h`](../inc/cvc/mol/view.h) builds:

```yaml
data:
  grl: ../data/molecules/1grl.pdb    # decoded as: molecule (the default for a molecule file)
scene:
  nodes:
    - node: protein
      type: molecule
      source: { data: grl }          # or { state: <key> }, or { node: <id> } (its `molecule`)
      style: cartoon                 # ball_and_stick (the default), spacefill, sticks, cartoon
      color_by: structure            # element (the default), chain, residue, b_factor, structure
      spheres: auto                  # auto, impostor, mesh
      frame: true                    # frame the main view on it once drawn
```

- **The styles.** Ball-and-stick: each atom a sphere of `atom_scale` (0.25) times its radius, each
  bond a cylinder of `bond_radius` half in each atom's colour. Spacefill: each atom a sphere of its
  radius. Sticks: the bonds, with a sphere of `bond_radius` at each atom. Cartoon: each chain's
  trace (C-alphas, or nucleotides' phosphorus) as a smooth tube, a wide flat ribbon through the
  file's HELIX ranges and a flat strand with an arrow through its SHEET strands. Bonds are found by
  distance: covalent radii plus `bond_tolerance` (0.45 Å), within a model, never between
  alternate locations, and none to metal ions.
- **The spheres** are impostors (VTK's sphere mapper: one point an atom, its fragments shaded and
  depth-written as the sphere's surface). `spheres: mesh` draws them tessellated instead, and
  `auto` (the default) does so by itself where the impostors' shader can't be built (and on the
  web from the start: WebGL 2 has no geometry shaders, which the sphere mapper needs); `info.spheres`
  says which draws. Both depth-test as spheres (`cvcgl_molecule`).
- **Its keys:** `source.molecule` (the key it follows), `source.status`, the view's parameters
  (`style`, `color_by`, `atoms` (all, polymer or hetero), `hydrogens`, `water`, `atom_scale`,
  `bond_radius`, `bond_tolerance`, `helix_width`, `sheet_width`, `ribbon_thickness`,
  `coil_radius`, `subdivisions`, `sides`, `sphere_detail`, `b_range`; each with its table's
  properties), `spheres`, `chains` (a list, a row a chain in file order: `.id` its whole name,
  `.label`, `.visible`, `.atoms`, `.color`; hiding a row hides that chain alone), `info.*`
  (`atoms`, `drawn`, `bonds`, `residues`, `helices`, `sheets`, `id`, `title`, `spheres`, and
  `bounds`, a camera frame request) and the job keys. A change rebuilds the view as a sliced job;
  what was drawn stays until the new one is done. It publishes the molecule it draws at
  `<node>.molecule`, the very pointer.
- **Picks.** A pick meets its spheres exactly and reports the atom beside the usual fields:
  `atom`, `serial`, `name`, `element`, `residue`, `residue_seq`, `chain` (its whole name),
  `model`, `b_factor`, `hetero` and `structure`; a pick on its sticks or cartoon names the atom nearest the point
  (`cvcgl_molecule_pick`).
- **Programs** ([`molecule_intrinsics.h`](../inc/cvc/mol/molecule_intrinsics.h), installed by
  `register_cvcgl_extensions`): `(mol.info m)` a dict of what the molecule holds (`id`, `title`,
  `atoms`, `models`, `chains` (a list of their whole names), `residues`, `helices`, `sheets`,
  `turns`, `hetero`, `bounds`); `(mol.torsions m)` a dict a residue (`chain`, its whole name;
  `seq`, `insertion`, `residue`, `kind`, and its angles in radians, nil where undefined);
  `(mol.blur m [params])` its density, a volume to `data-put` (`function`: `electron_density`,
  `atom_hydrophobicity`, `residue_hydrophobicity` or `charge`; `box`); `(mol.colored-blur m params)` the density with `red`, `green` and `blue`
  volumes, each point the colour of the atom giving it the most (`color_by`: a colour scheme);
  `(mol.ses m [params])` the solvent-excluded surface's distance field, a volume whose isosurface
  at `probe_radius` is the SES (TexMol's SkinRegion2); `(mol.surface field [params])` a field's
  surface ([`surface.h`](../inc/cvc/mol/surface.h)): a dict of `mesh` (its triangles, facing out),
  `triangles`, `area` (Å²), `volume` (Å³, where the field is at least the isovalue) and
  `isovalue`, the field `mol.ses`'s or `mol.blur`'s, a data object or a state path (`isovalue`,
  default 1.4, the SES's probe; a blur's surface is at 1; `mesh` 0 measures only, which is
  all a build without isosurfacing can do); `(mol.skin m surface [params])` a receptor's skin
  points from its surface ([`skin.h`](../inc/cvc/mol/skin.h), TexMol's SkinGenerator): a dict of
  `points` (an `f2d_points`: the atoms' centres, then each vertex moved out along its normal unless
  one taken lies within `clash_distance`), `interior` and `skin` (the counts), the surface a
  geometry with normals or faces (`mol.surface`'s `mesh`) or a state path holding one;
  `(mol.populate m [params])` the skin points on a grid (TexMol's AtomPopulator): the same, with
  `boundary` (how many cells the solvent-accessible surface crosses) and `dims` (`probe_radius`,
  `dims`, `seed`; a seed gives the same points); `(mol.f2d m points [params])` F2Dock's
  input for the molecule and its points, in memory: a dict of `f2d` (the records and their kinds,
  which `data-save` writes as `.f2d`), `molecule` (the records, which it writes as a PQR) and the
  counts `records`, `interior`, `exterior` and `skin`. The points are a data object (a `data:`
  entry `as: f2d_points`, TexMol's `.xyz`) or a list of `("I" x y z)` and `("E" x y z)`
  (`role`: `receptor` or `ligand`; `skin_radius`); `(mol.view m [params])` the view's meshes
  (`spheres`, `sticks`, `cartoon`) and its counts. `mol.skin`'s and `mol.populate`'s points are
  what `mol.f2d` takes. The docking intrinsics
  ([`dock.h`](../inc/cvc/mol/dock.h), [`dock_io.h`](../inc/cvc/mol/dock_io.h)) go with them:
  `(mol.dock-params [params])` `dock_params` as a dict with the `complex` type's preset applied: its
  seven keys (`peaks_per_rotation` and six weights) take the preset's values, replacing any given;
  `(mol.dock-input [params [files]])` a run's input, a dict of `input` (a `dock_input`, which
  `data-save` writes as a `.inp`), `text` (the file's text, for a service that writes it itself),
  `params` and `files` (`receptor_f2d`, `ligand_f2d`, `receptor_pqr`, `ligand_pqr`, `receptor_quad`,
  `ligand_quad`, `rmsd_atoms`, `rotations_file`, `grid_file`, `output`, `extra`);
  `(mol.dock-read TEXT)` and `(mol.dock-read-input TEXT)` the same from a file's text, which a
  document may already hold (`as: text`); `(mol.dock-results r)` the run's `count`, `reranked`,
  `statistics` and `poses`; `(mol.dock-poses r [start [n]])` its poses, best first (by `new_rank` in
  a reranked table), a dict each (`rank`, `score` and the score's parts, `clashes`, `conformation`,
  `rmsd`, `transform`, twelve numbers row by row, and a reranked table's `new_rank`, `new_score`,
  `del_gpol`, `area_proportion`; a column the file did not carry is nil), `start` and `n` paging the
  table; `(mol.dock-pose r RANK)` the pose whose `rank` is RANK, or nil: F2Dock's rank, not
  `new_rank`, so in a reranked table rank 1 need not be the best; `(mol.apply-pose m POSE)` the
  ligand under it (`molecule`, `atoms`); `(mol.pose-rmsd a b)` two molecules' RMSD, atom by atom.
  `r` is a `dock_results` — a data object or the state path of one (`data.run.poses`). All but
  `mol.info`, `mol.f2d` and the docking intrinsics are jobs with the `-async` and `-start` forms.
  `m` is a data object or the state path of one:
  `data.grl.molecule`, or a molecule node's `molecule`. `(mol.hls m [params])`, installed with
  `hls.surface` ([`hls_surface_intrinsics.h`](../inc/cvc/volume/hls_surface_intrinsics.h)), is
  TexMol's HLS molecular surface (its T2; `cvc::hls_surface`, the HLevelSet port): a dict of
  `volume` (the level-set function, larger outside), `isovalue` (-1.4, where the surface is),
  `source` (`atoms`), `inputs`, `iterations`, `dims` and the function's `min`, `max`, `offset`,
  `band` and `time` (`dim`, the grid's size, and `iterations`, `weight`;
  [PORT_PARAMETERS.md](PORT_PARAMETERS.md)). `(hls.surface in [params])` takes a molecule the same
  way, or a geometry (only its points are read: VolumeRover2's HLS Surface, Xu and Li's method;
  `edge_length`, `max_dim`, and the `multi_domain` scheme's `box` and `dims`), whose `isovalue`
  each run finds in [0, 1].

The `molecule` golden draws 1GRL's cartoon in the main view and its ball-and-stick in a viewport,
from one copy of the molecule.

**`type: volume_render`** ([`volume_render_nodes.h`](../inc/cvc/gl/ariadne/volume_render_nodes.h),
[`VolumeRenderNode.h`](../inc/cvc/gl/VolumeRenderNode.h)) is one volume the app holds, drawn by the
renderer a key picks, switchable while the document runs:

```yaml
data:
  head: { generate: sdf, params: { mesh: stanford.bunny, dim: 64, fit: { height: 100 } } }
scene:
  nodes:
    - node: head
      type: volume_render
      source: { data: head }         # or { state: <key> }, or { node: <id>, key: <key> }
      renderer: volren               # vtk (the default), volren, volslice or none
      transfer_function: { preset: grayscale }
```

`vtk` is VTK's GPU mapper (the `volume` type's), `volren` libcvc's raycaster (shading,
isosurfaces, shadows) and `volslice` view-aligned texture slices; `none` draws nothing. Writing
`<node>.renderer` swaps the renderer on the next frame: each is a child named for its kind, so its
own settings stay under `<node>.children.<kind>` (where `volren_controls` and `volslice_controls`
bind) and a renderer switched back to finds them as it left them. `<node>.transfer_function` is
one model bound to whichever renderer draws (`tf_binding_options::model_key`), so an edit carries
over a switch; with `none` the model keeps its range and overlays. `transfer_function:` also
takes `fit_opacity: true` (the seed's opacity fitted to the volume's histogram until someone
edits it) and `follow: <id>` (draw the model of the node `<id>` beside it instead of one of its
own; a `volume_grid` takes it too, so a main view and a volume grid share one transfer function):
[TRANSFER_FUNCTIONS.md](TRANSFER_FUNCTIONS.md) §6. The node reads no file:
`source:` resolves into `<node>.source.volume` as `volren`'s does (node_data.h: `{ node: <id> }`
follows a `volume_grid` realized before it by its `grid.volume`, else that node's `volume`), the renderers draw
the volume as it is held (its voxels shared), and a new volume at the key is drawn by the renderer
drawing then. Keys: `renderer`, `status` (what draws, or what the node waits for),
`source.volume`, `source.status`; data channel `volume`. Test: `cvcgl_volume_render`. The built-in
`volume`, `volren` and `volslice` types each keep their one renderer.

#### Lines from data: `type: ribbon` and `type: draped_link`

Two custom types draw lines whose points come from data
([`ribbon_nodes.h`](../inc/cvc/gl/ariadne/ribbon_nodes.h)): a vehicle's track that grows every
tick, a planned route replaced on each re-plan, a link between two moving things coloured by how
well it carries. Both are streaming nodes (`cvc::gl::RibbonNode`, `cvc::gl::DrapedLinkNode`), so a
change uploads only what changed and the node is never rebuilt. Each is a node of its own, updated
only when its data changes; `visible:`, `tags:` (and so views, §5.18), `transform:` and
`casts_shadow:` apply as to any node.

```yaml
scene:
  nodes:
    - node: ground
      source: { terrain: { size: 1200 } }
    - node: track_a
      type: ribbon
      source: { state: tracks.a }      # a list of numbers, three a point
      width: 3
      color: c1
      ground: ground                   # each point's z from the ground, plus lift:
      lift: 0.4
      window: { tail: 300, units: m }  # only its last 300 m
    - node: route_a
      type: ribbon
      source: { state: routes.a }
      color: [0.2, 0.9, 0.3]
      window: { from: routes.a_done, units: m }   # the driven front hidden as the car advances
    - node: link_ab
      type: draped_link
      ground: ground
      between: [car_a, car_b]
      value: links.ab.quality
      ramp: quality
```

**A ribbon's points** come from `source:`:

- `{ state: <key> }`: the key's `data()` when it holds floats
  (`std::shared_ptr<const std::vector<float>>`, which is read without a copy of the key's value, or
  `std::vector<float>`, `std::vector<double>`, float32 bytes, a mesh's points), else its value as
  text: numbers separated by commas, spaces, semicolons or brackets. The key is read again only
  when it was written.
- `{ data: <name>, item: <output> }`: an output of a dataset of the document's `data:` block
  (§5.17), read like a state key; a lazy dataset loads when the ribbon asks for it.
- `{ stream: <token>, replace: false, depth: 4 }`: a stream of float32 frames, by its token or its
  id (opened by the document, or at the root). Each frame's points are appended; with
  `replace: true` each frame is the whole line. A stream opened after the scene is realized is
  picked up when it opens.
- `points: [[x, y, z], ...]` instead of `source:`: a fixed line written in the document.

`fields:` says what each point's numbers are, in order: `x` and `y`, and any of `z`, `w` (that
point's full width) and `v` (its value). The default is `xyz`; `xy` puts the points at z = 0, or on
the ground.

What is drawn follows the data, and only what changed is written:

- A list that grew appends its new points: each uploads its own two vertices and re-mitres the one
  before (48 bytes a point).
- A list whose tail changed (a last point that is the live position) is written from the first
  point that differs.
- Anything else is written again whole, as one sub-range upload.
- A key that was not written since the last frame is not read.
- Past the ribbon's `capacity:` (256 points by default) it grows to twice that, one full upload.

**Width, colour and style.**

- `width:` is the ribbon's full width in metres (2 by default); a `w` field overrides it per point,
  and a segment tapers between its points' widths.
- `color:` is `[r, g, b]` (0 to 1), `"#rrggbb"`, or a style slot `c0` to `c7` (the chart's
  categorical colours: blue, orange, aqua, yellow, magenta, green, violet, red). The ribbon is drawn
  flat, unlit, in that colour; a `material:` block draws it lit instead.
- With a `v` field, `ramp:` colours each point by its value, blended along each segment: `quality`
  (red to yellow to green over 0 to 1), `heat` (blue to yellow to red), or up to eight
  `[value, colour]` stops. A named ramp runs over `range: [lo, hi]` when given. The values sit in a
  float texture beside the points, and a point written uploads its own texel.
- `opacity:` and `depth_offset:` (polygon offset toward the camera, for a line laid on a surface)
  are per node.

**On the ground.** `ground: <node>` names a heightfield or terrain node (or a `generated_world`)
declared before this one. Each point then sits on it: its z is the ground's height there (the
triangle under the point, clamped onto the grid) plus `lift:`. Without a ground, `lift:` is added to
the points' own z. The ground is sampled in its own coordinates: put the ribbon under the ground
node, or give it the same transform. When the ground is made again (a regenerated world), the ribbon
is draped on the new one.

**`window:`** draws part of the line, with no upload: a draw range and a cut at a fraction of a
segment.

- `{ from: <a>, to: <b> }` draws from `a` to `b`. Each is a number or a state key read each frame;
  `to: end` (or no `to:`) runs to the last point.
- `{ tail: <n> }` draws the last `n`.
- `units: point` (the default) counts points, fractionally; `units: m` counts metres along the line.

**A draped link** is a strip between two ground points that follows the terrain, placed in the
vertex shader over the ground's heights (a float texture shared by every link on that ground).
Moving, widening or recolouring it changes uniforms and uploads nothing.

- Its ends:
  - `between: [<node>, <node>]` follows two nodes each frame: their origins, anywhere in the scene.
    A world entity's node is `vehicle_<id>`; it is found again when the world draws it anew;
  - `from: [x, y]` and `to: [x, y]`, each a literal or a state key holding `x, y`;
  - or `source:` (as for a ribbon) holding `x0, y0, x1, y1`.
- `ground:` as for a ribbon. Without one the link lies on a flat ground at z = 0 under the scene.
- `width:` (2), `lift:` (0.5 m above the ground) and `stations:` (24 points along it).
- `color:` as for a ribbon, or `value:` (a number or a state key) through `ramp:` (`range:` too):
  the link's colour by a quality read each frame.
- `opacity:`, a number or a state key.

Coordinates are the node's own: give it the ground's transform, or nest it under the ground.

[`cvcgl_ariadne_ribbons`](../src/cvcGL/test/cvcgl_ariadne_ribbons.cpp) covers these from a document,
drawn for real. It counts the uploads of each append, both in the node and at the driver: one quad,
nothing made, never the whole node. It moves a window and a link and checks that nothing is
uploaded, and it checks the pixels, the value colours on both VTK mapper families, the streams and
a regenerated ground.

### 5.5 Commands as a request key

A component cannot call a C++ object, but it can write a key the object reads. A
long-running command is therefore a **request key** the node owns: the button's `on:`
program writes the operation's name, and the node's tick consumes it (writes `""` back),
runs it, and publishes `busy` and `status`:

```yaml
- button: Smooth
  on: (state-set "graphics.root.children.mesh.mesh_ops.request" "smooth")
  disabled_when: (= (state-get "graphics.root.children.mesh.mesh_ops.busy") "1")
```

A request written while a job runs waits in the key until the job finishes (the latest
write wins), so a click is never lost and two jobs never overlap. Parameters stay
ordinary live keys the job copies when it starts. The FTXUI backend draws such a panel
read-only: its buttons do not fire yet
([`ftxui_backend.cpp`](../src/cvc/ariadne/ftxui_backend.cpp)), and it has no scene.

### 5.6 `args:` and `argv` — the document's command line

A runtime takes only its own general flags, before the document path. Everything after the
path belongs to the document, as with `python script.py args`:

```
ari run --fps 30 conf.ari --room standup --camera
```

The runtime publishes it under the document root before `init:` runs
([`doc_args.h`](../inc/cvc/ariadne/doc_args.h)). All of it is read-only:

- **`argv`**: the strings as given. Its data is a DSL list, `(state-data-get "argv")`; its
  value is the same strings joined by spaces, for display.
- **`args.<name>`**: one per argument declared in an `args:` block that was given or has a
  default. Its value is the canonical text, `(state-get "args.room")`; its data is the typed
  value (string, bool, int or float).
- **`args`**: the whole set as one DSL dict of name → typed value.

```yaml
args:
  room:   {type: string, default: lobby, help: Room to join}
  camera: {type: bool, help: Use the real camera}
  peers:  {type: int, default: 8}
  file:   {type: string, positional: true}
  verbose: bool                  # shorthand: just the type
init: |
  (state-set "status" (str-concat "joining " (state-get "args.room")))
```

**Parsing rules:**
- `--name value` and `--name=value` both work.
- A bool is `--flag` or `--no-flag` (`--flag=false` works too); a bare flag never consumes
  the next argument.
- Declared positionals are taken in order, and `--` ends the options.
- If an option is repeated, the last one wins.
- A negative number is a value, not an option.

The load fails on any of:
- an unknown option;
- a malformed value;
- a missing `required:` argument;
- an extra positional.

The runtime then prints the generated usage and exits 2. `--help` or `-h` prints that
usage and exits 0. A malformed `args:` block (an unknown type, a default that is not of
its type, a bool positional, a required positional after an optional one) fails the load
too, since nobody could pass arguments to it. Without an `args:` block nothing is checked,
`--help` included: the document gets `argv` and makes of it what it wants. `ari check`
validates the block but not the arguments, and declared arguments take their defaults.

**Who can see them.** The command line is the outermost document's. Programs are chrooted to
their own subtree (§7), so a mounted module sees neither the document's `argv` nor its `args`
unless its parent grants a read-only hole (§7.4). A hole grants a node and everything under it:
- `link: {args: {to: args, mode: ro}}` hands the module the dict,
  `(get-attr (state-data-get "args") "room")`;
- `link: {room: {to: args.room, mode: ro}}` hands it one argument, `(state-get "room")`.

**A mounted document's own command line.** A module that declares an `args:` block of its own
gets a command line of its own, which the document that loads it passes: a `load:`'s
`argv: [...]` (§6.3), a `mounts:` entry's `argv` (§6.8). Its `args:` is parsed against it as a
top-level document's is, and `argv`, `args.<name>` and `args` are published under the mount's
sub-prefix before its `init:` runs. With no `argv` passed, its arguments take their defaults. A
parse error, a missing `required:` argument or `--help` refuses the mount, with its usage: a
`mounts:` entry's refusal and usage go to the feed, a `load:`'s to the load's warnings (it is left
out of the document). A module with a command line of its own gets no `link:` hole named `args`
or `argv`, where its own are published. Its `data:` entries whose `uri:` is `{ arg: <name> }` take
its own arguments (§5.17). The design is ARIADNE_SHELL.md 4.6. The command line needs no grant:
the parent chooses what to pass.

---

### 5.7 `requires:` and `has?` — what a document needs from its host

The same document can run under `arigl` (a GL window), `arigl --terminal`, `ari` (a terminal
with no GL at all), a browser page or a custom host. What each provides differs: `ari` has
no scene renderer and none of cvcGL's verbs, and only a kitty or Sixel terminal shows real
pixels. A document says what it needs in a top-level `requires:` list (roadmap §7.6, §16.3;
[`requires.h`](../inc/cvc/ariadne/requires.h)):

```yaml
requires:
  - gl.scene                              # fail the load unless a scene renderer is here
  - room-join                             # ... or unless programs can call (room-join ...)
  - {name: term.kitty, optional: true}    # only warn if this is missing
```

`AppRuntime::load` checks every entry before `init:` runs. If any required entry is
missing, the load fails with one error that names them all. A missing `optional: true`
entry warns (`optional requirement NAME is not available on this host`), which `ari test`
reports as a note and does not fail a document on (§13). A `scene:` on a host with no scene
adapter warns that the scene is ignored, unless `requires:` lists `gl.scene` as optional: that
entry's warning already says so. An entry is one of:

- a **capability token**, answered by the backend's `Capabilities` and the host:

  | token | holds when |
  |---|---|
  | `gl.scene` | a scene adapter realizes `scene:` (arigl in a window or `--terminal`, the cvcGL hosts) |
  | `gl.scene.shaders` | the scene runs the document's GLSL (a node's `shader:` block); arigl in a window or `--terminal` |
  | `scene.physics` | a scene's `physics:` and its nodes' `body:`s run, drawn or not: every host, headless ones too, in a build with Jolt. A document that needs the world but no picture lists this, not `gl.scene` |
  | `gl.ui.shaders` | the UI draws GLSL itself (`shader_canvas`): a GL window, never a terminal |
  | `gl.shaders` | both `gl.scene.shaders` and `gl.ui.shaders` |
  | `gl.view` | a live render view can sit in a widget |
  | `ui.windows`, `ui.menubar`, `ui.color` | movable windows; a menu bar; coloured styling |
  | `ui.fullscreen` | `(fullscreen ON)` makes the window cover the screen: a GL window, or the canvas in a browser; never a terminal (§10.7) |
  | `ui.maximize` | a window's title bar has a maximize button that fills it to the screen under the menu bar, and back (`tree.<id>.maximized`, §5.9); ImGui and FTXUI |
  | `button.icon` | `button:` takes `icon:`, a picture drawn in place of its label (§5.27); ImGui |
  | `menu.icon` | a `menu_item:` takes `icon:`, a picture or an application's icon at several sizes, drawn before its label at the size that fits the line (§6.8, *Icons*); ImGui. Elsewhere the label alone |
  | `button.selected` | `button:` takes `selected:`, the chosen button of a row drawn pressed in (§5.27); ImGui, FTXUI and tvision |
  | `button.default` | `button:` takes `default: true`: Enter in a one-line text field of its form presses it (§5.10); every backend |
  | `input.mouse`, `input.keyboard` | pointer input; key and text input |
  | `ui.group_click` | a group with `on_click:` is one item over its whole area, and `hover: highlight` lights it (§5.19); ImGui, FTXUI and tvision |
  | `ui.context_menu` | `context_menu:` on a window, a group, a viewport or the document opens a menu: a right-click or a long press in a window, the Menu key or Shift+F10 in a terminal (§5.30); ImGui, FTXUI and tvision |
  | `raster.bitmap` | images show in real pixels (a GL window, or a kitty or Sixel terminal) |
  | `input.on_change` | `message_input:` takes `live: true` and `on_change:` (the draft as it is typed), and a draft the document writes while it is edited (§5.15) |
  | `term`, `term.kitty`, `term.sixel` | a text terminal; one that speaks kitty graphics; one that draws Sixel |
  | `relay` | the document is a relay's server document, run by `arisrv --doc` (§9.7) |
  | `saved.mounted` | a mounted application's own `saved:` keys are kept across runs, in its record in the saved settings of the document that mounts it (§5.31): `ari run`, `arigl` and a browser page, while the outermost document has a `saved:` block. Not under `--no-saved-settings`, `snapshot`, `check` or `test`. An application asks it to tell its user whether what it keeps will last |
  | `audio.out` | sound plays here: the host installed an audio output, so a call's voices and its ring (`audio-tone`) reach a speaker. arigl's window and a browser; not `ari`, and not `arigl --terminal` (ARIADNE_CALLS.md §5) |
  | `image.fullscreen` | `fullscreen: true` on `image:` and `video:` shows the picture alone, filling the window or the terminal (§5.13) |
  | `image.badge` | `badge:` on `image:` and `video:` shows a label over the picture, dimmed under it, or on the line under it in a terminal (§5.11) |
  | `text.runs` | `text:` takes `runs:`: bold, italic and code runs and links, wrapped to its width; a terminal's Tab reaches each link and Enter activates it (§5.20); ImGui, FTXUI and tvision |

  GLSL runs in two places, and they are separate facts. The scene's shaders run in the
  scene adapter's renderer (`SceneAdapter::runs_shaders`), the UI's in the backend
  (`Capabilities::glsl`). `arigl --terminal` has the first without the second: it renders
  the scene offscreen through GL and draws the UI as text cells. So a document whose only
  GLSL is in `shader:` blocks requires `gl.scene.shaders` and runs there. One with a
  `shader_canvas` requires `gl.ui.shaders`, or lists it as optional and checks
  `(has? "gl.ui.shaders")`. `gl.shaders` asks for both, so it fails on `--terminal`.
- a **function** a program can call: a builtin, a stdlib function, a state intrinsic or a
  host verb (`Runtime::has_function`);
- a **widget type**, built in (`slider_int`, `button`, …) or registered
  (`register_widget_type`, a backend-native widget such as `stream_view`);
- a **grant token**, what a mounted document asks of the document that loads it rather than of
  the host ([`grants.h`](../inc/cvc/ariadne/grants.h); the design is ARIADNE_SHELL.md 4.5):

  | token | granted, the mounted document |
  |---|---|
  | `delegate.keys` | has its `on_key:` and `keys:` run for the keys it has the focus for (§6.8) |
  | `delegate.pointer` | has its `on_pointer:` run for the pointer over its own windows |
  | `delegate.signals` | has its `on_signal:` run for the signals passed on to it: an interrupt while it has the focus, a request to end always; `{delegate.signals: [SIGTERM]}` in `grants:` limits which |
  | `extend.menubar`, `extend.context_menu` | adds its `contributes:` items to the parent's menus and right-click menus (§6.3) |
  | `extend.settings` | adds its Settings page to the parent's Settings window (ARIADNE_SHELL.md SH18) |
  | `extend.tray` | has its tray icons join the parent's tray |
  | `access.settings`, `access.settings.read` | reads and writes, or reads, the settings the parent's `shares:` names, at `host.settings.<name>` (§6.3); `{access.settings: [theme]}` in `grants:` limits which |
  | `request.main_view`, `request.open` | may ask for the main view (SH6), or ask its shell to open a document (SH14) |
  | `request.main_window` | may ask the user to change the main window's look: a picture, a video, a colour, a gradient, or back to the scene (§5.31; ARIADNE_SHELL_SH18b.md) |
  | `net.origin` | reaches the origins it names, `{name: net.origin, origins: [https://api.example.org]}`, beyond its own (SH11); each written as a network policy writes one, `scheme://host[:port]`, and one with a path is refused |

  A token holds when the document asked for it and the loading document granted it (`grants:`
  on its `load:` or `mounts:` slot, §6.3, §6.8); `(has? NAME)` answers per mount, in programs, in
  `init:` and in reactive expressions. A required token not granted fails the load, or refuses a
  `mounts:` entry, naming it ("it requires what it is not granted: delegate.keys"); an optional
  one leaves `(has? ...)` false, without a warning. A token the document did not ask for is not
  given, except the two every mount has had, `extend.tray` and `extend.settings`, granted by
  default. Alone, the outermost document holds every `delegate.*` and `extend.*` token and
  `net.origin` (the launcher's allowlist decides), and no `access.*` or `request.*` token. It
  still grants those to its own mounts: it is the document that answers them (its main view, what
  it opens, the settings it shares). Below it, a mount grants only what it holds.

Whether or not `requires:` is there, the load also reads every program (`init:`, the
`on_*:` handlers and each widget's `on:` / `on_click:` / … programs). Any function a
program calls that the host does not provide gets a warning at load. Before, the program
stopped with "undefined symbol" the first time it ran. The scan skips special forms,
quoted data and names the program binds itself. It cannot see a name built at run time or
handed to `apply`, so it only warns; `requires:` is the authoritative list, and a name
listed there is not warned about again. `ari check doc.ari` shows both.

A `shader:` block is an implicit `gl.scene.shaders` the same way. When the host has a scene
but its renderer does not run the document's GLSL, the load warns once, naming the shaded
nodes; they draw unshaded. Listing `gl.scene.shaders` makes that an error, or (optional)
one "optional requirement" warning instead. A host with no scene at all already warns that
the scene is ignored, so it adds nothing. (`shader_canvas` would be an implicit
`gl.ui.shaders`, once that widget exists.)

Every document under `examples/ariadne/` declares a `requires:` block, and
`AriadneComponents.ShippedExamplesDeclareWhatTheyNeed` keeps it so. A document with a
`scene:` lists `gl.scene`, so `ari` refuses it with one error where it used to drop the scene
with a warning. One with a `shader:` block also lists `gl.scene.shaders` (`lsystem_forest.ari`,
as optional: its bump and bark presets are detail). Write `requires:` the same way in a new example: list what the document cannot
work without, and mark the rest `optional: true` (as `terminal_images.ari` does for
`raster.bitmap`, since half-block cells still show the picture).

A document that can run without something asks for it at run time with `(has? "name")`,
which answers the same question for a token, a function or a widget type. It works in
programs and in reactive expressions, a `load:`ed module's included (its `init:` too: a module's
host is the document's host). The load-time scan does not follow the guard: a call behind
`(has? "name")` still warns, until `requires:` lists the name as `optional: true`. So the two go
together: the entry says the document can do without it, and the guard is how it does.

```yaml
windows:
  - window: Scene
    visible_when: (has? "gl.scene")   # hidden in a plain terminal
    children:
      - button: Join call
        enabled_when: (has? "room-join")
        on: (room-join "" "lobby")        # endpoint, room
```

A host can ask the same thing in C++: `Runtime::has`, `has_function`, `program_names` and
`host_facts`.

A `load:`ed module (§6.3) may have its own `requires:`, kept on its mount wrapper
(`Widget::requirements`), and `AppRuntime::load` checks it with the document's:

- A required entry the host lacks fails the whole load. The error names the module:
  `... requires: room-join (module 'includes.call')`.
- A missing optional entry warns, also naming the module.
- An entry covers the calls of the programs in that module and the modules it mounts. The
  document's own entries cover every program, its modules' included. A module's entries never
  cover its parent's calls: what a module needs is its own business, and a parent that calls the
  same verb lists it too.

### 5.8 Window size, placement and scrolling

A window needs neither `pos:` nor `size:`. Its size:

- A window with a `size:` (px or `"%"` of the view, per axis; `min:`/`max:` bound it) opens at
  that size, or at its persisted `tree.<id>.geometry` (§11.4) once it has one. The user may
  resize it, unless it is `resizable: false` (§5.9), and that size is the one persisted.
- A window with no `size:` fits its content every frame, so it grows and shrinks with what it
  shows. It stops at the edge of the view, measured from where it stands, and never goes below an
  authored `min:` or past a `max:`. Its persisted geometry places it but does not size it. The
  user may still resize it, by an edge or a corner, unless it is `resizable: false` (§5.9): from
  then on it keeps the size they gave it, and content that wants more room (a table that fills
  its window, `fill:` in §5.3's *Tables*) has it.
- A window that closes and opens again in the same run (§5.9, or its `visible_when` turning true
  again) is sized as on its first opening: by its `size:`, else by what it shows now, rows it
  gained while closed included. Only a size the user gave it holds.

Content that does not fit the window, whatever set its size, scrolls. A window gets a scroll bar
on each axis where it needs one, and never clips its content or shrinks to a stub.

Where it opens: at its persisted position, else its `pos:`, measured from the work area below a
main menu bar. A window with neither is placed in a column down the left edge of the view when it
first opens, in document order, below the window before it and below any window already standing
there. When the next one would not fit below, it starts a new column to the right; a column never
starts past the right edge, so on a crowded view the last one overlaps instead. It is placed
once: from then on it stays where it is, as any other window does. A window dragged, grown or
opened over it covers it, and it does not move out of the way; a window that leaves the column
leaves its room empty; a window closed and reopened (§5.9) opens where it was. A window that opens
for the first time later goes where no window stands. A new document (`Runtime::forget_layout`)
lays every window out afresh.

How each backend does it:

- **ImGui** measures in logical pixels at the UI size (§5.14): a document's `px` (a window's
  `pos:` and `size:`, a column's width, a picture's or a plot's size, the area a group's
  `background:` takes) is multiplied by the UI size
  and the display's pixel ratio, as the UI's text and widgets are, and the geometry it persists
  is divided back, so a layout looks the same at any UI size and on a phone's dense screen. A
  window opens inside the view: no larger than the work area, and moved in from its `pos:` (or
  its persisted place) until all of it shows, so a layout made for a laptop opens on a phone in
  reach. In a browser the view is the canvas from the first frame, as the page has laid it out.
  When the view gets smaller later (a browser window made smaller, a phone turned on its side,
  fullscreen left), a window that showed in full moves back in the same way, no larger than the
  work area. A window moved in, where it opened or since, goes back toward its place and size as
  the view grows again, as far as the view allows, until it is there (not one that opened in a
  phone's list of titles, §5.14: its place is the list's). One the user moves or resizes
  meanwhile stays where they put it, and so does one the user left partly outside the view.
  ImGui gives a window with no size ImGui's always-auto-resize: it measures the window's widgets
  each frame, its labeled widgets at the width ImGui gives an auto-resizing window's items (16
  font sizes), and a row-split pane as wide as its own widgets. A window with a size gets a
  horizontal scroll bar as well as ImGui's vertical one, and a long label shrinks its slider,
  input, combo or colour widget rather than run past the window's edge. A
  `layout: {kind: horizontal}` row with no `col_widths` puts its cells side by side, each at its
  natural width, as the terminal backends do; a cell that would run past the line's room goes to
  the next line, as a word in a paragraph does (from the width the cell had the frame before, so
  a row settles in a frame). A cell whose widgets stretch to the line's end (a side panel's
  progress bar) stays on its line and takes what is left. One with `col_widths` is an ImGui table with a column per entry.
  `borders` and `resizable` need that table, so a row using them needs `col_widths` as well;
  without it the table has one column.
- **Nothing runs past a narrow window (ImGui).** The line's room is the window's (a table cell's),
  or, in a window whose width fits its content, the widest that window can be: the view's width,
  wherever it opened (one opened near the right edge is moved in, not wrapped there). A plain
  `text:` of several words wider than it wraps at a word there; one that fits, or a single word,
  draws as always. A picture with a fixed `size:` (an `image:`, a video's box) wider than it is drawn
  smaller, its shape kept. A `tabs` bar fits the line's room, left of a vertical scroll bar: tabs
  that cannot shrink into it scroll there behind arrows, and the ones scrolled out are not the
  line's width, so a side panel with many tabs stays beside its views. So a phone's window, a
  little over 400 px wide, has no horizontal scroll bar for a document laid out for 600.
- **A column at most so wide (`max_width:`, ImGui).** A group's `max_width: N` (px, the document's)
  makes its children's line at most N wide, centred where the group has more room: text wraps
  there, and a picture or a player that fills the width (`size: "N%"`), a card's frame and a grid
  stop at the column's edge. In a narrower room the line is the room, as without it. A feed's
  cards stay a readable width in a maximized window instead of stretching its pictures across
  the screen:

  ```yaml
  - type: group
    max_width: 680
    children:
      - include: card_list
  ```

  The terminal backends lay a window out after its widgets are drawn, so the line is the
  window's there. The capability token `group.max_width` (§5.7) says a host understands the key;
  an older host warns that it is unknown and draws the group at the room it has.
- **A column that scrolls on its own (`scroll: true`, ImGui).** A group's `scroll: true` draws its
  children in a region as wide as the line and as tall as the room left below it in its window,
  which scrolls them by itself: a column of tools taller than the window scrolls beside the views
  in the grid's other column, which stay where they are, and the window has no scroll bar. In a
  grid's cell the room is still the window's, less the cell's padding, as for a view's `fill:`
  (§5.18). In a window that fits its content (no `size:`) the children are drawn inline, as the
  window fits them; from the user's first resize the region follows the window. The volume grid's
  tools are one:

  ```yaml
  - type: group
    layout: { kind: grid, col_widths: ["100%", 380] }
    children:
      - include: views
      - type: group
        scroll: true
        children:
          - include: tools
  ```

  The terminal backends draw the children inline, in the window's own scrolling. The capability
  token `group.scroll` (§5.7) says a host understands the key; an older host warns that it is
  unknown and draws the group inline.
- **The terminal backends** lay a window with no size out at its content's size every frame,
  and cascade new windows instead of flowing them. That size is the content's natural one: content
  that stretches to the line's end (a clickable group's card, a message field) takes the window's
  width but doesn't widen it to the screen's edge, as under ImGui (FTXUI: libcvc 4.0.10; before
  it, such content widened the window to the edge). A window that would run off the screen stops at
  the screen's edge, and a window whose content is larger than it is (or than its `size:`) gets a
  scroll bar. Its body scrolls to keep the focused widget in view. The mouse wheel over it scrolls
  it too, 3 rows a notch, from where it shows, and stops with its last row at the bottom (a feed in
  `ari`). A `text_view` under the pointer takes the wheel first. After a turn of the wheel the
  window stays where the wheel left it: a click there focuses a widget without jumping to it.
  Tab and the arrows move the focus and the window follows it again. The wheel over a window
  that fits, or over the background, is left to the host and the document (`on_pointer:`), as
  before. On the tvision desktop the wheel over a window scrolls it the same way, whether or
  not it is the window in front (libcvc 4.0.11; before it, the window in front took the wheel
  wherever the pointer was). There the scroll bars are tvision's own, on the window's frame: a
  vertical one in its right edge when the body is taller than the window, a horizontal one in
  its bottom edge when it is wider, each with its arrows, its track and a thumb to drag. A
  window narrower than its body scrolls sideways under that bar instead of cutting the body off,
  and a sideways turn of the wheel moves it. After a bar or the wheel moves the body it stays
  there until Tab or an arrow key moves the focus.
  `ariadne_ftxui_test`'s `TheWheelScrolls*` and `AHostScrollBar*` tests turn it, and
  `ari_run_wheel_scroll_*` on a real terminal.
  On the tvision desktop, tvision's frame holds the window, and the host sizes that frame on every
  walk, in each axis: the document's size where it gave one, else the content's. That stops when
  the user resizes the window (the frame's corner, Ctrl-F5 then Shift and the arrows, or the zoom
  box): from then on it keeps the user's size, through a close and a reopen too. A
  `resizable: false` window has no corner and Ctrl-F5 only moves it, so only the zoom box changes
  its size. Nothing else
  counts as the user's: not a size the host gave the window to fit it, nor tvision scaling the
  windows when the terminal is resized, nor a move. Only the user's size is reported back to
  `tree.<id>.geometry`; for any other window the host reports its place alone.
  `ari_run_reopen_refit_ftxui` and `_tvision` check this in a tmux pane (Linux):
  [`src/ari/tests/reopen_refit.ari`](../src/ari/tests/reopen_refit.ari)'s windows gain rows while
  closed and must show them when they open again, and on tvision a window resized with Ctrl-F5
  must come back at that size.

### 5.9 Window chrome: closing, maximizing, resizing, and the Windows menu

A window's open state is `tree.<id>.open` (default open; `<id>` is its `id:`, else its title). A
window whose state is `0` is not drawn. A window's title bar has a close button (X) that sets it to
`0`. One that opens again is sized as §5.8 says: by its `size:` or its content, unless the user
resized it.

**What the user may do to a window.** As in a desktop's window manager, a window's title bar ends
with a maximize button and then the close X, on the right, and the user resizes the window by an
edge or a corner. Each is allowed unless the document turns it off on that window:

```yaml
windows:
  - window: Status
    closable: false     # no close button: the user can't close it
    maximizable: false  # no maximize button
    resizable: false    # no resizing by an edge or a corner
```

All three default to `true`. They are the window's own keys: a `resizable:` inside its `layout:`
is the layout's (a split's panes, a table's columns, §5.8). An `include:` may set any of them for
that use of the unit. `modal: true` (default `false`) makes the window a dialog: while it is
open, the other windows and the menu bar take no input (§5.32).

**Moving** (libcvc 4.0.13). The user moves a window by dragging its title bar, in every host, with
a mouse, a pen or a finger. A drag over the window's body belongs to what is under it: over a text
it selects (§5.28), over a slider it slides, and over nothing it does nothing.
- `drag_anywhere: true` (default `false`) lets a window that wants it move from anywhere in it,
  as a small floating badge or palette might. A drag over its texts then moves it too, so they
  can't be selected by a drag; their context menu (Copy, Select text...) still works. An
  `include:` may set it for that use of the unit.

  ```yaml
  windows:
    - window: Clock
      drag_anywhere: true # dragged from anywhere in it, not only its title bar
      children: [ { text: "12:00" } ]
  ```
- ImGui (`arigl`, the arigl-web page, a phone, cvcGL apps): title bar only, as ImGui's
  `io.ConfigWindowsMoveFromTitleBarOnly`, which `ImGuiOverlay` sets. Before 4.0.13 a desktop's
  windows moved from anywhere and only touch mode kept them to the title bar. A cvcGL app's own
  ImGui window opts in with `cvc::gl::ui::DragWindowAnywhere()` right after `Begin` (pycvc:
  `imgui_drag_window_anywhere()`). A window with no title bar, which only an app's own can be,
  still moves from anywhere, as ImGui has it.
- FTXUI: its title bar row; tvision: its frame. Neither has `drag_anywhere:`, which they ignore.
- `cvcgl_imgui_text_select` drags each, in the overlay and through the ImGui backend.

**Resizing.**
- A window with a `size:` resizes by its edges and corners, and the size the user leaves it at is
  the one persisted (§11.4). `resizable: false` keeps it at its `size:` (or a persisted size):
  - ImGui: no edge or corner drags it; a drag there does nothing (moves the window, in a
    `drag_anywhere:` window).
  - tvision: its frame has no resize corner, and Ctrl-F5 only moves it.
  - FTXUI (libcvc 4.0.10): a press on a window's left, right or bottom edge, or a bottom corner,
    and a drag resize it; the title bar moves it. The other edges stay put, and the window keeps
    to its `min:` and `max:` and to the screen. A press there without a drag changes nothing.
    `resizable: false`: a drag on its edge does nothing. FTXUI draws no handle: the frame is it.
    `ariadne_ftxui_test`'s `AWindowResizesByAnEdgeOrACorner` drags each.
- A window with no `size:` fits its content (§5.8), and the user may resize it as well, in every
  backend: from then on it keeps that size; `resizable: false` stops that as well. ImGui, which
  gives a window that fits its content no edges or corner of its own to drag, has the backend's:
  its right edge, its bottom edge and its bottom-right corner (drawn while the pointer is on it).
  There a double click on the corner fits the window to its content again, as ImGui's own corner
  does for a window with a size. A new document (`reset_layout`) fits it again too.
- A maximize still fills a window that isn't resizable, and a restore puts it back at its size.

**Maximizing.**
- **The button:** pressed, it makes the window fill the screen under the main menu bar, and turns
  into a restore button. Pressed again, the window goes back to the place and size it had.
- **The title bar:** a double click on it maximizes the window, or puts it back, where the backend
  sees double clicks (ImGui: in place of its collapse on a double click, for a window that has the
  button).
- **Moving or resizing it by hand** ends the maximize, and the button is the plain maximize button
  again:
  - Dragged by its title bar (or, in a `drag_anywhere:` window, by its body), the window comes
    back to the size it had, under the pointer, held where along the title bar it was grabbed.
  - Resized by an edge or a corner (ImGui, FTXUI), it keeps the size it was given, where it was
    drawn. That size is now the window's own, so a later maximize goes back to it.
- **The state** is `tree.<id>.maximized`, `1` or `0`. A document may write it to maximize a window
  or put it back.
- **How it starts:** a window's `maximized:` is the maximize it has while that key holds nothing:
  `true` (maximized everywhere), `phone` (maximized where the view is a phone's, under 500 CSS
  pixels on its short side, §5.14), or `false` (the default). The user's restore, or the
  document's write, sets the key, and from then on the key decides, across a restart too.

  ```yaml
  windows:
    - window: Feed
      id: main
      maximized: phone   # fills a phone's screen under the menu bar; a desktop's opens as laid out
  ```
- **In front:** a window that becomes maximized, by any of these, comes to the front of the
  others (see *Bringing a window to the front* below).
- **Geometry:** while a window is maximized its `tree.<id>.geometry` isn't written, so it keeps
  where the window goes back to, across a restart too.
- **By backend:**
  - ImGui: a square, and two squares one behind the other while maximized, the size of ImGui's
    close button, lit when the pointer is over it. Resting the pointer on a button names it
    (Maximize, Restore, Close).
  - FTXUI: `[↑]` beside the `[x]`, `[↕]` to go back (`[^]` / `[=]` without those glyphs). The
    window is drawn from the top-left as big as the terminal.
  - The tvision desktop has its own zoom box (and Ctrl-F5) instead, which this key doesn't follow.
- **The token** `ui.maximize` (§5.7) says the backend has the button.

**Bringing a window to the front.** A window comes to the front of the others when:
- the user clicks it (in a terminal, Tab moving the focus into it does too);
- the user picks it in the Windows menu (below), whether it was open or closed;
- it becomes maximized;
- the document writes `1` to `tree.<id>.raise`, once: the core clears it as the window is drawn.
  A handler that opens a closed window and wants it in front sets `tree.<id>.open` and this
  together.

ImGui and FTXUI do all of these. The tvision desktop does all but the maximize, which it has no
button for (its zoom box is its own). ImGui and tvision also give the window the keyboard.

Every document gets a **Windows** menu to show any of its windows again, closed or behind the
others, with no menu items to write:

- It holds an item per window, ticked while that window's `tree.<id>.open` is `1`. As in a
  desktop's window manager, picking a window shows it in front of the others: a closed one opens,
  and an open one stays open and comes to the front. The window's X closes it, so a
  `closable: false` window can't be closed from the menu.
- It lists only the windows no menu item of the document already toggles. A document with its own
  "Settings" or "View" menu bound to `tree.<id>.open` (`lsystem_forest.ari`,
  `conference_roster.ari`) keeps it, and the Windows menu lists only the windows that menu leaves
  out. When it leaves none out there is no Windows menu.
- A window made by `repeat:` is listed once per instance, under the title that instance shows
  (its `bind:`, else its label with `{i}` filled in), after the other windows. The list follows the
  repeat's count each frame. `conference_roster.ari` sets `windows_menu: View`, so its per-peer camera windows are listed by
  name at the end of its View menu.
- A host's menus (`AppRuntime::set_host_menus`) count as the document's: arigl's
  *Settings > Controls...* opens the Controls window, so arigl's Windows menu leaves it out. Under
  a host without one, the Windows menu is how the Controls window opens.
- It goes after the document's own menus (and a host's). When the menu bar already has a menu of
  the same title (`fem_gallery.ari`'s own Windows menu), the items go at the end of that menu,
  after a separator, instead of a second menu of that name. A document with no `menubar:` gets a
  menu bar holding just the Windows menu, but only when one of its windows has a close button;
  when every window is `closable: false`, nothing can be closed.

A document places or turns it off:

```yaml
windows_menu: false            # top level: no Windows menu (a string instead renames it)
menubar:
  - menu: View
    items:
      - windows_menu: Panels   # here, as a submenu titled Panels, instead of at the end
```

A bare `- windows_menu` entry places it under its default title. The menu is the core's (it calls
the backend's ordinary menu functions), so the ImGui menu bar, the FTXUI menu bar and the tvision
host's menu bar all show it, and its items write the same state the close buttons do. The open
state lives in the document's state tree like the geometry (§11.4): it holds for the run and
across a reload, but not across runs.

**Grouped per application** (SH19b, ARIADNE_SHELL.md 4.9): the document's own windows come first,
then each application's (§5.25) under its name, dimmed, a nested one's after its parent's and by
its path (`nicotina › tx.wtf`). A repeated mount's instance's windows go under the instance's name
(they were "tx.wtf: Sign in" before). *Applications* follows, the applications ticked while they
run, except when `app_menus:` hosts them in a menu (§5.25), which holds the same.

### 5.10 Forms: `autofocus:`, `password:` and the default button

```yaml
windows:
  - window: Sign in
    visible_when: (= (state-get "auth.state") "out")
    children:
      - { input_text: User, bind: auth.user, autofocus: true }
      - { input_text: Password, bind: auth.pass, password: true }
      - { button: Sign in, on: auth.submit, default: true }   # Enter in either field presses it
```

- **`autofocus: true`** on any widget gives keyboard focus to it, or to the first focusable
  widget inside it, when it appears: on the first frame it is drawn, and again each time it comes
  back after a frame without it (its window reopened, its `visible_when` true again, a `repeat:`
  instance added). It does not hold focus: the user tabs or clicks away as usual. With several in
  one frame, the last one drawn wins. The FTXUI and tvision backends move their focus to it; ImGui
  sets keyboard focus to the next widget (`SetKeyboardFocusHere`), so on an `input_text` it
  starts typing there. A field without it is focused only when the user moves to it.
- **`password: true`** on an `input_text` masks it on screen: ImGui draws its password field (a
  mask, and no copy or cut of the text), and the terminal backends show a `•` per character. It
  is masking only. The text is the bound state key's value like any field's, so it is as readable
  to scripts, `state://`, replication and the persisted tree as any other key; a document keeps a
  secret out of shared state by clearing the key once it has used it.
- **`default: true`** on a `button:` makes it its form's Enter key. Enter (or keypad Enter) in a
  one-line text field (`input_text:`, `input_int:`) presses it, exactly as a click would: its `on:`
  runs, in the button's scope. The field's text is committed first, and the field's own `on:`
  queued, so the button's program reads what was typed.
  - **Which button.** The field's form is the innermost group or window around it that holds a
    default button, at any depth (so the button may sit in a row of buttons under the fields).
    Two forms in one window are two groups, each with its default; a field in neither goes to the
    window's first default. A group without one passes the Enter out to the group around it.
  - **Where it stops.** A window, a loaded document (a `load:` or `mounts:` entry) and the
    document's root keep their Enter: a field never presses another window's or another
    document's button. Where no default is found, Enter only commits the field, as before.
  - A disabled default (`enabled_when:`, `disabled_when:`, a modal window over it) takes the Enter
    and does nothing, as it takes a click. A hidden one (`visible_when:`) is not there, and the
    Enter goes on out. The button may be drawn before or after the field.
  - **What keeps its Enter.** A `message_input:` sends on Enter and adds a line on Shift+Enter
    (§5.15), so it never presses the default. A combo, a checkbox or a focused button takes Enter
    for itself in a terminal, as before.
  - The backends: ImGui (`arigl`, and `arigl-web`, which draws with it) reads Enter and keypad
    Enter. FTXUI reads Return, and keypad Enter whether the terminal sends it as Return or in the
    keypad's application mode (`ESC O M`, and the kitty keyboard protocol's). tvision presses it
    on its own Enter key (`kbEnter`). The default button looks like any other button.
  - A message box's password field (§5.32) presses its first button on Enter too, as its plain
    field does.
  - The capability token `button.default` (§5.7) says a host understands the key.

### 5.11 Pictures by URL: `image:` with a URI

An `image:` whose `src` (or the value at its `bind:`) is a URI shows that picture. Design and
the work still to come: [ARIADNE_MEDIA.md](roadmap/ARIADNE_MEDIA.md).

```yaml
windows:
  - window: Profile
    children:
      - image: avatar                        # the label: the caption a failure shows
        src: https://media.example/u/42.webp
        auth: example                        # optional: the host sends credential `example`
        size: [48, 48]                       # a box in px; one number is a width
        fit: cover                           # contain (default) | cover | fill
        shape: circle                        # rect (default) | circle
        status: profile.avatar_status        # optional: loading | ready | failed
      - type: group
        repeat: (state-get "feed.items")
        children:
          - image: ""
            bind: feed.items.{i}.picture     # a key, or a computed expression, naming a URL
            size: [480, 270]
```

- **What counts as a URI.** A value that starts with `http://`, `https://`, `file://`, `cvc://` or
  `state://`. Anything else is the name of an image the host published (`set_image`,
  `--image NAME=FILE`), as before. `src:` may be a computed expression too.
- **http(s)** goes through the host's network (§10.3). The host must turn it on and allow the
  picture's origin (`ari --net-allow https://media.example`). `auth: NAME` sends credential
  `NAME` as `Authorization: Bearer`, on the same terms as `http-get`'s `auth`: only to an origin
  the credential is bound to, never following a redirect. The token never reaches state, an
  error, a tooltip or a published name. Without the network, an http(s) picture fails ("the host
  has the network off").
- **`file://`** paths resolve against the document's directory (`file://img/logo.png`), or are
  absolute (`file:///usr/share/...`). `cvc://` and `state://` resolve as `import:` does (§6.4).
- **Formats:** PNG, JPEG, GIF, BMP and, where libcvc has libwebp, WebP. Where it
  has ImageMagick, also TIFF, AVIF and HEIC. The format comes from the bytes, not the name or the
  Content-Type. A file over 64 MiB, or one wider or taller than 8192 px, is refused before it is
  decoded. A decoded picture is downscaled to 2048 px on its long side.
- **Off the frame.** The first frame that draws the widget starts the load, and the widget shows a
  neutral placeholder of the same box until the picture arrives, so nothing moves. The fetch, the
  decode and the fit run on the app's background pool. A failure shows a darker placeholder, says
  why in its tooltip, and is tried again after 30 s. Fitted pictures are kept in memory per
  runtime, up to 64 MiB, the least recently drawn dropped beyond it, but never one drawn in the
  last 2 s: what the screen shows stays, over the cap if it must. A picture is also dropped once
  5 minutes of drawing have passed without a frame that drew it, so a view another covers for a
  while (a feed under the picture viewer) has its pictures back at once. That is drawing time,
  not the wall's: a page that draws nothing for a while (a hidden browser tab, a phone put away)
  ages nothing, so its pictures are all still there when it draws again, never fetched a second
  time. The decoded pictures they are fitted from (up to 2048 px) are kept to fit another box (a
  window resized) within 64 MiB of their own, the most recently fitted from first. In a browser
  build without threads the page decodes a still picture itself, off its thread (below), and the
  decodes it can't run one a frame, between frames. Two widgets that show the same URL share one
  fetch. The encoded bytes of an http(s) picture without `auth:` are also kept in the
  app's HTTP cache (§10.3), so a picture dropped here and drawn again later is decoded from the
  cache, with no request while it is fresh. `ari snapshot` and `arigl snapshot` wait for the
  pictures they draw, those
  whose URL a reply puts in state included: they draw again until no picture is still loading
  (at most 10 s, as for requests).
- **Only what is near the screen loads**, as a browser's `loading="lazy"`. In ImGui an `image:`
  more than a screen (the display's height, and its width) from what its window shows, further
  down a long feed or scrolled past, isn't asked for: it isn't fetched or decoded, and isn't kept
  as one the screen shows. It keeps its room, at its placeholder's shape, or its picture's once
  that has loaded (`max_aspect:`'s box, past it), so the window scrolls as far as with every
  picture drawn and nothing moves as they load. Scrolled to within a screen, it loads, a screen before it shows. A collapsed window
  loads none. A snapshot waits for the pictures near the view, which are all those it shows. The
  terminal backends lay a window out after its widgets are drawn, so they can't tell: there every
  picture loads. Videos, backgrounds, buttons' icons and the pictures in a line of text load
  wherever they are.
- **The box.** `size: [w, h]` is a box; `fit` says how the picture fills it: `contain` (all of it,
  transparent bars), `cover` (all of the box, the middle of the picture) or `fill` (stretched).
  `shape: circle` makes the outside of the inscribed circle transparent. `size: w` keeps the
  picture's own shape at width `w`, and its placeholder is 16:9 (1:1 for a circle) until it loads.
  The fitted picture is made at the display's scale, where the source has the pixels: the box's
  size times the screen's pixels per px (`Backend::display_scale`), in quarter steps rounded up,
  from 1 to 2 (a phone's 3x screen gets 2x). So it is sharp on a HiDPI screen and no larger than a
  1x screen shows. ImGui's scale is the UI size times the display's pixel ratio and framebuffer
  scale. A terminal that draws pixels uses its cell's real width over the nominal 8 px, and
  half-blocks use 1. A window moved
  to a screen of another scale fits its pictures again, from the decoded picture the cache keeps;
  the old raster stands in until then. Until 2026-12-07 every picture was made at twice the box,
  four times the pixels a 1x screen shows, and a large window of phone photos passed the cache's
  cap.
- **Filling the width.** `size: "N%"` makes the picture that share of the width it has on its
  line: `"100%"` is as wide as its window, or its cell of a grid, and grows and shrinks with it,
  the picture's own shape setting the height. `size: ["N%", h]` is a box that wide and `h` tall.
  A small picture is scaled up to the width; a large one keeps its pixels up to the cache's 2048.
  `max_height: h` keeps a picture whose height follows its shape (a phone's portrait video, say)
  no taller than `h`: it is drawn narrower instead. `video:` takes both too (§5.13).
  `max_aspect: r` (at least 1) keeps such a picture's box within `r` times as tall as it is wide,
  and `r` times as wide as it is tall: a long screenshot or a banner a few pixels tall is drawn in
  the box that limit allows, fitted by `fit:` (`contain` letterboxes it, `cover` shows its
  middle), and its placeholder is that box's while the box is fitted. A picture inside the limit
  keeps its own shape. The capability token `image.max_aspect` (§5.7) says a host understands it.
  - ImGui measures the line where the picture is drawn. A window with no `size:` is as wide as its
    other content makes it, and at least the widget's own width (256 px for `image:`, 480 for
    `video:`), so a window holding only the picture still has room for it. While a window is
    resized the picture is fitted again each 64 px, and scaled in between.
  - The terminal backends lay a window out after its widgets are drawn, so they can't measure
    the line: there the picture is the widget's own width.
  - The capability token `image.fill` (§5.7) says a host does this. An older host reads
    `size: "100%"` as no size and draws the widget at its own width.
- **Every backend draws them**, since the core publishes the fitted picture as any other image:
  ImGui as a texture, and the terminal backends as Kitty, Sixel or iTerm pixels, or half-blocks
  (§4). Hosted tvision always draws half-blocks. In half-blocks, a transparent pixel leaves its
  half of the cell to the terminal's own background, so a round avatar has no corners on a light
  or a dark terminal. Kitty, Sixel and iTerm draw transparent pixels black.
- **Animated GIF and WebP pictures move**, every frame fitted to the box like a still, on a
  loop the widgets showing one picture share. A terminal gets at most 8 new frames a second.
  An animated WebP needs libwebp's demux library (cvcpkg's libwebp has it). An APNG, or an
  animation over 512 frames or 128 MiB decoded, shows its first frame.
- **A video URL** (`.mp4`, `.webm`, `.mov` or `.m4v`, a query or fragment after it allowed, the
  rule web clients use for avatars) in an `image:` plays as a decorative video (§5.13): looping,
  silent, fitted and shaped like the picture would be. Without a player it is the placeholder,
  and `status:` says `unsupported` (or `remote`, `failed`) where a picture would say `ready`.
- **`fullscreen: true`**: a click on the picture shows it alone, filling the window (or the
  terminal), until Esc (§5.13).
- **Save image...** is in its context menu: the user saves the picture to a file (§5.29).
  `save: false` leaves it out.
- **`badge:`** is a label shown over the picture, with the picture dimmed under it. A media
  grid shows "+3" this way on its last tile, for the pictures it leaves out:

  ```yaml
  - image: ""
    repeat: (state-get "post.tiles")   # the tiles shown, 4 at most
    bind: post.media.{i}.url
    size: [120, 120]
    fit: cover
    badge: (if (= "{i}" "3") (state-get "post.more") "")   # "+3" on the last, or ""
  ```

  - It is literal text, or an expression (`(...)`) giving it, which can use `{i}` in a
    `repeat:`. An empty text shows nothing, and the picture isn't dimmed.
  - It isn't `overlay:`, which is a widget type: on a host before this one, an `image:` with an
    `overlay:` key is read as an overlay window.
  - The picture stays the item, so its `on_click:`, hover and tooltip are its own.
  - ImGui draws the text centred on the picture, a third of its height (within one and four
    lines of text, and narrower than the picture). A click on the label is a click on the
    picture.
  - A terminal (FTXUI, tvision) can't draw over a picture's cells, so it puts the text in bold on
    the line under the picture, centred to its width. That line isn't part of the picture's
    click, but a clickable group around the picture (§5.19) takes a click on it.
  - It isn't drawn in the fullscreen view (§5.13), where the picture is shown alone.
  - `(has? "image.badge")` (§5.7) says the backend shows it. Where it doesn't (an older host),
    a document can put a "+3 more" caption under the grid instead.
- **The capability token `image.url`** (§5.7) holds in every host that does this, so a document
  for older hosts too gates its pictures with `(has? "image.url")` or
  `requires: [{name: image.url, optional: true}]` and draws its own placeholder elsewhere (an
  older host shows an unknown URI as text).
- **`status:`** names a state key the widget keeps `loading`, `ready` or `failed` in, with the
  reason under `<key>.error`. A document reads it to show something else when a picture is
  missing, and a test asserts on it.
- **In a browser build without threads** (ari.html, arigl-web) a picture's http(s) request is
  started, not sent in place (§10.2), so the frame loop goes on while it is out. When the browser
  hands the reply over, between frames, a still PNG, JPEG, GIF, BMP or WebP within the size caps
  goes to `cvc-image-worker.js`, which the page serves beside its module's .js: the browser
  decodes it there (`createImageBitmap`, downscaled to 2048 px), off the page's thread, and only
  the copy of its pixels and its fit to the box run between frames. The browser applies a JPEG's
  EXIF orientation there, which stb doesn't. An animated GIF or WebP (its frames), a picture the
  browser can't decode, and every picture on a page without the worker file are decoded with stb
  between two frames, one at a time, as are `file://`, `cvc://` and `state://` pictures, read in
  place.
- **Pictures in a line of text: `emoji:`.** A `text:` with `emoji:` names a state key that holds
  a map of shortcode names to picture URIs (a post's custom emoji, as a social site's API gives
  them) or to text. Each `:name:` in the text that the map names as a picture is drawn as that
  picture, one line tall at its own shape, in the line where the backend can put a picture there:

  ```yaml
  - text: ""
    bind: feed.items.{i}.line          # "Shipped it :party: at 14:50:47"
    emoji: feed.items.{i}.emoji        # {party: "https://media.example/e/12.gif"}
  ```

  - A shortcode is found as txwtf, Slack and Mastodon find one: 1 to 64 of `A-Z a-z 0-9 _ + -`
    between two colons that aren't glued to a letter, digit or `_` outside them. So the `:50:` in
    `14:50:47` stays part of the time, while `:a::b:` is two. The map's names are looked up as
    written, then in lower case.
  - A name whose value isn't a URI is replaced by that value, as text, in every backend: a
    unicode emoji's character (`100: "💯"`), which the font draws. A name the map doesn't have
    stays as it is. A terminal backend can't put a picture in a line of text, so there a picture's
    `:name:` stays text too.
  - The pictures load as an `image:`'s do (the host's network and its allowlist, the cache), and
    a picture still loading is a placeholder. An animated GIF or WebP moves in the line, on the
    loop every widget showing it shares. A video URL (as `image:` takes one, §5.11) plays in the
    line as a decorative video (§5.13): silent, looping, by itself, where the host has a player.
    Hovering a picture shows its `:name:`. `{i}` in `emoji:` is substituted in a `repeat:`.
  - The capability token `text.emoji` says a host does this.
  - A `text:` with `runs:` (§5.20) takes `emoji:` too, in each run.

### 5.12 Backgrounds: `background:` on a window or group

A window, an overlay or a group can have a picture behind its content: a profile's background,
a banner behind a name. It can also have a solid colour, written or computed each frame
(`background: { color: ... }`, §5.26), alone or under the picture.

```yaml
windows:
  - window: Profile
    background: {src: https://media.example/bg/42.jpg, opacity: 0.4}
    children:
      - type: group
        id: banner
        size: [auto, 120]                    # a group's background area is at least this
        background:
          bind: profile.banner_url           # or src:; a URI (§5.11) or a published image name
          auth: example
          fit: cover                         # cover (default) | contain | fill
          opacity: 1.0                       # 0..1
          terminal: banner                   # behind (default) | banner | none
          banner_rows: 6
          status: profile.banner_status      # loading | ready | failed, as image:'s
        children:
          - image: avatar
            bind: profile.avatar_url
            size: [64, 64]
            shape: circle
          - text: ""
            bind: profile.name
```

`background: URL` is short for `background: {src: URL}`. A video URL (as `image:` takes it,
§5.11) plays as a silent looping video behind the content, where the host has a player; an
animated GIF or WebP moves. The picture loads as an `image:`'s does
(§5.11), at its own shape, and each backend fits it to the area the content takes. Until it
has loaded, or when it failed, nothing is drawn behind the content.

- **ImGui** draws it behind the content: a window's fills the window's inner area, and a group's
  fills the group's area. That area is the full width available unless `size:` says otherwise,
  and at least `size:`'s height. `fit` decides which part of the picture shows, and `opacity` is
  how strongly it shows over the window's own background.
- **The terminal backends** (FTXUI, and tvision's window bodies):
  - **`behind`** draws half-blocks under the content, dimmed toward black by `opacity`. A cell
    the content writes text into keeps the picture's colour as its background, dimmed to at most
    40%, and the text is drawn in the terminal's own foreground unless the document coloured it.
    So text stays readable on any picture. Pixel protocols can't put text over pixels (Kitty's
    pictures are themselves cells, and Sixel and iTerm draw over the cells), so `behind` is
    half-blocks whatever `--graphics` says. A canvas's `background:` is not a container's: it is
    the bottom of the canvas's own picture (§5.33), in pixels where the terminal has them, and its
    texts' cells are left out of the picture.
  - **`banner`** draws the picture as a row `banner_rows` tall above the content instead, at full
    strength, and in Kitty, Sixel or iTerm pixels where the terminal has them (from the second
    frame, once the row's width is known).
  - **`none`** draws nothing in a terminal.
  - A terminal with no colour (`--graphics mono`) draws no background.

### 5.13 Video and audio: `video:` and `audio:`

```yaml
- video: clip                           # the label: the caption its messages use
  src: https://media.example/p/9.webm   # a URI (§5.11), or a computed expression giving one
  auth: example                         # optional: the host's credential, as image: takes it
  poster: https://media.example/p/9.jpg # optional: shown until the first frame
  size: [480, 270]                      # the picture's box; fit: as image: takes it
  bind: feed.items.{i}.player           # the player's state keys (below)
  autoplay: false
  loop: false                           # where the Loop box starts
  muted: false
- audio: voice note                     # the same, with no picture
  src: https://media.example/p/10.opus
  bind: feed.items.{i}.voice
```

- **`controls: false`** makes a decorative picture: no controls, and `autoplay`, `loop` and
  `muted` default to true. A muted one opens no sound device, so it plays in an SSH session too
  (it makes no sound there). `shape: circle` and `fit:` apply to its frames, and `status:` (as
  `image:` takes it) holds its state. A video URL in `image:` or `background:` is one of these.
- **The controls** are drawn with the widgets every backend has: Play / Pause, a seek slider
  with `m:ss / m:ss` as its value, Mute and Loop. "Open" is added where the media can't play here.
  They look and work the same in ImGui, FTXUI and tvision.
- **Save video...** is in the picture's context menu, with controls (§5.29).
- **Loop** starts checked when `loop: true`. Unchecking it lets the player stop at the end from
  then on, and checking it makes it start again there. A new `src:` for the same widget (a
  repeat's row showing another post) starts as the box is. With `controls: false` there is no box,
  and `loop:` (true by default there) is how it plays.
- **The picture.** The newest frame is published as an image and drawn like one: an ImGui
  texture, or Kitty, Sixel, iTerm or half-block cells. A terminal gets at most 8 frames a
  second. Before the first frame the poster shows, else a placeholder of the box.
  `size: "100%"` and `max_height:` (§5.11) make it as wide as its line, at the video's own shape:
  `size: "100%"` with `max_height: 480` is a feed's video, as wide as the post, a portrait one
  narrower.
- **With no frame, the box says why**, over the poster or the placeholder: `failed` (with
  `controls: false`, the error itself: there is no controls line to show it), what the player says
  keeps the picture away (a browser's `tap to start it`), or, after 3 s loading or playing with no
  frame, `loading` or `playing`. It isn't shown once a frame has been, where the widget has a
  `badge:` of its own, in a box narrower than 96 px (an avatar, an emoji), or in a terminal.
- **`autoplay: true`** starts it once it can, and from then on, until the user presses Play or
  Pause (or the document writes `playing`), it plays while its picture shows: scrolled out of its
  window's view, or its window closed, it pauses, and back in view it plays on. So a feed's
  videos play as they scroll by, not all at once. A terminal shows the whole window, so there it
  plays while its window is open.
- **The state keys** live under `bind:`, or `ariadne.media.players.p<n>` without one:

  | key | |
  |---|---|
  | `state` | `idle`, `loading`, `ready`, `playing`, `paused`, `ended`, `failed`, `remote` or `unsupported` |
  | `playing` | `1` / `0`; write it to play or pause |
  | `position`, `duration` | seconds (position at most 4 times a second while playing) |
  | `seek` | write seconds to seek; it is emptied once done |
  | `muted` | `1` / `0`; write it to mute |
  | `loop` | `1` / `0`, the Loop box; written from the start, and a document writes it to change it |
  | `error` | why it failed, or why it plays elsewhere |

- **A host plays them only if it has a player.**
  - `ari-media` (§9.2) and `arigl` have cvcMedia's FFmpeg + SDL3 player. FFmpeg decodes,
    frames are scaled to the box, and the sound plays through SDL3's audio subsystem, which is
    the clock (the wall clock without sound). The source is fetched whole first (the host's
    network policy and `auth:`, as for `image:`, at most 64 MiB) and read from memory. One with
    no `auth:` is fetched through the app's HTTP cache (§10.3), so playing it again does not
    download it again while it is fresh.
  - FFmpeg is cvcpkg's `ffmpeg-lgpl`, linked shared, so the LGPL's terms are kept.
  - The lean `ari`, or any build without FFmpeg, has no player. Its media widgets say
    `unsupported` and offer "Open".
  - **The browser pages** (ari.html, arigl-web) play through the browser's own `<video>` and
    `<audio>`. FFmpeg is never compiled to wasm.
    - Each player is a hidden element. It plays the sound itself, and a video's new frames are
      drawn into a canvas the size of the box and copied into the widget's picture. That is one
      copy per frame shown, and it works the same in both pages, under windows and menus.
      - The element sits in the viewport's top-left corner, 2 px, under the page and all but
        transparent: a phone's browser may not start or decode a video far outside the viewport.
      - A frame is read back with a 2D canvas kept in memory, else WebGL, else a GPU-backed 2D
        canvas. A frame that reads back empty or all one colour (black, or the green of a zeroed
        frame) is tried the other ways (twice a second at most), and the first that gives a
        picture is kept: a phone's hardware decoder can hand out frames one way reads as black.
        Until a video has shown a picture, blank frames aren't shown, and after 3 s the box says
        so with the ways it tried (`its frames come out black (2d, gl, gpu)`).
        A page that sets `Module.cvcMediaPaths` (say `["gl"]`) before a player opens uses that
        order instead.
    - The policy and credentials are decided in C++ before the element sees anything:
      - an http(s) URL with no `auth:` is given to the element (it streams and seeks with range
        requests), once the host allows its origin;
      - one with `auth:` is fetched with the bearer token alone (no cookies, no redirect) into a
        blob, with `cache: 'no-store'`: the browser's cache keys a reply by its URL alone, so a
        kept copy could be served to another user signed in later in the same browser;
      - `file://`, `cvc://` and `state://` sources are read from the page's files into a blob.
        A page lists its media in the config's `preload` to have them there.
    - A picture from another origin needs CORS to be read back. Without it the sound still
      plays and the error says so.
    - A browser plays sound only after the user has clicked or typed on the page. A muted
      `autoplay` starts by itself.
      - Where the browser refuses to start one (sound, or a phone that starts no video by
        itself, as some do on Data Saver), the box says `tap to start it`, and the next tap or key
        anywhere on the page starts it.
      - A browser that loads nothing before Play (preload none, as on Data Saver) leaves the
        player `ready` rather than `loading`, so `autoplay` starts it.
    - A site serving the pages under a Content-Security-Policy adds `media-src 'self' blob:`
      (and the media's origin when it is another). Without it the element falls back to
      `default-src`, and Chrome refuses media from another origin with "Media load rejected by
      URL safety check", which the player's `error` shows.
- **Over SSH** the sound would come out of the remote machine's speakers. So in an SSH session
  (`SSH_CONNECTION`, `SSH_CLIENT` or `SSH_TTY` set), players say `remote` and nothing is opened.
  - "Open" runs `(open-url URL)` where the host has it, else it warns with the URL.
  - An `auth:` source opened in a browser carries no token, so the browser needs its own
    sign-in. The tooltip says so.
  - `--media-play always` plays anyway, and `--media-play never` never plays.
- **Capability tokens** (§5.7): `media` means the media plays here, and `media.player` means
  the host has a player at all. `video.decorative` means `controls: false` and video URLs in
  `image:` and `background:` are understood, `image.animated` means GIF and WebP animate,
  `image.fill` means `size: "N%"` and `max_height:` are understood, `image.max_aspect` means
  `max_aspect:` is, `image.fullscreen` means
  `fullscreen: true` is (below), and `image.badge` means `badge:` is (§5.11). A video's
  `badge:` is drawn over its frames, above the controls.
- A player whose widget a frame did not draw (its window closed, its item scrolled out of a
  `repeat:`) is paused at once and closed 5 s later. `ari snapshot` waits while a player is
  still loading, as it waits for pictures.

**Fullscreen.** `fullscreen: true` on a `video:` adds a Full screen button to its controls, and on
an `image:` makes a click on the picture do the same. The picture is then shown alone, in place of
the whole document: no windows, no menu bar, a black background, the picture as large as fits with
its shape kept, and a video's controls along the bottom with Exit full screen in place of Full
screen.

```yaml
- image: ""
  bind: feed.items.{i}.media.0.url
  size: ["100%", 0]
  fullscreen: true                      # a click shows it alone, filling the window
- video: clip
  src: https://media.example/p/9.webm
  bind: post.player
  fullscreen: true                      # a Full screen button; post.player.fullscreen says 1 or 0
```

- **Leaving.** Esc, Exit full screen, or a click on the picture closes the view, and the document
  is drawn as it was. A new document (or a reload) closes it too.
- **The window.** In a GL window (`arigl`) the OS window goes fullscreen with the view, borderless
  at the desktop's mode, and goes back when the view closes. In a browser page the canvas goes
  fullscreen (`requestFullscreen`). The browser allows that only within the click's user
  activation, which still holds the frame after the click. The browser's own Esc ends its
  fullscreen without the page seeing a key, so the view closes when the page leaves fullscreen.
- **A terminal** (FTXUI) has no window to resize, so the view fills the terminal. Tab reaches a
  picture with `fullscreen: true`, and Enter shows it. The tvision desktop owns its screen, so
  there `fullscreen: true` changes nothing: the picture is drawn as without it, and a video has no
  Full screen button.
- **The player** is the same one, so a video keeps playing from where it was. Its frames are
  decoded for the view's size while it shows (`Player::set_frame_box`), and for the widget's own
  box again after it.
- **`<bind>.fullscreen`** (a `video:` with `bind:`) is `1` while the view shows it and `0`
  otherwise. Write `1` to open the view and `0` to close it.
- A click on a fullscreen picture inside a clickable group (§5.19) is the picture's, not the
  group's.
- Tokens (§5.7): `image.fullscreen` holds where the view opens (ImGui, FTXUI), and
  `ui.fullscreen` where the window can cover the screen as well (ImGui in a window or a browser).
  `(fullscreen ON)` (§10.7) does the window alone, for the whole document.

### 5.14 On a phone: UI size, hiding windows, the system keyboard

A document needs nothing of its own to work on a phone: the ImGui host (arigl, cyprty) does
this for every one.

- **UI size.** The UI is sized in logical pixels (CSS pixels in a browser) times the UI size,
  times the display's pixel ratio. A phone's canvas is about three device pixels to the CSS
  pixel, so without the ratio its UI would come out a third of its size. The UI size starts at
  1 (100%), on a touch device as with a mouse (touch mode widens the hit areas instead), and is
  the state key
  `<scene>.viewers.<viewer>.ui.scale` (arigl's: `ui.docs.ari.viewers.main.ui.scale`). The
  Controls window offers it as **UI size** (75% to 200%), under *Display* above the keys, for any
  host that calls `AppRuntime::set_host_ui_size`. A new size takes effect at the next frame, and
  the open windows grow or shrink with it. It holds for the run.
- **Hiding windows.** A document's panels start shown on a phone as anywhere else, and a round
  button in the bottom-right corner hides and shows them all (the menu bar too), so the scene can
  be had whole. A host may start them hidden on a view whose short side is under 500 logical
  pixels (`ImGuiOverlay::setPhoneHidesPanels(true)`); arigl's `AriRuntime::load` does not. The
  button stays above every window, even one dragged over its corner. A page's Fullscreen button
  (arigl-web's `fullscreen_button`) sits above it: cvcGL tells the page how far up the button
  reaches (the CSS variable `--cvcgl-toggle-clear`). A window collapses to its title bar with the arrow at the title's left (or a double
  tap on the title, which on a phone collapses rather than maximizes), closes with its X unless
  it is `closable: false`, and comes back from the View or
  Windows menu (§5.9). A window moves by its title bar only (on a desktop too, since 4.0.13), so
  a finger that slips off a widget does not carry its window away.
- **A list of windows.** A document laid out for a wider screen would have its windows moved
  into the phone's view all onto the same spot, one over another. So on a phone (a view under
  500 CSS pixels on its short side, either way up) a window whose `pos:` or `size:` does not fit
  opens collapsed instead: its title bar goes under those of the others that did, from the top of
  the view, and the panels show a list of titles over the scene. The arrow (or a double tap)
  opens one: it unfolds from its title, as wide as the view and no taller than the room below,
  over the titles after it. Windows that fit where they were put, and those with no `pos:` (the
  flow, §5.8), open as anywhere else. A window with `maximized: phone` (§5.9) opens maximized
  instead, filling the view under the menu bar: an app's one main window, a feed.
- **Labels.** A slider's, combo's or field's label stays in view: in a window that fits its
  widgets, a widget that would push its label past the view's edge is narrowed to leave it room.
- **Scrolling with a finger.** On a touch screen a finger drags a window's content along, its
  scroll bar untouched, and a finger that lifts while moving leaves the content gliding at its
  speed until friction stops it or it meets an end. This works in every window, child pane,
  `text_view:` and drop-down list that scrolls, and a press on content that is still gliding
  stops it (that press is not a tap). A drag scrolls when it starts on empty space, text, or a
  widget worked by a tap (a button, a checkbox, a selectable, a text field not yet being edited):
  past the drag threshold the widget's press is let go and it does not fire. A drag keeps its
  old meaning on a slider or a drag widget, a field being edited, a title or menu bar, a resize
  grip or border, a scroll bar, a table's column border, a scene view (§5.18), the transfer
  function editor, and any widget whose document handles `on_drag:`, `on_drag_start:` or
  `on_drag_end:` (§4.6). The window scrolled is the innermost one under the finger that scrolls
  along the drag's main axis, as the mouse wheel's is.

  The glide's speed falls as `v0 * exp(-friction * t)`, so a fling covers `v0 / friction`
  before it stops. Both are state keys beside the UI size, and a document reaches them under
  its own prefix in arigl (`viewers.main.ui.*`):

  | key | default | |
  |---|---|---|
  | `<scene>.viewers.<viewer>.ui.touch_scroll` | `1` | `0`: a finger's drag scrolls nothing (the scroll bars still do) |
  | `<scene>.viewers.<viewer>.ui.scroll_friction` | `2` | per second: 2 is iOS's normal deceleration, 10 its fast one; higher stops sooner, `0` glides to the end |

  ```yaml
  - slider_float: Scroll friction
    bind: viewers.main.ui.scroll_friction   # arigl: under the document's own prefix
    lo: 0.5
    hi: 20
  - button: Short flings
    on: (state-set "viewers.main.ui.scroll_friction" 8)
  ```

  On a touch screen arigl's Controls window offers it as **Scroll friction** under *Display*,
  for any host that sets `UiSizeControl::scroll_friction`. A mouse has the wheel and the scroll
  bars, so none of this applies to one.
- **The system keyboard.** A browser raises a phone's keyboard only for a focused text field,
  which the canvas is not. When a finger (or a pen) activates an `input_text`, the page focuses a
  hidden `<input>` placed at the field's caret, so the keyboard comes up and the browser keeps
  the field in view above it; what the keyboard types goes to the field, autocorrect and
  composed words included, and the field's deactivation puts the keyboard away. For a
  `password: true` field the hidden input is a password field too, so the keyboard shows no
  suggestions and learns nothing from what is typed (a text field's `autocomplete="off"` does not
  stop a keyboard's own suggestion strip); what was typed is cleared from the hidden input when
  the field changes and when the keyboard goes away. iOS raises its
  keyboard only for a focus made while the finger lifts, which is when the page makes it; a field
  that becomes active with no finger down (an `autofocus:` one) raises it on Android, and on iOS
  at the first tap on it. While the hidden input has the keys the canvas does not, so typing never
  reaches `on_key` or walks an avatar. A mouse click on a field types through the canvas as
  before. A native build has no phone yet; SDL3's `SDL_StartTextInput` is how one would raise the
  keyboard on iOS and Android.

### 5.15 Text buffers and message fields: `text_view:` and `message_input:`

Two widgets for a log and the field under it (a chat window, a console):

```yaml
- text_view: "##log"
  bind: chat.view.text          # the text, lines split on \n (a state path or a computed expression)
  height: 240                   # px (rows of 16 px in a terminal); 0 or left out: see below
  follow: true                  # stay at the bottom while lines arrive, if it is there (default)
  wrap: true                    # wrap long lines to the view's width (default)
  on_top: (chat-ui-more "chat" (state-get "room.token"))   # runs when the view reaches its top
- message_input: "##say"
  bind: chat.draft              # the draft: kept when the field loses focus, cleared when sent
  hint: Write a message         # shown while it is empty and not focused
  multiline: true               # Shift+Enter adds a line (default); false: one line only
  max_lines: 4                  # it grows to this many lines, then scrolls (default 4)
  max_length: 2000              # bytes (default 0: no cap)
  send: Send                    # a button beside it that sends it (ImGui; default: none)
  on: (chat-ui-send "chat" (state-get "room.token") (get-attr event "text"))
```

**`text_view:`** is read-only. Its text is a state path, or a computed expression (read-lane
rules, §2.1). The backend keeps its scroll position under the bound path, so a view that comes
back (a window reopened) keeps its place.

- **Following.** At the bottom, new lines keep it at the bottom. Scrolled up, it stays where it
  is.
- **Older lines.** When lines are added above (an older page), it moves by their height, so the
  lines in view stay put. Any other change of text (another channel) starts at the bottom.
- **`on_top:`** runs when the user scrolls the view to its top, once each time it gets there, and
  again when the wheel turns up there (ImGui) or the user presses Up against it (terminal). It
  also runs once for each text that does not fill the view, so a log with only a few lines asks
  for more until it fills or there is nothing older. An empty text does not run it. A disabled
  view runs nothing.
- **ImGui.** A bordered child window. Only the lines in view are drawn: their wrapped layout is
  kept and redone only when the text or the width changes, so a long log costs what is on
  screen. `height: 0` fills the window less what the window draws after the view (measured the
  frame before), which is how a log sits above its message field in a sized window. In a window
  that fits its content, it is 12 lines tall. Right-click copies the text.
- **Terminal backends** (FTXUI, and tvision, which draws FTXUI's widgets). The lines are
  word-wrapped to the width the view was laid out at last frame. It is `height` px tall in rows
  of `cell_px_h`, or 8 rows. With focus, Up and Down, PageUp and PageDown, and Home and End scroll
  it, and the wheel scrolls it from under the pointer. A gutter shows ▲ or ▼ (`^` or `v` without
  Unicode) where there is more.
- **A backend without one** draws the last lines as text lines (`Backend::text_view`'s default).

**`message_input:`** sends what is typed to its `on:` program.

- **Enter** sends it. The program reads it as `(get-attr event "text")`, and the draft at
  `bind:` is cleared. A message of blanks only is not sent. The field keeps the keyboard focus, so
  the next message can be typed at once. **`send:`** puts a button with that label on the field's
  right (ImGui), which sends it as Enter does; a terminal backend has Enter only.
- **Shift+Enter** adds a line (`multiline: true`, the default). In ImGui Ctrl+Enter does too. In
  a terminal, Shift+Enter usually reaches the program as a plain Enter, so Alt+Enter and Ctrl+J
  add a line there. Shift+Enter works where the terminal reports it (the kitty keyboard
  protocol, xterm's modifyOtherKeys).
- **Losing focus** keeps the draft at `bind:`. A draft written to `bind:` by a program shows in
  the field while it is not being edited.
- **ImGui** draws one line that grows with its wrapped text up to `max_lines`, then scrolls. The
  hint is drawn over it while it is empty. A bare-name `on:` (a host handler) gets no `event`;
  give it a program.
- **As it is typed: `live:` and `on_change:`.** `live: true` writes the draft to `bind:` at every
  change, not only when focus leaves. `on_change:` (it implies `live`) runs each time the draft
  changes, with `(get-attr event "text")` the draft, and once with `""` when a message is sent.
  Keys pressed between two drains run it once, with the draft as it is then.

  ```yaml
  - message_input: "##compose"
    bind: compose.draft
    max_length: 4096
    on_change: (compose-complete (get-attr event "text"))   # e.g. a #tag or @name completion
    on: (post-send (get-attr event "text"))
  - text: ""
    bind: (string.join (list (str (string.length (state-get "compose.draft"))) "4096") " / ")
  ```

  A draft the document writes to `bind:` while the field is being edited is taken by the field,
  with the cursor at its end. So `on_change:` can complete a word by writing the whole draft
  back. A key typed in the frame before that write lands is replaced by it. Without `live:` or
  `on_change:`, a field being edited keeps its own text, as before. `(has? "input.on_change")`
  holds where libcvc has this. `ariadne_ftxui_test`'s `MessageFieldLiveDraftAndACompletion` and
  `cvcgl_imgui_chat_widgets` type into one.

Both have the context menu of §5.28. On a `text_view:` it is Copy line (the message under the
pointer), Copy all and Select text...; on a `message_input:`, Cut, Copy, Paste and Select all.

### 5.16 Conference chat: the chat verbs and the chat component

In a conference, the relay (arisrv) keeps the chat. Each client is pushed what it may read:

- the room's messages, to everyone in the room;
- a direct message, only to the connections holding its two participants' pids.

A client asks for an older page when its log reaches the top. The state layout, the pagination
and the permissions are in [ARIADNE_CHAT.md](roadmap/ARIADNE_CHAT.md). `register_room_intrinsics`
adds the verbs to the action lanes: arigl's conference does, and so does every host that joins a
relay (a `relay:` block or `--relay`, §9.8.3), ari and arigl-web included (#1655). `ROOM` is the
`room-join` handle (or its token); or, with no `room-join`, the room of the relay a `relay:`
block joined, or a link's handle from `relay-open` (§9.8.10), as the link's participant. Without a
`room-join` the verbs read the room's chat and ask for it, and write nothing to the room: the
relay takes a post only from a present participant, so a document that posts joins first
(`room-join`; a call's link is joined by its relay). `CHANNEL` is `""` for the room or a peer's
pid:

| verb | returns |
|---|---|
| `(chat-post ROOM TEXT [TO])` | `{ok}`, or `{ok #f error}`: TEXT is empty or longer than 2000 bytes once cleaned, or there is no relay to send it to. TO `""` posts to the room, a pid is a direct message. The relay may still refuse it (its rate limit, TO not in the room): `chat-info`'s `error` says so. |
| `(chat-info ROOM [CHANNEL])` | `{available rev count oldest newest head first more loading error}`. `rev` changes whenever the messages held change; `oldest`..`newest` is the contiguous run held (`count` of them); `head` is the next seq and `first` the oldest the relay keeps; `more` says older ones are kept; `loading` says a page is on its way. It also asks for the newest page the first time a channel is read, and again when a push was lost. |
| `(chat-messages ROOM [CHANNEL [AFTER]])` | the run, oldest first, as `{seq from name text t clock mine via}` (`clock` is the local "HH:MM", `mine` is #t for your own, `via` a bridged user's system or `""`), or with AFTER only those after that seq. |
| `(chat-more ROOM [CHANNEL])` | `{ok loading more}`: asks for the page before the oldest message held. One request per channel is in flight; one unanswered for 3 s is sent again. |
| `(chat-conversations ROOM)` | the direct-message conversations: `{peer name head present}`. |
| `(chat-rev ROOM)` | a number that changes with every push the relay makes to you. |
| `(room-roster ROOM [KIND [LIMIT]])` | who is in the room: `"participants"` (the default), `"bridged"` (another chat system's users, below) or `"all"` (the participants, then the bridged), with at most LIMIT bridged users. Each entry has `pid`, `name` and `bridged` (`"0"` or `"1"`); a participant's also has `video_off` and `talking` (`"1"` while it talks, as its own client measures its mic: the room's `voice.talking`, which a document can't read itself), and its link (`ping`, `down`, `up`); a bridged one adds `via`, `uid` and `detail`. |
| `(room-bridged-count ROOM)` | how many bridged users are in the room. |
| `(room-bridged-rev ROOM)` | a number that moves whenever a bridged user comes, goes or changes. |

**Bridged users.** The relay's program can put another chat system's users in the room (an NMDC
hub's, say: §9.8.7). They are in `(room-roster ROOM "all")`, post to the room's chat (their
messages carry `via`), and take and send direct messages under their pid (`_nmdc_Zed_2eZ`), with no
camera, microphone or avatar. The users list shows them in rows of their own. The layout and rules
are in [ARIADNE_CHAT.md](roadmap/ARIADNE_CHAT.md), "Bridged users".

The shipped component `chat.ari` (§6.5) builds a chat window from these verbs, in the DSL:
- a channel picker, the room and each conversation, with what came since you last looked;
- a `text_view` that pages back when scrolled to the top;
- a `message_input`.

`room_users.ari` is the conference's users list. Its message button opens a conversation in the
chat window. `conference_roster.ari` (the document cyprty runs) is built from both:

```yaml
import: [cvc://components/room_users.ari, cvc://components/chat.ari]
windows:
  - include: room_users
    args: { id: users, rows: peer, chat: chat }
  - include: chat
    args: { id: chat, room: room.token }
on_tick: |
  (begin
    ...                                     ; join, media, avatar
    (room-users-step "peer" (state-get "conf.room") "chat")
    (chat-ui-step "chat" (state-get "room.token")))
```

`src/ari/tests/chat_component.ari` tests the components' logic under `ari test`. The room verbs are
played by the fake room, `cvc://testing/room.ari` (§13, "Stubbing host verbs"), which a document's
own tests can import too. `src/arigl/tests/chat_driver.ari` and `chat_two_clients.sh` run
scripted arigl clients through a local arisrv: one posts, a late joiner pages back through
everything, the two exchange direct messages, and a third checks it was pushed none of them.

### 5.17 `data:`: datasets in the state tree

A document names its datasets by URI. The host loads each one off the frame thread into one
shared place in the state tree, and the scene draws from there. The design and its later phases
are in [ARIADNE_DATA_ROADMAP.md](roadmap/ARIADNE_DATA_ROADMAP.md); the code is
[`data.h`](../inc/cvc/ariadne/data.h).

```yaml
data:
  city:                                             # the document's data.city
    uri: cvcpkg://cy-pca/scene-austin-south-small   # where it comes from
    path: share/cvc-scenes/austin_south             # the part of the package to keep
    as: city_bundle                                 # how to decode it
  notes: notes.json                                 # a bare URI: decoded by its extension
  big: { uri: https://example.org/big.tar.gz, load: lazy }

scene:
  physics: {}
  nodes:
    - node: city
      source: { data: city }          # the terrain and the buildings, drawn
      body: static                    # and in the physics world
```

**Sources.** A source can be any of these:
- a file or a directory, relative to the document;
- an `https://` URL;
- `cvcpkg://ORG/NAME[@VERSION]`, a cvcpkg data package;
- `state://PATH?data`, where the host registered the `state` scheme (`register_state_uri_handler`);
- any scheme a host registered (§6.4).

The uri may come from the command line: `uri: { arg: <name> }` takes the document's argument
`<name>` (§5.6) once it is parsed, a relative path relative to the working directory. Not given
and with no default, the dataset is not loaded, with a warning. The shell's catalog is one
(`data: { catalog: { uri: { arg: catalog }, as: json } }`, §6.8). A mounted document's takes its
own command line's argument (§5.6, *A mounted document's own command line*): a relative path the
`argv` passes is relative to the document that passes it, and its `args:` default relative to the
mounted document.

`https` and `cvcpkg` need the host's network: `--net-allow https://cvcpkg.org` (or
`AriRuntime.enable_net_allow([...])` in Python). A document that loads from the network lists
`net` in `requires:`.

**cvcpkg packages.** For a `cvcpkg://` source the host:
1. asks the registry (`CVCPKG_URL`, else `https://cvcpkg.org`) for the package's newest
   noarch build, or for `@VERSION`;
2. downloads its archive;
3. checks the archive against the registry's size and sha256;
4. keeps it in a cache keyed by that hash (`CVC_DATA_CACHE`, else the user's cache directory).

The next run reads the cache.

**Made datasets (`generate:`).** A dataset can be made instead of fetched. The entry names a
generator and its params, and the generator's files are decoded as a fetched dataset's are
(`city_bundle` unless `as:` says otherwise):

```yaml
data:
  world:
    generate: generated_world                       # cvc::world::generate_world's world
    params: { seed: 7, half_m: 600, preset: 1 }     # a preset quick-sets its counts first
scene:
  physics: {}
  nodes:
    - node: land
      source: { data: world }
      body: {}
```

The built-in `generated_world` makes the world and writes it as a version 2 city bundle
(ARIADNE_WORLDS §18.8): `world.json`, the terrain's heights and cell surfaces, and a glb per
mesh. It takes `generated_world_params`' fields by name (`seed`, `half_m`, `trees`, `rocks`,
`buildings`, `amp_m`, `water_level_m`, `preset`, `terrain`, `city`, `terrain_file`, `edge`,
`theme`, ...)
and `building_library`. A generated world is then the same kind of dataset as a loaded city, and
its `world` is the bundle read back, so the physics is the same on every host that decodes it.
Beside the decoder's outputs, `generated` holds the world as made (its raster, roads and props).
The same params from the same directory name the same dataset: a relative path in them (a
`terrain_file`, a `building_library`) is read from the asking document's directory, so two
documents in different directories get a dataset each. A host adds generators with
`register_data_generator`.

A `type: generated_world` node is shorthand for this: each world it makes, at load and on each
Regenerate, is its dataset `data.<id>` (or the node's `data:` prop), replaced in place with its
`rev` one higher, and its `body:` is that dataset's world, as a data node's is.

**Archives.** An archive is recognized by its bytes, whatever its name: tar (plain, gzip or zstd)
and zip (stored or deflate). It is unpacked in memory, and only its regular files are kept.
- `path:` keeps one directory of the archive, stripped from the paths, or names one file.
- A path that is absolute or climbs out with `..` fails the load.
- So does going past `sys.data.max_entries` files (default 100,000) or `sys.data.max_bytes`
  bytes (default 2 GiB).

**Where it lands.** The store is the `data` subtree at the app root, one node per request, so the
same request from two documents or a host is loaded once. The document's `data.<name>` is a
transparent link to that node, so `bind: data.city.status` and `(state-get "data.city.rev")` read
through it:

| Under `data.city` | |
|---|---|
| `status` | `idle`, `fetching` (or `generating`), `unpacking`, `decoding`, `ready` or `error`; the node's value is the same |
| `progress`, `error` | 0..1 while it loads; why it failed |
| `rev` | 1, 2, ... each time a load completes: what a watcher polls |
| `uri`, `canonical`, `sha256`, `size`, `as` | the request, what it resolved to (`cvcpkg://cy-pca/scene-austin-south-small@1.0.0+cvc.2`), the archive's hash and size, the decoder |
| `files`, `files.<i>` | the file count; each file's path, with its bytes on the node's `data()` |

**Decoders (`as:`).** Each decoder writes its outputs next to those keys. The default is `files`
for an archive or a directory, and otherwise one picked by the file's extension:

| `as:` | Writes |
|---|---|
| `files` | the files only |
| `bytes`, `text` | `content` (the bytes on `data()`), `text` (the value) |
| `json` | `json`: objects as children (a `.` in a key becomes `_`), arrays as `0`, `1`, ... with the count as the value |
| `mesh` | `geometry`: a `cvc::geometry`, from any format `read_geometry` reads |
| `volume` | `volume`: a `cvc::volume` |
| `heightfield` | `terrain` (a `cvc::height_field`) and `bounds.*`, from a `terrain.json` |
| `city_bundle` | `world` (a `world_geometry`), `terrain`, `buildings` (a `cvc::geometry`), `buildings_error`, `bounds.min_x` ... `max_y`, `satellite` (`satellite.png` decoded: the image on `data()`, its file path as the value); for a version 2 bundle also `version`, `hash` (its content hash), `water_level`, `region` (`min_x` ... `max_y`, when it is cut to one) and `generator` (its name; `version`, `seed`, `params`) |
| `point_classes` | `classes`: a `cvc::point_classes` from a `.vgr` (VolumeGridRover's point classes; the default for `.vgr`), its point count as the value |
| `volume_grid_session` | `session`: a `cvc::volume_grid_session` from a session's JSON (`as:` names it: `.json` alone is `json`) |
| `contours` | `contours`: a `cvc::contour_stack` from any contour format the app reads (the default for `.ser`, `.contour` and `.cvcc`), its polygon count as the value; a Reconstruct series' section files come from its archive or the page's preload |
| `molecule` | `molecule`: a `cvc::mol::molecule` ([`molecule.h`](../inc/cvc/mol/molecule.h)) from a `.pdb`, `.ent`, `.pdb1`, `.cif`, `.mmcif`, `.pqr` or `.xyzr` file (the default for those), or any format the app's molecule handlers read (TexMol's `.pts` too), with the readers' defaults; its atom count as the value. A `.cif` or `.mmcif` is PDBx/mmCIF, the only format of the PDB's largest entries: its first data block's `_atom_site` by the author's names and numbers, as a PDB file gives them, the helices and strands of `_struct_conf` and `_struct_sheet_range`, and an author chain by its whole name (`chain`), however long. A file with no atoms fails the load |
| `f2d` | `f2d`: a `cvc::mol::f2d_molecule` ([`f2d_io.h`](../inc/cvc/mol/f2d_io.h)), F2Dock's input records and their kinds, from a `.f2d` (the default for it) or any format the app's F2D handlers read; its record count as the value. A file with no records fails the load |
| `f2d_points` | `points`: a `cvc::mol::f2d_points` from TexMol's points file (SkinGenerator's `.xyz`; `as:` names it, since `.xyz` alone is `bytes`), its point count as the value |
| `dock_results` | `poses`: a `cvc::mol::dock_results` ([`dock_io.h`](../inc/cvc/mol/dock_io.h)), F2Dock's pose table from a `.out` (the default for it), best pose first, with the run's statistics and the parameters its header echoed; its pose count as the value. The columns are read by the file's `COLNAME` lines, so the 32-column table, the 29-column one and GB-Rerank's (four columns more) all read. F2Dock's own runs name the file `<name>_out.txt`, which is `text` by extension: that one needs `as: dock_results` |
| `dock_input` | `input`: a `cvc::mol::dock_input` from F2Dock's `.inp` (the default for it): a `dock_params` and the files it names, with any key `dock_params` does not model kept as it was; the complex type as the value |

A host adds its own with `register_data_decoder`.

**Generators.** `generate: NAME` with `params:` makes a dataset instead of fetching it:
`generated_world` (core: a world, as a version 2 city bundle) and, in cvcGL hosts, `sdf` (a mesh's
signed distance field, as `volume`: `params: { mesh: stanford.bunny, dim: 64, algorithm: v2,
fit: { height: 100, up: y } }`, `mesh` a mesh URI or a file beside the document) and `mesh` (a mesh
as `geometry`: `params: { mesh: stanford.bunny, triangles: 4000, fit: { height: 100, up: y } }`,
`triangles` decimating it with `cvc::simplify`, so a document has a mesh, or a point set, on the
state tree without a file of its own; a molecule file is its surface, the isosurface at `isovalue`
of its heavy atoms' blur map with `blobbiness` on a grid of `resolution` Å, as mesh_lab makes one:
`params: { mesh: 1grl.pdb, blobbiness: -0.3, resolution: 2, isovalue: 12 }`). A generator that writes its outputs itself and makes no files
runs no decoder. A host adds its own with
`register_data_generator`. The schema checks the bundled generators' `params:`, and a host's
when it registers their schema (§14.5).

**Saving.** The app saves data as it loads them: `(data-save PATH FILE [AS])` (below), or a host's
`data_save`, encodes what the state key PATH holds on its data channel and writes it as FILE.
`AS` names the encoder; without it the payload's type picks one:

| encoder | Writes |
|---|---|
| `bytes` | the bytes (a `DataBytes` or a string) as they are |
| `volume` | a `cvc::volume`, in the format FILE's extension names (`.rawiv`, `.mrc`, ...); or a `std::vector<cvc::volume>` as one file's variables, in a format that holds several (`.rawv`) |
| `mesh` | a `cvc::geometry` (a surface, a point set, lines), in the format FILE's extension names (`.off`, `.ply`, `.raw`, ...), as the `mesh` decoder reads it back |
| `point_classes` | `cvc::point_classes` as a `.vgr` |
| `volume_grid_session` | a `cvc::volume_grid_session` as its JSON |
| `contours` | a `cvc::contour_stack` in a one-file format, by FILE's extension: `.cvcc`, `.contour` or `.pcd` (a `.ser` or `.config` writes files beside it, and is refused) |
| `molecule` | a `cvc::mol::molecule` by FILE's extension: `.pdb` (or `.ent`, `.pdb1`), `.pqr`, `.xyzr` or TexMol's `.pts` (mmCIF is read, not written) |
| `f2d` | a `cvc::mol::f2d_molecule` as F2Dock's `.f2d`, as TexMol's F2DGenerator wrote it |
| `f2d_points` | a `cvc::mol::f2d_points` as TexMol's points file |
| `dock_results` | a `cvc::mol::dock_results` as F2Dock's pose table, the rows worst first as F2Dock writes them |
| `dock_input` | a `cvc::mol::dock_input` as F2Dock's `.inp` |

A relative FILE is the calling document's directory's: a mounted document's programs save in its
own, where its `data-load` reads. A sandboxed document granted the verb writes only within its own
directory (a `file:` one's; any other sandboxed document nowhere): a FILE that leaves it is a
`PermissionError`. A document whose directory is a URL (an `https://` one) writes no file. In a
browser the file downloads under its name instead. A host adds encoders with
`register_data_encoder`.

A whole dataset saves as its files: `(data-save-files NAME TARGET [EXPORTS])`, or a host's
`data_save_files`, writes every file the store holds for it at its path, as a directory TARGET, or
one zip when TARGET ends in `.zip` (always a zip download in a browser). A world's bundle saved so
loads again as the same world. EXPORTS adds a world's files for other software under `export/`
(`world::city_bundle_exports`): the terrain as `terrain.glb` (a mesh per surface, at most 1025
samples a side), its heights as a 16-bit grey `heightmap.png` at full size, the north row at the
top, and `heightmap.json` (the size, bounds, spacing, height range and water level). The bundle's
hash leaves `export/` out. So a node that edits data in memory reads and writes no file itself:
a `volume_grid` shows the volume the app loaded, and the app saves the points the grid publishes.

**Scene nodes.** A `source: { data: NAME }` node is an empty group at load. Once its dataset is
ready, the scene draws into it the first of the dataset's `world`, `geometry`, `terrain` or
`volume` that it has (`item:` picks one). An `item:` the dataset does not hold yet draws nothing, and
says nothing, until a program puts it there (`data-put`: a component's result, such as
`tight_cocone`'s `surface`, §6.5). It draws again whenever the dataset's `rev` changes, or
the document's link points at another dataset. What it drew before goes, and so do its bodies:
- a world's items become the node's children, its terrain becomes the node's height field (for
  `ground:`) and wears the dataset's `satellite` image (north at the image's top), and with
  `body:` its items are static bodies in the scene's `physics:` world;
- a mesh or a height field becomes one mesh node;
- a volume becomes a volume node.

A `volren`, a `volume_slice` and a `volume_grid` are no such group: each shows the volume itself and
follows it (docs/roadmap/DATA_FROM_STATE_TREE.md, `node_data.h`). Their source is
`{ data: NAME, item }` (item `volume` by default), `{ state: KEY }` (a program's or a filter's
key) or `{ node: ID, key }` (another node's published volume: `volume`, or a `volume_grid`'s
`grid.volume`). The node keeps where it looks in `<node>.source.volume` (a program may point it
elsewhere) and says in `<node>.source.status` what it waits for, or why it shows nothing. It
publishes the volume it shows as `<node>.volume` (a grid: `grid.volume`), the very pointer the key
held: no copy, so the main scene's volren and a grid's planes over one dataset show one volume, and
both redraw when a new one is put there (`data-put`, below) or the dataset loads again. A volren's
transfer function is seeded once its first volume arrives, since its `isosurfaces:` are values on
that volume's range.
[`volume_shared.ari`](../examples/ariadne/documents/volume_shared.ari) shows the bunny in a volren
and a grid, and smooths it with `volume.filter`.
[`volume_filters.ari`](../examples/ariadne/documents/volume_filters.ari) runs VolumeRover2's four
filters (bilateral, contrast enhancement, anisotropic diffusion, GDTV: `volume.filter`'s `filter`)
on a CT through the `volume_filters` component (§6.5), and puts each result back with `data-put`.
It first puts the CT's volume again under a second item of the same dataset (`original`, no copy),
which a `volume_slice` node with `source: { data: ct, item: original }` draws: the scan before any
filter, beside the filtered one.

**Region and water (`region:`, `water_level:`).** On a data node with `body:` (and on a
`generated_world` node, for `region:`), two props shape the world the physics and the navigator
get from the dataset, which itself stays whole (ARIADNE_WORLDS §18.8):
- `region: [min_x, min_y, max_x, max_y]` (world metres) cuts the dataset's world once: the terrain
  to the samples that cover it, each mesh to the faces whose centre is inside. The bodies, the
  walls at the world's edge (now the region's) and the navigator's grid (`scene.world.grid.*`) all
  follow the one cut. The drawing is not cut.
- `water_level: <m>` is the node's one water knob: below it the world gets a still-water field
  (1000 kg/m^3, from under the lowest ground up to the level; a vehicle in it wades, floats or
  sinks by its own physics), and the navigator's grid has its water at the same level. Without
  it the dataset's own level stands (a version 2 bundle's `water_level`, a made world's
  `water_level_m`); a version 1 bundle such as Austin has none, so no water. A scene `water` node
  over the node runs the water instead.

`tint: satellite` colours each vertex of what it drew other than the terrain (a city's buildings) by
the dataset's aerial image under it, over a grey floor so shaded facades still read (0.3 + 0.7 of the
photo), as the nav demos tinted Austin.

`frame: true` (or `first`) frames the main view's camera on what the node drew, the first time it
draws, and `frame: always` does so each time. It writes the bounds to the camera's `frame` request
(`<prefix>.viewers.main.camera.frame`, "min_x min_y min_z max_x max_y max_z"), which any program
or host can write as well.

**Document logic.**
- `(data-load NAME URI [AS [PATH]])` points `data.NAME` at a new request and starts it. The
  nodes bound to `NAME` keep drawing the old dataset until the new one is ready. A sandboxed
  document granted the verb loads only what its `data:` block may: a URI it may read, in a format
  on the sandbox's list, and what arrives is checked again (ARIADNE_SHELL.md 4.12). Anything else
  is a `PermissionError` at the call.
- `(data-generate NAME GENERATOR [PARAMS])` points `data.NAME` at a made dataset, PARAMS a JSON
  object string: `(data-generate "world" "generated_world" "{\"seed\": 7}")`.
- Both resolve a relative path against the directory of the calling program's document: a mounted
  document's programs use its own, as its `data:` block does. So do `data-save` and
  `data-save-files`.
- `(data-open NAME FILE [AS])` points `data.NAME` at a file the user picked and starts reading it.
  FILE is a handle that `file-dialog` or `file-pick` returned (§5.32, §10.8), or the dict they
  return. The file goes through the same decoders as a fetched one (AS, else by its name: a
  `.rawiv` is `volume`, an `.off` is `mesh`, a `.pdb` is `molecule`, a `.ser` is `contours`,
  ...), so it lands on the state tree as a dataset that the scene's nodes and a data browser
  read. Its `uri` is `picked:N/<name>`, the handle's number and the file's name, never its path.
  The same handle opened twice is one dataset. The file is read a slice at a time. Natively, and
  on a worker thread in a browser build with threads, each slice is waited for off the frame. In
  a browser build without threads, the page's File answers each slice from its event loop, and
  the frames go on meanwhile. `(data-reload NAME)` reads the file again; a file on disk whose size
  changed since it was picked fails (`the file changed since it was picked`). A misused call is an
  error at the call: a handle the app does not hold, or a FILE that is not a handle. A sandboxed
  document granted the verb opens only the formats on the sandbox's list (ARIADNE_SHELL.md
  4.12). It returns the store path.
- `(data-reload NAME)` loads it again (a made dataset is made again from its params).
- `(data-put NAME ITEM VALUE)` puts VALUE, a data object (a `volume.filter` result), as the
  dataset's output ITEM and raises its rev, so every node viewing `NAME` follows it; it returns
  the store path. A `state-data-set` of `data.NAME.ITEM` would make a key under the document's link
  instead. ITEM is one word and not one of the store's own keys (`status`, `rev`, ...). Reloading
  the dataset makes it again from its source.
- `(data-new NAME)` points `data.NAME` at a new, empty dataset held in memory: `ready` at once,
  `rev` 1, no outputs and no source, so `data-reload` does nothing to it. A program fills it with
  `data-put`, which is how a tool's result becomes a dataset of its own, beside its input rather
  than an output of it (arirov, §6.5). Each call makes another, at a store node no request shares
  (`data.new-NAME-N`), and the dataset `data.NAME` named before is left as it was. It returns the
  store path.
- `(data-close NAME)` takes `data.NAME` away: it is no longer one of the program's datasets, and
  every node viewing it draws nothing. A dataset that is the program's own, one `data-new` made or
  a file the user picked (`data-open`), goes from the store too, with its outputs and their
  memory, unless another of the store's entries still names it; a picked file still being read is
  left to finish. A dataset loaded from a URI (`data:`, `data-load`) stays in the store, where
  other documents and hosts share it by its path, and the next load of it is quick. It returns
  `#f` when `NAME` named no dataset, else `#t`.
- `(data-status NAME)` returns its status.
- `(data-files NAME)` lists its file paths.
- `(data-file NAME PATH)` returns one file's bytes, or nil.
- `(data-save PATH FILE [AS])` saves what the state key PATH (relative to the document, a leading
  `/` the root's) holds on its data channel as FILE, through the encoder AS (else the payload's
  type picks one), and returns `#t`; it raises, saying why, when PATH holds nothing, no encoder
  takes it, or the file can't be written.
- `(data-save-files NAME TARGET [EXPORTS])` saves the dataset's files as a directory TARGET, or a
  zip for `TARGET.zip` (in a browser, a zip download), with a world's `export/` files when EXPORTS
  is true, and returns where it wrote; it raises, saying why, when the dataset has no files yet.

**Hosts.** In C++, use `AppRuntime::data_store()`. In Python:
- `pycvc.data_load` and `data_wait` start and wait for a load;
- `data_files` and `data_file` read the files;
- `data_world`, `data_height_field` and `data_geometry` return the objects the scene draws, which
  share their arrays.

So a host reads `"<prefix>.data.city"` and never opens the bundle a second time.

### 5.18 Views of the scene: `type: viewport` and node `tags:`

A `viewport` widget shows the document's scene inside one of its windows, from a camera of its
own. It can show the whole scene, or only some of it, chosen by the scene nodes' `tags:`
(roadmap §9.5). An overview map, a second angle on the same scene, or a debug view of one layer
needs no host code. The `scene_view` component (§6.5) is the widget in a window of its own.

The demos in `examples/ariadne/documents/`: `scene_views.ari` (an overview map and a view whose
layers a menu picks), `viewer_grid.ari` (four cameras on one scene), `viewer_looks.ari` (one scene
drawn four ways), `viewer_scenes.ari` (three scenes from one set of assets),
`viewer_groups.ari` (two tagged groups of one scene) and `orthoslicer.ari` (a slice view down the
axis a switch picks, over three `volume_slice` planes).

```yaml
scene:
  nodes:
    - node: city                  # untagged: drawn in every view
      type: geometry
      source: { file: city.glb }
    - node: agents
      type: geometry
      tags: [sim]
      source: { stream: { handler: agent_glyphs } }
    - node: nav_field
      type: geometry
      tags: [sim, debug]          # in a view that shows sim OR debug
      source: { file: field.vtk }
windows:
  - window: Overview
    id: overview
    pos: [16, 16]
    size: [380, 330]
    children:
      - type: viewport
        view: overview            # its camera: <prefix>.viewers.overview.camera
        show: [sim]               # the untagged nodes, and those tagged sim
        mode: map                 # orbit (the default) | fly | map | track
        width: 360                # logical px; the window's width when unset
        height: 270               # 3/4 of the width when unset
```

| Key | Meaning |
|---|---|
| `view` | The view's name. Its camera is `<prefix>.viewers.<view>.camera`, so `camera_settings` (`args: { viewer: <view> }`) and actions drive it as they do the main one. Defaults to the widget's `id`. |
| `show` | Tags, as a list or one string (`show: "sim debug"`). The view draws the untagged nodes and the nodes that carry one of these tags. When unset, it draws every tag. |
| `hide` | Tags the view leaves out, whatever `show` says. |
| `bind` | A state key whose value is the tag list to show (space- or comma-separated), read every frame. Use it for a layers menu: a widget writes the key, and the view follows. |
| `mode` | Its own camera's mode: `orbit` (the default), `fly`, `map` (top-down, framed on what the view shows), `track` with `track: <node id>`, or `slice` (straight down one axis, below). (`camera: map` and the other mode names still mean the mode.) |
| `axis` | With `mode: slice`, the axis it looks down: `x`, `y` or `z`, or a view's name, `xy` (z), `xz` (y) or `zy` (x). `axis: { bind: <key> }` reads it from a state key every frame, so one view follows a switch. Defaults to `z`. |
| `camera` | Draw from a named camera instead of its own: one the scene declares (`scene: cameras:`, below), or `main`, the main view's. |
| `scene` | The scene it shows: a `scenes:` entry's name (below). Unset (or `""`): the document's `scene:`. |
| `shadows` | `true` (the default) draws the scene's shadows from the maps the scene's own renderer bakes. `own` bakes maps of its own from what this view draws, so a node it leaves out casts nothing there and a node the main view leaves out still casts; it costs one more bake. `false` draws none. |
| `chrome` | `false` leaves out the scene's grid, axes and bounding box. Defaults to `true`. |
| `clear_color` | `[r, g, b]` in 0..1, what the view clears to (one colour, never the scene's gradient). Defaults to the main view's background. (`background:` on a widget is the §5.12 backdrop key.) |
| `azimuth`, `elevation`, `zoom` | Where its own orbit camera starts once the view is framed: the orbit's azimuth and elevation in degrees, and a zoom factor on the framed distance (2 is twice as close). |
| `position`, `target`, `up`, `fov`, `near`, `far`, `orthographic`, `height` | Its own camera's authored viewpoint and lens, as a named camera's (Cameras, below). |
| `override` | Per-view restyling, and moving, turning or scaling, below. |
| `caption` | A label in the view's top-left corner. |
| `input` | `false` makes the view ignore the mouse. Otherwise a drag orbits its camera (the middle or right button pans), the wheel zooms, and a double-click puts the camera back where it started. `pick` makes the left button pick instead of orbiting (below); the middle and right buttons still pan, and the wheel still zooms. The view is outlined while the pointer is over it. |
| `pick` | With `input: pick`, the state key a pick writes under (bound like `bind:`). Defaults to `viewers.<view>.pick`. |
| `on_pick` | With `input: pick`, an action run on each pick (a program, or a bare name for a host handler), with an `event` dict of the same fields. The picked node's own `on_pick:` (below) runs as well. |
| `pointer` | A state key (bound like `bind:`) the view writes a pick's fields under, with `phase` `hover` and `button` 0, whenever the pointer moves over it with no button down: a probe that follows the pointer. In an orbit view each move costs a cell pick. |
| `refresh_hz` | Draw the scene at most this many times a second, and show the last picture in between (below). `0` or unset: every frame. |
| `width`, `height` | Its size in logical px. `width` unset is the room across; `height` unset is 3/4 of the width. |
| `fill` | `true` makes it as wide as the room across and as tall as the room left below it in its window. A share, `"N%"` or a number between 0 and 1, makes it that share of the room below, so views stacked in a window share its height: the first `fill: 50%`, the last `fill: true` (the `volume_grid` component's slice view and 3D view, §6.5). In a grid's cell (§5.3) the room is the cell's across and the window's below. A window that fits its content has no room to share: there a filling view is its `width` by `height`, the size the window opens at, and once the user resizes the window the view follows it. |

**Where its keys resolve.** `pick:` (and its default), `pointer:` and `axis: { bind }` resolve as
`bind:` does: in the scope the widget sits in, the document's prefix or a `load:`ed module's
`includes.<as>` (§6.3), and a leading `/` means the root. So a module's view writes its picks
inside the module's sandbox, where the module's own widgets and programs read them. A view of a
`scenes:` entry (below) keeps them under that scene's `scenes.<id>` in that scope. The view's
camera is not one of these: it stays under the scene's own prefix (`<prefix>.viewers.<view>.camera`,
or `<prefix>.scenes.<id>.viewers.<view>.camera`) wherever the widget sits, one camera per view
name. (`cvcgl_ariadne_pick`.)

**Picking.** In an `input: pick` view, the left button picks what the view draws: a press, each
move while it is held, and the release. Each pick tests the scene's nodes as this view draws them
(an override's restyled copy counts as its node; the grid, axes and bounds never do). It writes,
under the `pick:` key:

- `x`, `y`, `z`: the world point it hit, empty for a miss;
- `hit`: `1` or `0`;
- `node`: the id of the node it hit;
- `i`, `j`, `k` and `value`: on a `volume_slice` node, the voxel the point lies in and its value
  (empty elsewhere), and `axis` (`x`, `y` or `z`), the axis that slice looks down;
- `tags`: the node's own `tags:`, space-separated (in a context menu's `event`, a list,
  §5.30);
- on a `molecule` node (§5.4), the atom: `atom`, `serial`, `name`, `element`, `residue`,
  `residue_seq`, `chain`, `model`, `b_factor`, `hetero` and `structure` (written only on a hit
  there: check `node`);
- `button` (`1`), `mods` (`shift`, `ctrl`, `alt`, `super`, comma-separated), `phase` (`down`,
  `drag` or `up`) and `view`. The mods are ImGui's, so on a Mac `ctrl` is Cmd, the shortcut key,
  and `super` is Control. VTK's own window reports both keys as one flag, which is `ctrl`;
- `seq` last: one more on each pick, so a watcher sees two identical clicks.

`on_pick:` then runs with those fields in `event`. `(get-attr event "node")` is the node, for
example, so a tool such as a spawn-point editor is a program. A host can ask for the same hit test
at any point with `SceneViews::pick(view, x, y, hit)`. A terrain, a generated world and a body are
nodes like any other, so a click on the ground gives a point on it. (`cvcgl_ariadne_pick`.)

**A node's own `on_pick:`.** A node can carry an `on_pick:` (§5.4), so the scene says what a
click on each thing does and the view need not sort picks by node:

- **Which node's.** A press runs the `on_pick:` of the node it hits or, when that node has none,
  of its nearest ancestor that has one: a group's handler covers its children, and a child's own
  replaces it. A press that hits no such node runs none. In a slice view a press past the
  volume's edge lands on the plane, not on the node.
- **The press is the node's.** The node a press lands on keeps it: its `on_pick:` runs again on
  each `drag` and on the `up`, wherever they land, with the same fields. `node` and `hit` say what
  is under the pointer then, and `x`, `y` and `z` where, so a program can drag what it picked.
- **Scope.** It runs in the document's scope, as `on_key:` does (§6.3): its keys resolve against
  the document's prefix and it calls the document's functions, wherever the viewport sits, a
  `load:`ed module's included.
- **With the view's.** The view's own `on_pick:` runs too, in the view's scope. The two are
  separate programs, so neither waits for the other: do not count on which runs first.
  `SceneViews::pick` reports the node's in `PickHit::on_pick`.

(`cvcgl_ariadne_node_pick`.)

**Slice views.** `mode: slice` is a parallel view straight down one axis with no rotation
(`CameraController::Mode::Slice`): the plane a `volume_slice` node (§5.4) lies in, with the
screen's axes VolumeGridRover's — down z, x right and y up (its XY view); down y, x right and z up
(XZ); down x, z right and y up (ZY). A drag pans (any button that does not pick), the wheel zooms
about the pointer, and a double-click (without `input: pick`) frames the view again. The view is
framed on the `volume_slice` nodes on its axis that it shows, and it leaves out those on the other
two axes, overlays and all: seen edge-on, each would only draw a line across its own. Its camera
keeps its pose under `<prefix>.viewers.<view>.camera.slice.*` (`axis`, `center.{x,y,z}`, `scale`).

```yaml
- type: viewport
  view: slicer
  mode: slice
  axis: { bind: grid.view }        # xy | xz | zy, written by a switch
  input: pick
  pick: grid.pick
```

A pick in a slice view meets the plane of the nearest `volume_slice` node on its axis exactly,
not a cell under a tolerance, and an overlay drawn on top of the plane does not get in the way. It
writes `i`, `j`, `k` and `value` with `x`, `y`, `z`; past the volume's edge it still writes the
point on the plane (`x`, `y`, `z`), with `hit` 0 and no voxel, so a drag keeps reporting. In any
other view a pick that lands on a `volume_slice` node writes its voxel too. (`cvcgl_ariadne_slice_view`,
`cvcgl_camera_slice`.)

**Refresh rate.** A view draws the scene a second time, every frame: a mirror of the main view
draws every node again, with its own camera, so a map beside a busy scene can cost as much as the
scene. `refresh_hz: 5` draws it at most five times a second; the frames in between show its last
picture, which stays in the view's texture (*How it draws*, below; `Viewport::setRefreshHz`).
Moving or scrolling the view shows the same picture elsewhere and does not draw it. It draws at
once, whatever the rate:

- when it changes size, or is shown again;
- when its `show`, `hide`, `chrome`, `camera`, `shadows`, `override` or starting camera change;
- while the pointer drags, wheels or picks in it, and for three frames after, so what a pick
  changed shows without waiting.

Picks test the scene as it is, not the last picture. (`cvcgl_viewport_refresh`,
`cvcgl_ariadne_pick`.)

**Tags.** A node's `tags:` hold for its whole subtree, so a tagged child under a tagged parent is
drawn only where both are allowed: the parent's tags take the child out of a view that rules them
out. An untagged node is in every view, so content meant for the main view only needs a tag of its
own that the other views leave out (`hide: [main_only]`). The main view always draws every node. A
node hidden with `visible:` is gone from every view, and so is everything under it: its children,
the ones a `source: { data }` node draws when its dataset arrives included, keep their own flags
but draw only while every ancestor is visible. A `generated_world` node's meshes and water beside
it follow it too. A custom node type may tag the parts it makes on top of the node's own tags: a
`mesh_lab` node's skeleton children are tagged `skeleton`, and its own surface `surface`, that
tag covering the surface alone, not the children under it (§5.4). So `show: [skeleton]` shows an
untagged mesh_lab's skeleton without its surface, and `hide: [surface]` drops every mesh_lab's
surface and keeps its skeleton. A view with a `show:` list that names neither leaves a mesh_lab
out, as it would any tagged node. A view that names tags to show is framed on the nodes it lets
in, so it waits until one of them has bounds: `show: [skeleton]` is framed on the skeleton once
the run has made one, not on what else the view held before.

**Overrides.** `override:` restyles nodes in one view only. Each entry names a node id, a tag, or
`"*"` (everything), and sets any of `drawstyle` (`surface`, `wireframe`, `points`), `opacity`,
`color`, `line_width` and `point_size` (`material: { color, opacity }` spells the same fields), and
on a volume `transfer_function` (*Volumes in views*, below).
What an entry does not set stays as the node has it, its own `material: { opacity }` included
(§5.4), so a node see-through in the main view is see-through in every view unless an entry sets
its `opacity`. An entry covers the named node's subtree, and the entries apply in order, each adding
to the ones before it field by field:

```yaml
- type: viewport
  view: xray
  override:
    "*": { opacity: 0.5 }                                  # everything half see-through,
    buildings: { opacity: 0.15 }                           # the buildings more so,
    sim: { color: [1.0, 0.9, 0.15], opacity: 1.0 }         # and the agents solid yellow
```

An entry with `mode: replace` starts over from the node's own look: the entries before it no longer
apply to the nodes it covers (`"*"`'s included), and the ones after it add to it as usual.

An entry's `transform: { position, rotation, scale }` moves, turns and scales what it covers in
that view, spelled and composed as a node's `transform:` is (§5.4, Transforms: rotation in
degrees, x then y then z; `scale` one number or three, along the node's own axes).
It applies in the frame of the node the entry names, so `pack: { transform: { scale: 2 } }` draws
the group `pack` twice its size about its own origin, children and all. A tag entry applies in each
tagged node's frame, and `"*"` in world space. Transforms from several entries compose in order.
The main view and every other view keep the node where it is.

```yaml
- type: viewport
  view: exploded
  override:
    "*": { opacity: 0.5 }
    roof: { transform: { position: [0, 0, 6] } }                  # lifted off the house
    agents: { transform: { scale: 3 } }                           # each node tagged agents, 3x
    ground: { mode: replace, material: { color: [0.2, 0.2, 0.2] } }  # opaque: "*" no longer applies
```

A restyled actor is drawn in that view by a twin: a second `vtkActor` with its own `vtkProperty`
over the node's own mapper. The geometry, the shader replacements and the texture are shared, not
copied. The twin follows the node's transform, visibility and material every frame, so a node that
moves, changes colour or swaps LOD rung keeps its override.

**Volumes in views.** An override entry that covers a volume node, of any of the three kinds,
restyles it in that view only:

| Field | On a volume |
|---|---|
| `transfer_function` | the view's own transfer function: `preset:` and the `cvc::tf::model` keys, as a volume node's `transfer_function:` takes them (§5.4), its `auto` domain over the node's data range; or `{ bind: <key> }`, the model string at that state key (resolved as the view's other binds are), read every frame, so a `tf_editor` bound to the key drives one view's look. Nothing at the key, or a malformed model: the node's own |
| `color` | every colour point replaced by this colour, the opacity kept: the volume in one hue |
| `opacity` | every opacity point scaled |
| `transform` | moves a `type: volume` or `volslice` node, as it moves a mesh; a `volren` node stays where it is |

They apply in that order: the view's transfer function (the node's own when the entries set none),
then `color`, then `opacity`. `drawstyle`, `line_width` and `point_size` mean nothing to a volume:
the view logs one warning per entry that sets one over a volume, and ignores it. The main view and
every other view keep the node's own look, and the node's transfer function is never touched.

```yaml
- type: viewport
  view: hot
  camera: main
  override:
    "*": { transfer_function: { preset: hot } }      # every volume through the hot preset
- type: viewport
  view: edited
  override:
    ct: { transfer_function: { bind: views.ct_tf } } # a tf_editor bound to views.ct_tf drives it
    bones: { color: [1.0, 0.9, 0.6], opacity: 0.5 }  # one hue, half as dense
```

How each kind does it:

- A `type: volume` node (VTK's GPU raycaster) is drawn in a restyled or moved view by a stand-in, a
  `vtkVolume` with its own property (the node's, restyled) and the node's shader. With cvcpkg's VTK
  9.5.0+cvc.8 or later (`vtkGPUVolumeRayCastMapper::TransferFunctionsPerProperty`, which cvcGL turns
  on for a node's mapper once a view draws a stand-in of it) the node's own mapper draws every
  stand-in: it uploads the volume once and keeps each property's transfer-function tables. With an
  older VTK a GPU volume mapper keeps one record, for the volume it drew last, and uploads its
  volume again whenever another `vtkVolume` draws it, so a restyled stand-in has a mapper of its
  own, which holds a second copy of the volume on the GPU (and a moved, unrestyled stand-in over the
  node's mapper uploads the volume at every draw).
- A `volslice` node's slices face the camera they were swept for. A view from a camera of its own
  draws slices of its own, swept for its camera, over the node's shaders and volume texture
  (`VolSliceNode::viewProp`), with uniforms of its own: the eye and view direction a sample shader
  reads (`volsliceEye`, `volsliceView`), the slab growth and the opacity correction's exponent, so a
  sample shader lit by the eye is lit right in every view. A restyled view, `camera: main` too,
  draws slices of its own with a 256-entry transfer-function texture of its own, built from the
  node's transfer function with the view's look applied and rebuilt when either changes; the volume
  texture, the large one, stays the node's. A `camera: main` view that restyles nothing draws the
  node's own slices.
A `volren` node draws in every view, `camera: main` ones too. Its picture is raycast for one camera
at one size, so each view raycasts the volume for its own camera at its own size times
`volren.resolution_scale` (`VolRenNode::viewProp`), and draws it on a quad of its own, depth-tested
against what the view draws with that camera's near and far. A view raycasts again only when its
camera or size, the node's transform or clip planes, or the node's settings change (every frame it
draws, with `volren.continuous`), never while it is hidden, and no more often than it draws, so a
view with `refresh_hz` raycasts at most that many times a second. Each view that shows the node
costs a raycast of its own at its raster: a 360 x 270 view at the default scale of 0.5 casts
180 x 135 rays each time, beside the main view's. The jobs share the node's raycaster and take turns
on its worker thread (or, with no threads, in a slice of each frame), so views add latency rather
than threads; on CUDA they share the device and
the volume uploaded to it once, and a volume's shadow maps are built once for all of them. A view
draws the scene without the volume until its first raycast lands. A restyled view's raycast takes
the node's settings with its look applied to each volume's transfer function (the view's own
transfer function lowered over that volume's range, its isocontours becoming the volume's
isosurfaces as the node's `tf_binding` lowers them; then the colour, the isosurfaces' too; then the
opacity, the isosurfaces' too), and raycasts again when the look changes. The volume is the node's;
nothing is copied. Shadow maps depend on the opacity, so a node with shadows rebuilds them for each
look it raycasts with.
`examples/ariadne/documents/viewer_looks.ari` draws one scene four ways: wireframe, X-ray, a plan of
one layer, and a clay model. `viewer_grid.ari` is four independent cameras on one scene.

**Cameras.** A view's camera is its own unless it names one. `scene: cameras:` declares named
cameras, each at `<prefix>.viewers.<id>.camera`, with the same `mode`, `track`, `azimuth`,
`elevation` and `zoom` keys, and the viewpoint keys below. Every viewport with `camera: <id>` draws from that camera, so a drag,
the wheel or a double-click in any of them moves all of them, whatever each one shows or restyles.
`camera: main` follows the main view's camera, and moves it.

```yaml
scene:
  cameras:
    - camera: plaza
      azimuth: -60
      elevation: 30
      zoom: 1.3
windows:
  - window: Looks
    children:
      - { type: viewport, view: wire, camera: plaza, override: { "*": { drawstyle: wireframe } } }
      - { type: viewport, view: xray, camera: plaza, override: { buildings: { opacity: 0.2 } } }
```

A named camera is framed on the whole scene the first time a view shows it, and its near and far
planes span the whole scene. Named cameras and views share the `viewers.*` names, so give them
different ones.

**Authored viewpoints.** A camera can also say exactly where it looks from, and with what lens. A
named camera, a viewport's own camera and the main view take these keys. The main view takes them
from a `cameras:` entry named `main`. That entry is not a named camera of its own: `camera: main`
on a viewport still follows the main view, which now starts there.

```yaml
scene:
  cameras:
    - camera: main               # where the main view starts
      position: [12, -9, 7]
      target: [1, 1, 0]
      fov: 35
      near: 0.25
      far: 400
    - camera: plan
      orthographic: true
      position: [5, -20, 30]
      target: [0, 0, 0]
      height: 16                 # the view is 16 tall at the target
```

- **`position` and `target`**, `[x, y, z]` in world coordinates: the eye and the point it looks at.
  Together they replace `azimuth`, `elevation` and `zoom`. A `target` alone turns the framed view
  to look at it, from the same angle and distance, so `azimuth`, `elevation` and `zoom` still
  apply. A `position` alone looks from there at what the view framed. The pose is the orbit's own,
  so a drag or the wheel goes on from it; the orbit's elevation stays within 89 degrees, so a
  camera straight above its target sits just off vertical. With `mode: fly` the eye stands at
  `position` facing `target`.
- **`up`**, `[x, y, z]`: the world's up axis the camera turns about (`+z` by default; the scene is
  z-up).
- **`fov`**: the vertical field of view in degrees (VTK's 30 when unset).
- **`near` and `far`**: fixed clipping distances. Unset, they are fitted to what the view draws
  every frame.
- **`orthographic: true`**: a parallel projection in `orbit`, `fly` and `track`, as tall at the
  target as the field of view is, so the wheel still zooms it. `height` sets that height at the
  start; the eye slides along its line of sight to make it so, which a parallel view does not
  show. `map` and `slice` are parallel anyway.

`mode: map` and `mode: slice` take `near` and `far` but frame themselves otherwise.
(`cvcgl_ariadne_viewpoints`, `cvcgl_camera_viewpoint`.)

**Shadows.** When the scene casts shadows (`shadows: { enabled: true }`), every view draws them. A
view does not bake shadow maps of its own: it reads the ones the main view bakes
(`SceneGraph::makeShadowReceiverPass`). They are in light space, so they hold from any camera. A
view that leaves part of the scene out can bake its own instead (`shadows: own`,
`SceneGraph::makeShadowPasses`). A twin a `transform:` moves casts where the node is in shared maps,
and where the twin is in its view's own (`shadows: own`).

**Assets.** `assets:` names meshes, each a node's `source:` and `fit:`, that any node in any of the
document's scenes draws with `source: { asset: <id> }`. Each asset is read and fitted once. Every
node on it shares its geometry's buffers (`cvc::geometry` is copy-on-write), and the VTK arrays
built from them too: the asset's first node builds its points, cells, normals and texture
coordinates, and the others draw from the same arrays (`GeometryNode::shareArraysFrom`), so VTK
uploads them to the GPU once. A node that writes into its points or normals in place
(`updateVertices`, `updateNormals`) first gets arrays of its own; the others keep the shared ones.
Each node keeps its own transform, material, colours, tags and VTK actor.

```yaml
assets:
  bunny: { source: { file: stanford.bunny }, fit: { height: 4, up: y } }
  pillar: { source: { box: { size: [1.2, 1.2, 6] } } }
scene:
  nodes:
    - { node: statue, type: geometry, source: { asset: bunny } }
    - { node: post, type: geometry, source: { asset: pillar }, transform: { position: [7, 7, 3] } }
```

**Prototypes.** `prototypes:` names whole nodes, their children, materials and the rest, that a node
in any of the document's scenes stands in for with `use: <name>`, as VRML/X3D's DEF/USE and USD's
prototypes do. Assets share a mesh; a prototype shares a node tree.

```yaml
prototypes:
  streetlamp:
    type: group
    args: { switch: lamps.on }            # defaults for the {name} tokens below
    children:
      - node: pole
        source: { box: { size: [0.2, 0.2, 5] } }
        transform: { position: [0, 0, 2.5] }
        material: { color: [0.25, 0.25, 0.27] }
      - node: lamp
        source: { sphere: 0.4 }
        transform: { position: [0, 0, 5.2] }
        material: { color: [1.0, 0.9, 0.6] }
        visible: "{switch}"               # quoted: an unquoted {switch} is a YAML map
scene:
  nodes:
    - { node: lamp_a, use: streetlamp, transform: { position: [0, 0, 0] } }
    - node: lamp_b
      use: streetlamp
      args: { switch: lamps.north }       # its own switch
      transform: { position: [12, 0, 0], rotation: [0, 0, 90] }
      tags: [north]
```

- **The instance** is the prototype's node with the using node's keys over it. Each key the
  using node gives replaces the prototype's: its id, `transform:`, `tags:`, `visible:`, `repeat:`,
  a `source:` of its own. `material:` is the exception, merged key by key, so `material: { color }`
  recolours an instance and keeps the rest; and `children:` it gives come after the prototype's.
- **Args.** `{name}` tokens in the prototype's values are filled in from its own `args:` (the
  defaults), then the using node's `args:`, as a unit's are (§6.1). An arg is a string, so it
  fills in a value, not a list or a map. A token neither gives stays as written, so a `{i}`
  reaches `repeat:`: `use:` on a `repeat:` node makes a copy of the instance per index.
- **Shared meshes.** Each part of a prototype that draws a file, a URI or a primitive is read and
  fitted once for all its instances, and drawn from one set of GPU buffers, as an asset's nodes
  are. Not shared: a part whose source or fit has a `{name}` token (each instance may differ), and
  a part with a `body:` or a `world:` (physics takes a primitive's shape from its source).
- **Each instance is its own node**, with its own state under its id (`graphics.root.children.lamp_a`,
  and its parts under it), its own transform, material and tags, so a script moves or recolours
  one instance and not the others.
- **Nesting.** A prototype's nodes may `use:` other prototypes. A prototype within itself, at any
  depth, is not expanded, with a warning, and so is a name no prototype has. Each `use:` is a
  level of the document's nesting, and so is each node (§6.7): a scene nests at most 256 levels.
- **The schema** (§14) checks a using node as it is written, its `use:` and `args:` with its other
  keys. A prototype's values may hold tokens its instances fill in, so where it is declared only
  its `args:` are checked; each expansion is checked as a node, its args filled in (once for each
  set of args, its problems placed in the prototype, with the context `use <prototype>`), and
  `validate_*` checks each prototype with the args it declares.

**Scenes.** `scenes:` declares scenes of their own beside the document's `scene:`. Each entry takes
the keys `scene:` does: nodes, lights, shadows, background, chrome, cameras. A viewport shows one
with `scene: <id>`, from its own camera or a named camera that scene declares. Each scene is a
SceneGraph of its own, under state `<prefix>.scenes.<id>`, so its nodes are at
`scenes.<id>.graphics.root.children.<node>`. Its nodes' `visible:` binds and the widgets share the
document's prefix. It gets a viewport of its own (`scene.<id>`), never shown, which holds its
lights, background and shadow chain; the views of it mirror that viewport. While its shadows are on
and one of its views shows, that viewport draws one pixel, into a texture of its own that nothing
shows, so its maps are baked. While none shows, nothing bakes them. On the first frame one shows again, they are
baked for whatever moved meanwhile, whatever the scene's `update_interval`, so a view never draws
stale maps. A document may have only `scenes:`, and then the main view is empty.
`examples/ariadne/documents/viewer_scenes.ari` has three scenes (day, night, a studio) built from
the same assets.

**Scenes of mounted documents.** A document mounted with `load:` (§6.3) or in a `mounts:` slot
(§6.8) keeps its scene ([ARIADNE_SHELL.md](roadmap/ARIADNE_SHELL.md) 4.3). The host realizes it as
a SceneGraph of its own at the mount's sub-prefix: its nodes at
`<sub>.graphics.root.children.<node>`, its physics at `<sub>.physics`, its `scenes:` at
`<sub>.scenes.<id>`, its camera at `<sub>.viewers.main.camera`, every bind in it resolved under the
sub-prefix, as when it runs alone. Its own viewports (in its own windows) show its scene and its
`scenes:`, as alone. Its scene window shows it: a window in the mount's tree, titled by its name,
in which the scene's own renderer (its lights, its background, its shadows, its `volren` nodes)
draws into the window's texture. A viewport anywhere else shows it with
`scene: { mount: <as> }`, the document mounted as `<as>` in the viewport's scope: a further view,
which mirrors the scene's own viewport, its camera `<sub>.viewers.<view>.camera`. Views of a
mounted scene are named after the mount, so two documents' views of one name never meet.
`fill: true` makes a viewport as wide and as tall as the rest of its window (the scene window's
does), and `fill: 50%` half as tall, so views stacked in a window share it (the table above).

Only cvcGL's windowed host draws a mounted document's scene. `ari` on FTXUI or tvision has no scene
adapter (no `gl.scene`): a `mounts:` slot there refuses a document with a scene, and a `load:`'s
scene is not drawn, with a warning. arigl's terminal scene (TerminalScene, `arigl --terminal`) has
`gl.scene` but draws only the document's own scene (`SceneAdapter::draws_mounts` is false): a
`mounts:` slot there refuses a document with a scene too, naming that, a `load:`'s scene is not
drawn, with a warning, and the main view shows no application's scene. On either host a document
that lists `{name: gl.scene, optional: true}` in its `requires:` (it works without its scene) is
not refused: it opens without the scene, as a `load:` runs. So an application that travels as a
link opens in the terminal too (ARIADNE_SHELL.md 4.12, SH15). Either way the mount's scene
window stays hidden (`<sub>.ariadne.scene` stays 0), and the Windows menu does not list it. Its
world still runs (ARIADNE_WORLDS.md section 14, "Headless first"), as the document's own does on
such a host: on a clock of its own at its sub-prefix, held while it holds in the background.

**Groups in one scene.** Where the "scenes" should share the lights and the shadows, make them
tagged groups of one scene. `main_view: { show: [...], hide: [...] }` in `scene:` picks the groups
the main view draws, as a viewport's `show:` / `hide:` do, and the main camera is framed on them.
The props of the groups the main view leaves out come out of the main renderer for the length of
its draw, so the views, which mirror it, still have them. They cast no shadow in the main view's
maps either, so a view that shows them uses `shadows: own`.
`examples/ariadne/documents/viewer_groups.ari` shows a courtyard in the main view and a gallery in
a viewport.

**How it draws.** Each view is a mirror viewport of the main one
(`ViewportManager::addMirrorViewport`). It draws the same props, the same geometry, from its own
camera, less the props of the nodes it leaves out and with its twins in place of the props it restyles
(`Viewport::setMirrorFilter`).

It draws into a texture of its own, the size of the widget in framebuffer pixels
(`Viewport::setTextureSize`), and the widget draws that texture as an image in its window. So the
window stacks, clips and scrolls the view as it does any of its content:

- a window in front of the view's window covers the view, and the view covers a window behind its
  own;
- a window too small for the view cuts it off, and scrolling moves it; the picture keeps its size
  and its camera's aspect either way;
- later content in the same window draws over it, as over any image (a long `caption:` of one view
  is covered by the view beside it).

The view is drawn in the window's render, after the widget has placed it, at the window's
multisampling, and resolved as the window's own pixels are. It shows in the same frame as its
widget, the first frame included, and it is hidden on any frame its widget is not drawn: a closed
or collapsed window, another tab, scrolled out of sight. A pick, a pointer probe or a wheel at a
point on screen lands in the view's texture (`Viewport::windowToRenderer`). The main view is still
drawn into the window's own frame, under all of the UI.

What it costs: drawing the scene again, as before, and one resolve of the view's pixels each time
it draws. A mirror's props are re-synced from its source only when what it draws changes
(`syncMirrorProps`), which leaves the view examples cheaper per frame than when the views drew into
the window. `cvcgl_ari_frame_bench doc.ari` measures what a document's frame costs offscreen.

Every AriRuntime host (arigl, arigl-web, pycvc_gl) has the widget. A terminal backend shows its
placeholder. A new document removes the last one's views. (`cvcgl_ariadne_view_stacking`,
`cvcgl_ariadne_views`.)

Limits:
- A volume takes `transfer_function`, `color`, `opacity` and (but for `volren`) `transform`, and
  no `drawstyle`, `line_width` or `point_size`. A `volren` node does not move in a view. A restyled
  `type: volume` node costs a second copy of its volume on the GPU with a VTK older than cvcpkg's
  9.5.0+cvc.8 (*Volumes in views*).
- A view's shadows come from the main view's maps, unless it bakes its own. A node a view leaves
  out still casts its shadow there, and with `shadows: { focus: camera }` the maps follow the main
  camera, not the view's.
- A view's texture is no larger than the window: a widget larger than the window draws at the
  window's size and is stretched.
- Each view, and the main view, draws with its own lights only with cvcpkg's VTK 9.5.0+cvc.7 or
  later (`vtkOpenGLRenderer::UpdateLightingUniformsEveryRender`, which cvcGL turns on for every
  renderer of a window that has a view).
  VTK keeps the light uniforms on the shader program, which the window's renderers share, with
  only the time they were set. So with an older VTK, a prop the main view and a view both draw
  can be lit, in one of them, with the other's lights.

### 5.19 Clickable groups: `on_click:` on a group, `hover: highlight`

A group with an `on_click:`, `on_hover:` or `on_hover_end:`, or with `hover: highlight`, is one
item over its whole area. A feed's card opens its post wherever it is clicked:

```yaml
- type: group
  repeat: (state-get "feed.items")
  hover: highlight                          # lit while the pointer is over it
  on_click: (state-set "view.post" "{i}")
  on_hover_end: (state-set "feed.peek" "")
  tooltip: Open the post
  children:
    - text: ""
      bind: feed.items.{i}.text
    - image: ""
      bind: feed.items.{i}.media.0.url
      on_click: (state-set "view.picture" "{i}")   # the picture's own: not the card's
    - button: Like
      on: (state-set "feed.items.{i}.liked" "1")  # the button's too
```

- A click on the group's text, pictures or empty space is the group's. A widget inside it that
  takes clicks itself keeps them: a button, a checkbox, a field, or a widget with an `on_click:` of
  its own. The innermost one wins, so a clickable group inside another keeps its clicks.
- `on_hover:` runs every frame the pointer is over any part of the group, the widgets in it
  included. `on_hover_end:` runs once when the pointer leaves, or when the widget stops being drawn.
  It has no `event`. `on_hover_end:` works on any widget, not only a group.
- A `tooltip:` shows over the whole group. In the `event` of `on_click:` and `on_hover:`, `x` and
  `y` are measured from the group's top-left.
- **ImGui** (arigl, the browser page): a click is a tap. It must be released over the group, and the
  pointer must not have moved further than ImGui's drag threshold, so a finger scrolling a feed
  opens nothing. A widget's own `on_click:` (a picture's, a video's, a text's) is a tap the same
  way: the press alone runs nothing, so a finger that lands on a feed's picture to scroll it
  scrolls, and the picture's `on_click:` runs only for a tap that went down and came up on it. The group's area is as wide as the room it has (a card's whole row), however
  narrow its content. `hover: highlight` fills that area under the content with the header-hover
  colour, or the header-active colour while it is pressed.
- **Terminals** (FTXUI, tvision): a group with `on_click:` takes keyboard focus. Tab reaches it
  before the widgets inside it, and Enter or Space fires it. A left click fires it and focuses it.
  It has a one-column gutter on its left:
  - `▌` and a grey background while it has focus;
  - `│` while the pointer is over it, with `hover: highlight`;
  - blank otherwise.

  On a terminal with no block glyphs (the Linux console, `dumb`, `vt*`) the marks are `>` and
  `|`. A monochrome terminal gets no grey. The gutter column is always there, so focus never shifts
  the layout. A focused group scrolls into view like any focused widget.
- `(has? "ui.group_click")` holds where the backend does all this (ImGui, FTXUI, tvision). On
  another backend, a group's `on_click:` is still its last widget's.
- In a `repeat:`, `{i}` reaches the group's handlers (§6.5). `ariadne_ftxui_test`'s
  `GroupClick*` and `GroupHover*` tests drive a repeated card list by mouse and keyboard, and
  `cvcgl_imgui_group_click` taps, drags and hovers one through ImGui's own input.

### 5.20 Rich text: `runs:` on a `text:`

A `text:` with `runs:` is a paragraph of runs: plain, bold, italic or code text, and links. It
wraps to the width it has, and a link runs a program when it is activated: clicked, tapped, or
Enter on it in a terminal. A post's text with its mentions, hashtags and URLs is the case it is
made for:

```yaml
- text: ""
  runs:                                  # a list written here
    - "Shipped "
    - {text: "v2", style: bold}
    - " -- see "
    - {text: "the notes", href: "https://example.org/notes", tooltip: "Release notes"}
    - " or "
    - {text: "Retry", on_click: (state-set "job.retry" "1")}
  on_link: (state-set "view.open" (get-attr event "href"))
- text: ""
  repeat: (state-get "feed.items")
  runs: feed.items.{i}.runs              # a state path holding a list of runs, as a client writes one
  emoji: feed.items.{i}.emoji            # :name:s in the runs, as for a plain text: (§5.11)
  on_link: (state-set "view.open" (get-attr event "href"))
  max_lines: 3                           # three lines at most, the last ending in "…"
  size: 560                              # px: the widest it wraps at
```

- **A run** is a string (plain text), or a map:
  - `text:` the run's text. A `\n` in it ends its line.
  - `style:` words among `bold`, `italic` and `code` (`"bold italic"`); `plain`, or none, is
    plain. A word a host doesn't know is skipped, so a style a later host draws still shows here.
  - `href:` makes the run a link, and is what `on_link:` reads. It is the document's own string: a
    URL, a path such as `/user/ada`, or a key. Nothing opens it: the document decides.
  - `on_click:` (an event name or a program) makes the run a link that runs it, in place of
    `on_link:`. Only in a list written in the document.
  - `tooltip:` what hovering the link shows (in a terminal, focusing it), else its `href`.
- **Where the runs come from.** `runs:` is a list written in the document; or a state path, which
  holds a list as `state-set-tree` writes one (its elements `0`, `1`, … each a string, or a map of
  `text` / `style` / `href` / `tooltip`; a key with no elements, an empty list's `0` included,
  holds none); or an expression (`(...)`) giving a list of strings and dicts, a lone string or
  dict being one run. Runs from state or an expression are data: their links take
  `on_link:`, and an `on_click` among them is never run, so text that came from the network can't
  carry a program. At most 4096 runs and 256 KiB of text are drawn; the rest is left out.
- **`on_link:`** (an event name or a program) runs when a link with no `on_click:` of its own is
  activated, with `event.href`, `event.text`, `event.index` (the run's place in the list) and
  `event.link` (the link's, counting links only). A link activated with no handler warns once.
- **A click on a link is the link's**, not the text's own `on_click:` nor a clickable group's
  around it (§5.19): a card whose body has links opens its post on a click anywhere but a link.
  The paragraph is one item for its own `on_click:`, hover and `tooltip:`.
- **The width.** A paragraph wraps at a space between two words, never inside a word (a bold
  word glued to plain text is one word), and cuts a word wider than a whole line between two
  characters. It is as wide as its line: a window's width, a grid cell's, less what is beside it.
  In a window whose width fits its content (no `size:`, §5.8, or an `auto` width), it is as wide
  as its longest line, up to the edge of the view. `size: N` (px; a terminal's 8 px a column) is the widest it wraps
  at. `wrap: false` breaks only at `\n`. `max_lines: N` keeps N lines and ends the last in `…`
  (`...` without that glyph), its last words cut back to make room.
- **Characters.** A paragraph is measured and cut by grapheme cluster (UAX #29), what a reader
  takes for one character: an e and its combining accent, a flag's two letters, emoji joined by
  ZWJ or given a skin tone are each cut whole, never split between lines or before an ellipsis. A
  cluster whose characters are in two runs belongs to the first, so it is drawn in that run's
  style. A malformed UTF-8 byte is drawn as U+FFFD. `\r\n` ends a line once, and a lone `\r` ends
  one too. Scripts that need shaping or reordering (Arabic, Hebrew in a line of Latin, the Indic
  scripts) are drawn unshaped, in logical order.
- **`label`.** The text's own text, when it isn't empty, comes first, as `Label: ` before the runs
  (as a bound text's does). `color:` tints the runs that aren't links.
- **`emoji:`** works as on a plain text (§5.11): a `:name:` in a run is that picture, one line
  tall, in its run's style and link, where the backend puts pictures in a line.
- **ImGui** (arigl, the browser page) draws bold, italic and both in the UI font's own faces where
  its family's files are beside it (`Family-Bold`, `-Italic` or `-Oblique`, `-BoldItalic` or
  `-BoldOblique` beside `Family-Regular` or `Family`; Windows' `arialbd`, `ariali`, `arialbi` and
  `segoeuib`, `segoeuii`, `segoeuiz`), and synthesizes a face it lacks: bold twice, a pixel apart;
  italic slanted. ImGui has no shaping engine, so a ZWJ, a variation selector or any other
  default-ignorable character is never drawn, and a letter with combining marks that compose into
  one character (e and U+0301: é) is drawn as that character where the font has it. A character
  the font has no glyph for is a box, and the document is warned of one once; a mark it lacks is
  left out. Code is on a box in the frame colour; a link in the link colour (`TextLink`),
  underlined, the hand cursor over it and a thicker line while hovered or held. Each piece of a
  link (one a line, when it wraps) is an item of its own, so it takes the pointer before the
  paragraph and a card around it. A click is a tap, released over the link without dragging past
  ImGui's threshold, so a finger scrolling a feed opens nothing. Keyboard navigation reaches each
  link, and Enter activates it.
- **Terminals** (FTXUI, tvision): bold, italic and underline are the cells' own attributes; code
  is on a grey background and a link cyan and underlined where the terminal has colour. Each link
  is a stop in Tab order, after what comes before the paragraph (a clickable card, then its
  links); while it has focus it is inverted and its tooltip (or `href`) is on the tooltip line
  (tvision's status line), and Enter or Space activates it. A left click on any of its cells
  activates it, on each line a wrapped link takes. A terminal draws no picture in a line: a
  picture's `:name:` stays text, as for a plain text. A cell holds one cluster: an East Asian wide
  character or an emoji sequence takes two cells, an accent sits in its letter's cell, and a control
  or format character (a bidi override, a zero-width space) takes none and is not drawn. The
  widths are Unicode's (`cvc::text`, generated from Unicode 17 by
  `tools/unicode/gen_text_tables.pl`), and the same in both terminal backends.
- `(has? "text.runs")` holds where a backend does this (ImGui, FTXUI, tvision). Another backend
  shows the runs' text on one line, and its links do nothing. A document for older hosts gates
  its runs with `(has? "text.runs")` or `requires: [{name: text.runs, optional: true}]` and draws
  plain text elsewhere.
- In a `repeat:`, `{i}` reaches `runs:`, `on_link:` and a written list's runs. The layout is
  `layout_rich_text` (`cvc/ariadne/rich_text.h`), the same in every backend.
  `ariadne_runtime_test`'s `AriadneRichText*` tests check the runs a backend gets and the handlers
  that run, `ariadne_ftxui_test`'s `RichText*` drive links by mouse and keyboard in both terminal
  backends' paths, `cvcgl_imgui_rich_text` taps, drags and tabs through ImGui's own input, and
  `ari_rich_text` checks `ari snapshot`'s lines of `src/ari/tests/rich_text.ari`.
  `src/ari/tests/rich_text_conformance.ari` is what every backend is held to, each with a golden:
  `ari_rich_text_conformance` compares FTXUI's `ari snapshot` of it whole,
  `AriadneTvision.RichTextConformance` the tvision window's cells and their styles, and
  `cvcgl_ari_golden` ImGui's picture of it (`src/cvcGL/test/golden/rich_text_conformance.png`);
  `fuzz_rich_text` lays out runs from a fuzzer's bytes at random widths. `cvcgl_imgui_fonts` finds
  the faces, and `cvcgl_imgui_rich_text` checks the boxes and their one warning.

### 5.21 Labels: `label:` and `entity_labels:`

Any scene node can carry a label ([`scene_labels.h`](../inc/cvc/gl/ariadne/scene_labels.h)): text
drawn over the node in screen space, such as a vehicle's name tag. The labels of a scene are drawn
by one node, a `cvc::gl::LabelLayerNode` ([`LabelLayer.h`](../inc/cvc/gl/LabelLayer.h)), in the
overlay pass. Each draw reads the label's anchor from its node's world transform; nothing is
written to state.

```yaml
- node: car_a
  source: { box: [4, 2, 1.5] }
  label:
    text: Alpha                       # or bind: <state key>, read as it draws
    offset: 2                         # metres above the top of the node (or [x, y, z])
    color: [1, 1, 1]                  # the text: [r, g, b], "#rrggbb" or c0..c7
    backdrop: [0.05, 0.05, 0.07]      # the box behind the text, or none
    edge: c0                          # a frame round the box (or true, or none)
    size: 14                          # pixels at scale 1
    scale: 1                          # a number or a state key
    focus: { key: cam.follow, scale: 1.4 }   # larger while cam.follow holds this node's id
    fade: [300, 600]                  # whole nearer than 300 m, gone past 600 m
```

- **Text.** `label: <text>` is the text alone. A label with neither `text:` nor `bind:` shows the
  node's id. `bind:` takes the key's value while it holds one; `bold: true` is bold.
- **Where it sits.** `anchor:` is `top` (the top of the node's bounds, the default), `center` or
  `origin`. `offset:` is added to that point in world axes. The text sits centred above the
  point.
- **Backdrop and edge.** The backdrop is a box behind the text, at `backdrop_opacity` (0.6). The
  edge is a frame round it, `edge_width` pixels wide.
- **Size.** `scale:` multiplies `size:`. `focus:` multiplies it again by its `scale` (1.4) while its
  key holds its `value`: the node's id by default, e.g. the vehicle the camera follows.
- **Fade and cull.** `fade: [near, far]` is by the distance from the camera drawing it. The label
  is whole up to `near`, fades linearly to nothing at `far`, and is not drawn past it.
- **Depth order.** Labels are drawn farthest first, so a nearer label lies over a farther one.
- **Views.** A label is drawn only where its node is. A hidden node's label is hidden. A view that
  leaves the node out (`tags:`, §5.18) leaves its label out. A mirror or viewport fades and orders
  the labels by its own camera.
- **Cost.** The text is rasterised again only when its text, size or opacity changes. Opacity is
  in 32 steps across the fade band. A still label costs a projection and a quad.

The node's own VTK label (the `show_label`, `label_text` and `label_size` keys of every graphics
node) is still there. It is plain text at the node's centre; `label:` is the one with these rules.

`entity_labels:` in the `scene:` block gives every world entity (§5.4's world vehicles, **Entities**, drawn
as `vehicle_<id>`) a label in the same keys. Its text is `"{name}"` by default, and `{name}`, `{id}`,
`{archetype}` and `{team}` are filled in. An unnamed entity shows its node's id.
`entity_labels: true` gives the default look, e.g.
`entity_labels: { offset: 2.5, fade: [300, 600], focus: cam.follow }`. A label is made with each
entity's node and goes with it.

[`cvcgl_ariadne_labels`](../src/cvcGL/test/cvcgl_ariadne_labels.cpp) covers these from a document,
drawn for real:

- the fade rule, and a label culled past `far`;
- the pixels of a label's text, backdrop and edge above its node;
- the depth order;
- bound text, scale and focus;
- hidden nodes, and a renderer that leaves a node out;
- that a still frame rasterises nothing again;
- an entity's name label.

### 5.22 The tray: icons and a clock at the menu bar's right end

The menu bar's right end is a tray, like a desktop's system tray: icons with a count on them,
and a clock. The menus stay on the left.

```yaml
clock: true                    # top level: show the clock, whatever the host's default
menubar:
  - menu: File
    items: [...]
  - tray_icon: mail             # a named icon, or any text
    badge: (state-get "inbox.unread")
    tooltip: New messages
    on: inbox.open              # a click raises it ...
  - tray_icon: warning
    badge: (state-get "warns.count")
    tone: warn                  # info (the default), warn or error: the badge's colour
    items:                      # ... or, with items:, opens them as a menu
      - text: (state-get "warns.latest")
      - menu_item: Clear
        on: (state-set "warns.count" "0")
  - clock                       # here among the icons, instead of last
```

- **`tray_icon:`** goes in a `menubar:`, among its menus. The tray draws the bar's icons in the
  order written, after every menu and the Windows menu (§5.9).
  - Its value is a named icon or any text drawn as written. The names are `warning`, `error`,
    `info`, `check`, `gear`, `mail`, `sync`, `user`, `network`, `star`, `clock`, `menu` and
    `bell` (`cvc/ariadne/icons.h`), glyphs the UI fonts carry rather than emoji, which need a
    colour emoji font. `bell` is the exception: terminals draw it as the 🔔 emoji, and ImGui,
    whose fonts have no bell, draws one (`TrayIcon::icon`). A backend that can't draw the glyphs (the Linux console, a
    dumb or VT terminal: `Backend::unicode_glyphs`) draws each name's ASCII stand-in, `!` for
    `warning` and so on.
  - `badge:` is a text, or an expression giving one each frame, as a picture's badge is (§5.11).
    It is drawn over the icon's top right corner. "" and "0" show no badge.
  - `tone:` (`info`, `warn` or `error`, or an expression giving one) colours the badge: blue,
    amber or red.
  - `icon:` is a picture in place of the glyph: a URI (§5.11, with `auth:` for a credential), a
    picture the host published, or an expression giving either (an account's avatar URL). ImGui
    draws it round, as tall as the bar, cover-fitted; an animated GIF or WebP moves, and a video
    URL (an avatar can be one) plays there as a decorative video: silent, looping, by itself
    (§5.13). Until it loads, if it fails, and in a terminal, the glyph shows.
  - `tooltip:`, `visible_when:` and `id:` work as on any widget.
  - A click raises `on:`. An icon with `items:` opens them as a menu instead, hanging left from
    the icon so it stays on the screen.
- **When the bar is too narrow**, the menus fold into one first (§5.23). If the tray still has
  too little room, its icons leave from the left, the end nearest the menus. They go into a `»`
  icon at the tray's left end. Its badge sums the hidden badges, its tone is the strongest of
  theirs, and its menu lists each hidden icon with its badge and tooltip. The menus, folded or
  not, never yield to the tray: with no room for even the `»`, the tray is not drawn. So the
  rightmost icon is the one kept longest.
- **The clock** shows the local time as HH:MM. Its tooltip is the date and the time to the
  second.
  - It goes last, at the bar's right end, unless a `- clock` entry in the menubar places it.
  - The host decides whether it shows by default (`Runtime::set_clock`): arigl and ari show it in
    `run`, never in `snapshot` or `check`, whose frames must not change with the time of day.
  - A document's top-level `clock: true|false` overrides the host.
  - The user's choice overrides both: arigl's *Settings > Show clock* toggles the state key
    `ariadne.tray.clock`, which the runtime seeds from the document or the host and reads every
    frame.
  - A host or test pins the time it reads with `Runtime::set_wall_clock`.
  - **Joined to a relay** (a `relay:` block or `--relay`, §9.8.3), the tooltip adds the relay's
    time on a second line: "wss://relay/room: 14:05:11 (+2.50 s, round trip 18 ms)", the relay's
    clock minus this host's and the round trip the reading came from, its error bound.
    - The transport's link probe measures it. A Pong carries the answerer's wall clock
      (`Pong.wall_ns`, `state_transport.proto`), and the Ping's sender takes it as read half a
      round trip before the Pong arrived (`state_link_stats::note_peer_clock`).
    - Of the last 8 readings, the one with the shortest round trip is kept, as NTP picks. WS and
      gRPC both carry it; a peer that sends no wall time (an older one) gives no reading.
    - The relay session writes the reading once a second while joined
      (`cvc/core/server_clock.h`, one per `cvc::app`), and clears it when it leaves or loses the
      relay. A reading not renewed for 15 s is stale and not shown.
- **Per backend:**
  - ImGui draws the tray in its main menu bar, with the glyphs a little larger than the bar's
    text and each badge a pill.
  - FTXUI puts the tray after the bar's filler, each badge in its tone's colour. A click on a
    button fires it. A menu icon is a menubar title: F10 and Left / Right reach it as they reach
    the menus.
  - tvision draws the tray over the right end of its menu bar's row, where tvision's own demo
    puts its clock. A click on a menu icon opens a popup menu under it. The pointer resting on
    an icon shows its tooltip in the status line. `FtxuiBackend::hosted_tray` is the model it
    draws from.
  - A backend with no tray (`Backend::begin_tray`'s default) gets each icon as an ordinary menu
    at the end of the bar, titled by its glyph and badge, so every backend shows the icons.
- **A document with two bars of its own** shows them as one: the second bar's menus follow the
  first one's, and its tray icons go left of the first one's tray. The clock and the bell are the
  first bar's only. ImGui appends a bar begun again to the same strip, and FTXUI keeps the first
  bar's menus and tray and continues them (it used to keep only the last bar).
- `ariadne_runtime_test`'s `Tray*` tests check the order, badges, tones, overflow, clicks and the
  clock's three settings. `ariadne_ftxui_test`'s tray tests check the right-aligned layout, the
  overflow, a click, a menu that stays on the screen and the hosted model.
  `examples/ariadne/documents/tray_demo.ari` shows three icons and the clock.

### 5.23 A narrow menu bar folds its menus into one

When the menu bar is too narrow for its menus and its whole tray (§5.22), the menus fold into one
menu at the bar's left end, titled `≡` (the `menu` icon; `=` without the glyphs). Its items are
the bar's menus, each a submenu under its own title, the Windows menu (§5.9) included. The tray
keeps the bar's right end.

```yaml
menu_collapse: never            # top level: auto (the default), never or always
menubar:
  - menu: File
    items: [...]
```

- **`menu_collapse:`** at the top level, or `collapse:` on a `- menubar:` entry, decides.
  - `auto`, the default, folds the menus while they don't fit beside the tray, and unfolds them
    when the bar is wide enough again. It decides afresh every frame, so a window resized past
    the point flips the bar.
  - `never` keeps the menus in the bar whatever the room; the tray gives way instead, as §5.22
    says. `false` reads as `never`.
  - `always` folds them however much room there is.
  - Any other value warns and reads as `auto`.
- **How it decides.** Each frame, right after `begin_main_menu_bar`, the core gives
  `Backend::menus_fit` the titles the bar's menus show, in order, and the tray's icons. The
  backend answers whether they fit across its bar. A backend that can't measure its bar keeps
  the default, which answers yes, so its menus never fold.
- **Per backend:**
  - ImGui measures each title as `BeginMenu` lays out a bar's titles, and the tray as its
    `begin_tray` does. The `≡` menu opens the menus as ImGui's own nested submenus.
  - FTXUI counts columns: each title takes its width and two, the tray its icons' columns and one
    between them. Its `≡` dropdown lists each menu's items under the menu's title.
  - tvision measures against its own screen. The hosted model gives each menu inside `≡` as a
    `HostedMenuItem` with `submenu` set, followed by its items one `depth` deeper, and tvision
    nests them as its own submenus. The `≡` title has no Alt key.
- `ariadne_runtime_test`'s `TheMenusFoldIntoOne…` and `ADocumentSetsWhetherTheMenusFold`, the
  loader's `MenuCollapseSetting`, and `ariadne_ftxui_test`'s `ANarrowBarFoldsItsMenusIntoOne`
  and `AFoldedBarIsOneMenuOfSubmenus` check it.

### 5.24 Notifications: the host's feed and the tray's bell

Every host has one notification feed, kept on its `cvc::app` (`cvc/core/notify.h`), so two apps
in one process never share one. Everything that runs in the app posts to it: the outermost
document, every document it loads, the host, and the jobs they start. The menu bar shows it as a
bell in the tray (§5.22), before the clock.

```yaml
notifications: false            # top level: no bell, whatever the host's default
on_tick: |
  (if (> (int (state-get "mesh.holes")) 0)
    (notify "The mesh has holes" "warn" "(state-set \"tree.mesh.open\" 1)")
    #f)
menubar:
  - menu: File
    items: [...]
  - bell                        # here among the icons, instead of before the clock
```

- **There is nothing to propagate.** A loaded document (`load:`, §6) posts to the same feed as
  the document that loaded it, and the outermost document's bar shows it. Each entry is named
  by the document that posted it: its `meta.name`, else its mount id (the outermost document's
  are named by no one), as its menu is (§5.25). The runtime takes the name from the program's
  scope, so one document cannot post as another.
- **Posting from a document:**
  - `(notify TEXT [LEVEL [ON]])` posts and returns the entry's id. LEVEL is `info` (the
    default), `warn` or `error`. ON is a program run when the entry is clicked, in the scope and
    with the functions of the document that posted it.
  - `(notify-read ID)` and `(notify-clear ID)` mark one entry read or drop it, giving `#t` when
    there was one.
  - `(notify-read-all)` marks every entry read.
  - `(notify-clear-all)` drops the entries this document posted, its loaded documents' included,
    and says how many.
  - `(notify-status)` gives `{count unread worst rev}`, and `(notify-list [N])` the newest N
    entries (all of them by default), newest first, each `{id text level source time read
    repeat}`. A program is confined to its document's state, so these are how it reads the feed.
- **Posting from C++:** `cvc::notify(app, cvc::notification{...})`, safe from any thread. Its
  `path` (the state path of what posted it) is what the bell names it by.
- **What posts on its own:**
  - Every runtime warning (a broken expression, a resident that stopped, `AppRuntime`'s own),
    at level warn, named by the document that raised it.
  - A job started with `cvc::schedule_published_job` (§1.9 of the library ports roadmap: the
    DSL's `-start` forms, fe_lab's jobs) when it ends: a failure always, as an error; a job that
    ran a second or more, as info; a cancelled one never. Its text is "<what>: <status>", where
    <what> is the last name of the job's keys ("segment").
  - The chat component (§5.16, `components/chat.ari`) posts a direct message that comes while its
    conversation is not shown; a click opens the conversation. The room's own chat does not post,
    since that would be every line. Each client posts into its own feed: the feed lives outside the
    conference's shared tree (`conf.*`), so nothing in it replicates to another peer.
- **The feed.** It keeps the newest 100 entries. A post identical to the newest entry while that
  is unread (the same text, level and source) counts as a repeat of it ("(x3)") rather than a new
  entry. It mirrors itself into the state tree, for a widget to bind app-root-absolute
  (`bind: /notify.unread`): `notify.count`, `notify.unread`, `notify.worst` (`info`, `warn`,
  `error`, or "" when none is unread), `notify.rev`, and
  `notify.items.<id>.{text, level, source, time, read, repeat}`.
- **The bell** shows while the feed has entries, or always for a document's top-level
  `notifications: always` (its menu then says there are none). Its badge is the unread count, and
  its tone is the worst unread level. Its menu lists the newest 8 entries: an unread mark, the level's icon,
  the source, the text's first line and the time. A click on an entry marks it read and runs its
  ON. Then come *Mark all read*, *Clear all*, and *Show all...*, which opens the Notifications
  window with every entry (`tree._notifications.open`; its X closes it). A right-click on an entry,
  in the menu or the window, offers Copy, which copies its whole message (§5.28).
  - The host decides whether it shows by default (`Runtime::set_notifications`, on unless a host
    turns it off).
  - A document's top-level `notifications: true|false` overrides the host; `always` is true, the
    bell shown with an empty feed too.
  - The user's choice overrides both: arigl's *Settings > Show notifications* toggles the state
    key `ariadne.tray.bell`.
  - Opening the menu does not mark anything read: a hosted backend (tvision) has every menu open
    to every walk.
- **Per backend:** ImGui draws the bell itself (a dome, rim, knob and clapper in the text's
  colour), its fonts having no bell. FTXUI and tvision draw 🔔, and `*` without the glyphs.
- `ariadne_runtime_test`'s `Notify.TheFeedIsEachAppsOwnAndMirrorsItself`,
  `TheBellShowsTheFeedInTheTray`, `ProgramsAndWarningsPostToTheFeedFromTheirDocument` and
  `ADocumentPlacesOrTurnsOffTheBell`, and `result_job_test`'s `JobKeys` failure and stop tests,
  check it. `examples/ariadne/documents/tray_demo.ari` has a Notify menu.

### 5.25 Loaded documents as applications: their menus in the outer bar

The outermost document owns the menu bar. A document it loads (`load:`, §6.3) that has a
`menubar:` of its own is an application: its bar is not drawn where it is, but becomes one menu of
the outer bar.

```yaml
menubar:
  - menu: File
    items: [...]
root:
  - load: fe_lab.ari            # meta: { name: FE Lab }, with a menubar of its own
    as: fe
```

gives the bar `File  FE Lab  Windows`, where *FE Lab* holds FE Lab's menus as submenus, then
under a separator *Bring to front*, *Permissions...*, *Restart FE Lab* and *Quit FE Lab*.

- **Its name** is the loaded document's `meta.name`, else its mount id (`as:`, or the one the
  loader derives). Two mounts of one document are told apart by their mount ids: "Counter
  (counter)", "Counter (counter_2)". Its notifications are named the same way (§5.24).
- **Where it goes:** after the outer document's menus, before the Windows menu (§5.9), in tree
  order. The menus fold into `≡` with the rest (§5.23).
- **Nested applications** (SH19a, ARIADNE_SHELL.md 4.9): an application inside another (a mount
  in a mounted document, a repeated mount's instances) is drawn inside its parent's menu, after
  the parent's own entries and before its commands, never as a title of the bar. Quitting the
  parent takes them with it. `ariadne.apps.<key>.parent` names the parent's key (`""` at the top),
  and *Windows > Applications* names a nested one by its path (`Lab › Tools`).
- **Its own menu, `role: app`** (SH19a): a menu of its bar marked `role: app` has its items
  straight in the application's menu, first, so nicotina's `- menu: nicotina` with `role: app`
  gives `nicotina ▸ Sign in to another site` rather than `nicotina ▸ nicotina ▸ ...`. A menu titled
  like its application without the role is an ordinary submenu. Alone, the document draws it as an
  ordinary menu of its bar.
- **Quit from inside** (SH19a): a mounted document's `on: quit` and `(quit)` quit its application,
  the innermost one around the action, as its *Quit* does; the outer document goes on. (Before,
  they reached the host's quit handler and ended the outer document, the shell included.) A
  `load:` with no bar is no application, so its `quit` is still the outer document's.
- **What it holds:** the loaded bar's entries, drawn in the mount's scope and with its functions,
  so its items bind and run as they would in its own bar. A `windows_menu`, `clock` or `bell` entry
  in a loaded bar is ignored: those are the outer document's.
- **Its tray icons** join the outer bar's tray, after the outer document's own and before the bell
  and the clock. They are worked out in the mount's scope, so a badge reads the mount's state.
- **Quit** takes the application away: its windows, its menu and its tray icons go, and its
  `on_tick:` and the programs it started stop. Its state stays.
- **Restart** quits it, drops its state subtree and its notifications, and starts it again as when
  it was first loaded: its `link:` holes are planted, its command line (`argv`, `args`) and its
  `keys:` defaults are published, its `data:` is linked, its `state:` is written, its `init:` runs,
  and its `on_tick:` starts. (Before libcvc 4.0.14, the command line, the `keys:` defaults and the
  `data:` links were not written again, so a restarted `init:` did not see them.)
- **Move to its own process** (SH17f), between Restart and Quit, is there for a document from a
  file or the network that runs in the shell's process, in a shell that starts sandbox processes.
  It moves the running application to a process of its own, its programs with it (§6.8, *In a
  process of its own*).
- **Windows > Applications** lists every application, ticked while it runs. Untick one to quit it;
  tick a quit one to open it again as it was. A quit application's windows are not listed until it
  comes back. A quit stays for the run; nothing persists it.
- **No menubar of its own:** a document with none still gets a bar when it loads applications, as
  it does for its Windows menu. That bar holds the applications' menus, the Windows menu, and the
  applications' tray icons, with no clock or bell, since it is not the document's own bar.
- **Window identity:** inside a mount, the id a window gives the backend carries the mount's
  prefix (`count@ui.includes.counter`), so a document loaded twice has two windows, not one. Its
  state keys (`tree.<id>.*`) are the mount's own, as before.
- **A repeated mount** (`repeat:`) is an application per instance, named "<name> 1", "<name> 2"
  and so on, each in its instance's scope (`includes.<as>.<i>`). Each can be quit and restarted on
  its own. Its instances' windows are listed in the Windows menu too, each after its
  instance's name ("tx.wtf: Sign in"), so one behind a maximized window can be brought back
  (libcvc 4.0.13; before, only a non-repeated mount's windows were). How many there are is worked out each frame, as the repeat's count is. An instance is
  made once from its template, not copied each frame: it is a whole loaded document.
- **A name of the loader's** (`name:` on the `load:`, libcvc 4.0.7) names the application instead,
  worked out each frame in the loader's scope: a state key, or an expression on the read lane
  (`'(string.join (list "Lab" (state-get "lab.n")) " ")'`), with `{i}` the instance under
  `repeat:`. An empty value leaves the name above. A name two applications both come to is told
  apart by a number among its siblings: "tx.wtf", "tx.wtf 2"; under different parents both keep
  "tx.wtf" (SH19a). Its notifications go by it too. nicotina's main.ari
  opens a copy of its client per site and names each by its site:

  ```yaml
  windows:
    - load: nicotina.ari
      as: nicotina
      repeat: (int (state-get "slots.n"))
      name: slots.{i}.ui.name          # the site's host, which the copy writes
      link:
        ui: {to: "slots.{i}.ui", mode: rw}
  ```

  A repeated mount isn't a nested repeat: the module's own `repeat:`s use their `{i}` at its
  instance's sub-prefix, so the loader doesn't warn about them.
- **A mount repeated over a key's children** (`repeat: {children: sites}`, §6.3) is an application
  per child. With no `name:`, it is named by its child: `as: "{key}"` with no `meta.name` names
  the instance by the child's name (`tx_wtf`), and otherwise the child's name follows the name
  (`Site tx_wtf`) where a count's number would. A `name:` takes `{key}`
  (`name: sites.{key}.title`). Since an instance is its child, a site added or removed while the
  document runs leaves the others' applications as they were, quit or running. The numbered
  slots above can then be keyed by site:

  ```yaml
  windows:
    - load: nicotina.ari
      as: "{key}"
      repeat: {children: sites}
      name: sites.{key}.host
      link:
        session: {to: "sessions.{key}", mode: rw}
  ```
- **Mechanism:** `plan_windows_menu` walks the tree with each node's composed scope. It records
  each mount's first menubar (the mount, its bar, its name, its prefix and its functions), and a
  repeated mount's from its template. Each frame `plan_frame_apps` expands the repeated ones into
  their instances, each with a per-instance copy of its bar. The walk skips a menubar in place when
  it is drawn in an application's scope.
- **Mirrored in the state tree:** the Runtime writes the list under the document's prefix, as the
  feed mirrors itself to `notify.*` (§5.24), for a Processes window or a launcher to read:
  `ariadne.apps.<key>.name` (as the menu names it, a loader's `name:` included), `.scope` (its
  prefix from the document's: `includes.fe_lab`) and `.running` (1, or 0 while it is quit), and
  `ariadne.name`, the document's own `meta.name`.
  `<key>` is the scope without its `includes` segments, joined by `_`: `fe_lab`, a repeated
  mount's `cam_0`, a nested mount's `outer_inner`. It is written as the list changes, Quit and
  reopening included; an application gone from the tree is taken out (`mirror_apps`).
- **Whose a process is:** every process the Runtime starts records its context's chroot and the
  document's prefix, so `(ps)` and `(inspect)` give it a `scope` from the document's prefix: `""`
  for the document's own `on_tick:`, actions and tests, `includes.fe_lab` for the application's,
  the children they spawn included (STATE_EXEC_DEVELOPER_GUIDE.md, "Whose a process is").
  `components/dev/processes.ari` lists them by application (§6.5). With its chroot recorded, an
  action's async calls post their progress under its chroot, as
  [STATE_EXEC_EXCEPTIONS.md](STATE_EXEC_EXCEPTIONS.md) 3.10 says they do.
- **Where the menus go, `app_menus:`** (SH19b, ARIADNE_SHELL.md 4.9), a top-level key of the
  outermost document: `bar` (the default, as above), `false` (none; *Windows > Applications* still
  lists them), or a menu title. With a title the top-level applications are submenus of that menu
  of the bar, where its `- app_menus` entry stands, else after its items; a bar without that menu
  gets one after its menus. *Windows > Applications* is then left out. `components/shell.ari` sets
  `app_menus: Apps`, so its bar reads `Apps  Settings  Help  Windows` (Help is SH19c's):

  ```yaml
  app_menus: Apps
  menubar:
    - menu: Apps
      items:
        - menu_item: Launcher...
          on: ...
        - app_menu: '(state-get "shell.catalog.{i}.title")'   # its menu while it runs,
          app: shell.catalog.{i}.id                            # by its mount id;
          icon: { bind: shell.catalog.{i}.icons }              # otherwise this item
          repeat: (int (state-get "shell.catalog"))
          on: (shell-open {i})
        - app_menus                                            # the rest
  ```

  An `app_menu:` row places one application by its mount id (`app:`, a key or an expression): while
  it runs it is that application's menu, titled by the row and drawn with its icon (where the
  backend draws menu icons: `Backend::begin_menu_with`); otherwise it is an item running its `on:`.
  `- app_menus` lists the top-level applications no row above it placed.
- **A `load:`'s `menu:`** (SH19b) shapes its application's menu in its parent's: `submenu` (the
  default), `inline` (its entries straight in its parent's menu, without its title or commands:
  for a mount with one instance) or `none` (no menu; its windows are still in the Windows menu).
- **Terminals** (SH19b): FTXUI draws a submenu of a dropdown as a row, "Title ▸", that opens a
  popup beside it (Right, Return or a click), its items then the keys' list; Left or Escape closes
  it. tvision cascades natively (`TSubMenu`).
- **A menu's title from state** (SH19c): a `menu:` whose title starts with `(` is an expression,
  computed each frame in its scope, as a menu item's label is; under `repeat:` its `{i}` is filled
  in first. nicotina's submenu per site:
  `- menu: '(state-get "slots.{i}.ui.name")'` with `repeat: (int (state-get "slots.n"))`.
- **`ariadne.mounted`** (SH19c): `1` at a mounted document's own `ariadne.mounted`, written as it
  opens, before its `init:` runs; `0` at the outermost document's. A document hides what the shell
  already gives it with it: nicotina's own *Quit*, `visible_when: (= (state-get "ariadne.mounted")
  "0")`.
- `ariadne_runtime_test`'s `ALoadedDocumentsMenubarIsOneMenuOfTheOuterBar`,
  `QuitKeepsALoadedDocumentsStateAndRestartResetsIt`, `TwoMountsOfOneDocumentAreToldApart`,
  `ADocumentWithoutAMenubarShowsItsLoadedDocumentsMenus`,
  `TheApplicationsAreMirroredUnderTheDocumentsPrefix`, SH19a's `SH19_ANestedApplicationIsDrawnInItsParentsMenu`,
  `SH19_ApplicationNamesAreUniqueAmongSiblings`, `SH19_ARoleAppMenuIsSplicedIntoItsApplicationsMenu`,
  `SH19_AMountedApplicationsQuitQuitsItAlone` and `SH19_BringToFrontRaisesItsWindows`, SH19b's
  `SH19_AppMenusInAMenuHostsTheApplications`, `SH19_AnAppMenuRowPlacesItsApplication`,
  `SH19_AppMenusMakesItsMenuOrTurnsThemOff`, `SH19_ALoadsMenuShapesItsApplicationsMenu` and
  `SH19_TheWindowsMenuIsGroupedPerApplication`, `ariadne_ftxui_test`'s
  `SH19_ASubmenuCascadesBesideItsRow`, ctest `ari_snapshot_shell_bar_{ftxui,tvision}` and
  `ari_snapshot_apps_demo_bar_{ftxui,tvision}` (the bar lines) and `ari_run_shell_{ftxui,tvision}`
  (Apps › Counter › Add one in tmux), `ProcessRowsSayWhoseTheyAre` and
  `ProcessesListsByApplicationAndKillsARow`, the loader's `ALoadedDocumentIsNamedByItsMeta`, and
  `ari test src/ari/tests/processes_component.ari` (ctest `ari_processes_component`) check it. `examples/ariadne/documents/apps_demo.ari` loads
  `tray_demo.ari` and `apps/counter.ari` twice.

### 5.26 Colours from state: `color:` and `background: { color: }`

A text, a radio or `radio_row`, a button or a menu item can be drawn in a colour, and a group or a
window can be filled with one. The colour can be written in the document, held in a state key, or
computed each frame. So a row can take its colour from its item, and a value can turn red past a
threshold, without two copies of the widget switched by `visible_when`.

```yaml
meta: { min_libcvc: 4.0.0 }
init: |
  (state-set "palette.0" "c0")        ; the chart's slots, "#rrggbb", "r,g,b" or [r, g, b]
  (state-set "palette.1" "#e34948")
  (state-set "palette.2" "0.2,0.8,0.3")
windows:
  - window: Status
    children:
      - type: group                   # one row per item, in the item's colour
        repeat: "3"
        children:
          - text: "Item {i}"
            bind: items.{i}.status
            color: { bind: "palette.{i}" }
      - text: Temperature             # red past 80, else the default colour
        bind: temp
        color: '(if (> (float (state-get "temp")) 80) "1,0.2,0.2" "")'
      - radio: Follow                 # each option in its own colour
        bind: cam.follow
        options: [one, two, three]
        color: [c0, c1, c2]           # or "c0;c1;c2", or a key or an expression giving a list
      - button: Halt
        on: halt
        color: "#e34948"
  - window: Grid
    layout: { kind: grid, col_widths: [80, 80, 80] }
    children:
      - type: group                   # each cell filled from the palette
        repeat: "3"
        background:
          color: { bind: "palette.{i}" }
        children:
          - text: "{i}"
```

**`color:`** takes one of these:

- A colour written in the document: `[r, g, b]` (each 0 to 1), `"#rrggbb"`, `"#rgb"`, `"r,g,b"`,
  or `c0` to `c7`, the chart's eight slots (blue, orange, aqua, yellow, magenta, green, violet, red), so
  a row and its curve in a chart can share one. `none` is the default colour.
- `{ bind: key }`: the key's value, read each frame.
- `"(expr)"`: an expression on the read lane (§2.1), computed each frame.

A key's value, or an expression's, is a colour in the same forms: `"r,g,b"` or `"r g b"`,
`"[r, g, b]"`, `"#rrggbb"`, `"#rgb"`, `c0` to `c7`, or, from an expression, a list of three numbers.
`""`, `none`, `default` or nil means the widget's own colour, which is how an expression turns a
colour off. A `color` picker's key (`"r,g,b"`) can colour another widget directly.

- **What it colours.** A text's text; a button's label; a menu item's label (`menu_item` with
  `on:` or `bind:`); a radio's caption, options and the dot of the picked option.
- **A colour per option.** On a radio, a list gives each option its own colour: `[c0, c1, c2]`
  written in the document, `"c0;c1;c2"` in a key, or a list from an expression (each entry a
  colour's text or three numbers). An empty entry, `none` or nil leaves that option in the default
  colour. One colour colours the whole radio. On a text, a button or a menu item, a list's first
  entry is used.
- **`background: { color: }`** on a group or a window fills it, under its picture if it has one
  too, `opacity:` strong. It takes the forms `color:` takes, one colour. `background: [r, g, b]`
  is short for a written colour. A group that is a cell of a grid (`layout: { kind: grid }`) is
  filled to its whole cell. Any other group is filled over the area its content takes, the full
  width available unless `size:` says otherwise. A window is filled over its inner area. The text on
  a fill with no picture is black or white, whichever reads on it, unless the document coloured
  that text.
- **`{i}`** in `bind:` or in the expression is the instance's index under `repeat:`, as in a
  bind. In a flow map (`{ ... }`) a `{i}` must be quoted: `{ bind: "palette.{i}" }`.
- **Cost.** A key is read and its text parsed once a frame. An expression is cached the way a
  computed `bind:` and `tooltip:` are (§2.1): it runs again only after a write to a key it read.
- **Errors.** A broken expression, or one whose value is not a colour, draws the default colour
  and warns once (`take_reactive_warnings`). A key holding something that is not a colour does
  the same, and the warning names the key and its value. A `color:` that is none of the forms
  above warns at load and draws the default colour.
- **Which kinds.** `text`, `radio`, `radio_row`, `button` and `menu_item`, and `background:` on a
  group, a window or an overlay. A `combo` doesn't take one. The colour picker (`color: Tint`),
  a `tf_editor`'s `color:` and a custom type's `color:` are their own keys, as before. Since
  `color` is the last widget type the loader looks for, `color:` beside `button:` is that button's
  colour. The picker shows a field per channel; with `fmt: hex` it shows one `#rrggbb` field beside
  its swatch instead (`Backend::color_hex`; a backend without one draws the default picker), as the
  `volume_grid` component's class tables do. Its key holds `r,g,b` either way.

**Backends.**

- **ImGui** draws a text, a button's or a menu item's label in the colour (`ImGuiCol_Text`) and a
  radio option's dot in it too (`ImGuiCol_CheckMark`). A grid cell's fill is the table cell's own
  background (`TableSetBgColor`). Any other fill is a rectangle under the group's content.
- **FTXUI** draws the colour as the cells' colour, and a fill as their background. FTXUI picks the
  nearest colour the terminal has: at full colour it is the colour itself, at 256 colours the
  nearest of xterm's palette, at 16 the nearest of the sixteen.
  `FtxuiBackend::Options::palette` says which palette the terminal has, for a host that knows and
  for a test. With `Auto` (the default), FTXUI reads it from `COLORTERM` and `TERM`. A terminal
  with no colour (`--graphics mono`) draws no fill.
- **tvision** lays its window bodies out at full colour, and tvision draws each colour as the
  nearest the terminal has. Its own menu bar and menus are tvision's, so a menu item's colour is
  not shown there.

`ariadne_loader_test`'s `ComputedColorsParse`, `BadColorWarnsAndThePickerStays` and
`BackgroundColorParses` check the forms. `ariadne_runtime_test`'s
`ComputedColorTurnsRedPastAThreshold`, `RepeatedRowsTakeTheirPaletteColor`,
`RadiosButtonsAndMenuItemsTakeTheirColor` and `GroupFillInAGridCell` check what reaches a backend.
The terminal snapshots are `ariadne_ftxui_test`'s `ComputedColorsReachTheCells` (at full, 256 and
16 colours) and `ComputedColorsReachTheWindowCells` (tvision's cells). ImGui's pixels are checked
by `cvcgl_imgui_colors`.

### 5.27 Buttons with a picture, and the chosen button: `icon:` and `selected:`

A bar of buttons that go to places, or a row of choices, wants pictures on its buttons and the
current one to look pressed:

```yaml
- type: group
  layout: {kind: horizontal}
  children:
    - button: "👥"                          # the label: drawn where no picture is
      icon: (state-get "nav.icon.following") # a picture URI, or a published image; "" for none
      tooltip: Following
      selected: (= (state-get "feed.mode") "following")
      on: (state-set "feed.mode" "following")
    - button: "🌐"
      tooltip: Everyone
      selected: (= (state-get "feed.mode") "everyone")
      on: (state-set "feed.mode" "everyone")
```

- **`icon:`** is a picture: a URI (§5.11, fetched and cached as an `image:`'s is, with `auth:`
  for a credential), the name of a picture the host published, or an expression giving either.
  It is drawn in place of the label, one line of text tall (`icon_size:` N for N px), at its own
  shape. Until it has loaded, when it fails, when the expression gives `""`, and on a backend that
  draws no pictures on buttons, the button shows its label. So give it a label that stands on its
  own: an emoji, or a word.
- **`selected:`** is `true`, `false`, or an expression. While it holds, the button is drawn
  pressed in; `false` is a button of such a row that is never the chosen one (a bar's Back). On
  ImGui sunken, plainly so even where a picture covers most of the face: a deep shadow two steps
  wide along its top and left, its face lit in the active colour, its content two steps down and
  to the right (a picture a shade darker), with the row's other buttons raised beside it (a light
  top and left, a shadow two steps wide at the bottom and right). FTXUI and tvision draw it `[>label<]` in bold, as wide as `[ label ]`, so
  choosing another moves nothing. It is a look only: a click runs `on:` as on any button.
- In a `repeat:`, `{i}` reaches both.
- `(has? "button.icon")` and `(has? "button.selected")` say where the backend draws them (§5.7).
  Elsewhere a button with them is a plain button.

`ariadne_loader_test`'s `ButtonIconAndSelectedParse` checks the keys; `ariadne_ftxui_test`'s
`SelectedButtonIsMarked` the terminal's look; `cvcgl_imgui_group_click` taps a selected
button with a picture through ImGui's own input.

### 5.28 Copy, cut and paste: the context menu

Text in every host has a context menu, with nothing in the document asking for it. A right-click
opens it. So does a long press on a touch screen (half a second, the finger still), and Shift+F10
or the Menu key on the focused widget in a terminal. What it offers depends on what is under the
pointer:

| Under the pointer | The menu |
|---|---|
| A field: `input_text:`, `message_input:` | Cut, Copy, Paste, Select all |
| A text: `text:`, a bound value, a rich text (§5.20) | Copy, Select text... |
| A `text_view:` (a chat log, a console) | Copy (with a part selected), Copy line, Copy all, Select text... |
| A notification: the bell's entry, a Notifications window line (§5.24) | Copy |
| A picture by URL or file (`image:`), a `video:` | Save image..., Save video... (§5.29) |

A document adds items of its own over a window, a group, a viewport or the main view with
`context_menu:` (§5.30): they follow these entries in the same menu, under a rule, and over
anything without entries of its own they are the menu.

- **Cut and Copy** take the selection, or the whole text when nothing is selected. A `password:`
  field has neither.
- **Paste** puts the clipboard's text at the cursor, over the selection. A one-line field drops
  the text's line breaks. A multi-line `message_input:` keeps them, as LF.
- **Copy on a text with a part selected in it** (below) copies that part, and shows Ctrl+C beside
  it. A text view's menu then starts with that Copy.
- **Copy on a value** (a bound `text:` with a label) copies the value, not "label: value".
- **Copy line** copies the line under the pointer: in a chat log, the message it is on.
- **Copy on a notification** copies the whole message, every line of it, not the one line its
  entry shows.
- **Select text...** shows the text in a read-only field in a window of its own. Select a part
  of it there (drag, Shift with the arrows, Ctrl+A or its Select all), then copy it with its
  Copy, its context menu or Ctrl+C. On a touch screen, and in a terminal, this is how to copy
  part of a long message.

On a touch screen the menu opens under the finger. It takes no tap until the finger has lifted,
so the lift that ends the long press picks nothing.

**Selecting in place** (ImGui, libcvc 4.0.13: `arigl`, the arigl-web page, cvcGL apps). With a
mouse or a pen, a part of a text is selected where it is drawn, as on a web page:
- A drag over a `text:`, a bound value, a rich text or a `text_view:` selects from where it was
  pressed to the pointer, highlighted under the text (ImGui's `TextSelectedBg`). In a text view
  the selection runs across lines, and a drag past its top or bottom scrolls it.
- A double click selects a word, a triple click all of the text, and Shift with a click moves the
  selection's end. Ctrl+A after a click in a text selects all of it.
- Ctrl+C copies the selection (Cmd+C on a Mac, and on the arigl-web page on a Mac), as does Copy
  in the text's menu. A press anywhere else clears it. One text has a selection at a time.
- A press that something else takes is not a selection: a link in a rich text, a button, a
  clickable group (`on_click:`) around the text, a field. A text in a `drag_anywhere:` window
  (§5.9) moves the window instead.
- A finger doesn't select: its drag scrolls (§5.14) and its long press opens the menu, whose
  Select text... copies a part.
- The text draws as before: a frame with nothing selected draws what it always drew.

How each host does it:

- **ImGui, natively** (`arigl`, cvcGL apps): the system clipboard. That is SDL's under cvcGL's
  window, Wayland included. Under VTK's own window it is the platform's: Win32 through ImGui,
  NSPasteboard, or an X11 selection. Ctrl+X, Ctrl+C, Ctrl+V and Ctrl+A work in a field as they
  always did (Cmd on a Mac), and Ctrl+C and Ctrl+A on a text selected in place. The menu edits
  through the field's own callback, so ImGui's undo (Ctrl+Z) takes back a Cut or a Paste.
- **The arigl-web page**: the browser's own menu stays off the canvas, except over a field.
  - A right-click of the mouse on a field opens the browser's own menu: Cut, Copy, Paste, Select
    all, and whatever else the browser offers there. Its Paste is the browser's paste, which asks
    nothing: in Firefox and Safari there is no second Paste button to click (below). On the right
    press the page puts a transparent editor of its own under the pointer, a textarea (a password
    input for a `password:` field) holding the field's text and selection, and the browser opens
    its menu over that. Whatever the menu changes there (Cut, Paste, Select all, Delete, an undo)
    the field takes, text and selection, and Enter or leaving the field writes it to state as a
    typed edit does. Copy copies the editor's selection. A Paste drops line breaks in a one-line
    field, as below.
  - The editor goes after the menu's item, at the next press, or at the next key that is not its
    own. Ctrl+C, X, V and A (Cmd on a Mac) while it has the focus, the menu closed with Escape,
    are its own and do as the menu's items do. The field's own menu (below) is still there from
    the keys (Shift+F10, the Menu key) and a long press on a touch screen.
  - Copy is `navigator.clipboard.writeText`, from our menu and from Ctrl+C on a field or on a
    text selected in place.
  - Ctrl+V is the browser's own paste: its `paste` event carries the text, which the field takes.
    SDL cancels the keydown of every Ctrl chord, and a cancelled Ctrl+V pastes nothing, so the
    page keeps SDL from cancelling Ctrl+V's (`src/cvcGL/Clipboard.cpp`).
  - Our menu's Paste (from the keys or a long press) is `navigator.clipboard.readText()`, which
    answers later; the text goes into the field when it does. Chrome asks the user once for the
    permission. Firefox and Safari show their own Paste button by the pointer each time, which the
    user clicks: for a text copied from another page or program, no page can skip that button
    (Firefox's `document.execCommand("paste")` shows it too), which is why a right-click on a
    field opens the browser's menu instead. While the browser asks, a note under the field says
    "Click the browser's Paste button to paste (or press Ctrl+V)". A read that has not answered in
    a minute is given up, and its answer, should it come later, pastes nothing.
  - Safari allows these calls only inside the click itself, and ImGui sees a click a frame after
    the browser does. So the page makes the call in the pointer release over the menu item
    (`cvc::gl::clipboard::arm`).
  - When the browser refuses (the permission denied, its prompt dismissed, an `http://` page),
    the field takes the focus and a note under it says to press Ctrl+V. Ctrl+V works as it always
    did, through the page's `paste` event.
  - On a Mac the page uses Cmd, as a native app does: Cmd+X, C, V, A and Z, with "Cmd+" in the
    menus. The page's platform decides, and `?mackeys=0` or `?mackeys=1` overrules it
    (docs/CVCGL_WASM.md, "The window: SDL's canvas").
- **FTXUI** (`ari`):
  - Copy is an OSC 52 escape, as `(clipboard-set)`'s is (§10.7).
  - Paste asks the terminal for the clipboard with an OSC 52 read
    (`ESC ] 52 ; c ; ? ESC \`), and the answer is typed into the field. xterm with
    `allowWindowOps` answers, and foot, kitty and iTerm2 do once the user allows it. Most
    terminals stay silent, so after 3 seconds the tooltip line says to use the terminal's own
    paste (Ctrl+Shift+V, Shift+Insert or its menu). That paste types into the focused field as
    it always did.
  - A field selects with Shift and the arrows, Home and End. Typing replaces the selection.
  - For part of a text, use the terminal's own selection. The program has the mouse, so that is
    Shift+drag in most terminals.
- **The ari.html page** (xterm.js): it answers the OSC 52 read with
  `navigator.clipboard.readText()`, as above. While the program has the mouse, a right-click is
  the program's, not the browser's menu.
- **tvision** (`ari run --backend tvision`): Copy and Paste use tvision's `TClipboard`. That is
  the system clipboard on Windows. On Unix it is `wl-copy`, `xsel` or `xclip` when there is a
  display, else OSC 52. A Paste arrives as a paste of keys into the focused field. The bell's
  menu is tvision's own menu, which has no context menu, so copy a notification from the
  Notifications window (Show all...).

For a backend: the core calls `Backend::next_item_copy(TEXT)` just before an item whose Copy is
not the text it shows (a notification's entry), and the item after it copies what it shows again.
Each backend draws its own menus. `ImGuiBackend::context_item_drawn` reports each item's rect, for
a test.

The tests:

- `cvcgl_imgui_context_menu`: ImGui on a bare context, driven by the mouse and the keys.
- `cvcgl_imgui_text_select`: selecting in place, its Ctrl+C and Copy, in a text, a rich text and
  a text view, and the windows that move by their title bar.
- `ariadne_ftxui_test`'s `ARightClickOnATextOffersCopy`, `AFieldsMenuCutsCopiesAndPastes`,
  `ATextViewsMenuCopiesALineOrAll`, `ANotificationsEntryCopiesItsWholeMessage` and
  `APasteWithNoTerminalToAskSaysHowToPaste`.
- `ariadne_term_graphics_test`'s `Osc52ReadsAndItsAnswer`.
- `ariadne_runtime_test`'s `ANotificationsEntryCopiesItsWholeMessage`.
- `cvcgl_imgui_context_menu` also stands in for a browser's page: the field under the mouse it is
  told of, a right press its editor took (no menu of ours), and what the browser's menu did there,
  which the field takes.
- In a browser: `src/arigl/web/test/arigl_web_clipboard.mjs` runs arigl-web in headless Chrome,
  grants it the clipboard, and right-clicks through the page's own input. On a field it checks the
  editor under the pointer, its text, selection and focus, then the browser's Paste, Cut, Select
  all and Copy there (Ctrl+V, X, A and C with their editing commands, which the menu's items run;
  a headless Chrome shows no menu). It covers our menu's Copy, and from Shift+F10 its Paste, Cut,
  and a refused read followed by Ctrl+V. On ari.html it uses Shift+F10 and Paste through the OSC
  52 read. `arigl_web_mac_keys.mjs` tells Chrome it runs on a Mac and checks Cmd+Z and Cmd+V
  there, and Ctrl again under `?mackeys=0`.
- `cvcgl_imgui_overlay_keys`: ImGuiOverlay's keys from VTK's window with ImGui's Mac behaviours
  on and off, a Mac's missing key-up under Cmd included.

### 5.29 Saving a picture or a video: Save image..., Save video... and `save-url`

An `image:` whose picture comes from a URL or a file (§5.11) has **Save image...** in its context
menu (§5.28), and a `video:` has **Save video...**. As with Copy, the document asks for nothing.
A right-click opens the menu, or a long press on a touch screen. In a terminal, Shift+F10 or the
Menu key opens it on a picture that takes the focus (`fullscreen: true`, or a clickable group
around it).

These have no Save: a picture the host published by name, a decorative video (`controls: false`,
or a video URL in an `image:`), an `audio:`, a `background:`, and a button's or a tray icon's
picture. `save: false` on an `image:` or a `video:` leaves Save out of its menu:

```yaml
- image: ""
  bind: post.media.0.url
  save: false        # no Save image... in its context menu
```

**The bytes** are fetched as the widget's own fetch got them. They go through the host's network
and its allowlist (§10.3), with the widget's `auth:` credential. Without `auth:` they come through
the app's HTTP cache, as the picture's did, so a picture just drawn is not downloaded again while
it is fresh.

**The name** is the last part of the URL's path, percent-decoded and without its query. Its
extension is what the bytes are: a PNG, JPEG, GIF, WebP, AVIF, HEIC, TIFF, BMP or SVG picture, an
MP4, MOV, WebM, Matroska or Ogg video, or an MP3, FLAC, WAV or Ogg sound.

- txwtf's `/uploads/3f9a` holding a PNG is saved as `3f9a.png`.
- `photo.jpg` holding a PNG is `photo.png`. An extension of no known type is kept, and the type's
  is added: `view.php` holding a PNG is `view.php.png`.
- Characters a file name can't hold become `_`, and so does a dot at the start. A name Windows
  reserves (`CON`, `NUL`, `COM1`...) gets a `_` in front.
- A URL with no path part is `image` or `video`. A name is at most 200 bytes, its extension kept.

**Where it goes** depends on the host:

| Host | The save |
|---|---|
| ImGui, natively (`arigl`, cvcGL apps) | The system's Save dialog (SDL3's, like `file-pick`'s Open, §10.8). It opens in the Downloads folder, with the name filled in and a filter for its type. The host writes the file where the user chose, off the frame, and a notification says `Saved NAME to PATH`. |
| The arigl-web page | A browser download: a Blob of the bytes, and a click on an `<a download>` for it. The browser's own downloads list shows it. |
| The ari.html page | The same download. |
| FTXUI and tvision (`ari`) | A new file in the user's Downloads folder, never over a file already there (`photo (1).png`), and a notification naming its whole path (§5.24). |
| A GL window without SDL | As a terminal does. |

- **The Downloads folder.** On Windows it is the Downloads known folder. Elsewhere it is
  `$XDG_DOWNLOAD_DIR`, else `XDG_DOWNLOAD_DIR` in `user-dirs.dirs` (in `$XDG_CONFIG_HOME`, or
  `~/.config`), else `~/Downloads`. It is made when it isn't there. Over SSH it is the remote
  machine's. A host can name another folder (`Runtime::set_save_dir`).
- **In a browser,** the page fetches the bytes as it fetches the picture, so a picture from
  another origin needs that origin's CORS, and a Content-Security-Policy needs it in
  `connect-src`.
- **Safari's click rule.** A browser counts a download as the user's inside a click. Safari counts
  only the click itself, and ImGui sees a click a frame after the browser does. So arigl-web fetches
  the bytes when the menu opens, and the page's own pointer release over Save image... starts the
  download, as §5.28's clipboard calls are made (`cvc::gl::clipboard::arm`). A download whose
  bytes come after the release (a long video still loading, a `save-url` from a program, ari.html's
  menu) starts when they come. Chrome and Firefox allow that. Safari may ask whether to allow
  downloads from the site.
- **One Save dialog at a time.** Another save while one is open is refused (`a Save dialog is open
  already`).
- **A failure** posts an error notification, `Could not save NAME: WHY`: a 404, an origin the host
  doesn't allow, the network off, a full disk. A cancelled dialog does nothing.

**`(save-url URL [OPTS])`**, and `save-url-async`, give a document its own Save button. It does
what the menu's Save does, for any http(s), `file://`, `cvc://` or `state://` URL:

```yaml
- button: Save
  visible_when: (has? "save-url")
  on: (save-url (state-get "view.media.url") (dict "auth" "txwtf"))
```

| option | what |
|---|---|
| `name` | the file's name; its folders are dropped, and the type's extension is added or put in place of another type's. Default: from the URL |
| `mime` | its MIME type. Default: what the bytes are, else what the name's extension says |
| `auth` | the credential the URL is fetched with, as `image:`'s `auth:` (§5.11) |

An unknown option, a value that isn't a string, or a URL that isn't one of those is an error at
the call.

Call it from an action (a button's `on:`), as `file-pick` is called (§10.8): a browser counts a
download as the user's only after a click or a key. The program waits (parks) until the file is
saved, the user cancelled, or the save failed. The wait is an I/O call: it costs one step, however
long the user takes. It returns
`{ok cancelled name size error}`:

- `name` is the file's name as saved: `photo (1).png` when `photo.png` was taken, or the name the
  user typed in the dialog.
- The reply never holds the path, as `file-pick`'s gives no path (§10.8). The notification
  tells the user where it went.
- In a browser, `ok` means the download was handed to the browser.
- A failure is a reply (`ok` `#f`, with `error`), as with the http verbs. It is the program's to
  show: no notification is posted for it.

`(has? "save-url")` is true wherever the document has a backend, and so somewhere to save. A host
that has the verb has the menu's Save too. The verb is bound as it is in every group, so it works
from an isolated document's programs (docs/STATE_EXEC_THREADED.md).

For a backend:

- The core calls `Backend::item_save(MediaSave)` right after a picture that has Save.
- When the user picks Save, the backend hands the `MediaSave` back with `media_save_chosen`. In a
  browser, arigl-web also calls `media_save_prepare` when the menu opens. The core takes both each
  drain (`take_media_saves`).
- `Backend::ask_save_path(SavePathRequest, SavePathDone)` is the host's own Save dialog: ImGui's is
  SDL3's. Without one, the core has a browser page download the file
  (`browser_save_stage`/`browser_save_commit`, [`media_save.h`](../inc/cvc/ariadne/media_save.h)),
  or else writes a new file in the Downloads folder.

The tests:

- `ariadne_ftxui_test`'s `APicturesMenuSavesItIntoTheDownloadsFolder`: Save image... and Save
  video..., a new file beside one already there, the notification, `save: false`, a decorative
  video, and Shift+F10.
- `ariadne_files_test`'s `AriadneMediaSave.*`: the type, the name, a new file, and the Downloads
  folder, `user-dirs.dirs` and `$XDG_DOWNLOAD_DIR` included.
- `ariadne_files_test`'s `AriadneSaveUrl.*`: the verb with a host's dialog (a second dialog
  refused, a cancel), without one, a failure, misuse, and a credential under the host's policy.
- `ariadne_runtime_test`'s `AriadneIsolatedDocs.SaveUrlAsksForAPathOnTheFramesThread`.
- `cvcgl_imgui_context_menu`: Save image... in ImGui, then the dialog, and the file it writes.

### 5.30 A document's own context menu: `context_menu:`

A window, a group, a `viewport` and the document itself can each add items of their own to the
context menu (§5.28). Its items are a menu's `items:` (`menu_item`, `menu` for a submenu,
`separator`), and they know where the menu was opened: what it is over, and over a scene, which
node.

```yaml
# spawn-at, flatten, remove-node, open-card and move-card: the document's functions: (§6.6)
context_menu:                     # the document's own: over the main view, where no window is
  id: scene
  items:
    - { menu_item: Spawn here, on: (spawn-at (get-attr event "x") (get-attr event "z")) }
windows:
  - window: Map
    id: map
    context_menu:                 # over the window, where nothing inside it has a menu
      - { menu_item: Hide the map, on: (state-set "tree.map.open" "0") }
    children:
      - type: viewport
        view: overview
        context_menu:             # over the view: its items get the pick under the pointer
          - menu_item: Flatten here
            visible_when: (= (get-attr event "node") "terrain")
            on: (flatten (get-attr event "x") (get-attr event "z"))
          - menu_item: Remove this crate
            visible_when: (> (length (collections.filter (lambda (t) (= t "cargo")) (get-attr event "tags"))) 0)
            on: (remove-node (get-attr event "node"))
      - group:
        id: card
        context_menu:             # over the card, its text and anything in it
          id: card
          items:
            - { menu_item: Open, on: (open-card) }
            - { menu_item: Pinned, bind: card.pinned }
            - separator
            - menu: Move to
              items: [{ menu_item: Top, on: (move-card "top") }]
        children: [ ... ]
```

- **Where it goes:** on a `window:` (and an `overlay:`), a `group:` (and a `panel:`), a
  `viewport` (any custom widget is one item; a viewport adds its pick), a `table` or a `tree`
  (over all of it; its `event` adds the row or the node it was asked for on, §5.3), or the
  document's top level, where it is the main view's. Elsewhere the loader warns and ignores it. A
  loaded document's top-level one is ignored with a warning (the main view is the outermost
  document's); its windows and groups keep theirs.
- **One menu.** A request to open a context menu (a right-click, a long press, the Menu key or
  Shift+F10) opens one menu. Over a widget that has entries of its own (a field's Cut, Copy,
  Paste and Select all, a text's Copy, a picture's Save image..., §5.28 and §5.29) those come
  first, and then, under a rule, the items of the innermost `context_menu:` around it. Over
  anything else inside one (a viewport, a checkbox, a group's empty space) the menu is that
  `context_menu:`'s items alone. With no `context_menu:` around it, the menu is §5.28's, as it
  always was. So a field in a card shows Cut, Copy, Paste and Select all, then the card's items.
- **Which `context_menu:`:** the innermost around the widget. Over a group in a window, the
  group's; elsewhere in the window, the window's; over no window, the document's. A window
  without one adds nothing over its widgets, not the document's.
- **How it opens:** as §5.28's does, in every host. ImGui: a right-click (one released after a
  drag opens nothing over a widget without entries of its own, since a right-drag pans a view or
  turns the main view's camera), a long press on a touch screen (the menu takes no tap until the
  finger lifts), and the Menu key or Shift+F10 on the focused field, else at the pointer. FTXUI:
  the Menu key or Shift+F10 on the focused widget (with nothing focused, the document's), the menu
  hanging under it, and a right-click under the pointer; Up, Down, Enter and Esc work it. tvision:
  the same keys and clicks, the menu a popup of tvision's own at that place, so a short window
  does not cut it off; opened by a key, its first entry is lit, so Enter picks it (tvision's own
  popups light nothing until an arrow key). An item that runs closes the menu.
- **`event`:** its items' programs (`on:`, and the `on:` of a bound item) and their
  `visible_when:`, `enabled_when:` and `disabled_when:` see an `event` dict, taken when the menu
  opened and kept while it stays open:

  | Field | Value |
  |---|---|
  | `on` | what the `context_menu:` is on: `group`, `window`, `main`, `table`, `tree`, or a custom widget's type (`viewport`) |
  | `row`, `key` | over a `table`, the row it was asked for on (else the first selected; `-1` and `""` for none), its index and its key (§5.3) |
  | `key`, `path`, `name`, `depth` | over a `tree`, the node it was asked for on (else the first selected; `depth` `-1` for none, §5.3) |
  | `id` | that widget's `id:` (a window without one: its title; `""` over the main view) |
  | `menu` | the menu's `id:` (`""` without one) |
  | `via` | `pointer` (a right-click), `touch` (a long press) or `key` |
  | `px`, `py` | where it was opened, in px from the top left of the widget (of the window's content, of the screen for the main view); a terminal counts cells times the cell's px from its window's top left; `0` when a key opened it |
  | `node`, `hit`, `x`, `y`, `z`, `i`, `j`, `k`, `value`, `axis`, `view`, `mods` | over a scene view, the pick at that point, as an `input: pick` viewport writes it (§5.18), strings; over a widget that is no scene view `hit` is `"0"` and the rest `""` |
  | `tags` | the picked node's own `tags:`, a list (empty when none) |

  The main view's pick comes from the host (`Runtime::set_main_view_pick`; the cvcGL host picks
  its scene as the main view draws it, `main_view:` taken out), a viewport's from its widget
  (`CustomEdit::context_pick`). A terminal has no scene view, so there they are empty. Every field
  is always there, so `(get-attr event "node")` never fails. `visible_when:` reading `event` is
  worked out anew for each menu, never reused from the last one. Outside a menu's items `event` is
  `nil`.
- **`id:`** names the menu (`context_menu: { id: <name>, items: [...] }`) so that a document it
  loads can add to it with `contributes: context_menus: <name>` (§6.3,
  [roadmap/ARIADNE_SHELL.md](roadmap/ARIADNE_SHELL.md) §4.7): the items of each one that holds
  `extend.context_menu` follow the menu's own, under a rule and its name, and run in its scope
  with this menu's `event`. A menu without an id takes items from no one. `scene` is the shell's:
  the view in a mounted document's scene window opens it with what that document adds, and the
  main view's menu takes what the document itself adds to `scene`, opening with those alone. A
  menu opens only when it has items, its own or added.
- In a `repeat:`, `{i}` reaches its items: each row's menu acts on its row.
- `(has? "ui.context_menu")` says whether the backend opens them (§5.7): ImGui, FTXUI and
  tvision. Elsewhere a document with them still loads; no menu opens.
- **Mechanism:** the core brackets what a `context_menu:` is over with
  `Backend::begin_context_area` / `end_context_area` (inside `begin_window` for a window's body)
  and asks `begin_context_menu` after it, the main view's after the whole walk. While the backend
  says the open menu holds that area's items, the core emits them (`menu_item_action` and the
  rest). In ImGui the area is one group (the item drawn last inside it stays the last item, so
  `on_click:` and tooltips are unchanged); a menu §5.28's entries opened on a widget inside it
  remembers the innermost area, which appends its items to the same popup, and over the area
  elsewhere the area opens a popup of its own. In FTXUI each widget records its innermost area,
  and the one context menu holds the widget's entries and keeps the area's items as rows after
  them. Hosted on tvision (`Options::host_draws_context_menu`), `hosted_context_menu()` hands the
  menu to the host, which shows it with `popupMenu` and returns the choice through
  `pick_context_entry`. A viewport's pick key and its `on_pick:` event gained `tags`
  (space-separated there).

`ariadne_runtime_test`'s `ARightClickMenusItemRunsWithItsEvent`,
`ARightClickMenuOverAViewportGetsThePickAndItsVisibleWhenReadsIt`,
`TheDocumentsMenuIsTheMainViewsAndARepeatedGroupsMenuActsOnItsRow` and
`UiContextMenuSaysWhetherTheBackendOpensRightClickMenus` check the core; `ariadne_loader_test`'s
`ContextMenusParseOnWindowsGroupsViewportsAndTheDocument` and
`AContextMenuInTheWrongPlaceOrShapeWarns` the loader; `ariadne_ftxui_test`'s
`ShiftF10OpensTheMenuAroundTheFocus`, `TheMenuKeyOpensTheWindowsMenu`,
`ARightClickOpensTheMenuUnderThePointer`, `ShiftF10WithNothingFocusedOpensTheDocumentsMenu`,
`AFieldInACardOffersItsOwnEntriesThenTheCards` and `AHostedContextMenuIsAModelForTheHost` the
terminal; `cvcgl_imgui_document_menu` ImGui's right-click, right-drag, long press and Menu key,
and a text in a card, through its own input; `cvcgl_ariadne_pick` a right-click on a real
viewport (the node and its tags in `event`) and on the main view; the `context_menu` golden
(§12) an open menu; and `ari_run_context_menu_ftxui` / `_tvision` Shift+F10, Down, Enter and Esc
in a tmux pane (`src/ari/tests/context_menu_test.sh`, Linux CI).

### 5.31 The main window: `main_window:`, `front:` and applications' settings pages

*The main window* is the whole window behind every window: the main view, which draws the
document's `scene:`, unless the document says to show something else there. An outermost
document says what in a top-level `main_window:` block, and the shell lets the user choose it in
its Settings window (docs/roadmap/ARIADNE_SHELL.md 4.14).

```yaml
main_window:
  bind: shell.settings.main_window   # read from this subtree each frame
  show: scene                        # the defaults, for leaves the subtree does not hold
  override: ask
front: shell.front                   # the application in the main view
```

The block's literal fields are the defaults for the leaves of the `bind:` subtree, which the
runtime reads each frame from the state tree, so a change shows at the next frame. A leaf that is
empty or unset takes the default. A document without settings writes the fields in the block and
leaves out `bind:`:

```yaml
main_window:
  show: gradient
  gradient: { angle: 135, colors: ["#2b3a55", {color: "#0b0f18", at: 0.8}] }
```

| Leaf | Values | Default |
|---|---|---|
| `show` | `scene`, `image`, `video`, `color`, `gradient` | `scene` |
| `image.src` (`image:` alone in the block) | a URI (§5.11), a local path, or a published image's name | none |
| `image.fit` | `cover` (the window filled, cropped), `contain` (all of it, the colour around it), `fill` or `stretch`, `tile` (its own size, repeated from the top left), `center` | `cover` |
| `video.src` (`video:` alone), `video.fit` | a video URI (§5.13) or a local path; `fit` as `image.fit` | none, `cover` |
| `video.loop`, `video.muted` | `1` / `0` | `1`, `1` |
| `image.auth`, `video.auth` | the name of the credential an http(s) source is fetched with, as an `image:`'s `auth:` (§5.11): only to an origin it is bound to, so never past the allowlist as a typed link is | none |
| `color` | a colour as §5.26 writes one (`r,g,b`, `#rrggbb`) | `0.09,0.10,0.12` |
| `gradient.colors.<i>` | colour `i`, from 0, as many as are set in a row | `#2b3a55`, `#0b0f18` |
| `gradient.at.<i>` | where colour `i` sits, 0..1 | spread evenly |
| `gradient.angle` | degrees, as CSS's `linear-gradient`: 0 runs from bottom to top, 90 from left to right | 180 |
| `override` | `never`, `ask`, `always`: whether an application may take the main window over | `ask` |

- **`scene`** leaves the main view to show, as a document without the block has it. A document with
  a `main_window:` and no `scene:` of its own keeps the host's own stage (arigl's grid and axes) as
  its scene.
- **Every host draws what it can, and the colour stands in for the rest**, so a document never
  fails over it. The runtime asks the backend's capabilities before it draws: `scene` needs
  `gl.scene`, `video` a window that is not a terminal (`term`), `image` real pixels
  (`raster.bitmap`) or a colour terminal's half-blocks (`ui.color`), and `gradient` `ui.color`. A
  host without `ui.color` draws none of it. What is drawn is mirrored to `ariadne.main_window.shows`
  (`scene`, `image`, `video`, `color`, `gradient`, `none`, or empty without a block, and `front`
  while an application's scene is in the main view, below), so a settings page can say when the
  host shows the colour in place of what was chosen.
- **A source is read as a user pastes it** (`main_window_source`): the spaces and line breaks
  around it and the quotes Windows' *Copy as path* adds are taken off; a local path (`C:\...`,
  `C:/...`, `\\host\share\...`, `/...`) is read as a file; a file URI as a browser or a file
  manager writes it (`file:///C:/...`, `file://localhost/...`, `%20` for a space) is read as the
  file it names. The leaf keeps what was written. How its picture or video is doing is mirrored to
  `ariadne.main_window.status` (`loading`, `ready`, `failed`, or empty when no picture is shown)
  and `.error` (why it failed: not found, the network off, no player on this host), so a settings
  page can say why one does not show.
- **A link the user types is fetched past the allowlist**, as an address bar's is: the value a
  user committed in a text field bound to the leaf, or the saved settings brought back
  (`saved:`, below), goes to any origin, with no credential and not through the HTTP cache. The
  host's operator keeps it to the allowlist with a policy line, `user-links allowlist` (§10.3). A
  value a program wrote keeps to the allowlist of the outermost document's principal, as every
  other fetch does. With the network off (arigl and `ari` without `--net`, `--net-allow` or
  `--net-policy`; arigl-web without them in its page's `flags`) nothing is fetched. In the
  browser the link's server must also let the page's origin read it (CORS); where it does not,
  a host whose policy names a media relay (`media-relay`, §10.3) gets the picture or video
  through the hub instead. A link that does not load fails, and `.error` says why (the hub's
  own words when its relay refuses).
- **Every other kind covers the main view.** The host stops drawing it, and its camera stops taking
  the pointer (`SceneAdapter::show_main_view`); the scene stays realized, its world runs on, and the
  other views of it still draw. The colour fills the window first, so it shows around a `contain`ed
  or `center`ed picture, through a picture's transparent pixels, while a picture loads, when it
  failed, and where a host plays no video.
- **A gradient** is CSS's linear gradient: a line through the middle at `angle`, as long as the
  window's corners need, so the first colour reaches one corner and the last the opposite one. It
  blends in sRGB. Places out of order are moved up to the place before them, as CSS does.
- **A picture** loads through the picture cache as a `background:`'s does (§5.12), fetched as the
  document's principal. `tile` and `center` draw it at one picture pixel per display pixel; a
  picture tiny enough to need more than 16384 tiles is tiled at a multiple of its size.
- **A video** plays on a player of its own, silent and looping unless the leaves say otherwise, its
  newest frame drawn as a picture with `video.fit`. It plays only while it is shown.
- **ImGui** draws it on the background draw list, under every window, ahead of the menu bar. The
  backend hook is `Backend::draw_main_window(MainWindowDraw)`, the description in
  [`main_window.h`](../inc/cvc/ariadne/main_window.h) (with the gradient's bands and a picture's
  quads for each fit, so a backend only draws them).
- **FTXUI** draws it behind everything, in place of the host's background picture
  (`FtxuiBackend::set_background`): composed for the screen, each half-block cell the colour, its
  place's blend, or the picture placed for its fit (a picture pixel per terminal pixel for `tile`
  and `center`, by the cell size), in real pixels on a kitty, Sixel or iTerm terminal. It is
  composed again only when what it shows, its picture or the screen's size changes. **tvision**, an
  FTXUI backend in hosted mode, draws it as its desktop (the background body, window `""`).
- **Only the outermost document's** block is read. A mounted document's `main_window:` and `front:`
  are ignored with a warning: it changes what the main window shows only by taking it over.

**Taking the main window over.** `front: <key>` names the key that holds the application in the
main view, by its id (a `mounts:` entry's `as`, a `load:`'s mount id). Writing it is how an
application takes the main window over: the main view then draws that application's scene, in
place of the document's and of the default main window (§6.8, *The main view*). Only an open
application whose scene this host draws can be named: any other `front:` names is emptied at the
next frame, with the reason posted, and the verbs below refuse it by name.

- **`(app-request-view "main")`**, from an application's own programs, asks for it, and returns
  `granted`, `asked` or `refused`. It asks only if it holds `request.main_view` (its `requires:`
  asks, the loading document grants, §5.7); `override` gives the answer: `never` refuses, `always`
  grants, and `ask` posts *<name> asks to take over the main window. Click to allow it.*, whose
  click grants it and holds for the run. A second request while that notice stands posts nothing
  more; a dismissed notice may be asked again. `(app-request-view "window")` gives the main window
  back. From the document's own programs it answers `granted` and changes nothing.
- **`(app-view AS "main"|"window")`** is the document's own (a mounted document's programs get a
  `PermissionError`): it puts application `AS` in front, or takes it back, whatever `override`
  says, since that is the user's choice (a menu's *Show in the main view*).
- Set to `never`, `override` sends an application a request put in front back at the next frame,
  and leaves one the document put there. Quitting or closing the application in front empties
  `front:`, so the default comes back.
- `request.main_view` is read when the request is made, not when the program started: once a
  grant is withdrawn (SH9's *Permissions...*), the application's next request is refused, a notice
  still asking for it goes, and if a request put it in front it goes back, as `never` sends it.

**Changing the main window's look** (docs/roadmap/ARIADNE_SHELL_SH18b.md). An application that
holds `request.main_window` may ask the user to change what the default main window shows, as a
photo viewer's *Set as background* does. Taking the main window over is apart from it: holding one
token gives nothing of the other.

- **`(app-set-main-window LOOK)`**, from an application's own programs, asks to change the look to
  LOOK, a dict of the block's leaves (`show`, `image.src`, `image.fit`, `image.auth`, `video.src`,
  `video.fit`, `video.auth`, `video.loop`, `color`, `gradient.colors.N`, `gradient.at.N`,
  `gradient.angle`); a leaf it leaves
  out keeps the user's value, and a gradient's colours in LOOK are its whole list. It returns
  `granted` (written at the next frame), `asked` or `refused`. With no LOOK it asks for nothing
  and answers what a request would get now. From the document's own programs it raises
  `PermissionError`: those write the leaves themselves.
- **Refused, with nothing posted** and the reason warned once in the application's scope: it does
  not hold the token; the leaf `change` (beside `override`) is `never`, or the user did not allow
  it; LOOK names `override`, a key that is not a leaf, or a value that does not parse; a source is
  one the application could not read itself (a `file:` URI outside a sandboxed document's
  directory, an origin its principal may not reach, a link with the network off), or a published
  image's name or a `state://` URI, which go with the application while the change outlives it. A
  relative path is a file of the application's, resolved in its directory.
- **The user's answer.** `change: always` grants every request; `ask` (the default) asks: at once,
  in the Runtime's asking dialog (who asks, the look in words and drawn small, *Remember*, *Allow*,
  *Don't allow*), when the request comes within a second of the application's own input, else in a
  notice, *<name> asks to change the main window. Click to answer.*, whose click opens the dialog.
  A later request while one waits replaces the look asked for and posts nothing more. The answer,
  `allowed` or `denied`, holds for the run under the application's answers
  (`ariadne.grants.<key>.main_window`, kept across runs with *Remember*); *Permissions...* shows it
  as *Change the main window: Ask each time, Allowed, Not allowed*. A withdrawn token, *Not
  allowed* or `never` takes a waiting question away.
- **The change is the user's.** The shell writes LOOK's leaves under the block's `bind:` key, as if
  the user had picked them, with `set_by` (the application's name) and the look as it was in
  `previous.*`; a notice says *<name> changed the main window. Click to put it back.* At most one
  change a second is written for each application, the latest. A video's `video.muted` is written
  as `1`. Its source is fetched as the shell's on the allowlist: never as a link the user typed.
  A leaf the user changes on the page afterwards makes the look theirs again (`set_by` and
  `previous` go). **`(app-put-back-main-window)`**, the document's own (the Settings page's *Put
  back*), writes `previous` back and removes it; `#f` when no application's change stands.
- **A private file** (SH18b 9.2): LOOK's `image.auth` or `video.auth` names a credential the shell
  fetches the source with, as an `image:`'s `auth:` is fetched. LOOK must name the source it goes
  with, an http(s) one, and the application's principal must hold that credential for the source's
  origin; otherwise the request is refused before anyone is asked. The dialog says *using your
  sign-in to <host>*. A source in LOOK without a credential writes the leaf empty, so the user's
  sign-in never goes with an application's link, and a source the user types on the page drops the
  credential too. The source is fetched as the application's principal, whose credential it is:
  its own store when its catalog entry gives it one. Beside the credential the shell writes
  `image.fetched_as.*` or `video.fetched_as.*`, which the saved settings keep, so this holds after
  the application closes and after a restart. A source the user types drops them; Put back brings
  back `previous.*`'s; a look no application set is fetched as the shell's. While that principal
  has no token for it (a browser after a reload, before the user signs in again) nothing is
  fetched: the colour shows, and `ariadne.main_window.error` says *it needs your sign-in to
  <host>*.

**Applications' settings pages.** A document adds pages of its own to the Settings window of the
document that loads it with `contributes: settings:`, read with it when it loads:

```yaml
contributes:
  settings:
    - page: Display                    # the page's title, after the application's name
      children:                        # widgets of its own, bound and run in its scope
        - checkbox: Show the HUD
          bind: settings.hud
    - page: Driving
      section: main_window             # shown only while it is in the main view
      children:
        - combo: Camera
          bind: settings.camera
          options: [chase, cockpit]
    - page: Tuning
      root: settings.tuning            # or a settings: editor over a subtree of its own (§4)
```

- A page is `children:` (any widgets) or `root:` with what a `settings:` widget takes (`filter:`,
  `groups:`, `search:`, ...). It is bound, and its handlers run, in the contributing document's
  scope with its functions, so it reaches only its own keys.
- **`app_settings: applications`** (or `main_window`; `type: app_settings` with `section:`) is where
  the loading document shows them: each running application's pages of that section, the
  document's own first, then the applications in the order they opened, each under its own section
  titled *<application> — <page>* (a collapsing header in ImGui, a rule and the title elsewhere,
  `Backend::begin_section`). `main_window` pages show only for the application in front, and the
  document's own while no application is.
- A page shows while its application runs, and goes at the next frame after it is quit or closed;
  its values stay in its state, which a closed application keeps for the run (§6.8), so it shows
  them again when it reopens. A document alone shows its own pages where it places
  `app_settings:`.
- `contributes:` also takes `menus:` and `context_menus:`: items for the loading document's menus
  and right-click menus (§6.3).

`ariadne_main_window_test` checks each kind's fallback on a terminal and on one without colour,
FTXUI's cells for a colour, a gradient and a picture, tvision's desktop, and the real `shell.ari`
in FTXUI (its Settings window, an application's page, the note that the colour stands in); and it
checks the description's leaves (written, read back, and copied leaf by
leaf to another app), the literal defaults under a bound subtree, a bad leaf's warning, the
gradient's stops, line and bands and a picture's quads for each fit, each kind handed to the
backend (a published picture, a picture by URI once loaded, a video's frame from a registered
player), a mounted document's block ignored, the override gate (`never`, `always`, `ask` and its
notice clicked in the bell's menu, `never` sending a requested application back and leaving the
document's choice), `app-view` refused to a mount, closing giving the main window back, and an
application's pages while it runs, in front and after it closes and reopens. `cvcgl_ariadne_main_window`
checks each kind in ImGui's pixels: a colour, a gradient at 90, 0 and 135 degrees, a picture in
each fit, a video's frame, the main view not drawn under them, and drawn again for `scene`.

**Kept across runs: `saved:`.** The settings live in the state tree for the run. A document names
what outlives the run in a top-level `saved:` (a key or a list of them; `shell.ari` has
`saved: [shell.settings]`):

```yaml
saved: [shell.settings]     # these keys' leaves, and the applications' records, kept across runs
```

- **Where.** `ari run` and `arigl` keep them in the user's config directory beside the credential
  store (§10.3): `%LOCALAPPDATA%\cvc\shell\<meta.name>.settings` on Windows, else
  `$XDG_CONFIG_HOME/cvc/shell/...` or `~/.config/cvc/shell/...`. The file is JSON, written as the
  credential store is (a temporary file beside it, owner-only, renamed over it), and refused, not
  read and not written over, when another user owns it or others can write it (on Windows: its
  owner, and its access list). In a browser build it is the page's `localStorage`, key
  `cvc.settings.<meta.name>`, for the page's origin; no cookies. `--settings-dir DIR` moves the
  file, `--no-saved-settings` keeps nothing; `snapshot`, `check` and `test` never read or keep any,
  so they draw the same every time. A host turns it on with `AppRuntime::set_settings_store`
  (`saved_settings.h`: `file_settings_store`, `browser_settings_store`, `memory_settings_store`).
- **When.** The kept leaves go back at load, after `state:` and before `init:`, over the seeds; a
  key `--set` wrote before the load keeps its value, and nothing outside the `saved:` keys is
  ever written back, whatever the file says. What changes is written back, the whole file in one
  step, at most four times a second from the drain, and when the runtime goes.
- **Applications.** With `saved:`, each application its `mounts:` open has a record, found again by
  its principal and its document (never by its id, so another document opened under the same id
  gets nothing): its answers to what it asked for while *Remember* is ticked (the asking dialog's
  and *Permissions...*'s), its budget (`<entry>.budget.*`, 4.11 of the shell's design), the
  values its settings pages bind or edit, and the leaves under its own `saved:` keys. They go back
  as it opens: its answers before they are read, so it opens holding what was allowed; its budget
  before it is applied; its values and its own keys' leaves over its `state:` seeds and before its
  `init:`. A closed application's record is kept.
- **An application's own keys.** An application keeps something small for its user (its
  favorites, its last view) the way a document does, with a `saved:` of its own, relative to its
  scope. Run on its own, they are its file's leaves; opened in the shell, or in any document that
  mounts it, they are kept in its record in that document's file, and only there: the outer
  document's own leaves never hold them, and they go back only under the keys the application's
  `saved:` names as it opens. They are kept up to 256 KB an application, keys and values
  together (past it, what it kept last stays, and the feed says so once), so no application can
  stop the shell keeping its own settings. `(has? "saved.mounted")` says whether they will last:

  ```yaml
  saved: [favorites]
  init: |
    (if (has? "saved.mounted") #f
        (state-set "note" "Favorites last until you close the app."))
  ```

  A `load:` module's `saved:` warns and is ignored: what it shows is its document's to keep.

`ariadne_saved_settings_test` checks the format and what it refuses to read back, the owner-only
file replaced whole, a file others can write refused (POSIX modes, a Windows access-list entry for
Everyone) and not written over, the settings surviving a restart (back before `init:`, over a
seed, a `--set` winning), a drain writing what changed, nothing kept without `saved:`, an
application's record (answers, budget, values) coming back as it opens and not for another
document at the same id, an application's own `saved:` keys kept in its record (back over its
seeds and before its `init:`, only under its keys, none for another document at its id, none in the
outer document's leaves, `saved.mounted`), two apps keeping apart, the real `shell.ari`, and the
flags. `ariadne_saved_settings_web_test` (Emscripten, under node) checks `localStorage` across a
reload, an application's own keys too: two node processes on one `--localstorage-file`.
`ari_run_saved_mounted` runs `ari run --settings-dir` twice on a document alone and twice mounted
(`src/ari/tests/saved_mounted_test.sh`).

### 5.32 Dialogs: `modal:` windows, message boxes and file dialogs

A dialog asks the user something and waits. Three kinds come with the Runtime: a document's own
window made **modal**, a **message box**, and a **file dialog**. Each works in every backend:
ImGui (`arigl`, cvcGL apps, arigl-web), FTXUI and tvision (`ari`), and a test's mock. The message
box and the file dialog are drawn by the Runtime with the backend's own widgets, as `file-pick`'s
composed window is (§10.8).

```yaml
menubar:
  - menu: File
    items:
      - menu_item: Open...
        on: (state-set "ui.open" #t)
      - menu_item: Close
        on: (state-set "ui.ask_close" #t)
root:
  - file_dialog: Open a volume
    accept: [.rawiv, .mrc]
    show: ui.open                       # opens while this key is true
    bind: ui.file                       # the picked file's handle ("" cancelled)
    on: (if (!= (state-get "ui.file") "") (data-open "vol" (state-get "ui.file")))
  - message_box: Close the volume? It has changes.
    kind: question
    buttons: [Close, Cancel]
    show: ui.ask_close
    bind: ui.answer
    on: (if (= (state-get "ui.answer") "Close") (data-load "vol" ""))
  - window: Rename
    id: rename
    modal: true                         # the other windows wait for it
    closable: true
    children:
      - input_text: Name
        bind: ui.new_name
```

**Modal windows (`modal: true`).** While a modal window is open, every other window of the
document, its menu bar and its main view are drawn disabled, so they take no input. It comes to
the front the frame it opens. When several are open, the one opened last takes the input. It
closes as any window does (its close box, `tree.<id>.open`, §5.9). An `include:` site may set
`modal:` on a component's window. The backends draw it this way:
- ImGui: a shade over the view under it, which dims the other windows and takes the pointer they
  would get. A new modal window with no place of its own opens in the middle of the view.
- FTXUI: near the middle of the screen the first time, and kept at the front with the keyboard.
- tvision: its desktop raises the window each frame.

The Runtime's own windows (an application's ask, the opening sheet, the notifications) are never
blocked by a modal window.

**Message boxes.** `(message-box TEXT [OPTS])` (and `message-box-async`) shows a message box over
the document. The program waits, as `file-pick`'s does, until the user presses a button (it
returns the button's label) or closes the box (it returns `""`). The wait is one step, however
long the user takes. Its options (an unknown one is an error):

| option | what |
|---|---|
| `title` | its title; default by its kind: `Message`, `Warning`, `Error`, `Question` |
| `kind` | `info` (default), `warning`, `error` or `question`; a warning's and an error's text is drawn in their colour |
| `buttons` | its buttons, left to right: a list, or one comma-separated string (at most 8); default `OK` |
| `input` | a state key, in the program's scope, that a text field under the message edits as the user types. Enter in the field presses the first button. A mounted document's key cannot start with `/` |
| `password` | `#t`: the field shows a mask |

```lisp
(set why "")
(if (= (message-box "Ban this user?" (dict "kind" "warning" "buttons" (list "Ban" "Cancel")
                                            "input" "ban.reason"))
       "Ban")
    (ban user (state-get "ban.reason")))
```

A `message_box:` widget is the same box, declared. Its label is the text (an expression is read
when it opens), and `title:`, `kind:`, `buttons:`, `input:` and `password:` are the options. It
draws nothing of its own. It opens when its `show:` key turns true, and it closes with no answer
if the key turns false first. An answer writes the button's label (`""` for the close box) to
`bind:`, sets `show:` to 0, and then runs `on:` in the widget's scope.

**File dialogs.** `(file-dialog [OPTS])` (and `file-dialog-async`) is the Runtime's own file
dialog: a listing within the document's file access. It takes `file-pick`'s options (`accept`,
`title`, `dir`, `multiple`) and gives `file-pick`'s answer: a list of `{handle name size type}`,
empty when the user cancelled. The program gets a handle, never a path (§10.8). It differs from
`file-pick` in where it looks:
- **A local document** lists the disk, from `dir` (default: the working folder). Unlike
  `file-pick`, it never shows the system's dialog, so it looks and behaves the same in every
  backend.
- **A sandboxed document** (a `file:` or `remote:` principal granted the verb, ARIADNE_SHELL.md
  4.12) lists only its own files (`sandbox_files_root`): no `..` above them, and a name or path
  typed that lands outside is refused (`That is outside this document's files`). One with no
  files of its own gets an error.
- **In a browser page** (arigl-web, `ari.html`): the page's private files, the browser's origin
  private file system (OPFS), in place of a disk. These are the files the user brought in before.
  A **From this computer...** button opens the page's file picker, and the file chosen there is
  kept among the private files, so it is still listed after a reload, and is the answer. A
  browser that cannot write them (no `createWritable`) answers with the picked file itself.
  Without private files (node, an old browser) the listing is the build's file system, as
  natively.

The window shows the folder, a name field (type a name or a relative path, then Enter), the
folders, then the files `accept` takes, and Open and Cancel. A `file_dialog:` widget is the same
dialog, declared: its label is the title, with `accept:` and `dir:`. It opens while `show:` is
true, as a message box does, and writes the picked file's handle (`""` when cancelled) to
`bind:` before `on:` runs. `(file-info H)` gives the file's name and size.

**Stacking.** A dialog opened while another is open goes over it: the one under it is drawn
disabled until the top one is answered. A dialog is over every window of the document, a modal
one included. A killed program closes its dialog, unanswered.

`(has? "message-box")` and `(has? "file-dialog")` are true wherever the document has a backend.
Neither verb is on the sandbox's safe list: a sandboxed document calls them only when granted by
name. Each app keeps its own dialogs.

`ariadne_dialogs_test` checks these, natively and as wasm-mt under node (where the file dialog
lists node's disk). It covers the verbs' answers, a field editing its key, Enter and the close
box, misused options, and a modal window blocking the others and the menu bar. It also covers the
modal window opened last being on top, a dialog over a modal window and over another dialog, a
sandboxed document kept to its files, and the widgets opening and closing with their keys. The
data side is (data-open) (§5.17): the same test opens a picked volume, one whose reads answer
later from another thread, a reload, and a document's File > Open end to end.
`arigl_web_smoke.mjs`'s *a picked volume opens into a dataset* opens a RawIV the page's picker
gives, on the single-threaded and the threaded pages. The browser's private files are not driven
by a test yet: listing them and keeping a picked file there need a person at the page.
[`open_volume.ari`](../examples/ariadne/documents/open_volume.ari) opens a volume through
File > Open and shows it.

### 5.33 Drawing: `canvas:`

A `canvas:` draws the shapes a program keeps in state, in a box of its own, and tells the
document where the pointer is in the drawing's own units and which shape is under it. The shapes
are a display list: each is a child of `<bind>.shapes`, and its fields are its leaves.

```yaml
state:
  plan:
    shapes:
      floor: { kind: rect, x: 0, y: 0, w: 16, h: 10, fill: "#1d2430", hit: none, z: -10 }
      sofa: { kind: group, translate: "3, 7.5", hit: whole, tip: Sofa }
      sofa_seat: { kind: rect, parent: sofa, x: -2, y: -0.6, w: 4, h: 1.2, r: 0.2,
                   fill: "#4f7cac" }

windows:
  - window: Floor plan
    children:
      - canvas: Plan
        bind: plan                  # the display list: plan.shapes.<name>.*
        size: [480, 300]            # px
        view: [0, 0, 16, 10]        # its own units: x, y, width, height (metres)
        pick: plan.selected         # a click writes the shape's name here
        pointer: plan.hover         # the shape and point under the pointer
        on_drag: |
          (if (!= (get-attr event "shape") "")
            (state-set (str-concat "plan.shapes." (get-attr event "shape") ".translate")
                       (str-concat (get-attr event "cx") "," (get-attr event "cy"))))
```

[`canvas_floor_plan.ari`](../examples/ariadne/documents/canvas_floor_plan.ari) is this plan,
whole.

**Shapes.** `kind` is `rect`, `circle`, `ellipse`, `line`, `polyline`, `polygon`, `path` (SVG
path data in `d`), `text`, `image`, `sprites` or `group`; ARIADNE_SPEC.md §10.3 lists each one's
leaves. A shape is filled with `fill` and outlined with `stroke` and `width`; it is placed by
`translate`, `rotate`, `scale` and `matrix`, and by its group's (`parent`). Shapes are drawn by
`z`, then by name; a group's members come right after the group.

**Units.** `view:` is the part of the drawing the box shows, in whatever units the document likes
(metres above); `fit:` says how it fills the box, and `y_up: true` turns y upward, as a plot's.
Without `view:` a unit is a px. A text's `size` is in px, whatever the view.

**The pointer.** Every handler's `event` has the pointer in px (`x`, `y`, `dx`, `dy`) and in the
drawing's units (`cx`, `cy`, the drag `dcx`, `dcy`), the shape under it (`shape`, `""` for
none), the point in that shape's own units (`lx`, `ly`), its groups (`parents`), a sprites
batch's instance (`index`) and a text's link (`link`, `href`). The press, the move and the
release are `on_drag_start:`, `on_drag:` and `on_drag_end:`, and a drag names the shape it began
on until it ends, even once the pointer leaves it: so a program drags a shape by writing its
`translate` from `cx` and `cy`, and the next frame draws it there. `pick:` keeps the clicked
shape and point, and `pointer:` the hovered ones, for a document that would rather read state
than handle events. A shape with `hit: none` is never under the pointer (the floor above); a
group with `hit: whole` is named for any of its members (the sofa).

**Moving many things.** A program rewrites only the leaves that change. A group's `translate`
moves all its members with one write; a `sprites` batch moves all its instances with one write
to `at`. An application in a sandbox gets at most 2000 writes a frame through the gate
(ARIADNE_SHELL.md SH17), so a list it animates is built this way.

**Speed.** The canvas reads again only the shapes that were written since the last frame, and
builds again only those whose drawing changed: a shape whose `translate` alone changed is moved,
not built again. A terminal (FTXUI, tvision's windows, `ari.html`) draws it as a picture,
rasterized again only when what it shows changed: half-blocks, two pixels a cell, or the
terminal's own pixels with kitty, Sixel or iTerm. Its texts are cells, in their styles, each line
on the row it is hit on; a column is 8 canvas px and a row as many as keep a px square (16 on a
cell twice as tall as wide). A press is hit at its cell's middle. Without colour, or with
`terminal: text`, a backend draws the text form: the label, its size and count, and a line for
each shape with a `tip` or a text, which picks that shape.

## 6. Composition: include / import / load

Three mechanisms compose documents. They differ in **isolation**, not in how they
fetch:

| mechanism | fetch | scope |
|-----------|-------|-------|
| `include:` | none — an in-document `units:` template | **shares** the enclosing chroot |
| `import:` | cross-file | **shares** scope (merges `units:` only) |
| `load:` | cross-file | **own** `includes.<as>` chroot (isolated module) |

### 6.1 `include:` — template instantiation

`expand_include` ([`loader.cpp`](../src/cvc/ariadne/loader.cpp)) instantiates a
`units:` template: it clones the unit (`YAML::Clone`) and does a single-pass `{name}`
token substitution from the `include:`'s `args:`. Units are collected before the body,
so instantiation is order-free. A name-keyed expansion-stack guard (in `expand_include`,
[`loader.cpp`](../src/cvc/ariadne/loader.cpp)) refuses recursion and fan-out; an
unknown unit warns and renders empty. The `include:` entry is a level of the document's nesting,
and the unit's widget goes on a level below it (§6.7). `include:` is the static counterpart of
`repeat:`.

A unit may declare its parameters with defaults in an `args:` map beside its widget keys; the
include site's `args:` override them, and a `{token}` with neither stays literal. That is how a
shipped component binds a sensible node when included bare and any node when told:

```yaml
units:
  panel:
    args: { node: volume, title: Volume }   # declared defaults
    window: "{title}"
    id: "{node}_panel"
    children:
      - tf_editor: Transfer function
        bind: graphics.root.children.{node}.transfer_function
windows:
  - include: panel                # node=volume
  - include: panel
    args: { node: skull, title: Skull }
```

Any widget may carry an `id:` (not only windows): it names the instance a backend keys its
per-instance state on and that the core persists view state under (`tree.<id>.*`). An include
site may override the unit's `id:`, so two instances of one unit stay distinct. When the unit is a
window, the include site may also give it its own `pos:`, `size:`, `layout:`, `frame:`,
`closable:`, `maximizable:`, `resizable:` and `drag_anywhere:` (§5.8, §5.9). Each replaces the
unit's only where it is given, so a document arranges shared panels without forking them.

Args are strings. A unit takes whole widget lists through **slots**: a `- slot: NAME` item in
any of its widget lists marks where they go. The include site's `slots: {NAME: [...]}` puts its
widgets there, in place of the item; a single widget map works too, and a slot left unfilled is
dropped. The include site's widgets are its own: the unit's args are not substituted into them,
though a `repeat:` around the include still substitutes `{i}`.

```yaml
units:
  framed:
    args: { title: Untitled }
    type: group
    children:
      - text: "{title}"
      - slot: body
      - slot: footer
windows:
  - window: W
    children:
      - include: framed
        args: { title: Hello }
        slots:
          body: [ { text: first }, { button: Go, on: go } ]
```

### 6.2 `import:` — shared-scope library merge

`process_imports` ([`loader.cpp`](../src/cvc/ariadne/loader.cpp)) resolves a URI (or
list) through the shared resolver relative to the document's `base_dir`, merges another
`.ari`'s `units:` into scope, and recurses into that library's own imports. It dedups
and cycle-guards on the resolved `canonical` identity (in `process_imports`,
[`loader.cpp`](../src/cvc/ariadne/loader.cpp)), capped at `kMaxImportDepth = 32` /
`kMaxImports = 4096` (`loader.cpp`'s constants). Local units
override imported ones. This is how a document composes a library of shipped panels. A library
whose `meta:` says `test_only: true`, such as `cvc://testing/stubs.ari`, is imported only by a test
run (`ari test`, `arigl test`) and skipped with a warning anywhere else (§13, "Stubbing host
verbs").

An entry may be `{uri: URI, optional: true}`: a library the host may not have (a component
newer than it), whose absence is no warning, so `ari test` does not fail on it. A document's
own unit marked `fallback: true` stands in for a unit of that name only where no import defines
it, so a document adopts a shipped component and still runs on hosts without it:

```yaml
import: [{uri: cvc://components/card.ari, optional: true}]
units:
  card: {fallback: true, type: group, children: [...]}   # used where card.ari is not there
```

### 6.3 `load:` — isolated sub-module mount

`expand_load` ([`loader.cpp`](../src/cvc/ariadne/loader.cpp)) mounts an external
fragment as an **isolated module** in a fresh sub-context (its `units:` are its own),
based at its own directory. Guards: a resolved-URI cycle set, a per-chain depth cap
`kMaxMountDepth = 32`, and a document-wide aggregate cap `kMaxMounts = 256` (checked in
`expand_load`, [`loader.cpp`](../src/cvc/ariadne/loader.cpp)) that catches the `K^depth` fan-out
a depth cap alone would miss. The `load:` entry is a level of the document's nesting, and the
fragment's widgets go on below it (§6.7). The mount id is the explicit `as:`, else it is derived from
the URI basename, sanitized to a single state segment, with sibling duplicates
disambiguated `_2` / `_3`. A mounted module is sandboxed to its own state sub-prefix
(§7) and reaches the parent only through explicitly granted `link:` holes, and calls only the
functions its mount grants (§6.6).

A module's own programs are its `init:`, its `on_tick:` and its widgets' actions. What they need
from the host goes in the module's own `requires:` (§5.7). The loader
captures `init:` and `on_tick:` onto the mount wrapper (`Widget::init_script`,
`Widget::tick_script`), and the runtime runs both at the sub-prefix with the mount's functions:
`init:` once, `on_tick:` as the mount's own tick resident (§2.3). Its `state:` (§5.3), captured as
`Widget::state_seeds`, is written at the sub-prefix just before its `init:`. So a module can own a
loop, a request poller say, and be tested on its own with `ari test` (§13).

`on_key:`, `on_pointer:` and `on_signal:` are the outermost document's unless a module asks for
them and its parent grants them. Raw input and signals belong to the document, not to whatever
it mounts: a module that saw every key could read what is typed into the parent's fields, and two
modules could not both decide what Ctrl-C does. A module reacts to its own widgets. When it needs
more, it asks in its `requires:` for a grant token (§5.7), and the `load:` grants it:

```yaml
root:
  - load: fe_lab.ari
    grants: [delegate.keys, {delegate.signals: [SIGTERM, SIGHUP]}]   # what it may take
    deny: [extend.tray]                                              # ... or not (a default)
    argv: [--preset, bone]                                           # its command line (§5.6)
```

- `grants:` lists tokens, or `{delegate.signals: [...]}` and `{net.origin: [...]}` to grant only
  those signals or origins. With none, the module is granted `extend.tray` and `extend.settings`,
  as every loaded application has had; `grants: []` gives nothing; `deny:` takes tokens away.
  A module grants its own loads only what it holds, so a grant never widens down the tree. An
  unknown token warns.
- A module that holds `delegate.keys` has its `on_key:` and its `keys:` bindings (at its own
  `keys.<id>`) run for the keys it has the focus for, `delegate.pointer` its `on_pointer:` for the
  pointer over its own windows, `delegate.signals` its `on_signal:` for the signals passed on to
  it (§6.8 says which, and when). Without the token each is ignored with a warning, as before.
- `argv:` is the module's command line, parsed by its own `args:` block (§5.6).

The parent's input still comes first: its `on_key:` sees every key, and a key one of its `keys:`
bindings has never reaches a module. The parent can also pass on what the module needs through a
`link:` hole, which the module's `on_tick:` can read.

A module with a `menubar:` of its own is an application: its bar becomes one menu of the outer
bar, with Restart and Quit, and its tray icons join the outer tray (§5.25). The loader names it
by the fragment's `meta.name` (`Widget::app_name`), else by the mount id.

**A module per child of a key.** A `load:` with `repeat: {children: KEY}` (§6.5) mounts the
fragment once per child of `KEY`, while the document runs: a child added mounts a new instance,
and a child taken out unmounts its instance. With `as: "{key}"` each instance's mount id is its
child's name, so it is mounted at `includes.<name>`. Its `link:` targets, its `name:` and its
handlers take `{key}` as they take `{i}`:

```yaml
windows:
  - load: site.ari
    as: "{key}"                     # includes.tx_wtf for sites.tx_wtf
    repeat: {children: sites}
    name: sites.{key}.title
    link:
      session: {to: "sessions.{key}", mode: rw}
```

- **Its mount id.** `{key}` and `{i}` are the only parts of `as:` kept as written; the rest is
  sanitized as before. With a token, the instance's sub-prefix is `as:` with it filled in. Without
  one, the child's name is appended, as a count's index is: `as: site` mounts `includes.site.<name>`.
  A name's characters other than letters, digits, `_` and `-` are `_` in the sub-prefix, so a
  child always makes one segment. A `{key}` in `as:` without `repeat: {children: ...}`, or an `{i}`
  without any `repeat:`, warns and is taken literally (`_key_`).
- **An instance is its child.** Its sub-prefix, its holes, its `init:` and its `on_tick:` resident
  belong to the child. A sibling added or taken out does not move it: it keeps its state, its
  `init:` is not run again and its resident runs on. A positional `repeat:` count would shift
  every instance after the change onto its neighbour's sub-prefix.
- **A child taken out** has its resident stopped and its instance freed at the next frame. Its
  state stays under its sub-prefix, as a quit application's does. If the child comes back, the
  instance is made again over that state, and its `init:` does not run again (it ran once for the
  sub-prefix).
- `examples/ariadne/documents/sites.ari` mounts `apps/site.ari` per site, with Add and Remove.

A module adds to the document that loads it in a top-level `contributes:` block
([ARIADNE_SHELL.md](roadmap/ARIADNE_SHELL.md) 4.7):

```yaml
contributes:
  menus:                     # extend.menubar
    File:
      - { menu_item: Export STL..., on: (export-stl) }
  context_menus:             # extend.context_menu
    scene:
      - { menu_item: Smooth this mesh, on: (smooth-mesh (get-attr event "node")) }
```

- **Menus** are matched by title: the items join the parent's menu of that title (one straight in
  its bar), after its own, under a rule and the module's name, which is drawn dimmed and never
  runs, so a module cannot pass an item off as the parent's. An item runs in the module's scope
  with its functions, never in the parent's. A title the parent has not got, and every title
  without `extend.menubar`, goes in the module's own application menu.
- **... or by id** (SH19c, ARIADNE_SHELL.md 4.7): a lower-case key (`help`, `settings`: a letter,
  then letters, digits and `_`) also matches a menu of the parent's bar whose `id:` it is, whatever
  its title. `components/shell.ari`'s Help and Settings menus have the ids `help` and `settings`.
  With no home, such a menu goes in the module's own menu titled by the key, capitalised (*Help*).
  Within a module's part, items sort by `section:` (as text; none first), then `order:` (a
  number, 0 by default), then as written:

  ```yaml
  contributes:
    menus:
      help:
        - { menu_item: About FE Lab, on: ..., section: a }
        - { menu_item: Lab notes, on: ..., section: b, order: 1 }
  ```
- **Right-click menus** are matched by id (`context_menu: { id: ... }`, §5.30), with
  `extend.context_menu`, the same way; their items get the menu's `event`.
- **Alone**, a document adds the same items to its own menus (with no name: they are its own),
  and a menu title its bars have not got becomes a menu of its first bar.
- `settings:` adds pages to the parent's Settings window (§5.31).

A document names the settings the modules it loads may change in a top-level `shares:` block
(ARIADNE_SHELL.md 4.8):

```yaml
shares:
  settings:
    theme: shell.settings.theme      # a module with access.settings finds it at host.settings.theme
```

- A module holding `access.settings` for a name finds it at `host.settings.<name>` in its own
  scope, a read-write `link:` hole the runtime plants (§7.4); with `access.settings.read` it is
  read-only. `grants: [{access.settings: [theme]}]` limits the names. The document's other keys
  stay out of reach.
- A name is `[A-Za-z0-9_-]`; a key is the document's own (not empty, not app-root-absolute, not
  an expression). An entry at or above the key `main_window:` reads `override` from is refused:
  whether applications may take over the main window is the user's answer.
- A withdrawn token (§6.8, *Permissions...*) takes its holes away at the next frame.

A module keeps its scene ([ARIADNE_SHELL.md](roadmap/ARIADNE_SHELL.md) 4.3, 4.4). The loader
carries its `scene:`, `scenes:`, `data:` and `assets:` on the mount (`Widget::mount_scene`,
[`mount_scene.h`](../inc/cvc/ariadne/mount_scene.h)); its `keys:` are its grants' (above):

- **Its datasets** are bound at its sub-prefix (`<sub>.data.<name>`, relative to its own
  directory) as it is first drawn, just before its `state:` and `init:`, so `init:` reads their
  status as a document's does. A dataset whose URI is an argument (`uri: { arg: <name> }`) takes
  it from the module's own command line (§5.6, *A mounted document's own command line*); one its
  `args:` does not declare, or not given with no default, is not loaded, with a warning.
- **Its scene** is realized at its sub-prefix by a host with a scene (§5.18, *Scenes of mounted
  documents*) and shown in its scene window, a window the loader adds to the module's tree
  (`tree.ariadne_scene`, titled by its name), shown once the scene is realized
  (`<sub>.ariadne.scene` is `1`). `view: window` on the `load:` says so, the default; `view: main`
  puts it in the document's main view once, as its front application (§6.8, *The main view*), and
  then `<sub>.ariadne.scene` is `main`. A host that draws no mounted scene warns that it is not
  drawn (its world still runs), but for a module that lists `gl.scene` as optional on a host
  with no scene at all, whose optional entry's warning says so already. A `load:` under
  `repeat:` has a scene per instance, each at its
  instance's sub-prefix (`includes.<as>.<i>`, or the one its `as:` tokens make), realized as the
  instance appears and taken down as it goes; the main view does not show one.
- **Its world** steps on a world clock of its own, at its `clock: hz`, else at the rate of the
  clock above it (the document's). The clock is the app's, kept by the sub-prefix
  ([`scene_clocks.h`](../inc/cvc/core/scene_clocks.h): `cvc::scene_clock(app, prefix)` is the
  clock of the scene at a prefix or the nearest one above it), so its physics, animations and
  `sim.*` keys (at `<sub>.sim.*`) are its own. It keeps stepping while its scene is drawn nowhere,
  unless `in_background: hold`: then it stops while its scene window is closed or collapsed and no
  other view of it is drawn, and goes on when one is. Its `on_tick:` and actions run either way.
- **Its keys** are bound when it holds `delegate.keys` (above): each binding's key is at
  `keys.<id>` in its scope, written there only where unset, and a key-down runs the binding's `on:`
  there while the module has the focus, no text field outside it has the keyboard, and no binding
  above it has the key. Without the token its `keys:` warn and are ignored.

To mount one document per child of a key, the same document with the same grants each time, use
the repeat above. To mount documents while the document runs, picked by the user or a program,
use a `mounts:` slot (§6.8).

### 6.4 The URI resolver

All external references (`import:`, `load:`, scene `source:`, `fetch`) go through one
resolver ([`inc/cvc/ariadne/uri.h`](../inc/cvc/ariadne/uri.h)):
`parse_uri` → `resolve(uri, base)` → `{ok, content, canonical, error}`. The grammar is
`<scheme>://<path>[?query]`; a bare path is `file`. Schemes:

- **`file://`** — built-in, app-free.
- **`state://…?value | ?data | ?children`** — reads from the `cvc::state` tree
  ([`uri_state.cpp`](../src/cvc/ariadne/uri_state.cpp)).
- **`http(s)://`** — **opt-in**: registered when the host turns the network on (`ari` /
  `arigl --net-allow ...`, §10.3), which registers the app's HTTP cache
  (`register_cached_http_uri_handler`, "The HTTP cache" in §10.3), or by a host calling
  `register_http_uri_handler()` (or the cached variant) itself. It is *not* registered by
  default — see the caveats (§11).
- **`cvc://<relpath>`** — a location-independent component path, searched along
  `$CVC_ARIADNE_PATH` → host-supplied extra dirs → `share/libcvc/ariadne` beside the file
  holding libcvc (`<lib>/..` or `<bin>/..`, so a relocated install such as a cvcpkg prefix
  finds its own library) → the compiled-in install datadir `<prefix>/share/libcvc/ariadne`
  → cwd (`register_cvc_uri_handler`). Use this for shipped components so a document does
  not hard-code install paths.

The `canonical` field is the identity used for cycle-guarding and for resolving
relative bases in nested composition.

### 6.5 The shipped component library

`src/cvc/ariadne/components/` (installed to `<prefix>/share/libcvc/ariadne/components`
and embedded in the wasm demos) holds reusable windows a document imports by `cvc://` and
includes, at the top of the directory and in its collections (below). The `libcvc` cvcpkg bundles
and the release tarballs carry the directory from 3.7.10.
Earlier native bundles left it out, so with those a host needs `CVC_ARIADNE_PATH` pointing at a
copy (a libcvc checkout's `src/cvc/ariadne`). Each binds state keys a C++ object owns, so it needs no host code.

**Collections.** A domain's components sit in a subdirectory of the library, a collection, and a
document imports one by its path there: `cvc://components/<collection>/<file>.ari`.

| collection | holds |
|---|---|
| `volume/` | `volume_grid`, `volume_grid_segmentation`, `volren_controls`, `volslice_controls`, `transfer_function`, `volume_filters`, `hls_surface` |
| `mesh/` | `mesh_tools`, `fe_controls`, `contour_tiler`, `tight_cocone` |
| `mol/` | `molecule_view`, `surface`, `rcsb`, `dock_results` (arimol's windows; TexMol's later phases add theirs) |
| `dev/` | `processes`, `py_console`, `state_inspector`, `exec_console` |
| `params/` | a generated panel for each parameter table (*Parameter panels*, below) |

- **The indexes.** The top [`INDEX.ari`](../src/cvc/ariadne/components/INDEX.ari) lists the
  collections (`collections:`) and the components still at the top (`catalog:`). Each collection
  has an `INDEX.ari` of its own in the same shape, its entries' `file:` relative to the collection.
- **Node types.** Every catalog entry names the scene node types its component can drive in
  `nodes:` (`[]` for none). A document that can't run without a registered type names it in
  `customs:` (`- node: volume_grid` with `required: true`, §5.4), which arigl and the other cvcGL
  hosts check before they build the scene.
- **Old paths.** A component that moved into a collection left a forwarder at its old path, a
  document with one `import:` of the new path. An import brings the imported document's units and
  functions, the ones it imports included, so `import: cvc://components/volume_grid.ari` gets what
  it got before. The top index's `moved:` lists the forwarders. They go in a later major release,
  so a new document names the new path.
- **Unit names** are one namespace across every import (§6.1). Units keep their names when their
  file moves, and a new unit in a collection starts with the collection's name where a plain name
  could clash (`mol_surface`, not `surface`).
- **Paths stay inside the library.** A `cvc://` path is relative to the search path, and the
  resolver refuses one that could leave it: a `..` segment (with `/` or `\` between segments), a
  leading separator, or a `:` (a drive or a stream), on every platform. A component imports
  another by its `cvc://` path, in a collection as at the top (`volume/volume_grid.ari` imports
  `cvc://components/volume/transfer_function.ari`).
- **The check.** `AriadneComponents.ShippedComponentsLoadClean` walks the library, collections
  included. It fails on a file its directory's `INDEX.ari` doesn't list, an entry without `file:`,
  `unit:` or `nodes:`, and a subdirectory the top index doesn't list. A new collection is a
  directory, its `INDEX.ari` and an entry in the top index's `collections:`.

The components, by unit (the collection, where one holds it, in parentheses):

| component | drives |
|---|---|
| `viewer_settings` | a viewer (arg `viewer`, default `main`): the frame-rate readout, UI size, grid / origin axis / scene bounds, camera and shadows in one window |
| `stage_lighting`, `scene_controls`, `camera_controls` | a `rig:` light, `shadows:`, a viewer's camera (arg `viewer`) |
| `display_toggles`, `sim_transport`, `raster_view` | `show.*` layer keys, `sim.*` + host verbs, a host-published image (arg `keys`, default `raster`) |
| `nav_lab_stats`, `nav_lab_ledger` | several navigation policies side by side: their Stats and Ledger from a run log at a tick, written by cvc::nav's `publish_tables` / `publish_charts` (host verbs `arms.retarget`, `arms.seek`; [NAV_LAB.md](NAV_LAB.md)) |
| `nav_lab_events` | a replayed run log's events on a timeline, those showing at the play head, and the pair column drawn as links between the agents, written by cvc::nav's `replay_view` (host verb `arms.seek`; the host draws the frame's links and zones; [NAV_LAB.md](NAV_LAB.md#replay)) |
| `nav_lab_scrub`, `nav_lab_training`, `nav_lab_episode` (`nav_lab_scrub.ari`) | the checkpoint scrubber: checkpoint k beside step 0, the deployed metric, the training curve, the episode's time, written by `cvc::nav::scrub_view` (host verbs `scrub.prev`, `scrub.next`, `scrub.pick_step`) |
| `volren_controls`, `volslice_controls` (`volume/`) | a `volren` / `volslice` node (arg `node`, default `bunny_volume`) |
| `forest_controls`, `sea_controls`, `sky_controls` | a `forest_trees` / `wave_sea` / `cloud_sky` node (arg `keys`, below) |
| `world_controls` | a `generated_world` node (§5.4; arg `keys`) |
| `world_source` (+ `world_source_controls`) | a scene's worlds (`world: <name>` on its nodes): which world is on (generated, a data bundle, a terrain, a flat ground), its settings, Regenerate or load another bundle, and the ready revision other panels wait on (args `world`, `keys`, `data`, `as`, `title`, `id`) |
| `world_physics` (+ `world_physics_controls`) | a scene's physics world: on / off, pause, speed, step and restart, and its stats (bodies, awake, contacts, step time and its plot, bodies by node, a line per vehicle) (args `physics`, `title`, `id`) |
| `vehicle_selector` (+ `vehicle_selector_controls`) | a world document's vehicles (`world: vehicles: archetypes:`): pick one on a studio set (a `vehicle_preview` node in a `scenes:` entry), set it within its ranges, its controller and identity, spawn it into the scene's physics world, and remove spawned ones (args `vehicles`, `entities`, `scene`, `view`, `title`, `id`) |
| `spawn_points` (+ `spawn_points_controls`) | a world's spawn points on a minimap: add, remove or tag points (team, vehicle), the policy a spawn follows, and points suggested along the roads (args `spawns`, `view`, `title`, `id`) |
| `swarm_controls`, `swarm_minimap` | a `nav_swarm` node (§5.4, "Swarms"; arg `swarm`, its `keys:`): what its next build makes, its layers, the chase camera and the avoidance; and its minimap, a map view where a press drags a rally point or follows a vehicle |
| `water_controls` | a `water` node (arg `keys`, default `water`) |
| `boat_controls` | a `boat` node's helm: drive, throttle, rudder, goal, and what it does (arg `keys`, default `boat`: the node's id or `keys:`) |
| `weather_controls` | a `weather` node: the weather now, a storm started upwind or overhead, the sky cleared, the weather's time scale, the rain's effects, the lightning and the wet friction (arg `keys`, default `weather`) |
| `wind_controls` | the scene's one wind (`wind.speed`, `wind.dir`, `wind.gustiness`; §5.4 "Wind") |
| `mesh_tools` (`mesh/`) | a `mesh_lab` node (§5.4; arg `node`, default `mesh`) |
| `fe_controls` (`mesh/`) | an `fe_lab` node (§5.4; arg `node`, default `domain`) |
| `contour_tiler` (`mesh/`) | a `contour_lab` node (§5.4; args `node`, default `contours`, `title`, `id` and `slices`, the slice range's slider end): the component picker, the slice range, the tiler's parameters, Tile, Stop and Load, and a progress bar naming the slice pair |
| `tight_cocone` (`mesh/`) | no node: a point set the app holds, a dataset's geometry (args `source`, default `points`, and `item`, default `geometry`), and Tight Cocone's surface through it ([`tight_cocone.h`](../inc/cvc/geometry/tight_cocone.h), VolumeRover's TightCocone). Run starts `cocone.tight-start` on `data.<source>.<item>` with the parameters at `<job>.params.*` (arg `job`, default `tight_cocone`; the table's fields, [PORT_PARAMETERS.md](PORT_PARAMETERS.md)), its progress and Stop in the window. Call `(tight-cocone-step JOB RESULT)` from `on_tick`: it seeds the parameters, and once a run is done puts its surface in the dataset RESULT (arg `result`, default the source) as the output `surface` (`data-put`, §5.17), its counts under `<job>.info.*`; a node with `source: { data: <result>, item: surface }` draws it. `examples/ariadne/documents/tight_cocone_lab.ari` is the demo |
| `molecule_view` (`mol/`) | a `molecule` node (§5.4; args `node`, default `molecule`, `title`, `id` and `pick`, an `input: pick` viewport's key, default `molecule_pick`): the entry and its counts, the build's progress, style, colouring, which atoms, the sizes the style uses, a row per chain to show or hide it, and the atom a pick landed on. It loads no file; `examples/ariadne/documents/molecule_view.ari` is the demo (1GRL and 4HVP) |
| `surface` (`mol/`) | no node: a molecule the app holds, a dataset's molecule (args `source`, default `molecule`, and `item`, default `molecule`), and its molecular surface ([`surface.h`](../inc/cvc/mol/surface.h), TexMol's molecular surface): an SES field ([`ses.h`](../inc/cvc/mol/ses.h)) or a Gaussian blur ([`blur.h`](../inc/cvc/mol/blur.h)), then the isosurface through it. Run starts `mol.ses-start` or `mol.blur-start` on `data.<source>.<item>` and then `mol.surface-start` on the field, with the parameters at `<job>.ses.*`, `<job>.blur.*` and `<job>.params.*` (arg `job`, default `mol_surface`) in PP1's generated panels (the `mol_ses`, `mol_blur` and `mol_surface` tables), its progress, the stage and Stop in the window. Call `(mol-surface-step JOB RESULT)` from `on_tick`: it seeds the parameters, and once the surface is done puts it in the dataset RESULT (arg `result`, default the source) as the output `surface`, beside the molecule, and the field as `field` (`data-put`, §5.17), with the isovalue, the triangles, the area and the volume under `<job>.info.*`. arimol includes it |
| `pocket_tunnel` (`cvc://components/mesh/pocket_tunnel.ari`) | no node: a surface the app holds, a dataset's geometry (args `source`, default `surface`, and `item`, default `geometry`; only its points are read), and its pockets, tunnels and voids ([`pocket_tunnel.h`](../inc/cvc/geometry/pocket_tunnel.h), VolumeRover's and TexMol's PocketTunnel). Run starts `pocket-tunnel.compute-start` on `data.<source>.<item>` with the parameters at `<job>.params.*` (arg `job`, default `pocket_tunnel`), shown in PP1's generated panel (§7.5 of the apps roadmap; the table's fields, [PORT_PARAMETERS.md](PORT_PARAMETERS.md)), its progress and Stop in the window. Call `(pocket-tunnel-step JOB RESULT)` from `on_tick`: once a run is done it puts the shown features' facets, in the legacy colours, in the dataset RESULT (arg `result`, default the source) as the output `pockets`, and the counts and each shown feature's mouths and volume under `<job>.info.*`. `examples/ariadne/documents/protein_features_lab.ari` is the demo |
| `secondary_structures` (`cvc://components/mesh/secondary_structures.ari`) | no node: a surface the app holds (a map's isosurface, in Å for a molecule; args `source`, default `surface`, and `item`, default `geometry`), and its helices and sheets ([`secondary_structures.h`](../inc/cvc/geometry/secondary_structures.h), VolumeRover's and TexMol's SecondaryStructures). Run starts `secondary-structures.compute-start` on it; Select runs `secondary-structures.select-start` on the skeleton the last run kept, with the helix and sheet parameters as they are now (keys under `<job>.select`). The parameters are at `<job>.params.*` (arg `job`, default `secondary_structures`) in PP1's generated panel. Call `(secondary-structures-step JOB RESULT)` from `on_tick`: it puts a finished run's or Select's helices (cylinders), sheets (polygons) and skeleton (lines) in the dataset RESULT as the outputs `helices`, `sheets` and `skeleton`, and the counts, the helices' lengths and the sheets' areas under `<job>.info.*`. `examples/ariadne/documents/protein_features_lab.ari` is the demo |
| `curation` (`cvc://components/mesh/curation.ari`) | no node: a surface the app holds, a dataset's geometry (args `source`, default `surface`, and `item`, default `geometry`; only its points are read), with all but its largest pockets and tunnels filled ([`surface_curation.h`](../inc/cvc/geometry/surface_curation.h), VolumeRover's Curation). Run starts `curation.compute-start` on `data.<source>.<item>` with the parameters at `<job>.params.*` (arg `job`, default `curation`), shown in PP1's generated panel (the merge ratio, the pockets and tunnels kept, Tight Cocone's angles; [PORT_PARAMETERS.md](PORT_PARAMETERS.md)), its progress and Stop in the window. Call `(curation-step JOB RESULT)` from `on_tick`: once a run is done it puts the curated surface, a new geometry, in the dataset RESULT (arg `result`, default the source) as the output `curated`, beside the input, and the counts and every feature's mouths, volume and whether it was kept under `<job>.info.*` |
| `super_secondary` (`cvc://components/mesh/super_secondary.ari`) | no node: a point set or surface the app holds, a dataset's geometry (args `source`, default `surface`, and `item`, default `geometry`; only its points are read), and its super-secondary structures ([`super_secondary.h`](../inc/cvc/geometry/super_secondary.h), VolumeRover's SuperSecondaryStructures): the inside split into the stable manifolds of the distance function's maxima, merged where they meet wide. Run starts `super-secondary.compute-start` on `data.<source>.<item>` with the parameters at `<job>.params.*` (arg `job`, default `super_secondary`), shown in PP1's generated panel (Robust and Tight Cocone, the merge ratio, the segments returned; [PORT_PARAMETERS.md](PORT_PARAMETERS.md)), its progress and Stop in the window. Call `(super-secondary-step JOB RESULT)` from `on_tick`: once a run is done it puts the largest segments in one geometry, a colour each, the one `<job>.view.segment` names alone (the Segment slider), and Tight Cocone's watertight surface in the dataset RESULT (arg `result`, default the source) as the outputs `segments`, `segment` and `watertight`, beside the input, and the counts and the segments' volumes under `<job>.info.*`; the legacy library wrote them as `.off` and `.rawc` files in the current directory |
| `scene_view` | a window holding a view of the scene (the `viewport` widget, §5.18), from a camera of its own or a named one (args `view`, `scene`, `show`, `hide`, `mode`, `camera`, `chrome`, `shadows`, `caption`, `width`, `height`, `title`, `id`) |
| `card` | a card in a list: avatar / title / subtitle / timestamp header, body, `media` and `actions` slots; its args are state keys, so a `repeat:` includes one per item (not a window: embed it) |
| `paged_table` | a `type: table`'s rows (§5.3, *Tables*), sorted, paged and cached, and a Prev / Next pager under it (args `table`, the state prefix its keys live under, `on`, `prev`, `next`; slot `table`, the document's own table): `(table-init T PAGE)`, then `(table-set-rows T ROWS)` for rows the document holds, sorted by `T.sort` and paged into `T.rows.<i>`, `T.count` and `T.total`; `(table-fit T FIT DEFAULT)` for a page of the rows that fit a table with `fill: true`; or the `table-cache-*` functions for a server's pages, an LRU of `SIZE` pages each good for `TTL` seconds. Its functions come with the import, so a document may use them without the unit (not a window: embed it) |
| `transfer_function`, `transfer_function_editor` (`volume/`) | any node's `transfer_function` model (args `node`, `id`): the ColorTable2 editor with histogram / contour spectrum / contour tree layers — see [`TRANSFER_FUNCTIONS.md`](TRANSFER_FUNCTIONS.md) |
| `volume_grid` (+ `volume_grid_views`, `volume_grid_tools`) (`volume/`) | a `volume_grid` node (§5.4; args `node`, `title`, `id`, `view_size`, `layout`, `tools_width`): VolumeGridRover's slice view under an XY / XZ / ZY switch over a 3D view (`layout: switch`, the default) or all four in a 2 x 2 grid (`layout: quad`), the views filling what the window leaves beside the tools' column, so they follow it as it is resized, the tool, and the Probe, Point classes, Contours, Transfer function and Segmentation tabs. `volume_grid_tools`' tabs end in `slot: tabs`; `volume_grid_contours_tab` is the Contours tab alone (objects, the curve being drawn, edits, Tile with its progress and Stop, Save and Load through the app) |
| `volume_grid_segmentation` (+ `volume_grid_segmentation_tab`) (`volume/`) | the Segmentation tab in a window of its own (args `node`, `title`, `id`; the `_tab` unit is the controls alone, a group): thresholds, gamma, automatic seeds, Segment and Stop with a progress bar, the result's classes, how labels and surfaces draw, Save classes and Save labels |
| `volume_filters` (`volume/`) | no node: a dataset's volume (arg `data`, default `volume`: `data.<data>.volume`) and VolumeRover2's four filters on it as a `volume.filter-start` job (§5.17): bilateral, contrast enhancement, anisotropic diffusion and GDTV, each with only its own parameters shown (`volume_filter_params`' keys under arg `keys`, default `volume_filters`), Run, Stop, Apply (the result put back with `data-put`, so every view of the dataset redraws), Original (`data-reload`), and a progress bar naming the filter's pass. Its functions come with the import: call `(volume-filters-step KEYS DATA)` from `on_tick` to apply each result once its job ends (`KEYS.apply`, the *Apply when done* box). Demo: `volume_filters.ari` |
| `material_classes` (`volume/`) | no node: a dataset's volume (arg `data`, default `volume`: `data.<data>.volume`) classified into materials by V11b's EM fit ([MATERIAL_CLASSES.md](MATERIAL_CLASSES.md)) as a `volume.materials-start` job, with PP1's generated panel over the parameters at `<job>.params.*` (arg `job`, default `material_classes`), Run, Stop, Defaults and each class's role, mean and share. Call `(material-classes-step JOB RESULT)` from `on_tick`: once a run is done it puts the labels in the dataset RESULT (arg `result`, default `volume`) as the outputs `labels` (each voxel's class) and `roles` (its role index, 0 air .. 6 bone, when the values look like HU). arirov includes it |
| `hls_surface` (`volume/`) | no node: a point set or a molecule the app holds (args `source`, default `points`, and `item`, default `geometry`; `molecule` for a molecule's atoms), and its higher-order level set surface as a volume ([`hls_surface.h`](../inc/cvc/volume/hls_surface.h), the HLevelSet port: VolumeRover2's HLS Surface for points, TexMol's HLS molecular surface for atoms). Run starts `hls.surface-start` on `data.<source>.<item>` with the parameters at `<job>.params.*` (arg `job`, default `hls_surface`), shown in PP1's generated panel ([PORT_PARAMETERS.md](PORT_PARAMETERS.md)), its progress and Stop in the window. Call `(hls-surface-step JOB RESULT)` from `on_tick`: once a run is done it puts the level-set function, a new volume, in the dataset RESULT (arg `result`, default the source) as the output `hls`, beside the input, and the isovalue, the source, the counts, the grid's size and the function's range under `<job>.info.*`. A volren with `source: { data: RESULT, item: hls }` and an isosurface draws the surface; `(hls-surface-show JOB NODE)`, also from `on_tick`, moves that volren's first isosurface to each run's level (-1.4 for atoms, found in [0, 1] for points) through its transfer function, once the renderer has seeded it. An application opens the window from its Tools menu as a dialog, as VolumeRover2 did (the component's header shows how arirov includes its tools). Demo: `hls_surface.ari` (a scanned head's points and 1GRL's atoms at once, each in its dialog) |
| `chat`, `chat_panel` | a room's chat and direct messages through the chat verbs (args `id`, `title`, `room`); its functions come with the import: call `(chat-ui-step ID ROOM)` from `on_tick` (§5.16) |
| `shell` | not a unit but a document of its own: the Ariadne shell, which runs a catalog of documents as applications on demand (§6.8). `ari run cvc://components/shell.ari --catalog shell_apps.json [--open SLUG,...]` |
| `py_console`, `py_console_panel` (`dev/`) | a Python console in the document's own namespace (§9.6): a scrollback, an input line and Clear (args `id`, `title`; the `_panel` unit is the same without the window). It needs a scripting host and `console: true` in the document's `python:` block |
| `processes` (`dev/`) | the document's running DSL programs, a row each ([ARIADNE_SHELL.md](roadmap/ARIADNE_SHELL.md) 4.10), in one `type: table` (§5.3, *Tables*) that fills its window: the application each belongs to (its `(ps)` scope looked up in `ariadne.apps`, §5.25; the document's own rows by its `meta.name`), pid, name, status, cpu (its share of the time since the last poll the scheduler ran it, from `(inspect)`'s `elapsed_time`), steps (with an SI suffix: `243k`), what it waits on, memory, and a Kill button a row (args `id`, `title`, `rows`). Call `(processes-step ROWS)` from `on_tick`: it polls `(ps)` and `(inspect)` twice a second (`ROWS.every`), at most `ROWS.max` rows (50), the rest counted in `ROWS.more`, and each `mounts:` application's share of its budget (§6.8) in `ROWS.apps`, a second table. A click on a header sorts the rows by that column (`ROWS.sort`, before the cap: `-memory` keeps the biggest); a click on a row selects it by its pid (`ROWS.selected`), and its right-click menu has Kill too (`(processes-kill-pid ROWS PID)`). In a window with a size of its own it shows the rows that fit (`tree.<id>_table.fit`) and counts the rest under them. It lists only its own Runtime's processes (the document's and the documents it loads), in execution group 0 too, where it once listed every document's: a program with an owner sees only its owner's processes (§2.5). For an isolated document it lists, since threaded execution's S2c, those in the document's action and spawn groups too, after its own group's, as each group last published them |
| `state_inspector` (`dev/`) | the state inspector (VOLROVER-TEXMOL-APPS-ROADMAP.md §7.3): a tree of the document's state from arg `root` (default `.`, the document's own; args `id`, `title`), the selected node's `(state-info)` record as a property table (path, value, type, data type, comment, flags, children, when it changed, revision, link, expiry, each property), an edit line that Set writes back with `(state-set-typed)` as the node's own type (a value not of the type is refused, with the reason), and a Find box that lists nodes by path. Call `(state-inspector-step ID)` from `on_tick` to follow the shown node. It reads and writes through the document's own verbs, so it sees the document's state and its holes. Demo: `dev_tools.ari` |
| `exec_console` (`dev/`) | the exec console: a DSL input line whose every entry runs as a process of its own, named `console N`, read with `(parse)` in the console's dialect and run with `(eval)` (an entry that does not parse is reported at once, with where; the dialect box, `ID.dialect`, picks `sexp` or `clew`), its value or exception in a scrollback, over the document's process table (`processes`' rows, cpu column included) with Pause, Resume and Kill on the selected row; a click on a header sorts the table by that column (`ID.procs.sort`) (args `id`, `title`). Call `(exec-console-step ID)` from `on_tick`. An entry runs in the document's scope without its `functions:`. Demo: `dev_tools.ari` |
| `audio_buffers` | a conference's Audio window: each person's jitter buffer as a graph (what it holds and its target over the last 30 s) with how often it ran dry, and the buffers' tuning (args `id`, `title`, `rows`; the rows are `room_users`') |
| `room_users`, `room_users_compact` | everyone in a room from `room-roster` (bridged users in rows of their own, with no media), with local cam / mic / volume and a message button (args `id`, `title`, `rows`, `chat`, `self`); call `(room-users-step ROWS ROOM CHAT)` from `on_tick` |
| `conference`, `conference_avatar`, `conference_peers` | the conference app's windows (`conference.ari`, which imports `room_users` and `chat`): My Camera (your name, camera, mic and their pickers), Avatar (Colour, Wear, the Body where the world offers more than one, the energy budget and ledger), and a camera window per other participant (arg `rows`). Call `(conference-step)` from `on_tick` for the whole app, or its pieces for some of it: `conference-join`, `conference-media-open`, `conference-name-step`, `conference-devices-step`, `conference-avatar-step`. The baseline conference app (`examples/ariadne/documents/conference_roster.ari`) is these placed in a document with its menus; another app adds its own windows beside them |
| `call_incoming`, `call_window`, `call_tile` | a call's windows (`call.ari`, ARIADNE_CALLS.md §5). The incoming-call dialog (the app writes `ID.from`, `guest`, `video`, `group`, `warn` and `ID.open`; Accept with audio or video, or Decline, writes `ID.choice`; `(call-incoming-step ID)` rings through the mixer meanwhile). The call window: a tile per member, 1 to 8, named from their verified call tokens, Mute, Camera, Hang up and the safety code on demand. `(call-join ID URL TOKEN OPTS)` with OPTS `{media, keys, issuer}`, `(call-step ID)` from `on_tick`, `(call-leave ID)`; `ID.state` is `connecting`, `live` or `ended`, with `ID.reason`. Each window shows `ID.title` when the app writes one ("Call with Ada"), else its `title` arg. A host without audio (`(has? "audio.out")` false) joins without sending media and shows who is in the call, who talks and the code. No signalling: the app rings and accepts, the component only joins |
| `http_cache` | the app's HTTP cache (§10.3): what it holds of its budget, its hits, misses, revalidations and evictions, the budget and the largest entry in MiB, how long a reply that says nothing stays fresh, on / off, and Clear (the bare action `http_cache.clear`). It binds app-root keys (`/sys.net.http_cache.*`), so it shows the same cache in any document; arigl puts it in every one (*Settings > Network cache...*) |
| `rcsb` (`mol/`) | no node: the Protein Data Bank at the RCSB (rcsb.org). Type a PDB ID or words and Search: an ID is looked up, words are a full-text search of the archive, a page at a time (ID, title, method, resolution, atoms, year), from RCSB's Search API and its data service's GraphQL, both with `Access-Control-Allow-Origin: *`, so a browser page reaches them too. Open, or a double-click, opens the selected entry's mmCIF file (`<ID>.cif`, which every entry has: the largest have no `.pdb`): it writes `{job}.open.*` and `open.n`, and with arg `data` loads it into that dataset (`data-load`). Args `job` (default `rcsb`, its keys), `data` (default `""`, none), `title` and `id`; `{job}.urls.*` point it at another server. The host must allow `https://search.rcsb.org`, `https://data.rcsb.org` and `https://files.rcsb.org` (§10.3); with the network off the window says so. `mol_rcsb_test` runs it against a local stand-in for the three services |
| `dock_results` (`mol/`) | no node: a docking run's poses (F2Dock's pose table, T4). The table is the app's data (`data.{data}.poses`, a `.out` decoded `as: dock_results`): the window reads it through `mol.dock-poses`, a page of rows at a time (rank, score, shape, elec, hydrophobicity, vdw, clashes, RMSD, conformation) with the run's statistics under `{job}.stats.*`, and holds no copy. Show, or a double-click on a row, puts the ligand (`data.{ligand}.molecule`) under that pose (`mol.apply-pose`) in the dataset `result` as its output `molecule`, where a scene's molecule node draws it beside the receptor; it also writes `{job}.shown.*`, which an app with slots of its own follows. Args `job` (default `dock_results`), `data` (`poses`), `ligand` (`ligand`), `result` (`pose`, `""` for none), `title` and `id`. Call `(dock-results-step JOB DATA)` from `on_tick:` so a new table is picked up: it follows the dataset's `rev` and which dataset `data.{data}` names (a load, a `data-put`, another dataset), not the item's value, so the page stays where Next moved it until the table changes. `dock_test` pages it across frames, over a decoded dataset and one filled by `data-put`; `molecule_intrinsics_test` covers what it reads |

Each window component also takes `title` and `id` args, and every arg has a default, so a bare
`include:` works. A document with two nodes of a kind includes the panel twice, each with its
own `node` (or `keys`) and `id`; the window's geometry persists under `tree.<id>`. The forest,
sea, sky and world realizers keep their live keys scene-wide (`forest.*`, `sea.*`, `sky.*`,
`world.*`). A node's `keys:` prop moves them under a root of its own, and the panel's `keys` arg
names the same root:

```yaml
import: cvc://components/forest_controls.ari
windows:
  - include: forest_controls                           # forest.*: the south wood
  - include: forest_controls
    args: { keys: north, title: North wood, id: north_forest }
scene:
  nodes:
    - { node: south, type: forest_trees, count: 40 }
    - { node: north, type: forest_trees, count: 80, keys: north }   # north.count, north.seed, ...
```

`camera_controls` and `scene_controls` also ship their widgets without the window
(`camera_settings`, `shadow_settings`); `viewer_settings` is built from them.

**Parameter panels.** `components/params/` holds a panel for each `cvc::param_table`, generated
from the table (`cvc::param_panel_ari`, [PORT_SHARED_PIECES.md](PORT_SHARED_PIECES.md)):
`params/<stem>_panel.ari` has a `<stem>_panel` window and a `<stem>_params` group of the same
widgets, both taking `keys`, the key root the table's fields sit under. A port's window starts from
one and puts its own buttons in the `before` and `after` slots:

```yaml
import: cvc://components/params/seeded_segmentation_panel.ari
windows:
  - include: seeded_segmentation_panel
    args: { keys: graphics.root.children.grid.grid.segment, title: Segment }
    slots:
      after:
        - { button: Segment, on: (state-set "graphics.root.children.grid.grid.request" "segment") }
```

[`params/INDEX.ari`](../src/cvc/ariadne/components/params/INDEX.ari) lists them with their default
`keys`. They are checked in, and `param_panel_test` fails when one is not what the generator writes.

The `card` is a generic social or inbox card (§5.11 pictures, slots in §6.1):

```yaml
import: cvc://components/card.ari
windows:
  - window: Feed
    children:
      - type: group
        repeat: (state-get "feed.items")
        children:
          - include: card
            args: {id: post_{i}, avatar: feed.items.{i}.author.avatar,
                   title: feed.items.{i}.author.name, subtitle: feed.items.{i}.author.handle,
                   time: feed.items.{i}.when, body: feed.items.{i}.text}
            slots:
              media:
                - image: ""
                  bind: feed.items.{i}.media.0.url
                  visible_when: (!= (state-get "feed.items.{i}.media.0.url") "")
                  size: [440, 248]
                  fit: cover
              actions:
                - { button: Reply, on: (state-set "compose.reply_to" "{i}") }
```

Inside a `repeat:`, `{i}` is the instance's 0-based index. It is filled in wherever an instance
names state or shows text: `id`, `label`, `bind`, `on`, the pointer handlers (`on_click`,
`on_hover`, `on_drag`, `on_drag_start`, `on_drag_end`), a `text_view`'s `on_top`, a
`message_input`'s `hint` and `send`, the `*_when` predicates, `tooltip`, `badge`, `options`,
`src`, `status`, `poster`, `emoji`, a `background:`'s `src`, `bind` and `status`, and a `load:`
mount's `link:` holes. A nested `repeat:` keeps its own `{i}`: the outer index does not reach
into it.

**Repeating over a key's children.** `repeat: {children: KEY}` draws an instance per child of the
state key `KEY` (resolved as a `bind:` is, through a `link:` hole too), in name order, worked out
each frame. In each instance `{key}` is the child's name, filled in wherever `{i}` is, and `{i}` is
its place this frame:

```yaml
- type: group
  repeat: {children: sites}
  layout: {kind: horizontal}
  children:
    - text: "{key}"
    - button: Remove
      on: (state-delete "sites.{key}")
```

- An instance is its child, not a position. Its backend id is the child's name (a count's is its
  index), and a repeated mount's sub-prefix goes by it (§6.3). So when a child is added before
  the others, or one is taken out, the others keep their ids, their state and their programs.
- A key that isn't there, or has no children, draws nothing. Past 4096 children the rest are
  left out, with a warning, as a count is capped.
- `KEY` is a state key, not an expression. Any other key in the map warns and is ignored.
- A count's instances have `{key}` too: their index, the same as `{i}`.
- `{key}` is a runtime token, as `{i}` is. An `include:` arg named `key` fills `{key}` in when
  the document loads, before any repeat sees it.

Slots `note` (a row above the header), `extra` (lines under the byline, in the header's text
column) and `body` (widgets after the body text) take more of a post's parts. A part whose key
is empty is not drawn. The avatar is a circle `avatar_size` px across (40),
loading through `avatar_auth`'s credential where its URL needs one. A one-column grid with an
outer border frames the card: an ImGui table, a box in a terminal.

A component that drives a node takes the node as an include arg (`node`, or `keys` where the
realizer keeps its keys under a root of its own; §6.1), so a document drives two nodes of a kind by
including the component twice. A component may also carry `functions:` (§6.6), which the import brings with its units: `chat` and
`room_users` keep their windows current that way, from the document's `on_tick`.
`examples/ariadne/documents/mesh_lab.ari` uses the last two, and so does
`examples/ariadne/documents/fem_gallery.ari`, which steps one `fe_lab` and one `mesh_lab`
through the twenty items of [FEM_GALLERY.md](FEM_GALLERY.md). Run them from the repository
root, where the component path resolves:
`arigl run --component-path src/cvc/ariadne examples/ariadne/documents/fem_gallery.ari`.

**Applications.** An application built from the library lives in a repository of its own, as
documents and nothing else, with a cvcpkg recipe that installs them beside the stock hosts and a
launcher that runs them in one: nicotina (cy-pca/nicotina), sublevels (cy-pca/sublevels), and
arirov, VolumeRover rebuilt from these collections, in transfix/volrover beside the legacy code it
replaces ([VOLROVER-TEXMOL-APPS-ROADMAP.md](roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md) §9, item 2).
Every node type, job and verb an application uses is libcvc's (that roadmap's §1, rule 3), so a
feature one needs lands here and ships in a libcvc release before the application uses it; its
CI runs the released hosts. A host runs one by its path, or by its `cvc://` URI when a package put
it on the component search path: `AppRuntime::load` takes a `cvc://` document
(`arigl run cvc://components/shell.ari`, the arigl-web page's `?src=cvc://...`) and loads the file
the list finds, as if named by its path.

arirov shows what the data verbs are for: each dataset the user opens is `data.d0`, `data.d1`, ...
under its prefix (`file_dialog:`, `data-open`), listed in a `table`; the *current volume* is a
dataset of the app's own, `data.volume`, whose volume is the chosen one's (`data-put` of the same
pointer), so a raycast, `volume_grid`'s node, `volume_filters` and `material_classes` all follow
the choice; and each tool's result, put in an output dataset of the tool's own, is taken into a
new dataset (`data-new`, then `data-put`) and freed again with `data-close`.

---

### 6.6 `functions:` — code a document shares with its programs and its modules

`defun` inside a program defines a function for that program alone, and the stdlib scope is
frozen. A document declares the functions all of its programs can call in a top-level
`functions:` block, and grants some of them to the modules it `load:`s.

```yaml
functions: |
  ; a scalar state_exec program of (defun name (params) body...) forms, nothing else
  (defun semver-part (v i) (int (nth (string.split v ".") i)))
  (defun semver-major (v) (semver-part v 0))
  (defun fetch-text (url)
    (set r (http-get url))
    (bytes.decode (get-attr r "body")))
init: (state-set "major" (str (semver-major "3.7.5")))
root:
  - button: Refresh
    on: (state-set "latest" (fetch-text "https://example.org/version"))
  - load: badge.ari
    as: badge
    link: {server: {to: args.server, mode: ro}}
    functions: [semver-major]          # a list of names, one name, or "*" for all of them
```

- **Declaring.** The block is split into its top-level forms. Each must be
  `(defun name (params) body...)`; anything else (a `set`, a bare atom, a form that does not
  parse) is skipped with a warning. When a name is defined twice, the later definition stands,
  with a warning.
- **Who can call them.** Every program in the document's scope: `init:`, every `on:` action,
  the residents (`on_tick:`, `on_key:`, `on_pointer:`, `on_signal:`), key bindings, `tests:`
  (§13), and the functions themselves. The read lane (`bind:`, `visible_when:` and other reactive
  expressions) has its own reduced environment and does not get them.
- **`import:`.** A library's `functions:` merge into the importer's, as its `units:` do. When two
  imports define the same name, the later one stands, with a warning. The document's own
  definition replaces an imported one silently. A library of functions with an `ari test`
  document that imports it is a unit test (§13).
- **Granting.** A `load:` entry's `functions:` names the functions its module may call. They come
  from the parent's scope: its own, its imports', and the ones its own mount granted, so a grant
  can pass down nested mounts. A granted function brings along the parent's functions it calls,
  transitively, and the module can call those too. A name the parent does not define is skipped
  with a warning. A module whose mount grants nothing gets none: it is isolated by default, as
  its state is.
- **A module's own.** A loaded fragment may have its own `functions:` and `import:`s. They are
  visible inside the module only, never to its parent. One that replaces a granted function of
  the same name warns.
- **Code, not authority.** A function runs in the program that calls it. In a module it is
  chrooted to the module's sub-prefix (§7.3), so `(state-set "out" ...)` writes
  `includes.<as>.out`, and it reaches the parent's state only through the module's `link:` holes.
  Granting a function never grants state.
- **How they run.** The functions are a prelude, their sources one per line, that the runtime
  runs ahead of each program in the scope (`Widget::functions`, a `FunctionScope` on the root and
  on every mount wrapper). Each program defines them in its own process at the start, at about one
  step per function against the action's step budget (§7.4 limits), so no closure or environment
  is shared between processes. A resident defines them once, before its loop.
- **Checked at load.** The free-head preflight (§5.7) knows each scope's functions. A program that
  calls a function its scope lacks, such as a module calling one its mount did not grant, gets
  the same "this host does not provide" warning as a missing host verb. The function bodies are
  checked too, as `functions:`.

`LoadResult::functions` lists the document's functions, and `LoadResult::root.functions` holds the
same as a `FunctionScope`. A mount's are on its wrapper widget.

### 6.7 How deep a document nests

A document's widgets nest at most `kMaxNesting` levels deep, 256
([`loader.h`](../inc/cvc/ariadne/loader.h)). Each widget is a level, and so is each `include:`
and `load:` entry: the unit's widget, or the fragment's widgets, go on a level below the entry.
A context menu's items and a tab bar's tabs are a level below their widget, as children are. The
count runs through the whole document, across every unit and every mounted fragment.

A scene counts the same way: each scene node is a level, and so is each `use:` of a prototype
(§5.18), whose node goes on a level below it. Scenes are parsed after the widgets, so a scene has
all 256 levels to itself. Written out, a scene's YAML stops it at about 247 nodes (see below);
through `use:`s of prototypes that `use:` others, the limit is all that stops it.

A load that would go deeper fails (`LoadResult::ok` is false) and builds no tree and no scenes.
The error is at the first widget past the limit, where it is written: for a widget in an
`include:` expansion, the same place in the unit, in the unit's own file. It counts the
`include:` and `load:` entries on the way down, and names each one that goes into another file:

```
ari: lib.ari:510:9: a widget nested deeper than 256 levels, the most a document may (each widget,
include: and load: a level; docs/ARIADNE.md §6.7), with 127 include: and 1 load: on the way, by
way of main.ari:5:9 load: frag.ari, frag.ari:4:5 include: level0 (in lib.ari)
```

A scene that goes deeper fails the same way, at its first node past the limit; for a node in a
prototype's instance, that is where the node is written in the prototype:

```
ari: scene.ari:102:1310: a scene node nested deeper than 256 levels, the most a document may (each
scene node and use: a level; docs/ARIADNE.md §6.7), with 100 use: on the way
```

`LoadResult::error_source`, `error_line` and `error_column` hold that place, and `ari validate`
reports the error there (§14.3). A JSON schema cannot count across files, so the loader does it.

The loader parses a document a level at a time on the native stack, and the limit keeps a load
inside the smallest stack a host loads on: wasm's 2 MiB (`-sSTACK_SIZE` for ari's browser build,
arigl web, arigl-web, cyprty and the examples). In MSVC Release the parse takes about 0.9 KB of
stack a level through `include:`s, 1.1 KB a level written inline and about 2 KB for each `load:`,
so a document at the limit loads, and draws, on 2 MiB (`ariadne_deep_nesting_test` checks that),
where the parse alone would go about 2,300 levels deep. A scene level takes about 0.6 KB (0.2 KB
in wasm), so a scene at the limit loads on less than 192 KiB. The shipped documents nest at most
11 levels, and their scenes 2. Drawing has no limit of its own: the per-frame walk keeps its place
on the heap.

Two parts of a load go down a level of YAML at a time rather than a widget or a scene node:

- **yaml-cpp's own parse**, about 0.9 KB a level. It stops at about 500 levels of YAML, which is
  about 246 widgets written inline (two levels of YAML each): reading a document that deep takes
  384 to 448 KiB in MSVC Release.
- **The schema check** (§14.2), about 2.8 KB a level, inside json-schema-validator. It goes at
  most `kMaxSchemaDepth` levels of YAML deep, 128 (the document, or the `include:` expansion,
  is level 1). That is ten times the deepest shipped document's 13. A document, library, fragment
  or `include:` expansion whose YAML goes deeper is not checked. Instead it gets one schema
  issue, at its first value past the limit: `nested more than 128 levels of YAML deep, the most
  the schema check goes (docs/ARIADNE.md §6.7): this document is not checked` (for an `include:`
  expansion, `this widget is not checked`). The load goes on,
  as it does for any schema issue, and `ari validate` fails the document. The deepest check that
  runs takes 320 to 384 KiB.

So the most stack a load takes is for a fragment as deep as yaml-cpp reads, `load:`ed at the
bottom of a 254-level chain: 640 to 704 KiB in MSVC Release, about a third of 2 MiB. Checking
every level of it took 1.5 to 1.6 MiB. `ariadne_deep_nesting_test` loads each worst case on
1 MiB: that fragment, a document and a scene as deep as yaml-cpp reads, and a scene at the limit.

### 6.8 `mounts:` — documents mounted on demand

A `load:` is fixed when its document is parsed: its fragment loads at start and stays. A `mounts:`
slot mounts documents while the document runs, one per child of a state key, loaded when the child
appears and freed when it goes. The Ariadne shell (`cvc://components/shell.ari`, below) is built on
it. The design is [ARIADNE_SHELL.md](roadmap/ARIADNE_SHELL.md) 4.2 and 4.11.

```yaml
root:
  - mounts: shell.apps                 # one mount per child of shell.apps
    allow: { bind: shell.allow }       # the URI prefixes that may be mounted; empty: any
    catalog: { bind: shell.catalog_uris }   # the documents that run as the local principal
    in_background: { bind: shell.settings.hold_background }   # run, hold, or a key holding one
    opening: { bind: shell.settings.opening }   # how a document from a file or a link opens (below)
    processes: { bind: shell.settings.processes }   # ... and whether in a process of its own (below)
```

Each child of the key is an entry:

```
shell.apps.<id>.uri               the document to mount (relative to the slot's document)
shell.apps.<id>.args.<name>       its args: substitutions, as a load:'s args: are
shell.apps.<id>.catalog           1: one of the document's catalog, run as `local` (below)
shell.apps.<id>.budget.steps      its budget, when not its principal's default (below)
shell.apps.<id>.budget.time
shell.apps.<id>.budget.memory
shell.apps.<id>.background        run or hold: its world while its scene is drawn nowhere
shell.apps.<id>.grants            the grant tokens it gets, picked from the slot's (below)
shell.apps.<id>.argv              its command line (§5.6)
shell.apps.<id>.net_policy        a local application's own network (§10.3 "Per principal"):
shell.apps.<id>.credential_store    a --net-policy file, a --credential-store and an
shell.apps.<id>.e2ee_store          --e2ee-store SPEC, read as it opens
shell.apps.<id>.verbs             the host verbs a sandboxed one may call beyond the safe ones,
                                    by name (a list, or one string joined by commas; §10.3
                                    "The sandbox")
shell.apps.<id>.requested_by      who asked to open it, and what they said: a request.open's
shell.apps.<id>.from                (below), shown on its sheet and its badge
```

and the Runtime writes back `status` (`open`, `refused`, `closed`, `fetching` while a link's
document is on its way, §9.4, or `asking` while it waits for the user's answer: SH9's dialog, or
its sheet below), `badge` (below), `error` (why it was refused), `principal`, `name`, `holds` (the
grant tokens it holds) and `net_origins` (the origins it reaches beyond its principal's), the
last two comma-separated, and `source.*`: where a link's document came from (§9.4). `<id>` is a state key
segment (`[A-Za-z0-9_]`, not starting with a digit). `background` is the slot's `in_background:`
when the entry says neither run nor hold (that a value, or a key holding `hold` or a true value;
else run). `view` (`window` or `main`) is where its scene is drawn: written, it moves it (*The
main view*, below), and the Runtime writes it back as it moves. `grants` and `argv` are each a
value split at spaces (and, for
`grants`, commas) or a child per item (`argv.0`, `argv.1`, ...).

- **Mounting.** When an entry with a `uri` appears, the Runtime asks its host's loader for the
  document. The loader resolves and parses it as `load: <uri>` with `as: <id>` and its `args:`
  would be (`load_mount`, [`loader.h`](../inc/cvc/ariadne/loader.h): the same resolver,
  component paths and guards, and the `min_libcvc` gate), and keeps nothing: the Runtime keeps
  what it mounts. Its widgets nest at most 256 levels, counted from its own top as a document's
  are (§6.7); one that nests deeper is refused with that error. `AppRuntime` gives its Runtime
  that loader (`Runtime::set_mount_loader`). The
  mount is at `includes.<id>` under the slot's scope, exactly as a static `load:` would be: its
  `state:` is written (§5.3) and its `init:` runs as it opens, its `on_tick:` starts, whether or
  not its windows show. Each mount is
  an application (§5.25): its menu bar becomes one menu of the outer bar, and one without a bar
  gets a menu with its commands alone. Both end in Restart, Quit and Close. It is mirrored in
  `ariadne.apps.<id>` with its `principal`.
- **Closing.** When the entry goes (or Close in its menu removes it), the mount is quit: its
  `on_tick:`, its actions and every process under its scope are stopped, its widgets and its
  budget are freed, and it is no longer an application. Its state stays under `includes.<id>`, so
  the same entry opened again resumes it, its `state:` not written and its `init:` not run again.
  An entry whose `uri` or `args` change is closed and the new document opened, its `state:`
  written and its `init:` run.
- **Caching and hot reload.** A mount is parsed when it opens and again only when its `uri`, its
  `args` or one of its files changes: `AppRuntime::reload_if_changed` watches the mounts' files
  (`Runtime::mount_sources`) beside the document's. A mount parsed again keeps its `on_tick:`
  resident when the program is the same, as a static `load:` does on a reload.
- **What may be mounted.** Any local file or URL, unless `allow:` lists URI prefixes (literally,
  or `{ bind: <key> }`: the key's children's values, or its own). A local prefix is relative to
  the slot's document. Local paths are compared in canonical form, the form the document's own
  path has: links followed, and Windows short names such as `RUNNER~1` spelled out. A prefix that
  ends in `/` matches only under that directory. A refused entry is posted to the feed (§5.24),
  its `status` `refused` and its `error` saying why.
- **`requires:` at mount time.** The document goes through the scan a static load's modules go
  through (§5.7), and where that scan would fail the load or warn, the mount is refused instead,
  naming what is missing: a `requires:` entry this host lacks, a function a program calls that it
  does not provide, or `gl.scene` for a document with a `scene:` on a host that draws none. An
  optional entry this host lacks is not refused: the document said it copes. A mount's scene is
  drawn as a `load:` module's is (§6.3): realized as it opens, taken down as it closes.
- **Limits.** At most 256 open mounts and 32 levels of them, as a document's `load:`s.
- **Grants** (§5.7, ARIADNE_SHELL.md 4.5). The slot's `grants:` (and `deny:`), written as a
  `load:`'s are (§6.3), is the most any of its applications may get; without one, `extend.tray`
  and `extend.settings`. An entry's own `grants` picks from it: a token the slot does not grant
  is left out. What the slot's document does not hold itself is not passed on. A document that
  requires a token it is not granted is refused, naming it; its entry's `holds` lists what it
  holds. An entry whose `grants` change is closed and opened again with them, resumed (its
  `init:` not run again).
- **Asking the user** (ARIADNE_SHELL.md 4.5). `grants: { grant: [...], ask: [...] }` also names
  tokens the slot puts to the user when an application asks for them (`grant:` absent: the
  defaults). A dialog names the application and each token in words, with *Allow*, *Deny* and
  *Remember*. A required asked token holds the entry at status `asking` (its entry's `asking`
  lists what it waits for) until the user answers: allowed, it opens with it; denied, it is
  refused, naming it. An optional one lets it open without, and allowed later opens it again
  with it, resumed. The answers are kept for the run under `ariadne.grants.<key>` (`allowed`,
  `denied`, `remember`), per application.
- **Permissions...** in each application's menu lists what it asked for and what it holds, each a
  checkbox. Unticked, a token comes off at the next frame: `(has? ...)` answers without it, its
  input and signals stop, its contributed items leave the parent's menus and its settings holes
  are cut. `ariadne.apps.<key>.asked` and `.grants` mirror both lists.
- **Argv** (§5.6, ARIADNE_SHELL.md 4.6). An entry's `argv` is parsed by the document's `args:`;
  `argv` and `args.*` are published under its sub-prefix before its `init:` runs. A bad one
  refuses it, with its usage in `error` and in the feed. An entry whose `argv` changes is closed
  and opened again as a new run, its `state:` written and its `init:` run.
- **Input and signals** (ARIADNE_SHELL.md 4.6). The document's own come first: its `on_key:` sees
  every key, a key one of its `keys:` bindings has never reaches an application, and its
  `on_signal:`, when it has one, takes a signal over. Then:
  - a key goes to at most one application, the one with the focus, when it holds
    `delegate.keys` (its `on_key:`, and its `keys:` bindings at its own `keys.<id>`; the release
    goes where the press went). None goes to an application while a text field outside it has the
    keyboard (`Backend::item_has_keyboard`), nor while the Keys window waits for a key;
  - the focus is the application whose window has it (`Backend::window_focused`: in ImGui the
    focused window; in FTXUI the window holding the focused widget, else the one last clicked or
    raised; in tvision the desktop's current window): it moves off every application when the
    focus goes to the document's own window or to none. A program of the document's sets it with `(app-focus AS)`, until the focused window
    changes. The document reads it at `ariadne.focus` (`includes.<id>`, "" for none);
  - the pointer over an application's window (`Backend::window_hovered`) goes to its
    `on_pointer:` when it holds `delegate.pointer`; a button's moves and release go where it went
    down. Over the main view it goes to the front application's (*The main view*, below), and a
    press there that no window takes gives that application the focus;
  - without an `on_signal:` of the document's own, an interrupt (SIGINT, SIGQUIT) goes to the
    focused application, which takes it over (the host does not end), and a request to end
    (SIGTERM, SIGHUP, ...) to every application holding `delegate.signals` for it: their handlers
    run in the next drain, and the host's default still ends the shell. With one, it passes a
    signal on itself with `(app-signal AS NAME)`.

  A host whose UI takes an event (arigl, where ImGui wants it; `ari`, where FTXUI or tvision
  used it) posts it with `InputEvent::ui`: never the document's own, it can still reach the
  application that has the focus or the window.
  A static `load:` granted the tokens takes input the same way, focused by `(app-focus <its as>)`.

**The verbs.** A document's own programs open and close entries in its first `mounts:` slot:

```
(app-open URI [AS [ARGS]])  write <slot>.<AS>.uri, and args.<name> from the ARGS dict; return AS.
                            Without AS an id is made from the URI's name ("counter" for
                            apps/counter.ari, numbered when taken), and an entry already open on
                            the same URI is returned as it is
(app-close AS)              remove the entry: the mount closes at the next frame. #t when there was one
(app-focus AS)              give the keyboard focus to application AS (an entry of the slot, else
                            the document's load: of that id), and raise its open windows (SH10);
                            "" takes it off every one
(app-signal AS NAME)        pass signal NAME ("SIGTERM") on to AS's on_signal:, when it holds
                            delegate.signals for it
(app-info URI)              what a document shows of itself, read without running any of it:
                            {ok, uri, name, description, icons}, each of its meta.icons as
                            {src, size}, src a URI against the document's directory; {ok: #f,
                            error} when it cannot be read. A local document (a file, cvc://,
                            state://): one from the network gets {ok: #f} until SH13 fetches it
```

A mounted document's `(app-close)`, `(app-focus)` and `(app-signal)` raise a `PermissionError`.
Its `(app-open)` and `(app-info)` ask its shell, under `request.open` (without it, a
`PermissionError` naming the token), and park the program until the shell knows what the URI
names. The token holds only where there is a `mounts:` slot around the document to open one in:
a part an application loads and grants it to (nicotina's `nicotina.ari`, from `main.ari`) holds it
in a shell, and not when the application runs on its own, where `(has? "request.open")` is
false:

```
(app-open URI [OPTS])  open URI as the shell's own application, beside this one: an entry in the
                       first mounts: slot of the nearest document around it that has one, with
                       requested_by (this application's name) and from (OPTS's "from", text).
                       {opened kind error front}: kind is ari, aria or other (the media type, then
                       the extension); for other, or an error, nothing opens. An entry of that
                       slot already open on URI is the answer: while it runs it comes to the
                       front, as its Bring to front does. front is #t when its windows were
                       raised; #f for a new entry, or with error "not raised: ..." when none was.
                       Taken only within a second of this application's own input (a click, a
                       key, a link in its window), counted to the call; otherwise {opened #f,
                       front #f, error "dropped: ..."}
(app-info URI)         a document's meta:, fetched and read without running any of it: {ok kind
                       name description icons origin pinned publisher signature size error}
```

A URI that is not a link must be one the requester may read itself (a `file:` one's directory, a
`remote:` one nothing local); a relative one resolves against its own document. A document with
no slot gets a `RuntimeError` from its own `(app-open)` (`app-info` needs none).

An application brought to the front by `(app-open)` gets the focus and has its open windows
raised, as *Bring to front* in its menu does. While a sheet or prompt is showing (the opening
sheet, an ask, a dialog or a modal window), its windows are raised behind it, and the focus stays
where it was. arigl (ImGui) and `ari` (FTXUI) can do that; in tvision nothing is raised behind a
sheet, and the answer has `front #f` and an `error` saying so. Every window of it closed is
`front #f` too. So a "go there" button can use one call whether the other application is open or
not, and show its own directions when `front` is false. An older libcvc's answer has no `front`,
so a document that reads it with `get-attr` should allow for it being missing.

**Opening documents from files and the network** ([ARIADNE_SHELL.md](roadmap/ARIADNE_SHELL.md)
4.12, 4.13, SH14). A slot with `opening:` opens a document whose principal is `file:` or
`remote:` as a browser opens a page: at once, sandboxed (§10.3), with a badge. The block's
literal fields are the defaults for the leaves its `bind:` subtree does not hold, read each time
one opens:

```
opening.open               any (any file or link) | catalog (only the catalog's applications)
opening.ask                1: the sheet comes before every such document
opening.refuse_unsigned    1: one whose signature is not verified, retired or unbound is refused
opening.trusted.<i>.publisher, .key, .asks, .name   the publishers the user always trusts
```

- **The sheet.** Before any of its programs runs, its `init:` included, the entry is held
  (`asking`) when it asks for more than the sandbox gives (a token its slot puts to the user, a
  host verb it may not call, network origins: `asking` lists them, a verb as `verb:<name>`), or
  when `ask` is on and the user has not let this URI open yet. The Runtime draws the sheet over
  every window: the document's own words, where it comes from, who published it, who asked to
  open it, what it asks for in words, its size; *Allow*, *Open without them* (everything optional),
  *Cancel* (the entry goes, nothing of it ran) and, when it is signed and `opening:` has a `bind:`
  to keep the trusted rows in, *Always trust this publisher*. The answers are kept with SH9's
  (`ariadne.grants.<id>.allowed`, `denied`, `consent`), and the entry opens with them. A trusted
  publisher's document asking no more than it was trusted with opens without the sheet.
- **The badge**: where it comes from and how far it is trusted (`127.0.0.1, pinned, signed by
  alice, opened from Feed`), in the entry's `badge`, after each of its windows' titles, and in its
  application menu as an item that runs nothing, among the commands at the end: before
  *Permissions...*, after *Show in the main view* or *Show in a window* when that is offered.
- A catalog (`local`) document never shows a sheet or a badge, and a slot without `opening:` opens
  every document at once, as before.

**In a process of its own** ([ARIADNE_SHELL_SH17.md](roadmap/ARIADNE_SHELL_SH17.md) 4.2, 4.8,
SH17a). A slot with `processes:` and `own` on starts an OS process of its own, `ari-sandbox`, for
each top-level document whose principal is `file:` or `remote:`. The shell finds the binary next to
the libcvc library it loaded (or in `../bin` beside it), never on `PATH`. As with `opening:`, the
literal fields are the defaults for the leaves its `bind:` subtree does not hold, read each time one
opens:

```
processes.own    1: such a document runs with a process of its own (off by default)
processes.max    the most such processes at once (16); past it, a document is refused, naming it
```

- **Opening.** The entry is `starting` until its process has started and answered: nothing of the
  document runs before then, its `init:` included. A process that fails to start, or stops before
  it answers, stops the entry (`stopped`, its `error` the reason): it is never opened in the
  shell's process instead.
- **Running.** The application runs only while its process does. If the process crashes or exits,
  the application stops as Quit stops it: its programs, windows, menus and tray icons go and its
  state stays. Its entry is `stopped`, with the reason (`it crashed (signal 11, SIGSEGV)`,
  `it exited (code 3)`, `killed: it stopped reading its pipe (more than 4 MiB waiting)`), and the
  feed says *&lt;name&gt; stopped: &lt;reason&gt;*. Nothing restarts it by itself. Opening it again
  (Windows > Applications, or that notice's click) starts another process, and it runs once that
  process answers. A process that answers no ping for 5 s posts *&lt;name&gt; is not responding*.
- **Quit, Close and the shell's end.** Quit and Close end the process: `close`, then a kill
  500 ms later. When the shell exits, however it exits, its processes die with it.
- **Its output.** The process's stdout and stderr go to its own log in the shell, at most 100 lines
  a second. They never reach the terminal, so `ari`'s screen stays whole.
- **Its state** (SH17b). The process holds a replica of the application's state, rooted where the
  shell's is (`<slot's scope>.includes.<as>`): the shell sends it the subtree as it opens, then
  each write the shell makes there. What the process writes comes back through the shell's write
  gate, which takes a write only under the application's own subtree, never to a key the shell
  owns there (`tree.*`, `ariadne.*`, `args`, `argv`, and while a world runs `scene.world`,
  `physics`, `vehicles`, `entities` and `spawns`) but a value on its own windows' `open` and its
  own tab sets' `tab` (`tree.<id>.open`, `tree.<id>.tab`) and, while its world runs, on one of the
  world's inputs (`world_inputs.h`: what a document writes and the world reads, such as
  `vehicles.spawn.request`), as the application sets them in the shell's own process; never a
  delegation, a flag or a comment, a value
  of at most 1 MiB of a plain type, within the application's memory cap, and through a settings
  hole only when `access.settings` grants the setting read-write. A refused write is counted and
  posted once (*&lt;name&gt;: it was refused &lt;why&gt; (&lt;key&gt;)*); one under its subtree is
  answered with the key's value as the shell has it, and one outside it with nothing. Past 10,000
  writes the shell has not yet applied, the application stops, with the reason.
- **Without sandbox processes.** A libcvc built without protobuf has no `ari-sandbox`
  (`CVC_SANDBOX_PROCESSES`): its shell runs such a document in its own process, under the sandbox
  above, and the entry's `badge` says *not isolated*, as it does for a process the OS does not
  confine (below).
- **Its programs** (SH17c). Every program the shell starts for the application runs in its
  process: its `init:`, its `on_tick:`, each handler (a widget's, a menu's, a delegated key, pointer
  event or signal, a notification's click), and what those spawn and fork. Its pids come from a
  range of its own. Its host verbs (`notify`, the network verbs, the mount verbs and the rest) are
  calls to the shell, which checks each one before it runs: the verb against the sandbox and the
  application's grants as they are now, its arguments at most 64 KiB, and at most 32 calls in
  flight, 100 a second and 8 open WebSockets. A refused call raises in the program, with the same
  text as in process. `(has? NAME)` follows a grant at once. The shell's own `(ps)` lists its
  processes too, and the shell's `(kill PID)` stops one.
  - A file the user picked is a handle the shell gave the process, never a path. A call naming one
    it was not given is refused, it holds at most 1024, and they are let go when its process stops.
    A name it gives a file the user saves (`save-url`'s `name`, `data-save`'s FILE) is cleaned of
    separators, reserved characters and device names, to at most 255 bytes.
  - A request to end (SIGTERM) that reaches its `on_signal:` runs there. `ari` waits up to 2 s for
    such handlers before it exits, then their processes go.

  What changes for a document:
  - its windows wait as *starting* while its `init:` runs, at most 5 s;
  - a host verb called where its program cannot wait (a generator's body) raises a
    `RuntimeError` saying it needs the shell;
  - a grant withdrawn while a program runs refuses at its next call, not only in programs started
    after it;
  - Quit ends its spawned children too, with its process.
- **The files its scene names** (SH17d-6a). The meshes, volumes and textures its `scene:` nodes
  name (`source: { file }`, an SDF's `mesh:`, `material: { texture }`, its assets' meshes) are
  parsed in its process. So is a `contour_lab`'s contour file, even one a program names later,
  with the files its format reads beside it (a Reconstruct series' section files); the shell tiles
  what comes back. The shell fetches each file as before, sends its bytes, and draws what
  comes back once it has checked it; what it holds of them counts toward the application's memory.
  A built-in mesh (`stanford.bunny`) has no file and is made in the shell, as before. None is read
  in the shell's process instead: one that cannot be parsed there, or whose result the shell
  refuses, is not used, and the shell says why. Its node is not drawn, but a texture's node is:
  it is drawn without the texture. A mesh's texture coordinates come back with it.
  (`ARIADNE_SHELL_SH17.md` 5.5, SH17d-6a.)
- **Its clips and DEMs** (SH17d-6d). The model a clip track poses (its clips, skins and morph
  targets) is read in its process too, and checked whole before the shell decodes it: every index
  in range, its nodes one tree, what it draws within the caps. A model that does not come back,
  or fails the check, is not used: the clip track does not pose its node, and says why. A `dem`
  heightfield's `.npy` is read there and only its samples come back; the shell builds the ground
  from them. Another generator's `file:` is not read, and says so. (`ARIADNE_SHELL_SH17.md` 5.5,
  SH17d-6d.)
- **Its procedural nodes** (SH17d-6b). What the shell computes for a scene's procedural nodes has
  caps: a `forest_trees`' 500 trees of at most 5 levels and 4 branches, a `nav_swarm`'s 5000
  agents on a grid of at most 256, a `generated_world`'s 5000 trees, 2000 rocks, 1000 buildings and
  7 generations, a `cloud_sky`'s 8 variants and 32 layers, an `entity_layer`'s 256, a `ribbon`'s
  million points, an SDF's 256 a side, and 1024 bodies a scene. A node past one, as written, is not
  built and says why. A live key a program writes later is read at its cap only for `forest.*`
  (`count`, `levels`, `branches`), `swarm.agents` and `world.*` (`trees`, `rocks`, `buildings`,
  `tree_gen`). (`ARIADNE_SHELL_SH17.md` 5.5, SH17d-6b.)
- **mesh_lab's and fe_lab's files** (SH17d-6c). The meshes and volumes their `source.*` keys name,
  even ones a program writes later, are parsed in its process too; a molecule file's surface is
  made there, and only its mesh comes back. (`ARIADNE_SHELL_SH17.md` 5.5, SH17d-6c.)
- **Its generated meshes** (SH17d-6e). The mesh file a `data: { generate: mesh }` or `{ generate:
  sdf }` entry names is parsed in its process too; the decimating, fitting and SDF are done in the
  shell from what comes back. (`ARIADNE_SHELL_SH17.md` 5.5, SH17d-6e.)
- **Its generated worlds** (SH17d-6f). A `generated_world` node's `terrain_file` (the `dem`
  generator's `.npy`) and `building_library` are parsed in its process too, and a world dataset's
  (`data: { generate: generated_world }`); the world is built in the shell from what comes back.
  Another generator's `terrain_file` is refused. A node whose `terrain_file` does not come back
  makes its first world from the default terrain and city, and its `world.status` says why; one
  whose `building_library` does not come back warns, and looks for a library as it does when none
  is named. A library where every host looks (`$CVC_NAV_BUNDLE`) is the host's own, read in the
  shell. (`ARIADNE_SHELL_SH17.md` 5.5, SH17d-6f.)
- **Moving one out** (SH17f). A document from a file or the network that runs in the shell's
  process (it opened while `own` was off) moves to a process of its own while it runs: from its
  menu's *Move to its own process*, and by itself when `own` is turned on. Its programs move as
  they are, mid-run, with their pids, the values they share and the messages waiting for them; its
  `init:` does not run again. A program in the middle of something that cannot cross holds the
  move back: an async call or data work in flight, a lock held or waited for, or a value it shares
  with something outside the application (one the shell posted both to it and to a channel of its
  own, say). So does data it stored on a node of its own with `state-data-set` (bytes, a value or
  an object instance), which a move does not carry yet: the reason names the node, and deleting
  it lets the move go. The shell tries each frame
  for a second, then gives up and says why (*&lt;name&gt; was not moved to its own process:
  &lt;why&gt;*), and the application runs on in the shell's process. So it does when its new
  process refuses it or does not answer in 5 s. Its programs never run in both processes at once.
  A move the setting began and gave up on is not tried again until `own` goes off and on.
- **Not isolated.** An entry whose process the OS does not confine says *not isolated* in its
  `badge` (after its origin and trust when its slot has `opening:`), after each of its windows'
  titles and in its application menu, as the badge above is shown. On Windows the shell confines
  each process it starts ([ARIADNE_SHELL_SH17.md](roadmap/ARIADNE_SHELL_SH17.md) 4.7, SH17e): a
  token that opens no file, socket or other process, a job that holds one process and no
  clipboard, and no code made at run time; an application whose process plays media
  (`ari-sandbox-media`) keeps the badge there until that process can also run without win32k's
  system calls. On Linux (x86-64 and aarch64) a seccomp filter lets it read and write what it was
  given, allocate memory it cannot run, make threads and signal itself, and nothing more; it
  starts in namespaces of its own with an empty root where the kernel makes them, and otherwise
  Landlock refuses it every file. The shell checks that before the application's first byte
  reaches the process, so entries there have no badge; a process that fails the check stops the
  application, *ari-sandbox could not be confined (&lt;what&gt;)*. There a process may use the
  application's memory cap beyond what it used as it started; past that it stops, *killed: out of
  memory (past its N MiB)* on Windows, *out of memory (past its N MiB): an allocation failed* on
  Linux. Where the user's systemd delegates the shell a cgroup scope (a desktop session's does),
  each Linux process runs in a cgroup of its own, without swap, its threads and CPU capped: there
  the kernel kills it past its cap, whatever allocated the memory, *killed: out of memory (past
  its N MiB)*. On macOS a sandbox profile refuses the process every file, the network, other
  processes and the system's services, and the shell checks it the same way. macOS sets no
  memory limit of its own, so the shell reads the process's memory four times a second and stops
  it past its cap, *killed: out of memory (past its N MiB)*. A macOS process the shell left
  running when it ended (it ignored its closed pipe) is stopped when the shell next starts one.
  Elsewhere no platform confines the process yet, so every entry with a process of its own
  says so: from its first process, from each one it gets when opened again,
  and, for one moved out, from its move. `own` stays off by default until then.

**The main view** ([ARIADNE_SHELL.md](roadmap/ARIADNE_SHELL.md) 4.4, SH6). An application's scene
is drawn in its scene window, or in the main view as the document's front application: the one
its top-level `front:` key names (§5.31, *Taking the main window over*). One application at a
time; another put there sends the one before back to its window.

- **What is drawn.** The scene's own renderer, the one its scene window draws into a texture,
  draws into the window's frame instead, the whole window under every window, from the camera
  its window showed (`<sub>.viewers.main.camera`), which the main view's pointer, wheel and keys
  then steer. The document's own main view is not drawn under it (one scene, never two), the
  default main window draws nothing (`ariadne.main_window.shows` is `front`), and its scene
  window is hidden: its `<sub>.ariadne.scene` is `main` while it is in front, `1` in its window.
  Moving it moves nothing else: its graph, world, clock and camera are the ones it had, and a
  world held in the background runs while it is in front.
- **Who moves it.** `(app-view AS "main"|"window")` (§5.31), the application's menu (*Show in the
  main view*, *Show in a window*, offered while the document has a `front:` key and the
  application's scene is drawn), a `load:`'s `view: main` (once, as it is first drawn) and an
  entry's `view` (when written): the user's choices, which the `override` setting never sends
  back. An application asks with `(app-request-view "main")` (§5.31). Escape held for a second
  sends the front application back to its window, whatever anything binds.
- **What can be in front.** Only an open application whose scene this host draws: on a host
  without `gl.scene` (`ari` on FTXUI or tvision) none, so `app-view` throws naming `gl.scene`, a
  request is refused, a `load:`'s `view: main` is warned about, and the main window keeps its
  colour; an application without a scene is refused the same way, naming why. A `front:` written
  to any other is emptied at the next frame, the reason posted.
- **Focus.** A press on the main view that no window takes gives the keyboard focus to the front
  application; `ariadne.scene_focus` names the scene a host's scene settings act on (arigl's
  Settings: shadows, grid, axes, box): after a press on the main view the front application's
  (`includes.<id>`; "" the document's own), and an application's whose window takes the focus
  while its scene is drawn. Opening a menu moves neither.

**Principals and budgets.** Every mount runs as a principal, from where its bytes came: `local`
for a `cvc://` or `state://` document and for a local file that is the document's catalog's,
`remote:<scheme>://<host>` for one from the network, and `file:<its directory>` for any other
local file. A local file is the catalog's when the slot's `catalog:` lists it (a URI, or a prefix
ending in `/`) or its entry's `catalog` flag is true; the shell sets the flag on what it opens from
its catalog, and `catalog:` covers the catalog's documents opened any other way. Neither makes a
document from the network `local`. The slot's document writes both, and a mounted document cannot
write outside its own scope (§7.4), so it cannot make itself `local`. The principal is decided as
the entry opens. An entry whose flag changes while it is open is opened again as its new
principal, its state kept and its `init:` not run again; one that `catalog:` lists as well keeps
its principal and runs on. Its programs and widgets reach the network, its credentials, the
end-to-end keys and sign-ins as that principal (§10.3 "Per principal"). Each mount has a budget
for its programs, counted over every process
whose scope is under it (the mount's actions, its `on_tick:` resident, what they spawn and fork):

| | `local` | `file:`, `remote:` |
|---|---|---|
| steps a frame | 100000 | 20000 |
| seconds of evaluation a frame | 0.025 | 0.005 |
| memory held | 256 MB | 64 MB |

(`Runtime::default_mount_budget`). The defaults were settled against the shipped examples: the
example documents' programs, run mounted, use at most a few hundred steps and well under a
millisecond a frame. An entry's `budget.steps`, `budget.time` and `budget.memory` replace them (0:
no limit). A frame that spends a mount's steps or seconds, or a mount holding more memory than its
cap, holds its processes: each waits for the next frame, as `(await)` parks it, and none is
killed for it. The others run on. The scheduler does it (`frame_account`,
[`process.h`](../inc/cvc/state/state_exec/process.h): `execute_options::account`, a spawned or
forked child keeping its parent's). A mount's memory is its processes' heap shares, which the
scheduler measures for a process under an account with a memory cap (`(inspect)`'s
`heap_memory`), summed by the Runtime four times a second. A sandboxed mount's state on the tree
counts too: each node's name and value and 256 bytes for the node, weighed once a second, links
not followed (a granted hole is its parent's, a dataset the store's), and more than 20000 nodes
weighs more than any cap (`sandbox_state_bytes`). A mount held every frame for 3
seconds posts a notice: *Counter is using all the time it is allowed. Click for Allow more,
Quit or Restart.* Its click opens the Budgets window, whose Allow more doubles the mount's
budget in its entry. The mirror carries each mount's share,
`ariadne.apps.<id>.budget.{steps, max_steps, time, max_time, memory, max_memory, held}` (its last
frame's), which the Processes window (§6.5) shows. A static `load:` keeps sharing its document's
budget.

`Runtime::mounts()` lists the mounts as they stand, for a host or a test.

**The shell.** `cvc://components/shell.ari` runs a catalog of documents as applications:

```
ari run cvc://components/shell.ari --catalog <prefix>/share/libcvc-examples/ariadne/documents/shell_apps.json
ari run cvc://components/shell.ari --catalog shell_apps.json --open counter,json_feed
arigl --shell                         # on the examples' catalog, in arigl's window (§9)
```

`--catalog` is in the format arigl's gallery reads (`{"demos": [{slug, title, desc, doc}]}`,
each `doc` relative to the catalog; an entry without one is left out). It is a `data:` entry
whose uri is the argument (§5.17). Nothing in it loads until it is picked: the Apps menu lists
the entries by icon and title, and the Launcher window lists them with Open and Close and each
one's state. Picking an entry that is open brings it to the front (`(app-focus)`: the keys go to
it and its windows are raised). `--open` opens entries at start: a slug opens that catalog
entry, anything else (a document's absolute path or a URI) a document from elsewhere. The
catalog's documents run as `local`; any other document opened by `(app-open)` runs as `file:` or
`remote:`. The applications opened from elsewhere are listed in the Apps menu too, under a
separator, while they run (`shell.others.<k>.{id, uri, title}`, `shell.others` their count), and
closing one takes it off. It includes the Processes window
(§6.5). `examples/ariadne/documents/shell_apps.json` lists the example documents without scenes
(`tray_demo`, `json_feed`, `apps/counter`). For the Apps menu, a `menu_item:` whose label is an
expression is worked out each frame on the read lane, as a text's bind is:

```yaml
- menu_item: '(state-get "shell.catalog.{i}.title")'
  icon:
    bind: shell.catalog.{i}.icons
  repeat: (int (state-get "shell.catalog"))
  on: (shell-open {i})
```

**Icons** (ARIADNE_SHELL.md 4.9, SH10). A document names its icon at several sizes, as a web page
names its favicons, each `src` relative to the document:

```yaml
meta:
  name: Counter
  icons:
    - { src: ../icons/counter-16.png, size: 16 }
    - { src: ../icons/counter-32.png, size: 32 }
    - { src: ../icons/counter-64.png, size: 64 }
```

A host reads them without running any of the document: `(app-info URI)`, or `read_app_info` in
C++ ([`loader.h`](../inc/cvc/ariadne/loader.h)). An action `menu_item:` takes `icon:`:

- a picture, as a button's (§5.27): a URI, a published image's name, or an expression;
- an icon set, as a list of `{src, size}` written as `meta.icons` writes them (each `src` against
  the document's directory), or `{ bind: KEY }`, a set a program wrote at `KEY.0`, `KEY.1`, ...,
  each with `src` and `size`, ended by an empty `src`. The shell writes each catalog entry's at
  `shell.catalog.<i>.icons` from `(app-info)`.

The backend draws it before the label, a line tall (`Backend::menu_item_with`, a `MenuItemLook`).
Of a set it draws the smallest icon at least as large as the line (its height times the display's
scale, `Backend::menu_icon_px`), scaled down, or the largest, scaled up, when none is that large
(`choose_icon`, [`app_icons.h`](../inc/cvc/ariadne/app_icons.h)). A set with no icon (an empty
list, a key nothing wrote) draws a tile with the label's first letter, as does one whose picture
is still loading or failed. ImGui draws them (`menu.icon`, §5.7). A backend that draws no
pictures in a menu, the terminals among them, shows the label alone, where it would be with no
`icon:`.

## 7. State prefix and mount scoping

### 7.1 The one bind rule

Every relative reference in a document is resolved by `resolve_bind(prefix, bind)`
([`bind.h:29`](../inc/cvc/ariadne/bind.h)):

- `bind` empty → empty (no binding);
- `bind` starts with `/` → strip it, resolve **app-root-absolute** (the only escape out
  of the document's subtree);
- else, non-empty `prefix` → `prefix + SEPARATOR + bind`;
- else → `bind` as-is.

Widgets and scene binds use the same rule, which is why a widget `bind:` and a scene
`visible:` on the same relative path co-resolve to one key.

**Grid sizes (§11.4).** A grid the user can resize keeps its sizes under its id, the way a
window keeps `tree.<id>.geometry`: a row split's pane heights in `tree.<id>.tracks`, a
resizable table's column widths in `tree.<id>.columns`. A `type: table` (*Tables* in §5.3) is
such a grid: its columns' widths persist the same way, under the table's id (one whose columns are
from state keeps their labels beside them, in `tree.<id>.column_labels`). A grid's id is its `id:`, else its
`label:`, else one the walk makes from where the grid sits in the document (`~0_2_1`, the child
index at each level), so two unnamed grids in one window never share a backend table or a key.
That id moves when the document's structure above the grid changes, so give a grid whose sizes
should outlast such an edit an `id:`. Both are comma-separated px, one
entry per track. The walk seeds the backend from the key before the grid opens (each
backend applies it once, so a live drag wins) and writes back what the backend reports after
it closes; the write is skipped when nothing changed. A `0` entry means "not set": that
track keeps its authored size. The backends differ in what they report:

- The FTXUI backend reports a track it holds at a size (authored px, seeded, or dragged) and
  `0` for one it lays out naturally, so a stretch pane or column is never pinned at the size
  one frame happened to give it. Seeding fixes a track at the persisted width.
- The ImGui backend reports every pane height and every column's drawn width
  (`WidthGiven`). Seeding gives a fixed column its width and a stretch column its weight,
  so stretch columns keep their persisted proportions at another table width.

### 7.2 Two prefix conventions

- The roadmap-canonical convention roots a document at `ui.docs.<docId>` (its tree under
  `.tree.<id>.*`, a mount under `.includes.<as>.*`).
- `AriRuntime` instead roots at the **scene's** `getStatePrefix()` (e.g. `cvcgl`,
  [`AriRuntime.cpp`](../src/cvcGL/ariadne/AriRuntime.cpp)) so that widget binds and scene
  binds land in the same subtree and co-resolve.

Same rule, different prefix string — pick the one your host wants; nothing else changes.

### 7.3 Mount sub-prefix

`Widget::scope` ([`widget.h`](../inc/cvc/ariadne/widget.h)) is a relative segment. When
the runtime emits a container it computes `sub_prefix = resolve_bind(parent_prefix,
scope)`, pushes it (RAII `ScopeGuard`), and resolves the children against it
(`Runtime::Impl::emit_container`, [`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)). A mount's
*own* reactive fields (e.g. its `visible_when`) stay in the **parent** scope — they are evaluated
before the push. A repeated mount gets `includes.<as>.<i>` per instance. One repeated over a
key's children gets `includes.<as>.<name>` per child, or `includes.<name>` with `as: "{key}"`
(§6.3).

### 7.4 Default-deny and `link:` holes

A mounted module is sandboxed to its sub-prefix. Access to the parent's state is granted
**per name** via a `link:` hole (`LinkHole`, [`widget.h`](../inc/cvc/ariadne/widget.h)):

- scalar `name: target` grants read-write;
- map `name: {to:, mode: ro|rw}` **fails closed** — only an exact `"rw"` mode is
  writable (`expand_load`, [`loader.cpp`](../src/cvc/ariadne/loader.cpp)); anything else is
  read-only, a missing mode too. A hole whose name starts with `/` is rejected.

At reconcile, `wire_holes` ([`ariadne.cpp`](../src/cvc/ariadne/ariadne.cpp)) plants a
transparent link at `resolve_bind(sub_prefix, name)` pointing to
`resolve_bind(parent_prefix, target)`, with writability set from the mode. Reads see
through the link; a read-only hole keeps writes local to the module. Holes are torn down
(`clearLink`) and re-planted every reconcile, so a re-mount can never inherit a stale grant.

A hole grants the target's whole subtree, not only the node it names. With
`link: {tree: search.res}`, the module's `bind: tree.packages.0.name`,
`(state-get "tree.packages.0.name")`, `(state-children "tree.packages")` and
`(state-data-get "tree.meta")` all reach the parent's `search.res.…`, including keys the
parent writes after the mount. Paths are resolved by `cvc::state::findThroughLinks` (reads)
and `childThroughLinks` (writes) ([`state.h`](../inc/cvc/state/state.h)), which follow a
transparent link on every hop of the path; Ariadne binds (`bind.h`) and the state_exec
`state-*` natives use them. The mode covers the whole subtree:

- `rw`: a write under the hole (`state-set`, `state-set-tree`, `state-data-set`,
  `state-from-json`, the atomics, a widget commit) lands on the target's descendant, created
  when absent. A write through a chain of links lands only when every link on it writes through:
  a read-write hole whose target is a read-only one (the document's own read-only hole, such as
  its read-only settings hole, `host.settings.<name>`) or an opaque link refuses the write
  (`read_only_error`, naming that link), since following it would write what the parent may only
  read (`state::resolveWriteLink`).
- `ro`: a write under the hole lands on the hole's own local child and never touches the
  target. Reads keep seeing the target, so the local copy is shadowed. The atomics
  (`state-cas`, `state-swap`, `state-incr`) refuse instead (`read_only_error`), since their
  write would not land on the node a read sees.

Default-deny still holds. Paths have no parent step, so a hole reaches only its target and
what is under it; a transparent link the parent keeps inside that subtree is followed (it is
part of what the parent granted), an opaque one is not. `state-delete`, the expiry natives
and `state-watch` still act on the physical path and do not reach through a hole. A fragment may declare
the holes it expects with `needs:`; an ungranted expectation warns and the fragment falls
back to a local (fail-safe) binding. A per-mount `init:` runs once at the sub-prefix
**after** the holes are wired, with `(has? ...)` as the document's own `init:` has it and
with the module's functions (§6.6). The mount's `on_tick:`
resident starts right after it (§2.3). A reconcile keeps that resident running when the new tree
has the same mount at the same sub-prefix with the same program (its body and its functions), as
a reload of an unchanged document does, and stops it otherwise. A repeated mount's resident runs
per instance and restarts at a reconcile. An instance stops when its outermost `repeat:` count
drops below it, or, under `repeat: {children: ...}`, when its child is gone (a nested repeat's
instances are not watched: they stop at the next reconcile). A module's functions come
only from its own `functions:` and the mount's `functions:` grant, never from its parent
implicitly.

---

## 8. Channel scoping

Message channels (`msg-send` / `msg-recv` / `msg-pending`) are **chrooted per document,
exactly like state**. The rule is `resolve_channel_key(root_path, channel)`
([`intrinsics.cpp`](../src/cvc/state/state_exec/intrinsics.cpp)):

- channel contains `#` → used verbatim (these are runtime-internal tick/key/pointer
  channels, and are policy-exempt);
- channel starts with `/` → app-root-global escape (strip the `/`; permitted only for a
  channel the document declared `global: true`);
- `root_path` empty → identity (backward-compatible with un-prefixed hosts);
- else → `<root_path>.channels.<name>` (private-by-prefix).

Cross-scope sharing reuses the §7 hole mechanism: a mount's `channels:` grant lowers into
a transparent link under the reserved `channels.` subtree, and `resolve_channel` follows
the link's **target string** — a channel key is a redirect, so the target node need not
exist (`resolve_channel`, [`intrinsics.cpp`](../src/cvc/state/state_exec/intrinsics.cpp)).

The grant's mode fails closed, as `link:`'s does (§7.4): the scalar form `local: parent` is
read-write; the map form `local: {to: parent, mode: ro|rw}` is read-only unless the mode is
exactly `rw` (any case), a missing mode included. On a channel, read-only means **receive
only**: `msg-recv` and `msg-pending` work, and `msg-send` raises a `PermissionError` before
anything is sent on either bus or counted (`intrinsic_msg_send`). `resolve_channel` reports the
planted link's writability, which `wire_holes` set from the mode.

### 8.1 Authoring surface

```yaml
channels:
  - telemetry                      # bare name — private to this document
  - { channel: alerts, global: true }   # reachable app-root as /alerts
lint:
  channels: strict                 # strict | warn | off  (default: strict when a channels: block is present)
  quiet: false
```

Declaring a `channels:` block is the **gate** — channel enforcement runs only for
documents that declare one.

### 8.2 Two enforcement layers

Both key off `lint.channels`:

- **Load-time static lint** (`lint_channels`,
  [`loader.cpp`](../src/cvc/ariadne/loader.cpp)) walks each program lane's AST for
  `(msg-* "literal")` calls, skips `#`-channels, and errors or warns on an undeclared
  channel. A `/`-prefixed reference must match a channel declared `global: true`.
- **Runtime backstop** (`Runtime::set_channel_policy`,
  [`ariadne.h`](../inc/cvc/ariadne/ariadne.h)) catches an undeclared *dynamic* channel
  name (one the static lint could not see), fail-safe, exempting `#`-channels and
  grant-linked channels. The host feeds the policy from the `LoadResult`.

> The runtime global allowlist must be fed from each declared channel's `global` flag,
> not its `shared` flag (`shared` is documentation/intent for what a mount *may* be
> granted; `global` is what actually lives at app-root). The reference host and
> `AriRuntime` both key on `global`.

---

## 9. Running a document

Three runtimes run a document. They share their general flags
([`host_cli.h`](../inc/cvc/ariadne/host_cli.h)) and the rule that everything after the
document path is the document's (§5.6):

| Runtime | Links | Runs a document | Source |
|---|---|---|---|
| `ari` | libcvc only (FTXUI, optionally tvision) | in the terminal; a `scene:` is dropped | [`src/ari`](../src/ari/main.cpp) |
| `arigl` | libcvc + cvcGL (VTK, ImGui) | in a real window, or `--terminal` with its scene rendered behind the widgets | [`src/arigl`](../src/arigl/main.cpp) |
| `arisrv` | libcvc + gRPC + WebSocket | headless, as a server (the conference relay + WS↔gRPC bridge); with `--doc`, a server document on the relay (§9.7) | [`src/arisrv`](../src/arisrv/main.cpp) |
| `arix`, `ariglx` | `ari`, `arigl` + an embedded CPython (pycvc, pycvc_gl, numpy) | as `ari` and `arigl`, plus a document's `python:` block and a Python program in place of the document (§9.6) | [`src/ariadne_python`](../src/ariadne_python/python_engine.h) |
| `arisrvx` | `arisrv` + an embedded CPython | as `arisrv`, plus the operator's Python program beside the relay, serving ASGI apps on a script thread of its own (§9.8) | [`src/arisrv`](../src/arisrv/main.cpp), [`src/ariadne_python`](../src/ariadne_python/server_link.h) |

Each is its own cvcpkg package, built from its recipe in [`cvcpkg/recipes`](../cvcpkg/recipes)
against the installed libcvc: `cvcpkg install ari`, `cvcpkg install arigl`, and for a room's
server `cvcpkg install arisrv` (linux, macOS and windows). arisrv's transports, its Jolt avatars
and its libjpeg-turbo video rungs are libcvc's, so it needs a libcvc built with them: every
libcvc after 3.7.8 is. Its planes are gRPC, with WebSocket on top for browser clients, so it needs
`CVC_ENABLE_GRPC`. A libcvc build without gRPC leaves arisrv out and says so, and arisrv's
standalone configure refuses an SDK without gRPC. For a build of your own, gRPC comes from cvcpkg:
`cvcpkg install grpc protobuf --prefix <p>`, with `<p>` on `CMAKE_PREFIX_PATH`.

```
arigl run      [--terminal] [--world-thread] [flags] doc.ari [document args...]
arigl snapshot --png out.png [flags] doc.ari [document args...]       # offscreen window frame
arigl snapshot --mp4 out.mp4 --seconds S [flags] doc.ari [...]        # the scene running, recorded
arigl snapshot --terminal [--ansi] [--png scene.png] doc.ari [...]    # a terminal frame as text
arigl check    [flags] doc.ari
arigl test     [--tap] [--timeout S] [flags] doc.ari...              # tests:, offscreen (§13)
```

`arigl` registers cvcGL's bundles before it loads a document
([`bundles.h`](../inc/cvc/gl/ariadne/bundles.h)): its node types and shader presets, the
stream and media verbs, and the `stream_view` widget (ImGui in a window, the terminal one
with `--terminal`). In both modes it routes OS signals to `on_signal:` and exits 128 + N
for one the document does not handle. A snapshot's frames run at `--fps` (20 by default),
so a live stream delivers into them; in a window the scene clock steps a fixed 1/30 s a
frame rather than the wall time, so its frames are reproducible.

**`--world-thread`** (`arigl run` in a window, native builds): the scene's world (its physics and
its vehicles' navigators) steps on a thread of its own, in a local server-role holon
(`cvc::ariadne::world_worker`), rather than on the frame's. The holon's clock follows the scene's
tick for tick, one quantum at a time, so the world takes the same steps in the same order. The
frame holds the world's lock from its start to its end: it pumps the document, publishes what
the worker ran (the `physics.stats` and vehicle keys are written on the frame's thread, as
always), and draws the bodies from the poses the worker captured; the worker steps while the
frame renders and waits. A world further behind its clock than the scene allows holds the clock,
so it runs slower than its speed rather than further behind, as it would on the frame's thread.
How far is a setting, `scene: clock: { max_lag: <s> }`: seconds of world time at 1x, growing with
the speed as the clock's catch-up does (by ceil(speed) past 1x), more than 0 and at most 10;
0.25 s (`cvc::kSimCatchup`) by default. A world the holon can't take (no Jolt, a build without
threads) stays on the frame's thread, and arigl says so once. Snapshots, `--terminal`, the
browser (single-threaded or not: its main thread must not wait on a worker's step, so arigl says
so and ignores the flag), the headless hosts, the gym and arisrv step on their own thread as
before, bit for bit. On the frame's thread (arigl without the flag, snapshots, `--terminal`, the
browser, the headless `AppRuntime`) `max_lag` is the catch-up one frame may run (the clock's stall
guard: a stall's time past it is dropped and counted in `sim.dropped`), so the same document
bounds its world's lag the same way on each of them. The gym runs the steps it is asked for, and
the relay keeps its holon's own catch-up. It is the fleets roadmap's D3
([FLEETS_AND_NIGHT_ROADMAP.md](roadmap/FLEETS_AND_NIGHT_ROADMAP.md)), and OW7's first part
([ARIADNE_WORLDS.md](roadmap/ARIADNE_WORLDS.md) §18.2).

**The camera from the command line.** The main view's camera is state under
`viewers.main.camera` (`CameraController.h`): `mode` (0 orbit, 1 fly, 2 track, 3 map), the orbit
pose `orbit.center.x|y|z`, `orbit.distance`, `orbit.azimuth`, `orbit.elevation` (degrees), the fly
pose `fly.position.x|y|z`, `fly.yaw`, `fly.pitch`, and the chase camera's `track.target` (a scene
node's id), `track.back`, `track.height`. `--set` writes the `viewers.` keys a second time once the
document has loaded, after the scene's first framing, so they hold:

```
arigl snapshot --png lake.png --set viewers.main.camera.orbit.center.x=22 \
  --set viewers.main.camera.orbit.center.y=180 --set viewers.main.camera.orbit.distance=40 \
  --set viewers.main.camera.orbit.elevation=15 examples/ariadne/documents/terrain_lab.ari
arigl snapshot --png crate.png --set viewers.main.camera.mode=2 \
  --set viewers.main.camera.track.target=crate_b --set viewers.main.camera.track.back=14 \
  --set viewers.main.camera.track.height=5 examples/ariadne/documents/terrain_lab.ari
```

**Recording a video.** `arigl snapshot --mp4 out.mp4 --seconds S` runs the document's scene
on its clock for S seconds of scene time and records it: `S × fps` frames, `--fps` a second
(30 by default), offscreen at `--width × --height` (1024 × 768 by default; both even). Each
frame steps the scene clock by exactly 1/fps, however long it takes to render, so the
physics, the clock's tickers (the water's waves, the clouds) and the custom nodes' ticks
advance with it, and a slow machine makes the same video, only more slowly. The frames are
paced no faster than real time, as a snapshot's are. `--png FILE` beside it also writes the
last frame; `--frames N` first runs N frames unrecorded (a world still building, say), each
1/fps of scene time too. `--seconds` without `--mp4` runs the same frames and writes only the
`--png`. The video is encoded
([`video_writer.h`](../inc/cvc/media/video_writer.h)) in process through the FFmpeg libraries
cvcMedia links for its player, as H.264 where they have libx264 or libopenh264; else by an
`ffmpeg` program on PATH, fed raw RGB on its stdin (its MP4 default: H.264 with libx264);
else in process as MPEG-4 Part 2 (cvcpkg's ffmpeg-lgpl has no H.264 encoder), which most
players play but a browser may not. arigl says which it used. With none of them it exits 2
before loading the document, saying why. `--mp4` and `--seconds` are for a window's snapshot:
`--terminal`, `run` and `check` refuse them, as do `ari` and the browser shell. Aim the
camera with `--set`, as above; track mode follows a node through the recording:

```
arigl snapshot --mp4 crates.mp4 --seconds 5 --width 1280 --height 720 \
  --set viewers.main.camera.mode=2 --set viewers.main.camera.track.target=crate_b \
  --set viewers.main.camera.track.back=14 --set viewers.main.camera.track.height=5 \
  examples/ariadne/documents/terrain_lab.ari
```

**The browser's texture units, natively.** VTK sizes its texture-unit table from
`GL_MAX_TEXTURE_IMAGE_UNITS`: 32 or more on a desktop GL, 16 in WebGL2. In the browser the
low-memory mapper also takes a unit for each vertex array it draws from (positions, normals,
texture coordinates, ids), so a node's own shader textures (`setShaderTexture`, shared shader
inputs) get what is left. A draw that runs out goes without the texture, and VTK logs it every
draw. `CVCGL_LOWMEM_MAPPER=force CVCGL_TEXTURE_UNITS=16` draws natively with the browser's mapper
and its 16 units (`ViewportManager::limitTextureUnits`), and cvcGL names the first texture each
node runs out of:

```
CVCGL_LOWMEM_MAPPER=force CVCGL_TEXTURE_UNITS=16 \
  arigl snapshot --png lab.png examples/ariadne/documents/terrain_lab.ari
```

The cvcGL examples
(`ariadne_hello`, `ariadne_stream`, `ariadne_conference`, `ariadne_terminal`) still build;
`arigl` is meant to replace them once it does everything they do.

**The shell, in place of the gallery** (ARIADNE_SHELL.md SH10). `arigl --shell [catalog]
[shell args...]` (or `arigl run|snapshot|check [flags] --shell ...`) runs the Ariadne shell,
`cvc://components/shell.ari` (§6.8), on a catalog of documents in the gallery's format: the
catalog named, else `CVC_ARIGL_GALLERY`'s, else the examples' installed one
(`<prefix>/share/libcvc-examples/gallery.json`). Its Apps menu lists the documents with their icons
and loads one only when it is picked; several run at once, each in its scene window, and Close
frees one until it is picked again. What follows the catalog is the shell's own (`--open
SLUG,...`). Natively, `CVC_ARIGL_GALLERY` naming a catalog makes `arigl run` and `snapshot` of a
document open the shell on that catalog, with the document opened as one of its applications: its
catalog entry when the catalog lists it, else as a document from elsewhere. A document given
arguments of its own, or a component library without the shell, runs on its own as before, with a
note. The catalog's entries that are programs (`program:`), not documents, are not in the shell's
menu.

**A gallery of documents, in the browser.** The browser gallery still runs the gallery mode, until
it moves to the shell too. With `CVC_ARIGL_GALLERY` naming a catalog of demos (JSON,
[`src/arigl/gallery.h`](../src/arigl/gallery.h)), arigl-web's menu bar is its own and the same
for every document: **Demos**, **Document** (the document's own menus, as submenus) and
**Settings** (the scene's shadows, grid, origin axis, bounding boxes and extent labels, which
`arigl` without a gallery adds after the document's menus). Settings' *Controls...* and the
scene's items show only while the loaded document has a scene (`scene:`): `AriRuntime::load`
writes `ariadne.scene` (`1` or `0`) under the document's prefix, and the items'
`visible_when:` reads it. A document with no scene (a feed, a form) gets *Show clock* and *Show
notifications* alone, and *Network cache...* while the network is on: it opens the `http_cache`
component (§6.5), the settings window of the app's HTTP cache (§10.3), which arigl puts in every
document, closed, in a window and in `--terminal` alike. A demo picked from Demos that is a
`.ari` document loads in place of the running one, in the same window; any other demo opens its
page. That is how the examples' browser gallery runs every `.ari` demo in one app
(`<gallery>/arigl/?doc=<name>`). The catalogs come from `examples/web/demos.json`: the build tree
and the `libcvc-examples` install get one (`share/libcvc-examples/gallery.json`), and the browser
gallery writes one for what it deployed.

These `AppRuntime` pieces make that possible for any host:

- `set_host_menus(menus)` puts the host's menus in every document it mounts, and gives a
  document without a menubar one. Their `menu_action` events go to the host's `on()` handlers.
  The document's own menus go where the list holds `AppRuntime::document_menus()`: given a
  label, inside one menu of that name, so the bar keeps its shape from document to document (the
  menu is greyed out for a document without menus); without one, in the bar as written, where a
  host menu named like one of them adds its items to it. With no `document_menus()`, the host's
  menus go first.
- `set_host_keys(keys)` adds the host's key bindings to every document's, and gives each
  document the Controls window (§5.3), even one with no keys of its own. `set_host_mouse(m)`
  adds the host camera's pointer settings to that window, above the keys.
- `set_host_windows(windows)` puts the host's windows in every document, after its own, each
  closed until its `tree.<id>.open` is set (a host menu's `menu_toggle` on that key opens it).
  A document that has a window with the same id keeps its own. arigl's Network cache window is
  one: arigl loads it from `components/http_cache.ari`.
- `load()` clears the last document's scene first (`SceneAdapter::clear()`: its nodes, free
  lights, rigs, physics, and the background, shadows and chrome it set), whether it is a hot
  reload or a switch to another document. A document without `channels:` also drops the last
  one's channel policy.

### 9.1 Native (C++)

The reference host is
[`ariadne_hello.cpp`](../examples/ariadne/hosts/ariadne_hello.cpp). The shape is:

```cpp
cvc::ariadne::Runtime rt(app, prefix);
rt.set_backend(&backend);           // backend must outlive rt
backend.install(rt, view);          // sets the view's overlay draw callback → rt.render()

register_cvc_uri_handler(/*extra dirs*/);        // cvc:// components
auto lr = cvc::ariadne::load_file(path);
if (!lr.ok) throw std::runtime_error(lr.error);

run_init(app, prefix, lr.init_script, nullptr);  // init seeds win over widget defaults
rt.set_tick_program(lr.on_tick_script);
rt.set_key_program(lr.on_key_script);
rt.set_pointer_program(lr.on_pointer_script);
if (lr.has_channels_block)
  rt.set_channel_policy(declared, global, strict, quiet);  // `global` from c.global
// ... realize scene if lr.scene.any(), then run the frame loop:
//   processUIEvents → cam.update → rt.drain() → sync_scene_visibility → tick_scene
//   view.render()  (fires rt.render() via the overlay callback)
```

**One pump a frame for several documents.** `drain()` is two halves, `drain_begin()` (the frame's
host work: the queued events and key bindings, the actions and residents submitted, the frame's
tick posted) and `drain_end()` (a pump of the document's scheduler, then the sweep of what
finished). A host with one Runtime calls `drain()`. A host with several calls `drain_begin()` on
each, then `app.exec_pump_frame()` once, then `drain_end()` on each: that one call pumps the app
scheduler once and every isolated document's group (§2.5), in one fork-join pump of the app's pool
with a 0.1 s deadline, and each `drain_end()` sees that the frame was pumped
(`app.exec_pump_generation()` moved since its `drain_begin()`) and only sweeps. `AppRuntime` has
the same pair, with its scene work, warnings and frame hooks after `drain_end()`:

```cpp
for (auto &d : docs) d->drain_begin();   // AppRuntime or Runtime
app.exec_pump_frame();                   // group 0 once, and every document's group
for (auto &d : docs) d->drain_end();
for (auto &d : docs) d->runtime().render(); // or the backend's draw, between pumps
```

With several documents on `app.exec_scheduler()` this is what makes the app scheduler's budget
200000 steps a frame, not 200000 per document. Calling `drain()` on one Runtime and the split on
another would pump a document's group twice a frame: a host picks one. To put documents on the
pool's workers, the host builds the app's pool with workers before anything builds the app
scheduler or the lock manager (`app.exec_pool(opts)` first, or `state_exec.threads` in the tree;
[STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.13) and sets `ariadne.exec.isolate_documents`;
`Runtime::isolated_group()` (null in group 0) and `isolation_reason()` say what happened to each
document. A host with one isolated document can keep calling `drain()`, whose `drain_end()` then
pumps the document's group through the pool itself (on the frame's thread, as nothing else is in
that pump).

**The host thread.** A Runtime's host calls are made on the host thread, between pumps, never
from inside one (from a native, a callback or a host verb that the app's pool runs): `render`,
`drain`/`drain_begin`/`drain_end`, `set_root`, `AppRuntime::load`, the `set_*_program` calls,
`set_channel_policy`, `post_input`, `post_signal`, and the destructors. `post_input` and
`post_signal` may start their residents before they post, so a host that catches an OS signal on
another thread hands it to the host thread first. Debug builds assert it in `render`,
`post_input`, `post_signal` and the `set_*_program` calls, which start or kill. `run_program` is
the host thread's too, but it only queues the program for the next drain, so a host function may
call it from inside a frame. Destroying a Runtime, or a change that moves its document out of its
group (§2.5), while a pump of the app's pool holds that group is refused in every build, from any
thread: it is printed and logged, then the process aborts, before anything is touched. So a host
verb that would close or reload an isolated document records the request instead, and the host
acts on it after the frame. A document in the app scheduler is not refused, nor one whose group no
pump holds.

**Thread-affine subscribers.** A host that connects a state subscriber which must run on the host
thread (a renderer's camera, a HUD) under, at or above a document's prefix declares it before
`load()`: `AppRuntime::declare_thread_affine_prefix(prefix)` (it forwards to
`Runtime::declare_thread_affine_prefix`). An isolated document is then pumped on the host thread
when a declared prefix is at, above or under its own: a write under the document emits
`childChanged` on every ancestor, so a subscriber above it hears every write too. `AriRuntime`
declares its scene prefix.

**Scripting engines.** A runtime that uses a scripting engine (`AppRuntime::use_script_engine`) is
pumped on the host thread when isolated. An activation's natives run its language inline, charged
to its process, under a frame budget its language's activations share.
`use_script_engine` declares `Runtime::require_host_thread`, which a host extension whose programs
run host code inline may call too. Call it before `load()`. A later declaration follows the
late-registration rule: the document moves once nothing of it runs, or at its next load. Until
then `Runtime::start_process` refuses a process with natives of its own. An activation runs in
the document's group, and `ScriptLane::stop` and `running` reach it there.

An exported call (`ScriptLane::export_activation`) parks the calling program on the program's own
host, its group's when the document is isolated. The activation then finishes the call through
that same host.

**Adding verbs.** A host adds its own natives to the documents' programs with a provider,
`register_action_intrinsics(app, provider, affinity)` ([`ariadne.h`](../inc/cvc/ariadne/ariadne.h)),
called once at setup, before the first load (the list is the app's own). A provider runs each time a program's env is built and
binds natives into it. Its kind (`cvc::state_exec::provider_affinity`) says where those natives may
run in an isolated document's group that a worker pumps:

| Kind | In an isolated `any` group | Choose it when |
|---|---|---|
| `any` | bound as it is, run on whatever thread pumps the group | the native touches only its arguments, its own context, thread-safe tables, and the tree through `cvc::state`'s pinned lookups; an async function registered on `*ictx.host`, whose kernel runs on the background pool, qualifies |
| `host_proxied` | wrapped: on a worker its process parks, the native runs on the frame's thread after the group's pump, and the program resumes at the next frame | the native touches host state that only one thread may (a UI, a raw tree walk, process-global tables); it must be synchronous |
| `host_only` (the one-argument form's kind) | not bound: a call is a `NameError`; a document whose env would hold one is pumped on the host thread instead | the native needs the host thread itself (GL, SDL, a GIL-holding callback) or nobody has audited it |

In the app scheduler, and in a group pumped on the host thread, every kind is bound as it is. A
provider's body itself runs where the env is built, which for a spawned child in an `any` group is a
worker: an `any` or `host_proxied` provider reads only its context and its own thread-safe state,
and binds what it binds into the new env. A value it binds that is not a native is made fresh for
each env, or is immutable. A provider that posts a message for a program (a done channel, an event)
posts it to `ictx.host->parking_scheduler()`, the program's group, or to `app.exec_scheduler()`
only when that is null (the `init:` lane), never to `app.exec_scheduler()` directly; and registers
its async functions on `*ictx.host`, which every lane sets
([STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md#ariadne-providers), "Ariadne
providers"). `AppRuntime::register_verb`, `register_function` and `register_async_function` are
`host_only`, and `register_async_verb` is `any`. Register providers and verbs before `load()`, or
before the first frame: one registered once a document's programs run moves it only the first time
nothing of it runs, at the latest at its next load (§2.5), so until then a late `host_only` name is
a `NameError` in a document a worker may pump, and the app's log says so once.

### 9.2 In a terminal (`ari`, `FtxuiBackend`)

`ari` ([`src/ari/main.cpp`](../src/ari/main.cpp)) runs a document in
the terminal with no GL, VTK, or ImGui:

```
ari run      [flags] doc.ari [document args...]   # take over the terminal
ari snapshot [flags] doc.ari [document args...]   # print a frame (--width W --height H --frames N --ansi)
ari check    [flags] doc.ari                      # load + warnings
ari test     [flags] doc.ari...                   # headless test run (§13)
```

Its flags (`--backend ftxui|tvision`, `--prefix P`, `--fps N`, `--no-mouse`,
`--component-path DIR`, `--log FILE` for the run's warnings as they happen (§2.4),
`--exec-policy P` for the scheduler's policy (§2.2), and the snapshot ones) go **before** the
document. They are the
general flags every runtime shares, parsed by
[`host_cli.h`](../inc/cvc/ariadne/host_cli.h). Whatever follows the document is the
document's (§5.6): `ari run doc.ari --help` prints the document's own usage. A general
flag written after the document goes to the document, and `ari` points that out.

`ari snapshot --click TEXT` (repeatable) clicks, after the frames, where each TEXT is drawn, in
order: the left button pressed and released on its second cell, as a terminal reports a click, so
the document takes it as the user's own input (a link's `on_link:`, a button's `on:`, and so a
`request.open`, §6.8). It then draws a few frames and, with the network on, waits as `snapshot`
does, before the next. A TEXT that no frame shows within `--settle` seconds fails the snapshot
(exit 1, after the last frame). The column is counted in characters, so a wide glyph before TEXT
on its row moves the click.

Three of the general flags are for pictures. `--graphics auto|kitty|sixel|iterm|color|mono` sets
how images draw (see *Pixel graphics* in §4), and `--image NAME=FILE` publishes a picture
for the document's `image:` widgets with `src: NAME` (an `image:` can also name a URL itself,
§5.11)
([`terminal_images.ari`](../examples/ariadne/terminal/terminal_images.ari) is an example).
With `--ansi` and `--graphics kitty`, `sixel` or `iterm`, `snapshot` also prints the images, after
clearing the screen, at the terminal's cell size (`--cell-size WxH` where it can't be asked).

**`ari-media`** is the same program with sound: cvcMedia, libcvc's GL-free media library
([`src/cvcMedia`](../src/cvcMedia/CMakeLists.txt)), is linked in. It brings up SDL3's audio
subsystem alone, with no window, display or SDL video, and still no GL, VTK or ImGui, so it
plays sound in a terminal; `ari-media info` lists the playback devices. The lean `ari` links
libcvc only, with no SDL. `ari-media` is its own package
([`cvcpkg/recipes/ari-media`](../cvcpkg/recipes/ari-media/recipe.yaml), depending on `sdl3`),
a separate binary name, so the two never install the same file and a launcher can prefer
`ari-media` where it is installed. In a libcvc build it is built with cvcGL or with
`-DCVC_BUILD_ARI_MEDIA=ON`. cvcMedia holds the SDL3 audio output that used to be cvcGL's
(`cvc::media::playback`; cvcGL links cvcMedia and keeps the `cvc::gl::playback` names), and
its FFmpeg player plays the `video:` and `audio:` widgets (§5.13). The `ari-media` package also
depends on `ffmpeg-lgpl`, linked shared.

`ari` is its own cvcpkg package (`cvcpkg install ari`, linux for now), built from
[`cvcpkg/recipes/ari`](../cvcpkg/recipes/ari/recipe.yaml) against the installed libcvc,
like `cvc-cli`. It is a thin host over `AppRuntime` with no `SceneAdapter`. Its
`register_quit()` routes `on: quit` and the `(quit [code])` verb to `request_close(code)`, and
`run`, `snapshot` and `check` exit with `exit_code()` (§13). An OS signal the document does not
handle ends it with exit status 128 + the signal number. Embedding the same thing:

```cpp
cvc::ariadne::FtxuiBackend backend;          // outlives the AppRuntime
cvc::ariadne::AppRuntime rt(app, prefix);    // no SceneAdapter: a scene: is not drawn (its world runs)
rt.set_backend(backend);
rt.register_quit();                          // on: quit and (quit [code])
rt.load(path);
backend.run(rt);  // owns the terminal; drains every iteration; returns on quit / Ctrl-C
return rt.exit_code();
```

To route OS signals as well, install your handlers in `RunOptions::on_start` (it runs after
FTXUI has installed its own), restore them in `on_stop`, and return pending signal names
from `take_signal`. [`host_signals.h`](../inc/cvc/ariadne/host_signals.h) has what `ari` uses:
a `signal_route` in trap mode, made in `on_start` and dropped in `on_stop`, sends the signals to
one app, and `signals_of(app).take_trapped()` takes them; `signal_number` maps a name to its
number. The signals an app takes, and its stop flag (a route in stop mode, which `arisrv` and
`cvc serve` use), are the app's own; only the route, the one pointer a signal handler follows,
is the process's. Signal handlers are process-wide, so libcvc never routes them by itself: a
host program opts in around its own loop.

Give the document its command line with `rt.set_document_args(args, "myhost run doc.ari")`
before `load()`. When the arguments don't match its `args:` block, `load()` throws
`document_args_error`, carrying the usage text and whether `--help` was asked for.

`run()` forwards keys and pointer events the UI did not use to the document's
`on_key` / `on_pointer`, so document-level input works here today.
[`terminal_tour.ari`](../examples/ariadne/terminal/terminal_tour.ari) exercises every
widget kind the backend draws.

**In the browser.** An Emscripten build of libcvc with `ftxui` and `yaml-cpp` in its wasm
deps prefix (`cvcpkg install ftxui yaml-cpp --platform wasm --arch wasm32 --link static`)
builds `ari` as `bin/ari.js` + `ari.wasm` + `ari.html`. The page puts an xterm.js terminal
on the module's stdin/stdout, which is all FTXUI's Emscripten screen uses. Serve `bin/`
over plain http and open `ari.html`; it is single-threaded and needs no COOP/COEP. A page
has no argv, so the build bakes in one document, `CVC_ARI_WASM_DOC` (default
`terminal_tour.ari`), with the component library at `/components`. The same `ari.js`
runs headless under node: `node ari.js snapshot --width 100 /terminal_tour.ari`. CI's `ari-wasm`
job does exactly that.

With `tvision` in the deps prefix too (`cvcpkg install tvision --platform wasm --arch wasm32
--link static`, cvc.4 on), the build also has `ari_tvision` (`ari_tvision.js` + `.wasm` +
`.html`, built by name): the same document on the tvision desktop, from the same page with
`--backend tvision` baked in. Upstream tvision needs ncurses and `select()`, neither of which a
page has, so cvcpkg's recipe patches in a browser console
(`recipes/tvision/emscripten-browser-console.patch` in cy-pca/cvcpkg): ANSI output on stdout
ending each frame with a NUL as FTXUI does, non-blocking stdin decoded by tvision's own
escape-sequence parser (keys, SGR mouse, bracketed paste), the size through the exported
`tvision_set_screen_size(cols, rows)`, which the page calls beside `_ftxui_on_resize`, and an
event wait that yields with `emscripten_sleep`. Both pages are in the gallery.

What differs from a real terminal:

- The loop yields with `emscripten_sleep`, which suspends `main` under JSPI (`-sJSPI`, so the
  page needs a browser with it: §9.4). A hidden tab throttles timers, which slows redraws and
  `on_tick`.
- Ctrl-C reaches the document's `on_signal:` as SIGINT, as in a terminal. Only keys
  the browser lets a page see get through: Ctrl-W / Ctrl-T / Ctrl-N belong to the
  browser. Ctrl-Z is ignored, because a page has no job control.
- Quitting (`on: quit`, `(quit)`, or Ctrl-C with no handler) ends the program, and
  the page offers to run it again.
- Startup pauses for about half a second. FTXUI waits up to 500 ms for the terminal
  to answer its capability queries, and xterm.js can only answer once the loop yields.

**With a 3D scene (cvcGL).** The terminal backends stay GL-free; cvcGL extends them.
[`cvc::gl::ariadne::TerminalScene`](../inc/cvc/gl/ariadne/TerminalScene.h) is a `SceneAdapter`
that realizes the document's `scene:` into an offscreen `SceneRenderer`, renders it every
frame at the size the backend draws the screen from (`FtxuiBackend::image_raster`: the
half-block grid, two pixels per cell, supersampled; or the cells' real pixels on a terminal
with Kitty or Sixel graphics), and hands the frame to the backend as its background
(`FtxuiBackend::set_background`), so widgets, menus and windows draw over the scene the way
ImGui draws over the GL canvas. With pixel graphics a drag maps cells to the frame's own
pixels, so a map pan keeps the grabbed point under the pointer. Passed as
`RunOptions::background_input`, its `handle_input` turns background drags into orbit,
middle-drags into pan and the wheel into zoom. `arigl --terminal` is the host
(`arigl run --terminal [--backend tvision] doc.ari`, or `arigl snapshot --terminal --ansi`
for one frame as text), as is the older example
[`ariadne_terminal`](../examples/ariadne/hosts/ariadne_terminal.cpp);
[`terminal_scene.ari`](../examples/ariadne/documents/terminal_scene.ari) is a small example. No display is needed: VTK picks X, EGL or OSMesa at run time
(`VTK_DEFAULT_OPENGL_WINDOW=vtkEGLRenderWindow` forces EGL).

In the browser the same host is `arigl_term` (`arigl_term.js` + `.wasm` + `.data` +
`arigl_term.html`, built by name in a wasm build with FTXUI): `arigl run --terminal` behind an
xterm.js page derived from `ari.html`. VTK renders the scene into a hidden `#canvas` in the page
(WebGL; the scene reaches the terminal only through stdout), and the page loads xterm.js's image
addon, so by default the scene is drawn as iTerm2 inline images at the cells' real pixels
(`?gfx=iterm`), or as half-blocks (`?gfx=color`, `?gfx=mono`). `?doc=documents/terminal_scene`
picks a document under `/ariadne`. The page writes the program's output once per animation
frame, the text and the images after it together. FTXUI repaints every cell each frame, which
deletes the image tiles under them, and the addon decodes each image asynchronously, so for a
moment the half-block underlay can show through: the picture flickers between its real pixels
and the half-block version, never to blank.

### 9.3 Writing a Python host

A Python program can be a document's host: it opens the document, the document calls into it,
and the two pass data both ways. `pycvc.ari.Host` ([`pymod/ari.py`](../bindings/pycvc/pymod/ari.py))
is that host. It is pycvc's, and a window or offscreen Host also needs pycvc_gl, which it draws
through; `pycvc_gl.ariadne`, its first name, is the same module. The programs in
[`examples/ariadne/python`](../examples/ariadne/python) are the place to start:

| Example | The C++ host it mirrors | What it shows |
|---|---|---|
| [`hello.py`](../examples/ariadne/python/hello.py) | `ariadne_hello` | a button calls a Python function, another raises an event Python handles; Python writes the document every frame |
| [`data_feed.py`](../examples/ariadne/python/data_feed.py) | `ariadne_stream` | Python pushes two plotted series, a table, a numpy picture, a live video stream and a learning run on a log-y `chart:` (three series, a band, a gap, markers, a play-head), and reads the document's controls |
| [`form.py`](../examples/ariadne/python/form.py) | `nav_compute` | a two-way form: a function returns a dict the document writes with `state-set-tree`, an async function runs a Monte Carlo while the UI keeps drawing, a watch recomputes a preview |
| [`nav.py`](../examples/ariadne/python/nav.py) | `nav_convoy`, `nav_city_drive.ari` | a Python loop drives Humvees on a `cvc::nav` sim_world (pycvc) through Austin, or a block city when its bundle is not installed: true-scale models, routes planned for their turning radius, Jolt physics or nav's kinematic bicycle (the Plant combo), a chase or overview camera, readouts and a map picture |
| [`coph.py`](../examples/ariadne/python/coph.py) | (none) | CoPH's crossing demo on pycvc's `NavCophFleet`, libcvc's C++ CoPH with no torch: two learners cross a maze with doors, a few CoPH ticks a frame, sharing packets or not (the Packets checkbox); a top-down picture, each agent's version, policy and energy account, and its distance to goal. No `scene:`, so it runs headless, and in a browser on ariglx-web (`?src=coph.py`) |

Each takes `--offscreen` (GL with no window), `--headless` (no GL), `--frames N` and
`--png PATH`; off a window it presses its own buttons and prints what the document shows.

For a controller of your own driving N Ackermann cars, start from `pycvc_gl.cars`: a template
(`python -m pycvc_gl.cars --copy DIR` writes `cars.py` and `cars.ari`) whose document carries
its worlds in its scene (Austin through its `data:` block, a generated world, a flat square) and
its cars as its world's vehicles (`pycvc_gl.cars.HostCars`), picks the plant with
`nav_plant.vehicle`, binds the navigators' settings, and runs headless too. [CARS.md](CARS.md)
describes it.
`nav.ari` has a `scene:`, so it requires `gl.scene` (§5.7) and `nav.py` has no headless run.

`nav.py` finds Austin with `pycvc_gl.scenes.find_scene()` (`$CVC_NAV_BUNDLE`, else
`<prefix>/share/cvc-scenes/austin_south`: `cvcpkg install scene-austin-south-small
vehicle-humvee`) and the Humvee with `find_vehicle_model()`. `pycvc_gl.vehicle.VehicleModel`
makes a glTF vehicle +X forward, +Z up and true to scale with cvcGL's own fit
(`pycvc_gl.fit_vehicle_geometry`, as a world vehicle's model look is fitted), and
`seat_transform` / `body_transform` place it from a heading or
a physics body's pose. Its planning grid is `pycvc.nav_world_rasterize(city.world(), rows, cols,
...)`, cvc::nav's rasterizer (no VTK), which also gives the terrain's height at each sample
(`pycvc.nav_world_grid(world, cell)` is the same grid walled at its edge, with its signed distance
and free points; `AriApp.grid(node, cell)` gives it for a scene's generated or data node, and
`AriApp.world_geometry(node)` that node's world, under a drawn host too through `ari_app_attach`): the
navigator gets the grade (`nav_sim_world_set_terrain` with the Humvee's
`nav_plant.terrain_config_of`), and the routes keep off the slopes `nav_terrain_build` marks
infeasible for it. The Jolt plant drives on flat ground with the buildings as boxes, as the C++
city demos do; `--relief` puts it on the city's own terrain and building mesh
(`pycvc.nav_plant(..., ground=field)` starts each vehicle on the ground under it). There the grade
term halves the rollovers but does not end them: the limit it applies is the climb, and a Humvee
cornering on a 10-25 degree side slope at 5-9 m/s can still roll (4 of 16 in 96 s of Austin).

Its `scene:` block is `terrain_lab.ari`'s soft afternoon look (§5.4): a pale sky gradient, a
low warm `three_point` sun with a cool fill, and shadows that follow the camera with soft edges
(`shadows.softness`, the shadow filter's radius in texels). The city's materials are matte (low
specular), set from Python on the nodes it adds.

```python
from pycvc.ari import Host

host = Host(mode="window")       # "window", "offscreen" (GL, no window) or "headless" (no GL)

@host.function("greet")          # (greet NAME) in any of the document's programs
def greet(name):
    return f"Hello, {name}!"     # numbers, str, list, dict, None (and numpy) go back

@host.async_function("solve")    # (solve ...) parks its program; this runs on a pool thread
def solve(a, b):
    return heavy(a, b)

@host.on("reset")                # a button or menu item with `on: reset`
def reset():
    host.set("count", 0)

@host.on_frame                   # every frame, after the document's programs, before the draw
def tick(dt):
    host.set_series("signal", samples)   # a plot: draws it
    host.set_plot("learn", [{"label": "train", "x": steps, "y": loss}],
                  markers=[(best_step, "best", "best")])   # a chart: with bind: learn

host.load("doc.ari")             # register first: requires: is checked here
host.run()                       # until the window closes or the document quits
host.close()
```

**Keys.** A key is relative to the document's state prefix, as a `bind:` is (§7): `host.set("a.b",
1)` writes what `bind: a.b` shows. A key starting with `/` is app-root absolute. The prefix is
the host's `name` (`Host(name=...)`, `"ari"` by default).

**Python to the document.**

| Call | What the document sees |
|---|---|
| `host.set(key, value)` (also `host[key] = value`) | the value's text: an int, a float (shortest round trip), `"1"`/`"0"` for a bool, `""` for None |
| `host.set_tree(key, value)` | a subtree, as `(state-set-tree)` writes one: dict keys and list indices name children, a list's node holds its length |
| `host.set_table(key, rows, columns=None)` | rows at `key.<i>.<column>` and the row count at `key`, for `repeat: (state-get "key")` (column names at `key_columns`) |
| `host.set_series(key, values, limit=None)` | the comma-separated numbers a `plot:` draws |
| `host.set_plot(key, series, x=None, markers=(), max_points=2000, fmt=".6g")` | the subtree a `chart:` with `bind: key` draws (§4): each series values, an `(x, y)` pair or a dict with `y` and any of `x`, `lo`, `hi`, `label`, `style`; markers as `(x, label, kind)` or dicts; a series longer than `max_points` decimated by min/max, so its peaks, troughs and gaps survive |
| `host.publish_image(name, array)` | the picture `image:` widgets with `src: name` show: (H, W), (H, W, 3) or (H, W, 4), uint8 or float in [0, 1], row 0 at the top |
| `host.open_stream(id, w, h)` | a live video stream at `streams.<id>` for a `stream_view` widget or a `type: stream` node; `stream.publish(frame)` sends one |
| `host.open_raster(id, w, h, key_every=30, mirror=None)` | a raster stream at `streams.<id>` for a node's `material: { texture: { stream } }` (§5.4, "Live textures"): paint it (`fill`, `paint_grid`, `pixels()` then `mark`), then `publish()` what changed |
| `host.run_program(script, done=None)` | a program queued as one of its actions (`done(how)` gets `""` or why it did not finish) |
| `host.emit(event)` | the event a button raises: its `on()` handler runs in the next frame |

**The document to Python.** `host.on(event)` handles a bare `on: event`.
`host.function(name)` and `host.async_function(name)` make a Python callable a function the
document's programs call with arguments (`pycvc.host_function` builds it; values convert as
`pycvc.Exec`'s do, §10.1). A synchronous function runs inline in the frame. An async one is an
async function on the calling program's async host (the app's, or an isolated document's group's,
§2.5; [STATE_EXEC_EXCEPTIONS.md](STATE_EXEC_EXCEPTIONS.md) section 3): its program parks while it
runs on the app's background task pool, `(name-async ...)` returns a future,
`with_call=True` passes the call first (`call.cancelled()`, `call.post(value)`), and
`done_channel` also posts its value there. Their exceptions are the document's: the call raises
a `PythonError` (its `python_type` names the Python exception), which a `try` catches.

**Reading back.** `host.get(key, default)`, `get_float`, `get_int`, `get_bool` (which reads
`"1"`/`"true"`/`"yes"`...), `get_series` (a numpy array), `get_tree` (the inverse of `set_tree`),
`host.watch(key)` (a callback with the new value after a frame that changed it; `tree=True`
for a subtree), `host.warnings`, and the frame: `host.snapshot(path)` (PNG) and
`host.frame_rgb()` (an (H, W, 3) array).

**The scene.** In a GL mode `host.scene` is the document's `SceneGraph`, so Python can add its
own nodes beside the ones the `scene:` block realizes: `host.lab` is a `pycvc_gl.lab.Lab` over
it (meshes, markers, paths, fields), and `host.frame_bounds(lo, hi)` aims the camera.
`nav.py` draws its agents and tracks that way.

**Modes.** `"window"` needs a display. `"offscreen"` renders into an offscreen window: a capture,
or CI on a software GL (VTK picks GLX, EGL or OSMesa at run time; the ImGui overlay needs GLX, so
CI runs it under Xvfb, see `pycvc-linux` in ci.yml). Its scene and UI clocks step by each frame's
`dt`, so its frames are reproducible. A small view lays its windows out as on a phone (§5.14),
so captures use 1024 x 768 or more. `"headless"` has no GL at all: a `pycvc.AriApp`, an
`AppRuntime` with no backend and no scene. The document's `init:`, residents, actions, host calls
and state all run, but nothing is drawn, so a computed `bind:` is never evaluated, a `scene:` is
dropped with a warning, and a document that `requires: gl.scene` does not load. Tests and CI use
it.

**The loop.** `host.step(dt)` runs one frame. `host.run(fps=60, frames=None, until=None,
realtime=None)` runs frames until the document quits or the window closes, `frames` have run, or
`until()` is true. `realtime` paces them: it sleeps out the rest of each frame's `1/fps`. By
default a window paces, and so does a headless Host given no `frames`, one that stays up (a
service), which would otherwise spin a core. `run(frames=N)` headless, and an offscreen Host, run
their frames back to back, as fast as they can, which a batch run and a capture want. Each frame's
`dt` is `1/fps` either way, so an `on_frame` hook that advances by `dt` runs ahead of the clock
when unpaced. Under a scripting host a bare `run()` is the host's own loop, paced by its `--fps`
(§9.6).

**Threads and the GIL.** Handlers, functions, `on_frame` hooks and `watch` callbacks run on the
thread that calls `step()`/`run()`; an async function runs on a pool thread. An async function
may compute and write state, but the scene and the pictures (`publish_image`, `host.lab`,
`host.scene`) belong to the frame's thread: hand its result to an `on_frame` hook. A frame releases the
GIL while C++ runs (so do `load()`, `wait_idle()` and the destructors of the runtime and the
app), and each Python call takes it back, so an async function or another Python thread runs
while the frame does. A callback may read and write state and queue programs, but not run a
frame: `step()`, `run()`, `frame()` or `render()` from inside one raises `RuntimeError`
(`AriRuntime` refuses it too), and `load()` from inside one waits for the frame to end.
`close()` waits for the async functions still running, so a long one should watch
`call.cancelled()`. It then takes everything down, the app last (one passed as `Host(app=...)`
goes when its caller lets it go), so the app's coverage shard (`CVC_ARI_COVERAGE`, §13) is
written before `close()` returns, whatever still holds the Host: the functions the document
called do. A closed Host's state can't be read or written (`RuntimeError`). Python functions are
`host_only` host functions (§9.1), so a document that can call one never runs on a pool worker:
with `ariadne.exec.isolate_documents` on, its group is pumped on the frame's thread, where the
function takes the GIL back for its call.

**Errors.** An exception in an `on()` handler, an `on_frame` hook or a `watch` callback is raised
from the `step()`/`run()` that ran it. A function's is the document's (above); one it does not
catch stops that program with a warning, logged through `logging` (`pycvc.ari`), and with
`Host(strict=True)` raised from `step()` as an `AriadneError` whose cause is the Python
exception: what a test wants.

**The caps.** Ariadne caps each action at 0.1 s and 5000 steps (§2.2), sized for a document's
own code, and a Python function's run time counts against the time cap (an async one's CPU time
as steps too). A Python host raises them: `Host` sets `ariadne.limits.action_max_time` to 30 s
and `action_max_steps` to 0 (no limit) unless `limits=` says otherwise (`limits={}` keeps
Ariadne's). An async call parks its program, so a long one costs the UI nothing.

**Underneath.** `Host` composes the bindings, which a program can use directly:
`pycvc_gl.AriRuntime(view, cam, ui)` ([`AriRuntime.h`](../inc/cvc/gl/ariadne/AriRuntime.h)) in a
GL mode and `pycvc.AriApp(app, prefix)` headless, both with `load`, `frame`, `render`, `step`,
`run`, `on`, `register_host_function(pycvc.host_function(name, fn, is_async=False,
with_call=False, done_channel=""))`, `register_quit`, `run_program`, `take_warnings`,
`wait_idle`, `has_function`, `prefix`; `AriRuntime` adds `publish_image`, `enable_streaming`,
`set_fixed_clock`, `post_key`, `post_pointer` and `reload_if_changed`. The older
`register_verb(name, fn)` (no arguments, no value) and `register_async_verb(name, fn)` (no
arguments, `str()` of the value) still work. In C++ the same functions are
`AppRuntime::register_function(name, native_fn)` and `register_async_function(name, marshal,
done_channel)`.

### 9.4 A document set, installed or served

An app written as `.ari` documents ships them as a directory: `main.ari` and the files it
imports, relative to itself (`import: lib/feed.ari`, `load: ../shared/panel.ari`), plus any
`cvc://components/...` it takes from the shipped library (§6.5). The same directory runs in
both hosts without changes.

**Installed** (`share/<app>/`, from the app's cvcpkg recipe, which depends on the `arigl`
or `ari` package): `arigl run <prefix>/share/<app>/main.ari`, or in the terminal
`ari run <prefix>/share/<app>/main.ari` (FTXUI, or `--backend tvision`), from any working
directory. Both runtimes load through the same loader. Every relative reference resolves
against the directory of the file that makes it, and `cvc://` finds the component library
beside the libcvc in the same prefix (§6.4). A launcher only has to pass the path and its
flags. `ctest -R '(ari|arigl)_docset'` checks this with
[`src/cvc/tests/data/ariadne_docset`](../src/cvc/tests/data/ariadne_docset/app/main.ari).

**Served** (any site path, e.g. `/apps/<app>/`): put the `arigl-web` package's files (the
stock browser host) beside the documents and open `/apps/<app>/?src=main.ari`. The package's
`ari.html` runs the same documents in ari's terminal backend, in an xterm.js terminal:
`/apps/<app>/ari.html?src=main.ari`. Either runtime fetches the document and, before the app
starts, every file it names by a relative path
(`import:`, `load:`, `vinay:`, and the files those name), writing each at its URL path in
the browser's file system. Then it runs the local copy, so relative references resolve as
they do on disk ([`web_document.h`](../inc/cvc/ariadne/web_document.h),
[`doc_fetch.h`](../inc/cvc/ariadne/doc_fetch.h)). By default the
document must be on the page's own origin. The page's `ariadne.config.json` names the
document, any other origins it may come from, the host flags (the network flags `--net` and `--net-allow`, ...), and
the extra data files to fetch; both pages read the same file. The URL can only add document
arguments. A download that breaks off (the module, its Python zip, the document or a file it
names) is fetched twice more past the browser's cache (`cache: 'reload'`); one that still breaks
fails the load with its name and how much of it arrived. A failed load shows what the runtime
printed: an error page in arigl-web, the terminal itself in `ari.html`. [CVCGL_WASM.md](CVCGL_WASM.md#arigl-web-the-stock-browser-host)
has the details, the sizes, and what wasm-mt needs.

**Which browsers.** Every browser build (arigl-web, `ari.html`, ariglx-web, and the gallery's
demos and `arigl_term`) is built with wasm exceptions and JSPI (JavaScript Promise Integration),
with no Asyncify fallback ([WASM_JSPI_EXCEPTIONS.md](roadmap/WASM_JSPI_EXCEPTIONS.md)). They
run in Chrome 137, Firefox 153 or Safari 27, or later. On an iPhone or iPad every browser,
Chrome and Firefox included, is WebKit, so there they need iOS 27 (iPadOS 27). Each page checks
for JSPI (`WebAssembly.Suspending` and `WebAssembly.promising`) before it fetches anything of
the module. Without it, the page says what the browser needs, in place of a load that would
fail part way: those versions, or iOS 27 on an iPhone or iPad (told by the user agent, and an
iPad's Mac user agent by its touch screen), and the browser's own user agent.
`window.ariadneWeb.state` is then `unsupported` and `ariadneWeb.needs` holds the text.
`arigl_web_smoke.mjs` checks the gate in headless Chrome with `WebAssembly.Suspending` deleted
before the page's script runs, as Chrome, on an iPhone and on an iPad.

**Packed** (`.aria`, docs/roadmap/ARIADNE_SHELL.md 4.12): `ari pack DIR` writes `DIR.aria`, a zip of
every file under the directory (names starting with `.` and links left out) and `aria.manifest`:
the entry document (`main.ari`, or the directory's one `.ari` at its top, or `--entry`), its
`meta` (name, version, description, `icons`), and each file's SHA-256, size and path, written as
world-pack index lines (OW5k, `world_pack.h`), so one checker serves both. It prints the
manifest's SHA-256: a link pins the archive with `#sha256=<it>`. `--sign KEYFILE` adds
`aria.sig`, an Ed25519 signature over the manifest by a signing key of the publisher's own
(`ari pack --new-key KEYFILE` makes one and prints its public key, for the account that lists
it; never the end-to-end identity key), and `--publisher` names that account in the manifest.
The pin and the signature cover the manifest and the manifest covers every file, so packing the
same files again with another compressor changes neither. `ari pack --check FILE.aria [--pin
SHA256]` reads an archive as the shell does. The reader is strict ([`aria.h`](../inc/cvc/ariadne/aria.h)):
the archive holds exactly the manifest's files, the manifest and the signature; no absolute
path, `..`, link, directory, duplicate name (also told apart only by case), name a Windows disk
cannot hold, byte outside what the central directory lists, encryption, data descriptor, zip64
or comment; each file's size is checked before it is inflated and its SHA-256 after; the total
size (512 MiB) and the file count (4096) are capped before anything is inflated; and the
manifest is checked against the pin before it is parsed.

**From a link** (a shell's `mounts:` entry, natively; ARIADNE_SHELL.md 4.12, SH13): an entry
whose `uri` is `https://...` (or `http://` to localhost, for tests) is fetched on a thread of its
own, its `status` `fetching` meanwhile, and opened from a cache per principal and content hash
([`doc_link.h`](../inc/cvc/ariadne/doc_link.h)). The reply's media type decides what it is
(`application/vnd.cvc.ari+yaml`, `application/vnd.cvc.aria+zip`); a generic one
(`application/octet-stream`, `text/plain`, none; a YAML type for an `.ari`, a zip type for an
`.aria`) leaves it to the path's extension; anything else is not a document and is refused. An
`.ari` is fetched with the files it names relative to itself, from its own origin only, as the
browser fetches a served set; an `.aria` is read strictly as above. A fragment
`#sha256=<hex>` pins the `.ari`'s bytes or the `.aria`'s manifest, and bytes that do not match
are refused; a pinned link already in the cache opens from there at once, its pin checked again,
with nothing fetched; an unpinned one is fetched every time it is opened. The cache is
`CVC_ARIADNE_DOC_CACHE`, else `%LOCALAPPDATA%\cvc\cache\ariadne-docs` or
`$XDG_CACHE_HOME/cvc/ariadne-docs` (`~/.cache/...`), one directory per principal and one per set
in it, capped at 1 GiB (the sets used longest ago go first); a host sets another with
`AppRuntime::set_doc_cache`. Fetching needs the host's network on (`--net`), and reaches the
link's own origin whatever the launcher's allowlist says. The document runs as
`remote:<origin>` (§6.8), its fetched set recorded as its principal's files
(`ScopePrincipal::files_root`). The entry's `source.kind` (`ari`, `aria`), `source.url`,
`source.pinned`, `source.sha256`, `source.signature` (`unsigned`, `verified`, `retired`,
`unbound`, `unchecked`; a `wrong` one refuses the archive), `source.signer`, `source.publisher`
and `source.from_cache` are what the shell's badge shows (SH14). A signature is `verified` when
the manifest's publisher lists the key (`AppRuntime::set_publisher_keys`, the account's list),
`retired` when they list it as rotated out, and `unbound` when it is valid but no account lists
it.

A relative path the document hands a scene source (`source: { file: ... }`, a `material:`
texture, an `sdf:` mesh) resolves against the document's directory, wherever the host was
started; one found only relative to the working directory is still read from there
(ARIADNE_SPEC.md §9.3).

### 9.5 From Python (DSL only, via `pycvc.Exec`)

If you only need to run `state_exec` programs against an app's tree (no widgets, no
scene), `pycvc.Exec` ([`bindings/pycvc/pycvc_exec.h`](../bindings/pycvc/pycvc_exec.h))
is the lighter handle. It owns a **private** async scheduler and lets you register Python
callables as DSL functions (§10). One `Exec` is driven by one thread — use a separate
`Exec` per thread.

### 9.6 The scripting hosts: `arix` and `ariglx`

`arix` and `ariglx` are `ari` and `arigl` with an embedded CPython
([`src/ariadne_python`](../src/ariadne_python/python_engine.h); the plan for the rest, the browser
and `arisrv`, is [roadmap/ARIADNE_SCRIPTING_HOSTS.md](roadmap/ARIADNE_SCRIPTING_HOSTS.md)). They
take the same commands and flags, and add:

- a document's `python:` block, run at load;
- a Python program in place of the document: `ariglx run app.py`;
- `<host> python [args]`, the interpreter as a plain `python3`;
- `--python-path DIR` (repeatable): DIR on the interpreter's `sys.path`, as `PYTHONPATH` puts it.

The interpreter is the prefix's when the host is installed beside a `python312` (with what is in
its site-packages: pycvc, pycvc_gl, numpy, ...), else the one the host was built against.
`PYTHONHOME` and `PYTHONPATH` work as for `python3`. There is one interpreter per process: numpy
and the SWIG modules are not sub-interpreter safe.

Each is a cvcpkg package of its own (Linux), so the stock hosts stay Python-free:
`cvcpkg install ariglx` brings `python312`, `numpy-cp312`, `pycvc-cp312` and `pycvc-gl-cp312` into
the same prefix, and `ariglx` finds them there. `arix` brings pycvc but not pycvc_gl, and a
Python program needs no more: its `Host` is pycvc's (`pycvc.ari`), with no GL in `arix`.

**A document's `python:` block.**

```yaml
requires: [python, python.numpy]
python:
  path: [py]              # sys.path entries, relative to the document (its directory is always one)
  modules: [sim]          # imported at load
  export:                 # functions to export by name
    - sim.step_world
    - {name: sim.reset, as: reset-world, async: true}
  source: |
    import numpy as np

    @export
    def histogram(values, bins=16):
        counts, edges = np.histogram(values, bins)
        return {"counts": counts.tolist(), "edges": edges.tolist()}
init: (state-set-tree "hist" (histogram (list 1 2 2 3)))
```

- The block is its source alone (`python: |`), or a map of `source:`, `modules:`, `path:`,
  `export:`, `console:` (below) and `optional:`.
- **When.** It runs on every load (a reload too), after the document parses and before its
  `requires:` is checked and `init:` runs, in a module of its own, fresh each load. A reload also
  reloads the modules it imports from the document's own directories.
- **Exports.** They become the document's host functions, as `Host.function` makes them (§9.3):
  `(histogram xs)` passes the call's arguments as Python values and returns the function's value.
  - `@export` marks a function in the source, where `export` is already defined. A module marks its
    own with `from _arihost import export` (or `pycvc.ari.export`, which also imports
    under plain `python`).
  - `export:` names functions too; `as:` gives one another name, and `async: true` makes it an
    async function (§10.1).
  - Exporting goes through pycvc, so pycvc must be importable.
- **Errors.** A Python exception in a call is a `PythonError` the document can catch
  ([STATE_EXEC_EXCEPTIONS.md](STATE_EXEC_EXCEPTIONS.md)). One at load fails the load, with the
  traceback from the document's code.
- **Caps.** As `Host` does, the host raises the per-action caps (§2.2) to 30 s and no step cap, so a
  Python call can take its time, unless the app's tree already sets them.
- **Tokens.** `python` holds where an embedded Python runs the block, and `python.<module>` where
  `<module>` is importable (`python.numpy`): list them in `requires:`, or ask with
  `(has? "python.numpy")`. A stock host fails a document that requires `python` with an error that
  names the scripting hosts, and ignores a `python:` block with a warning.
- **Optional.** `optional: true` says the document runs without its Python too, as an app keeps
  its console for the hosts that have one (arirov, VOLROVER-TEXMOL-APPS-ROADMAP.md §1 rule 5): a
  stock host then skips the block without the warning, and the load's check of what programs call
  does not warn about the console's natives (`python-console`, `python-console-clear`) that a
  skipped `console: true` block would have given. The document must not list `python` in its
  `requires:`, and no feature of it may need the block.
- **Trust.** Natively the block runs with the user's authority, like any program they start (it
  can `import os`), so run a document with Python only when you would run the program.

**A console.** The shipped component `cvc://components/dev/py_console.ari` is a Python console: a
scrollback, an input line, and Clear. It is plain widgets (`text_view`, `message_input`, §5.15),
so `ariglx`, `arix` and `ariglx-web` all draw it. Under ImGui (`ariglx`, `ariglx-web`) the input
line has a Run button; `arix` runs the cell with Enter. A document turns it on with
`console: true` in its `python:` block:

```yaml
requires: [python]
python:
  console: true
  source: import math
import: cvc://components/dev/py_console.ari
windows:
  - include: py_console
    args: { id: console, title: Python }
```

- Each submission runs as one cell, as a notebook runs one, in the namespace the block ran in. The
  block's names are there, and a name one cell sets is there for the next, in every console of
  the document.
- The cell's stdout and stderr are shown (up to 64 KB). If its last statement is an expression,
  its value's repr is shown too, and kept as `_` in that namespace. Only the cell's thread is
  captured: another thread that prints while a cell runs (an async export, say) prints where it
  always does.
- `input()` raises EOFError. An exception shows its traceback from the cell's own frames.
  `SystemExit` ends the cell, not the document.
- A cell runs on the frame's thread until it ends, so a long one holds the frame.
- Behind it are two natives: `(python-console ID SOURCE)` returns `{ok output log}`, where `log`
  is console ID's scrollback, and `(python-console-clear ID)`. In a document whose `python:` block
  lacks `console: true`, both raise a `PermissionError`; a document with no `python:` block has
  neither function. A server document (`arisrvx`) has no console: it warns that the key is
  ignored.

**A Python program in place of the document.** `ariglx run app.py [args]` (or `snapshot`, `check`;
`arix` too) runs `app.py` as `__main__`, with `sys.argv` = `[app.py, args...]` and its directory
first on `sys.path`. Its `pycvc.ari.Host()` adopts the host (mode `"embedded"`, the default
inside a scripting host) instead of opening a window of its own: the same window, runtime and
state, with the rest of `Host`'s API (§9.3).

```python
from pycvc.ari import Host

host = Host()  # this ariglx's window and document runtime


@host.function("twice")
def twice(x):
    return 2 * x


host.load("app.ari")
host.run()  # the host's own loop: run's window, snapshot's frames
```

- `host.run()` runs the host's loop, once, and returns the document's exit status. A program that
  loads a document and returns has the host run it then. The host exits with the program's status,
  or the document's when the program's is 0.
- `on_frame` hooks, `watch` callbacks and `on` handlers run in each of the host's frames, whichever
  loop drives them. An exception in one is printed and closes the document with status 1.
- `pycvc.ari.current_host()` is that Host (None under plain `python`), and the same program
  runs under plain `python`, where `Host()` opens a window.
- The examples under `examples/ariadne/python/` take their mode from `pycvc.ari.main_args`. With no
  `--offscreen` or `--headless` it says `"embedded"` inside a scripting host, so `Host(mode=...)`
  adopts it as `Host()` would, and `"window"` under plain `python`.
- In `arix` the Host has no GL (its mode is `"headless"`).

**`<host> python`.** The embedded interpreter as `python3`, with the host's packages:
`ariglx python -m pytest`, or `ariglx python -m grl_snam.ariadne live austin-freedrive`. That
interpreter has no document attached, so `Host()` there opens a window of its own.

**matplotlib.** In `ariglx`, matplotlib's default backend is pycvc_gl's,
`module://pycvc_gl.ariadne_mpl` ([`ariadne_mpl.py`](../bindings/pycvc/pymod_gl/ariadne_mpl.py)),
unless `MPLBACKEND` or a matplotlibrc names another; `matplotlib.use()` selects it anywhere else.

- A draw publishes the Agg canvas's pixels as the picture `figure-<num>` (`Host.publish_image`):
  nothing is PNG-encoded.
- `plt.show()` opens each figure in a window of `pycvc_gl/figures.ari` (ids `ari_figure_<k>`),
  which a program with no document of its own gets. A blocking `plt.show()` runs the host's loop
  until those windows are closed, which ends a scripting host's loop (a later blocking one warns
  that it can't show). Closing a figure's window closes the figure.
- A document of its own (`ariglx run doc.ari`, or a program that loaded one) gets no figure
  windows. There, and during a load, from a function the document calls, or in a frame,
  `plt.show()` neither blocks nor loads a document: a figure is shown by the document's own
  `image: src: figure-1`, or by the name `pycvc_gl.ariadne_mpl.bind(fig, "name")` gives it.
- `draw_idle()` draws once in the next frame, and timers, so `FuncAnimation`, tick on the frames.
  `plt.pause()` runs the host's frames for its interval, where the program runs them.
- `display(obj)`, predefined in a `python:` block and in `pycvc.ari`, shows an object's
  richest form in a figures.ari window as IPython's does: a figure, a numpy picture, a PIL image
  or `_repr_png_` as a picture, else markdown or plain text. Where there is no such window (a
  document of its own, `arix`, `ariglx --terminal`, `arisrvx`) it prints the text/plain form, as
  IPython does outside a notebook.
- A plain `python` program gives its figures its own `Host`: `ariadne_mpl.show_in(host)` in place of
  `plt.show()`, or `ariadne_mpl.attach(host)` once it has made a figure (pyplot's next figures
  follow its current one), and `display(obj, host=host)`. On an offscreen or headless Host a
  blocking `plt.show()` returns at once, as Agg's does. Nothing is the process's: there is no
  default host. Pan, zoom and the mouse come later (roadmap C2), and so does the browser.

**In the browser: `ariglx-web`.** The `ariglx-web` package is arigl-web's page (§9.4) with
`ariglx` in it, built to WebAssembly, single-threaded (wasm) or threaded (wasm-mt, which needs a
cross-origin-isolated page: COOP and COEP)
([`cvcpkg/recipes/ariglx-web`](../cvcpkg/recipes/ariglx-web/recipe.yaml)). Serve
`share/ariglx-web/` beside the documents as for arigl-web, with the same `ariadne.config.json`.
The page fetches `python312.zip` with the module and puts it on `sys.path`. The zip holds the
stdlib and the pure-Python packages.

- **What runs.** A document's `python:` block runs at load as it does natively, with pycvc,
  pycvc_gl and numpy (`?src=main.ari`), and so does its `wasm:` block (below).
- **A program as the entry point.** `?src=app.py` runs a Python program in place of the document.
  Only a document's own imports are fetched ahead, so list the files the program loads in the
  config's `preload`.
- **`host.run()` returns 0 at once.** The page's frames run between yields to the browser, and
  Python is never on the stack at a yield. The page runs the document once the program returns,
  so a program reports from `on_frame` or `watch`, not after `run()`.
- **The packages are fixed when the page is built.** A browser can't load an extension module at
  run time, so every C extension is linked into the module: numpy now. A `.py` beside the
  document works as it does natively.
- **`xml.parsers.expat` and `hashlib`'s SHA-2 work** with python312 3.12.10+cvc.23 or later. The
  wasm bundles before it lack their objects, and the page refuses to build against one. `hashlib`
  has no OpenSSL backend: it offers CPython's own hashes.

**A document's `wasm:` block: WebAssembly guests.** An `arix` or `ariglx` built where wasmtime's
C API is found (the cvcpkg `wasmtime` package; [`src/ariadne_wasm`](../src/ariadne_wasm/wasm_engine.h))
also runs a compiled plugin, a guest, from any language that compiles to WebAssembly. The cvcpkg
`arix` and `ariglx` packages are built with it, and `cvcpkg install arix` brings `wasmtime` into the
same prefix. `ariglx-web` runs guests too, on the browser's own WebAssembly, once a guest is
transformed for it (*In the browser*, below). The BSDs come later
(roadmap/ARIADNE_SCRIPTING_HOSTS.md §8, G3).

```yaml
requires: [wasm]
wasm:
  module: scorer.wasm            # beside the document; a .wat file is compiled from text
  export: [score_route, {name: rank, as: rank-routes}]
  hooks: {on_tick: tick, on: {replan: replan}, watch: {route: route_changed},
          on_key: key, on_pointer: pointer, on_signal: signal, msg_recv: {jobs: take_job}}
  imports: [state.read, call]    # narrows what the guest's calls reach
  limits: {memory_mb: 32}
```

- **Exports.** Each is a function of the document: `(score_route r)` runs the guest's export as the
  calling program's own work, a slice of gas per step of its process, charged to it, as
  `collections.map` runs its function. `(score_route-async r)` returns a future, and the export
  runs as an activation of its own on the app's scheduler. `init:`, which can't wait, runs the call
  to its end there instead.
- **Pure exports.** `{name: score, pure: true}` makes an export a function of the read lane too
  (§2.1), so a `visible_when`, a computed `bind:` or a `text:` expression can call it. There it runs
  to its end inside the expression, under the read lane's caps (100,000 steps, 5 ms).
  - Its state calls reach the read lane's state readers only. A writer, a message or another host
    function fails with a `PermissionError`, and a `yield` goes straight on.
  - Its result is kept as the expression's is, until a path it read is written, so it must be a
    function of its arguments and what it reads.
  - It is still a function of the document's programs.
- **`ari_init`.** A guest that exports it has it run at every load, before the document's
  `init:`, under the `init:` lane's caps (10 million steps, 5 s). It may call the host, as an
  export may. A failure fails the load.
- **Hooks.** Each runs an export with the event as its one argument, the dict the DSL's own hook
  reads:
  - `on_tick` at the end of every frame, one at a time;
  - `on: {event: export}` when a button or menu item fires `event`;
  - `watch: {path: export}` when the value under the document's prefix changes;
  - `on_key`, `on_pointer` and `on_signal` with the `event` an `on_key:`, `on_pointer:` or
    `on_signal:` program gets (§2.3), beside the document's own program if it has one. Every
    event comes, in order, none coalesced. A guest's `on_signal` takes the signal over as
    `on_signal:` does, so the host doesn't close;
  - `msg_recv: {channel: export}` with `{channel, value}`, for each message on the channel, as
    `(msg-recv channel)` in a program of the document would take it (its channel policy too).

  A key, pointer, signal or message hook runs one event at a time. Events that come meanwhile
  wait their turn, and a burst is taken in the frame it came in. An event whose call fails is
  warned of once per message, and the next event still runs.
- **What a guest can reach.** Its `call` import calls any function a program of the document can
  call, in the process the guest runs in (the calling program's, or a hook's or a future's
  activation), under the document's prefix and locks: the state functions, the host's functions,
  the document's `functions:`. `imports:` narrows that to the groups named (`state.read`, `state.write`,
  `msg`, `net`, `call` for the rest); a call outside them fails with a `PermissionError`.
  `state.write` holds every state function that writes: `state-set`, `state-set-tree`,
  `state-set-typed`, `state-data-set`, `state-from-json`, `state-delete`, the atomics
  (`state-cas`, `state-swap`, `state-incr`), the expiry setters, and `state-put` (what `<-` of a
  state path calls).
- **State, quickly.** The state imports (`state_get`, `state_exists`, `state_children`,
  `state_data_get`, `state_set`, `state_data_set`, `state_delete`, `state_swap`, `state_incr`,
  `state_cas`) call the same functions `call` reaches, under the same prefix, `link:` holes and
  `imports:`, but inside the guest's slice: a step each, where a `call` ends the slice for the
  activation to make it. A guest that reads and writes state in a loop pays for the loop, not for
  a round trip per value.
- **Host objects by handle.** A volume, a mesh or a height field a program passes (from
  `state-data-get`, or a `data:` block's node) reaches the guest as a handle, not its bytes. The
  guest asks for its sizes (`data_info`) and copies only the region it reads (`volume_read`,
  `volume_sample`, `mesh_read`, `heightfield_read`) into its own memory, at a step per 256 bytes.
  A handle it hands back, as a result or a call's argument, is the object again. `imports:`
  without `data.read` refuses these calls.
- **Writing volumes.** `volume_write` copies a box from the guest's memory into a volume, and
  `volume_new` makes a new one, zeroed, from `dims`, `voxel` and `bounds` (data_info's map). The
  guest writes its own copy: the first write to a volume anyone else holds (the state tree, a
  renderer) copies it, and the handle names the copy from then on, so nothing else changes until
  the guest stores the handle with `state_data_set`. A new volume counts against a call's
  allocation limit, as a native's allocation does. `imports:` without `data.write` refuses
  both.
- **Limits.** A guest's work is charged as DSL steps (`ariadne.limits.wasm_gas_per_step`, 1000
  units of gas a step; gas is about one unit an instruction, counted the same natively and in the
  browser, ARIADNE_SCRIPTING_HOSTS.md §8.5) to the process it runs in, the calling program's or
  the activation's, so
  that process's caps (the action caps, §2.2) bound it. The guests share `ariadne.limits.wasm_frame_budget` (0.008 s) of each frame, and its memory
  is at most `ariadne.limits.wasm_max_memory` (256 MiB), which `limits: {memory_mb}` may lower.
- **One call at a time.** An instance runs one call at a time. The call holds the instance's
  lock, `wasm:<module's stem>` under the document's prefix (`lock-query` shows it), and the others
  wait for it as a program waits in `with-lock` (§2.1, the other lanes' locks). So an action gives up after
  `ariadne.exec.lock_timeout` (1 s) with a `TimeoutError`, while a resident waits. A call back
  into the guest from inside one of its own host calls, through a document function say, would
  wait on itself, so it raises a `RecursionError` there instead.
- **Errors.** A trap, or the guest's `fail`, is a `WasmError` the document can catch; its `trap`
  says what happened. A trap with the guest's memory at its limit is a `MemoryError`.
- **WASI.** A module built for WASI (`wasm32-wasip1`, wasi-sdk) loads on every host: each guest is
  linked WASI preview 1 as stubs. The clocks, random numbers and sleep work (a sleep returns at
  once); argv is the module's name, then the block's `wasi: {args: [...]}`; the environment is
  empty; stdout and stderr take every byte and drop it, and stdin is at its end; every file,
  directory and socket call is `ENOTCAPABLE`. A `wasi:` request for `dirs:` or `env:` fails the
  load until `arisrvx` grants them (roadmap/ARIADNE_SCRIPTING_HOSTS.md §8.6.1). `proc_exit` ends
  the guest, not the host: the call returns nil for status 0, and raises a `WasmError` with `exit`
  for any other. Every later call is a `WasmError` with `exited` until the document reloads, and a
  setup (`_initialize`, `ari_init`) that exits fails the load. The details are in
  [`wasm_engine.h`](../src/ariadne_wasm/wasm_engine.h).
- **The ABI** a guest is written to (values as CBOR in its memory, `ari_alloc`, the `call`,
  `reply`, `yield` and `fail` imports, the state imports, and the data calls on handles) is in
  [`wasm_engine.h`](../src/ariadne_wasm/wasm_engine.h).
- **In the browser (`ariglx-web`).** The page fetches the guest with the document (the module the
  block names, beside it) and runs it in the same gas slices, so a call counts what it counts
  natively. A page can't pause a running module by itself, so the guest must be transformed ahead:
  metered, then put through Asyncify. In CMake that is `cvc_ariadne_wasm_transform`
  ([`ariadne_wasm.cmake`](../src/ariadne_wasm/ariadne_wasm.cmake)); by hand it is the three
  commands listed there (binaryen's `wasm-opt`, which emsdk ships, and `ari_wasm_meter`). The page
  refuses a `.wat` module, or one that wasn't transformed. A guest over 8 MB loads too: Chrome
  won't compile or instantiate a module that large on the page's own thread, so the page does both
  asynchronously, and the document's load waits for them.

### 9.7 A server document: `arisrv --doc`

`arisrv --doc server.ari` runs a document on the relay
([`server_document.h`](../inc/cvc/ariadne/server_document.h); the plan is
[roadmap/ARIADNE_SCRIPTING_HOSTS.md](roadmap/ARIADNE_SCRIPTING_HOSTS.md) §6.1 and §6.5.3). It is a
headless `AppRuntime`, with no backend and no scene, over the relay's own app tree: room rules,
bots and checks, written in the DSL and held to its caps and its chroot.

```yaml
# server.ari, run by the relay: arisrv --doc server.ari
requires: [relay]              # a relay's server document; elsewhere the load fails
server:
  publish: [board]             # every client is sent it; only this document writes it
init: (state-set "board.status" "up")
on_tick: |
  (state-set "board.present" (length (state-children "room.participants")))
  (state-set "board.rev" (state-get "sim.tick"))   # a live view watches this one key
```

- **When it runs.** In this order:
  1. arisrv reads the `server:` block and chooses the room's world (below), before anything else
     that could fail late.
  2. It binds its ports, as it always has.
  3. It publishes the world, in one revision, seeds the avatar catalog, and publishes the
     world's rules (below).
  4. It applies `--set`.
  5. It loads the document, which runs its `init:`.

  `--set` comes after the world and the policies, so it overrides them (the worlds plan's WD0),
  and before the document, so its `ariadne.limits.*` bound `init:` too. A client that connects
  before the document has loaded still gets `init:`'s writes, live.
- **Every room step** (60 a second), `on_tick:` and the other residents run, ahead of the avatar
  holon. What they write goes out at the end of that step, which §6.5 of the roadmap calls "the
  next relay tick".
- **The clock.** `on_tick:` runs once per room step: it is the room rules' cadence, not a
  per-tick controller.
  - Before each step the relay writes its world clock (the avatar holon's) to the document's
    `sim.tick` and `sim.time`. These are the keys a scene's `clock:` publishes in a window (§9).
  - `sim.tick` counts 120 a second, so it moves by about 2 a step, and never back. A change that
    takes effect "at world tick N" means the same here as in the holon.
- **The relay's loop.** The programs run on it, under the DSL's caps (`ariadne.limits.*`, which
  arisrv's `--set` reaches, since it is applied before the document loads). A slow `on_tick:`
  delays everyone's poses, so keep it short.
- **Its own state.** The document binds under `ui.docs.arisrv`, which the relay never sends. No
  client gets the document or its own state.
- **`requires: [relay]`** holds only in a server document. On any other host, a document that
  requires it fails to load, and the error says it runs on the relay (`arisrv --doc`).
- **`server: publish:`** names the namespaces the document publishes.
  - A name is a dotted path of identifiers. It may not be `conf`, `ui`, `arisrv` (the relay's
    own records, which no client is sent), `ariadne`, `state_exec` or `room`, or under one of
    them, and none may be inside another or overlap the document's own prefix.
  - Each is a writable hole of the same name in the document's chroot (§7.4): `board` there is
    the tree's `board`. `state-set`, `state-set-tree` and the atomics write through it.
    `state-delete` and `state-watch` act on the physical path (§7.4), so to take entries out,
    rewrite their parent with `state-set-tree`. The entries it drops go from every client too: a
    removal replicates as one delete, like a write.
  - Every client is sent the published namespaces, live and in a joiner's snapshot. Clients'
    interest takes only `conf` for now, so they drop them until a document subscribes (the
    roadmap's `relay: subscribe:`, S2).
  - Only the server writes them. Bound writes refuse a client's write there, as anywhere outside
    its own participant, so a document that publishes needs `--bind-writes on`: arisrv refuses to
    start without it.
  - Writes reach clients in the order a program makes them. So a live view can watch one key:
    write a section's fields, then its `rev`, and a client holds those fields by the time it
    sees `rev` move.
- **`server: leave_grace_s:`** is how long the relay keeps a departed participant's subtree in the
  room tree, in whole seconds (default 300; 0 removes it as its connection ends). One that joins
  again in time finds what it published still there. `arisrv --leave-grace-s` overrides it.
- **Rasters.** `(raster-open (dict ... "mirror" "fog.tint"))` with `fog` published keeps its frames
  where every client is sent them; a subscribing client's node wears it with
  `material: { texture: { stream: fog.tint } }` (§5.4, "Live textures").
- **`room`** is a read-only hole on the relay's room, `conf.rooms.<room>`:
  `(state-get "room.topic")`, `(state-children "room.participants")`. A write under it stays in
  the document's own subtree.
- **What the relay sends** is the room tree and the published namespaces, with or without a
  document. Anything else in its tree, such as a `--set` key outside `conf`, stays on the relay.
- **Stopping.** `(quit [code])` stops the relay with that exit status. A document that fails to
  load stops it with 1. One arisrv cannot read, or a bad `server:` block, stops it with 2 before
  it listens.
- **A `scene:` with nodes or lights is the room's world** ([roadmap/ARIADNE_WORLDS.md](roadmap/ARIADNE_WORLDS.md)
  WD1). The relay publishes it into `conf.rooms.<room>.scene` before `init:` runs, and every
  client builds the room from that, look included: the light rig, its tuning knobs and the shadows
  are the world's, not the client document's.
  - **What the room carries:** the background, the chrome, the shadows (resolution and
    `update_interval`), every light and rig, and each top-level geometry node with a plane, box or
    sphere source or a mesh by URI (with its `fit:`), its transform and its plain material.
  - **What it leaves out**, with a warning at start-up: other node types and sources (a
    heightfield, a volume, a custom node), children, textures, shaders, a `fit:` with `up: x` or
    `flip`, and a `visible:` bind.
  - **Bodies and `physics:`.** A body is published as a static, since the holon builds its statics
    from the published objects; a server-dynamic one waits for WD3, with a warning. The parse,
    `physics:` and bodies included, is kept on the runtime (`ServerDocument::scene()`). This
    runtime is the one the world runtime will run the world in, headless, as the holon's one
    physics world (§14 of the same roadmap). Until then the load warns that the physics is not
    simulated.
  - **Without one**, the room's world is the stock world `--scene` names: `cvc://worlds/default.ari`
    (the 20 m room) or `cvc://worlds/large.ari`. `--scene` and a `--doc` with a `scene:` both
    naming it stop arisrv with 2. A stock world opens in arigl too (`arigl
    cvc://worlds/default.ari`), to see the room without a relay.
- **A `world:` block sets the world's rules** ([roadmap/ARIADNE_WORLDS.md](roadmap/ARIADNE_WORLDS.md)
  WD2; [`world_rules.h`](../inc/cvc/ariadne/world_rules.h)): what every avatar moves under. The relay
  publishes them as four sections of the room (`physics`, `avatars.archetypes`, `avatars.policy`,
  `controllers`; [`room_rules.h`](../inc/cvc/ariadne/conference/room_rules.h)), and every holon, the
  relay's and each client's, runs under them.

  ```yaml
  scene:
    physics: { gravity: [0, 0, -9.80665] }   # the world's gravity
  world:
    avatars:
      archetypes:                  # every avatar has the first, for now
        person: { body: { mass: 70, width: 0.5, height: 1.7, density: 985 }, controllers: [walker@2] }
      policy:
        max_speed: 4.0             # the veto: the fastest an intent may ask for (m/s)
        allow_vertical: false
        energy: { enabled: true, force_max: 840, power_max: 1200, reserve_max: 30000,
                  refill_rest: 400, refill_walk: 300, refill_run: 100, refill_exhausted: 300,
                  transport_cost: 0.2, run_cost: 0.4, empty: rest, recover_fraction: 0.25 }
      shared_reserve: { enabled: true, capacity: 600000, regen: 1500, start: 600000 }
    controllers:                   # walker@2: walker@1 on land, wading and swimming in water
      walker@2: { kernel: walker, version: 2, params: { walk_speed: 2.0, run_speed: 4.0,
                  wade_depth: 0.3, swim_depth: 1.2, wade_slow: 0.6, swim_speed: 1.0,
                  swim_sprint: 1.8, swim_force: 300, dive_speed: 0.8, climb_height: 0.6,
                  swim_cost: 0.8 } }
      # humanoid@1: { kernel: humanoid, params: { max_vx: 1.0 },
      #               policy: { max_speed: 1.2, energy: { reserve_max: 120000, refill_run: 300 } } }
  ```

  - **A controller's own policy.** `policy:` on a controller sets its avatars' `max_speed`,
    `allow_vertical` and any `energy:` key, over the room's `avatars: policy:` key by key; a key
    it leaves out (or gives as `~`) is the room's. So a robot can carry a bigger battery and
    refill at its own rates while people in the same room keep theirs, and each avatar's ledger
    books what it spent under its own. The Avatar window shows the policy of the avatar's
    controller. Every battery refills from the room's `shared_reserve:` (ARIADNE_WORLDS.md section
    18.13).

  - **Each key left out keeps the default**, which is the block above. Archetypes, when given,
    replace the default list; controllers join it, or replace one by id.
  - **What cannot run stops arisrv with 2**: a controller kernel this build does not have, an
    archetype allowing a controller nobody defines, a body that is not positive, a limit that is
    negative. A key it does not know is a warning, and so is `catalog:` (the relay seeds its own),
    a `fixed_dt` other than the room's 1/120 s, and `materials:`.
  - **Where they come from.** The `--doc`'s, when it has a `world:` block or is the world;
    otherwise the stock world's, whose `world:` block states the defaults. `--avatar-energy on|off`
    and `--avatar-empty rest|stop` override the energy policy.
  - **When they take effect.** At start-up, from the start. A section the relay rewrites while the
    room runs names a world tick a little ahead, and every holon switches on it; a client that hears
    of it late re-runs its prediction from that tick.
  - **An admin changes them live** with `(room-call "server.rules" TEXT)` after `server.rcon`
    (`--rcon-password-file`): TEXT is a `world:` block that amends the rules in force, a controller
    named keeping what it leaves out. It lasts until the relay restarts; the document is what a
    restart runs.
- **Other hosts** ignore a `server:` block, with a warning, and a `world:` block silently.
- **Not yet:** a reload when the file changes, the network (`--net`), `on_signal:` for arisrv's
  own SIGTERM, and a `python:` block in the server document itself (arisrvx runs the operator's
  Python beside the relay instead, §9.8).

#### 9.7.1 Clients' programs: `room-run`

A client can send its relay a DSL program to run there as the client's own (the roadmap's §6.3,
tier 2; [`server_document.h`](../inc/cvc/ariadne/server_document.h)). The server document opts in:

```yaml
server:
  client_programs: { steps: 2000, time: 0.02 }   # or `on`: the action lane's caps
```

```lisp
(room-run "(state-set (nth args 1) (+ (car args) 1)) (+ (car args) 1)" 41 "score")   ; 42
```

- **The call.** `(room-run "source" arg ...)` parks the program until the value of the source's
  last form comes back. `(room-run-async ...)` returns a future for `(await f)`, and
  `(room-run-opts (dict "timeout" S) "source" arg ...)` sets how long to wait. In the program,
  `args` is the list of the arguments. The source and the values ride `room-call`'s path (§9.8.1),
  typed the same way, so this needs bound writes too: arisrv refuses to start a document with
  `client_programs:` under `--bind-writes off`.
- **Where it runs.** On the relay's loop, as one of the document's actions, under the action
  lane's caps (`ariadne.limits.action_max_steps`, `action_max_time` and `action_max_memory`,
  §2.2). `client_programs:`'s `steps`, `time` (seconds) and `memory_mb` can only lower them. It
  runs in a stock arisrv as it does in arisrvx, and never in Python.
- **What it reaches.** Its chroot is its sender's own participant,
  `conf.rooms.<room>.participants.<pid>`. It reads and writes there and nowhere else: it has no
  `room` view, no published namespace, and none of the document's own state or functions. A
  write must be one the client could make itself: `state-set`, `state-data-set` and the atomics
  (`state-incr`, `state-cas`, `state-swap`), never on a key the relay owns there (`pose`,
  `device`, `net.relay`, a stream's `ready`) or on a path the tree would trim onto one. Any other
  write is a `PermissionError`.
- **Its environment** is default-deny. It holds the read lane's builtins (§2.1), those writers
  and `args`, and nothing that spawns, sends or receives messages, watches, locks, sleeps, opens
  a file or the network, or stops the relay.
- **One at a time.** A second program from a client whose first is still running is answered
  `rate_limited`.
- **Each client's limits.** A relay can give each client caps of its own
  (`ServerDocument::set_client_limits`; [roadmap/ARISRV_IDENTITY.md](roadmap/ARISRV_IDENTITY.md)
  §2.6). They are read at each start, so a change applies to the client's next program. They
  replace the document's caps for that client: lower, or higher up to the action lane's
  (`ariadne.limits.action_max_*`), which hold over every process. So `client_programs:` (and
  `client_guests:`) are what every client gets, and an admin can give one client more, or less.
  A client whose limits refuse it programs is answered `forbidden`.
- **Errors** raise as `room-call`'s do (§9.8.1), with these codes:
  - `unavailable`: the relay runs no document with `client_programs:`, or its document hasn't
    loaded.
  - `forbidden`: this client's limits refuse it programs.
  - `invalid`: the source doesn't parse on its own, or is over 64 KiB.
  - `rate_limited`.
  - `failed`: the program raised. The message is its report.
  - `resource_exhausted`: a cap stopped it.
  - `too_large`: its value is over `--call-result-max`.
  - `internal`: its value doesn't cross the wire (a function, say).

#### 9.7.2 Clients' WebAssembly guests: `room-run` with a module

In arisrvx built with wasmtime, a client can send a WebAssembly module in place of the source (the
roadmap's §6.3 and §8.6, phase G4; [`wasm_engine.h`](../src/ariadne_wasm/wasm_engine.h) has the
guest ABI). The server document opts in with its own key:

```yaml
server:
  client_guests: { steps: 2000, time: 0.05, memory_mb: 8 }   # or `on`
```

```lisp
(room-run (guest-bytes) 41 "score")                       ; its export `run`, with (41 "score")
(room-run-opts (dict "export" "score" "timeout" 2) (guest-bytes) 41)
```

- **The call.** The first argument is the module's bytes (a `b"\0asm..."` literal, or bytes the
  client read), and the rest are its arguments. It calls the module's export `run`, or the one
  `"export"` names, with the CBOR list of the arguments, and returns its value. It rides
  `room-call`'s path as a program does, as the call's `guest` and `export`.
- **As its client's program.** The guest is run by a program of its client's (§9.7.1): the same
  chroot, the same environment (its `call` and its state imports reach only the read lane's
  builtins and the five writers, each held to the bound-writes rule), the same caps, and the same
  one at a time with that client's programs. Its gas is charged as steps, so `steps` caps it.
  `memory_mb` caps its linear memory too, 16 MiB without it, and never above
  `ariadne.limits.wasm_max_memory`. It can read the host objects in its participant
  (`data.read`), and makes none (`data.write` is a `PermissionError`). It has WASI's stubs alone
  (§8.6.1's grants are the server's guests'), no `ari_init` and no hooks.
- **Off the loop.** The relay compiles the module on the app's pool, and starts the guest's
  program only once it has compiled, so the wait costs none of its caps; meanwhile the client
  counts as running, and a module that takes over 10 s to compile ends `resource_exhausted`. The
  last 16 modules stay compiled, so the same bytes sent again start at once. Its instance is its
  own, made when it starts and gone when it ends; its `_initialize` and each `ari_alloc` get a
  thousand steps of gas, charged to it.
- **What it refuses.** `invalid`: bytes that aren't a module, a module over 1 MiB, or one with a
  start function (which would run to its end as the instance is made: export `_initialize`
  instead). `failed`: a module that doesn't compile, or doesn't export the function, and every
  trap, `fail()`, `PermissionError` and `MemoryError`. `unavailable`: no `client_guests:`, or a
  relay without WebAssembly. `forbidden`: this client's limits refuse it guests. Stock arisrv
  refuses to start a document with `client_guests:`, and arisrvx refuses one under
  `--bind-writes off`.
- **Each client's limits** apply as for programs (§9.7.1): its `steps`, `time` and `memory_mb`,
  the last capping its linear memory, never above `ariadne.limits.wasm_max_memory`.

### 9.8 Python beside the relay: `arisrvx`

`arisrvx` is arisrv with an embedded CPython 3.12 ([`server_link.h`](../src/ariadne_python/server_link.h),
[`ariadne_server.py`](../src/ariadne_python/ariadne_server.py); the plan is
[roadmap/ARIADNE_SCRIPTING_HOSTS.md](roadmap/ARIADNE_SCRIPTING_HOSTS.md) §6.5). `arisrvx --python
main.py [relay flags]` runs the operator's program next to the relay, for a service with an HTTP
API for programs and live state for Ariadne clients:

```python
# main.py, run as: arisrvx --python main.py --doc server.ari [relay flags]
from fastapi import FastAPI
from pycvc.ariadne import Host, serve_asgi

app = FastAPI()
host = Host()                       # the relay's tree and the script thread's loop

@app.post("/jobs/{name}")
async def start(name: str):
    host.set_tree(f"svc.jobs.{name}", {"state": "queued"})   # svc is the document's publish:
    return {"ok": True}

serve_asgi(app, host="127.0.0.1", port=8780)
host.run()                          # until SIGTERM; the app's shutdown, then the relay
```

- **The script thread.** The program runs on a thread of its own with one asyncio loop
  (`host.loop`), which serves its ASGI apps (uvicorn) and its tasks. The relay never runs Python,
  never takes the GIL and never waits on the program: a sync handler holds up only the loop. A
  program keeps each task it starts (`host.loop.create_task`) until the task is done: asyncio holds
  tasks only weakly, so one waiting on a stream of its own (`asyncio.open_connection`) is freed by
  the next full garbage collection, mid-await, and its work never finishes.
- **Writes.** `host.set`, `set_tree`, `set_series` and `set_plot` (as `pycvc.ari.Host`'s)
  take paths from the tree's root and are queued. The relay applies them on its next room step
  (60 Hz), ahead of the server document's programs, coalesced per path and in the order of each path's last write
  (a section's fields, then its `rev`). `--script-write-budget N` caps a step at N bytes (65536 by
  default; 0 for none); the rest wait for the steps after, in order, and one write larger than the
  cap still lands. `set_tree` writes as `(state-set-tree)` does: only what changed, and the
  children it doesn't name are removed. Clients receive what the server document publishes
  (`server: publish:`, §9.7), which needs `--bind-writes on`.
- **Reads.** `host.get`, `get_tree` and the rest read the relay's tree as it is, so a write of the
  program's own shows a step later.
- **Startup.** The program starts before anything listens. The relay listens once its ASGI apps have
  started (their lifespan startup and their bind); one that fails stops arisrvx with 1 and its
  traceback, before it listens. A program that returns without `host.run()` has its loop run by the
  host. `--http-listen ADDR:PORT` serves the program's `app` for a program that doesn't call
  `serve_asgi`.
- **Stopping.** On SIGTERM or SIGINT the relay keeps running while the program shuts down: each
  ASGI server stops accepting, finishes its requests within `--shutdown-timeout` (10 s), and runs
  its app's shutdown; the loop's other tasks are cancelled. Its last writes go out, and then the
  relay stops. `host.stop(code)`, or an ASGI server that ends by itself, stops the relay too, with
  that exit status. The host owns signals: uvicorn installs none.
- **Logging.** Python's `logging`, uvicorn's included, goes to stderr as `[arisrvx] <logger>:
  <level>: <message>`, unless the program sets up its own.
- **`arisrvx check [main.py] [relay flags]`** runs the program without serving, then loads the
  server document (its `python:` block, its `requires:`, which take `python.fastapi` and the like,
  §9.6, and its `init:`). It reports a missing module, an `--http-listen` with no `app`, a port
  that is taken (the relay's and the apps'), and a document whose `init:` fails (served, that is a
  warning, and the relay serves the rest), and exits 1 on any of them, 2 on a bad flag. It also
  names the functions clients may call.
- **`arisrvx python [args]`** is the embedded interpreter as a plain python3.
- **Under plain `python`** the same program runs: `pycvc.ariadne` ships with pycvc, `Host` keeps a
  tree of its own, writes land at once, and `run()` takes SIGINT and SIGTERM itself. arisrvx has
  the module built in; it needs pycvc only for the functions below, which convert DSL values.
- **Packages.** `cvcpkg install arisrvx fastapi-cp312 uvicorn-cp312` (Linux), and `pycvc-cp312` for
  `room-call` and a server document's `python:` block. Stock arisrv refuses the Python flags and
  names arisrvx.

#### 9.8.1 Functions clients call: `room-call`

The program exports functions; a client calls one and waits for its value (roadmap §6.5.5;
[`room_calls.h`](../inc/cvc/ariadne/conference/room_calls.h)):

```python
from pycvc.ariadne import CallError, Host, export

host = Host()

@export(clients=True, roles=["staff"], timeout=600)
async def instance_create(ctx, project: str, spec: dict):
    job = await service.create(ctx.principal, project, spec, key=ctx.idempotency_key)
    async for step in job.steps():
        ctx.progress(step.fraction, step.message)
    if job.failed:
        raise CallError("conflict", job.reason, detail={"job": job.id})
    return job.result

host.run()
```

```lisp
(let ((r (room-call "instance_create" (dict "project" "acme" "spec" spec))))
  (state-set "created" (get-attr r "id")))
```

- **The call.** `(room-call "fn" arg ...)` parks the program until the value comes back;
  `(room-call-async ...)` returns a future for `(await f)`; `(room-call-opts (dict "key" K
  "timeout" S) "fn" arg ...)` sets the call's idempotency key and its timeout. One dict argument
  is the function's keyword arguments. The call rides the caller's own participant path, to the
  relay alone, and the reply goes only to the connection that holds the caller's pid. So it takes
  bound writes (`--bind-writes on`, the default).
- **Values keep their types.** Arguments and values are DSL values on both sides. They are sent as
  typed CBOR ([`value_cbor.h`](../inc/cvc/state/state_exec/value_cbor.h), symbols as themselves),
  so nil, booleans, ints, floats (`2.0` stays one), strings, bytes, symbols, lists and dicts
  arrive as they were sent. In arisrvx, pycvc converts them, as for every pycvc value: the
  function gets `int`, `float`, `str`, `bytes`, `pycvc.symbol`, `list` and `dict`, and what it
  returns goes back the same way. A value that doesn't cross (a function, a host object) fails the
  call where it is sent, as a `TypeError`.
- **`ctx`**, passed first to a function exported with `clients=True`:
  - `principal`, `{"id": <the caller's pid>, "roles": []}` until S5's `authenticate` hook says who
    it is;
  - `call_id`;
  - `idempotency_key`, the caller's or the call id;
  - `deadline`, a `time.time()`;
  - `progress(fraction, message)`, which lands in the caller's tree at `calls.<fn>.progress` and
    `calls.<fn>.message`, and is posted to its future.
- **Gates and errors.** `roles=` needs one of them, else `forbidden` (a `PermissionError`), and the
  function never runs. `raise CallError(code, message, detail=...)` reaches the caller with those as
  fields (a `RuntimeError`; `try` catches it). Any other exception is `internal`; its traceback is
  logged on the relay, never sent. A call past its `timeout` (the export's, or the caller's if
  shorter; 30 s when neither says) is cancelled: `deadline_exceeded`, a `TimeoutError`. A value
  over `--call-result-max` (1 MiB encoded; 0 = none) is `too_large`. A name no client function has
  is `not_found`. A relay with no Python (stock arisrv), or no pycvc beside it, answers
  `unavailable`.
- **Where they run.** An `async def` runs on the loop; a plain function runs inline on it, and one
  that runs longer than `--script-slow-ms` (50 ms; 0 = never) is logged by name, since it held up
  every other caller. `is_async=True` runs a plain function with `asyncio.to_thread` instead.

#### 9.8.2 A server document's `python:` block

A server document's `python:` block (§9.6's form) runs on the script thread too: arisrvx starts the
thread for it even without `--python`. Its exports (`@export`, `export:`), and the program's, are
the document's functions. A call from one of its programs parks the program and runs the function
on the script thread, and `init:` waits for it in place. Values cross as above, typed, and a raise
is a `PythonError` a `try` catches. A reload runs the block again.

#### 9.8.3 Joining a relay: `relay:` and `--relay`

Every host joins a relay as a client, from a document's `relay:` block or the host's `--relay URL`
([`relay_session.h`](../inc/cvc/ariadne/conference/relay_session.h)): `ari` and `arix`, `arigl`
in a window and in a terminal, `ariglx`, and `arigl-web` in a browser page. A graphics client of a
server's state, its scene included, is then a document and a stock host:

```yaml
relay:
  url: grpcs://ops.example.com:7700   # grpc://, grpcs:// (TLS), or ws:// (plain)
  room: ops                           # the relay's --room (default standup)
  token: env:OPS_ROOM_TOKEN           # env:NAME, file:PATH, or credential:NAME / oidc:NAME
  ca: certs/ops-ca.pem                # grpcs://: the CA (default: gRPC's roots)
  subscribe: [cyprov]                 # the published namespaces to mirror
  optional: true                      # runs without the relay too (default false)
```

- **With a token** (`env:NAME`, `file:PATH`), the host joins at the document's load, before its
  `init:` runs, and the load fails if it can't (unless the block is optional, below). `--relay URL`, `--relay-room NAME` and
  `--relay-ca FILE` set those over the block (whose `subscribe:` stays); with `--relay` the token
  is `CVC_ARIADNE_ROOM_TOKEN`, never the command line.
- **With a credential** (`credential:NAME`, or `oidc:NAME` for the credential an
  `(oidc-sign-in ...)` keeps, §10.5; `--relay-credential NAME` on the command line), the token is
  read from the host's credential store at every join.
  - The credential must be bound to the relay's origin by a policy line, and that origin allowed:
    `https://host:port` for `grpcs://`, `http://host:port` for `grpc://` and `ws://`, as in
    `credential ops-sso https://ops.example.com:7700`.
  - The join waits until the credential holds a token (a sign-in the document starts), and
    happens from the host's frames. Until then `room-call` answers `unavailable`.
- **Reconnects.** Once joined, a connection the relay closes (a restart, `host.disconnect`, a
  network drop) is dialed again after 1 s, then twice as long each time up to 30 s.
  - Each dial reads the token again. A credential the relay refused is renewed first, which an
    OIDC sign-in does with its refresh token.
  - Meanwhile `room-call` answers `unavailable`.
  - The host keeps its participant id, so its bound writes are its own again.
- **Optional relays** (transfix/libcvc#2031). A document that uses its relay for some things and
  works without it says `optional: true`, and runs either way:
  - With no URL (the block names none and the host was given no `--relay`), the host warns
    once, `relay: no URL given: running without a relay`, and `relay.status` is `none`.
  - With a relay that can't be joined at the load (nothing answers, or it turns the host away),
    the host warns (`relay: could not reach grpc://127.0.0.1:9: running without a relay; dialing
    again`), `relay.status` says why (`unreachable: could not reach grpc://127.0.0.1:9`), and the
    relay is dialed again after 1 s, then twice as long each time up to 30 s, until it joins.
  - Meanwhile `room-call`, `room-run` and the stream verbs raise `unavailable`, as after a lost
    relay.
  - Without `optional:`, a block that names no URL and a relay that can't be joined fail the
    load, as before: that is right for a document that can do nothing without its relay.

  ```yaml
  relay: { room: standup, optional: true }
  root:
    - text: '(str-concat "relay: " (str (state-get "relay.status")))'
  ```
- **Where it stands.** The session writes `relay.status` (`joined`, `dialing`, `waiting for
  credential NAME (…)`, `lost; dialing again (…)`, and an optional block's `none` or
  `unreachable: …`) and `relay.joins` (1, then 2 after a reconnect, …) under the document's
  root, for a status line or a test to wait on. It is written at the load, before `init:` runs,
  so a document's first tick never takes a join under way for no relay: `init:` sees `joined`
  (a token's join, made at the load), `dialing` (a credential's, or any in a browser page: a
  relay is coming), `none` or `unreachable: …` (ARIADNE_SPEC.md §8.6, `relay:`, says what each
  means).
- A subscribed namespace lands at its own path and is linked read-only under the document's root,
  so `cyprov.projects.acme` binds as any of the document's state.
- **Mounted applications** (a `mounts:` entry, a shell's catalog; libcvc 4.0.13,
  transfix/libcvc#1683). An application's own `relay:` block is joined as it opens, before its
  `state:` and `init:`, and left as it closes. Where the connection comes from follows its
  principal (ARIADNE_SHELL.md 4.12, SH11: credentials are per principal):
  - A `local` application (the shell's catalog) reads its block as the document does, the host's
    `--relay` flags over it. It **shares** a connection whose relay, room, CA and token or
    credential are the same and whose principal's network is the same (no `net_policy` or
    `credential_store` of its own): the document's, or another application's. So a shell's
    catalog applications signed in with one credential (`txwtf.<host>`) are one participant.
    Otherwise it gets a connection of its own, with a participant id of its own.
  - A sandboxed one (`file:`, `remote:`) always gets its own. It never takes the host's flags or
    a secret from the host: its token is a credential of its own principal's (`credential:NAME`,
    `oidc:NAME`) or none, and `env:`, `file:` or `password:` refuses the mount, as does a relay
    whose origin its principal's network does not reach (a `net.origin` grant names it).
  - Its subscriptions are linked read-only under its scope (`includes.<as>.svc`), and no other
    application's are; its `relay.status` and `relay.joins` are at `includes.<as>.relay`
    (written before its `init:`; `none` for an optional block with no URL; `not joined` once it
    closes); its programs' `room-call` goes through its connection, with progress
    in its own `calls.<fn>`, and answers `unavailable` while that is not joined, never through the
    host's. An application with no `relay:` block calls through the document's relay, as before.
  - A shared connection that is joined and does not mirror a namespace an application asks for
    dials again (once), since the relay's snapshot comes as a link opens: calls in flight on it
    then end `unavailable`.
  - With more than one connection in an app, each sends only its own participant's subtree (what
    a relay's bound writes accept anyway). Two relays with a room of the same name meet at
    `conf.rooms.<room>` in the app's tree.
  - A `load:` module's `relay:` block is not joined (it is part of its document, which holds the
    relay): the load warns.
- **TLS for native clients.** `arisrv --tls-cert PATH --tls-key PATH` serves both gRPC planes over
  TLS, and clients dial `grpcs://`. The WebSocket listener stays plain: a reverse proxy terminates
  TLS for browsers, and the native client has no `wss://` yet.
- **Listen addresses and IPv6.** `--state-listen`, `--media-listen`, `--ws-listen` and
  `--lane-listen` take `ADDR:PORT`, an IPv6 address in brackets. The defaults (`0.0.0.0:7700`
  to `0.0.0.0:7703`) are IPv4 only. `[::]:PORT` is IPv4 and IPv6 on that port: gRPC and the
  WebSocket listener bind one dual-stack socket, and an IPv4 client on it is named by its IPv4
  address (`203.0.113.7`, not `::ffff:203.0.113.7`) in the client registry, the authenticate
  hook's `peer` and the logs. `[::1]:PORT`, or any other IPv6 address, is IPv6 only. arisrvx's
  `--http-listen [::]:PORT` (and `serve_asgi(host="::")`) binds a socket for each family on one
  port, since uvicorn alone would bind `::` IPv6 only. Clients dial `grpc://[2001:db8::1]:7700`
  or `ws://[2001:db8::1]:7702/` (a zone id as `%25`, RFC 6874: `ws://[fe80::1%25eth0]:7702/`). A
  malformed listen address (an unclosed bracket, anything but `:PORT` after one, a port past
  65535) is refused at start. The client registry's address fallback id takes a public IPv6
  address as its /64, since one host can use any address in its /64, and keeps the local address
  whole; the rcon guard counts an IPv6 address as its /64.
- **In a browser page** (`arigl-web`), the page's own WebSocket dials `ws://` or `wss://` (its TLS
  is the browser's). Nothing in a page may wait for the socket, which the page's event loop opens,
  so every join, a token's too, is begun at the load and made from the frames: the load does not
  fail on a relay it cannot reach, and `relay.status` says how the join goes. The page's config
  names the relay with `"flags": ["--relay", "{ws_origin}/<path>"]` and takes a room token from
  the URL's fragment (`"fragment_env": {"token": "CVC_ARIADNE_ROOM_TOKEN"}`), or the document
  signs in and joins with `token: oidc:NAME`.
- **Conference mode first.** In `arigl`, `CVC_ARIADNE_RELAY` (its conference client) holds
  the link to the relay when it is set: a `relay:` block is then read and not joined, and
  `--relay` is ignored, with a note.
- A relay that turns the host away (a wrong token, or its authenticate hook, §9.8.4) fails a
  token join's load at once: "refused this host (unauthenticated…)". A refused credential, or a
  refused reconnect, is dialed again after the backoff, renewed first. A principal the service
  revoked stays out, and its calls stay `unavailable`.

#### 9.8.4 Who joins: `host.authenticate`

The program can decide who joins, in place of the room token (roadmap §6.5.4):

```python
@host.authenticate
async def auth(cred):                 # cred.bearer, cred.transport ("grpc" | "ws"), cred.peer
    user = await verify(cred.bearer)  # a JWT check, an IdP's userinfo, a table
    if not user:
        return None                   # refused
    return {"id": user.sub, "name": user.name, "roles": ["staff"] if user.staff else []}
```

- **The bearer.** It is gRPC's `authorization: Bearer` header, or the WebSocket's `cvc-token.<t>`
  subprotocol, as for a room token. A client presents it with `relay: token:` or
  `CVC_ARIADNE_ROOM_TOKEN`; it may be up to 4096 characters, an OIDC access token for one. On a
  relay with call rooms a call token (`cvc-call.<jwt>`) is the relay's own to check, and the hook
  never sees it (§9.8.9).
- **The verdict.** It is a principal, a dict with a str `id` (and whatever else the service keeps:
  `roles`, `name`), or None.
  - The hook runs on the program's loop, before the connection is admitted.
  - A None, a raise, or no verdict in `--auth-timeout` seconds (5) refuses the connection before
    it is sent anything (`unauthenticated`).
  - Declare the hook before the program serves.
- **What the principal keys.**
  - The connection's bound writes: its participant can be taken over only by a connection of the
    same principal.
  - Its calls' `ctx.principal`, with the role gates checked against its `roles`.
  - Their limits: `--call-concurrency` (8) calls in flight and `--call-rate` (no limit) calls a
    second per principal. Past either, a call is answered `rate_limited`.
- **`host.disconnect(principal_id)`** closes that principal's connections on the relay's next step.
  Their participants leave as any closed connection's do. Re-checking long-lived connections is the
  service's job: a task that calls it.

#### 9.8.5 What each principal reads: `host.read_scope`

With an authenticate hook, the program can bound what each principal's connections read
(roadmap §6.5.6):

```python
@host.read_scope
def scope(principal):                 # sync and quick
    if "staff" in principal["roles"]:
        return ["cyprov"]             # path prefixes; "" is the whole tree
    return ["cyprov.public"] + [f"cyprov.projects.{p}" for p in projects_of(principal["id"])]
```

- **What it bounds.** The relay sends a connection only the tree under its prefixes:
  - its bootstrap (the admit snapshot), its live changes, snapshot replies and broadcasts;
  - pushes and messages the relay targets at it, from either plane.
  - A delete or reset at a node above a path it reads still reaches it.
- **What it always reads.**
  - Its own participant subtree, `conf.rooms.<room>.participants.<pid>`, where its calls' replies
    land.
  - The room's nodes above that, as nodes alone (a join waits for the room's node).
- **When it is asked.**
  - As each connection authenticates. A hook that raises, or answers anything but a list of str,
    refuses the connection.
  - On `host.refresh_scope(principal_id)`, which raises what the hook raises and then leaves the
    scope as it was.
  - A later authentication that answers differently re-scopes the principal's other connections
    too.
- **A change.** On the relay's next step, each of that principal's connections is sent:
  - a delete of each subtree it could read and no longer can (a node above a path it can still
    read stays);
  - then one snapshot of what it can newly read.
- **Not scoped.** Conference media and avatar poses are link-level, not tree state, so they are not
  scoped. A blob a client fetches by its digest is not checked either; a client learns a digest
  only from an entry it may read.
- **Rules.**
  - It needs `host.authenticate`. Without it, a program fails to start, and `arisrvx check` reports
    it.
  - Declare it before the program serves.

#### 9.8.6 Testing a service without a server: `ServerHarness`

Under plain `python`, `pycvc.ariadne.testing.ServerHarness` plays arisrvx for a service's tests
(roadmap §6.5.8). There is no relay and no network, so the tests run under `pytest`, with FastAPI's
`TestClient` for the HTTP half:

```python
import myservice                                     # its Host, hooks and exports
from pycvc.ariadne import CallError
from pycvc.ariadne.testing import Refused, ServerHarness

harness = ServerHarness(myservice.host, publish=["cyprov"])
alice = harness.connect("test-token")                # through host.authenticate
assert alice.call("instances_list", project="acme") == []
assert alice.progress["instances_list"][-1] == (1.0, "done")
assert alice.get("cyprov.public.status") == "up"     # what the relay would send her
```

- **Connecting.** `connect(bearer, transport=, peer=, pid=)` asks the program's authenticate hook,
  within `auth_timeout`. It raises `Refused` when the relay would refuse the connection: the hook
  refuses, raises or runs out of time, or the read_scope hook fails for the principal. Without an
  authenticate hook, a client's principal is its pid. `client(principal)` makes a client as though
  the hook had admitted it.
- **Calling.**
  - `client.call(name, *args, **kwargs)` runs the export as `room-call` would: the role gate, `ctx`
    (principal, call id, idempotency key, deadline, progress), the timeout, `CallError`, and the
    per-principal limits (`call_concurrency`, `call_rate`).
  - An error raises as a `CallError` with the code the client would get: `forbidden`,
    `deadline_exceeded`, `rate_limited`, `not_found`, `internal`, `unavailable`, or the export's
    own.
  - `call_with(name, args, kwargs, key=, timeout=)` is `room-call-opts`. `acall` and `acall_with`
    are for a test already on `host.loop`.
  - Arguments and results cross as the wire carries them, through pycvc's conversion. A tuple
    arrives as a list, an int stays an int, and a function doesn't cross (a `TypeError`).
  - `client.progress[name]` holds the `(fraction, message)` steps of the latest call.
- **Reading.**
  - `client.get(key)`, `get_tree(key)` and `reads(key)` see what the relay would send the client:
    the namespaces in `publish` (all of them without it), bounded by the principal's read scope.
  - The scope is asked at each connect, and again on `host.refresh_scope`.
- **Closing.** `host.disconnect(principal_id)` closes that principal's clients: their calls are
  `unavailable`.
- **The room's chat** (§9.8.7). `ServerHarness(room="nmdc")` names the relay's room
  (`host.room`; `standup` by default), and each connected client is a participant in it, named
  `connect(..., name=)`. `client.chat_post(text, to=None)` posts as the relay takes a post (a
  refusal raises `ChatRefused` with the relay's reason) and runs the program's `on_room_chat` /
  `on_room_dm` hooks to the end. `client.chat_messages(channel="")` and `harness.room_messages()`
  read the history, the program's bridged posts included; `client.roster(kind)` is
  `(room-roster ROOM KIND)`; `client.leave()` takes the client out of the room. The program's
  `room_presence` and `room_chat_post` land at once, where arisrvx applies them a room step later.
- **Not modeled.**
  - The relay's result cap (`--call-result-max`).
  - The room's own tree (`conf`), where each participant's own subtree is, and the chat's rate limit
    and pages.
  - Byte streams, and so the `stream_admit` and `stream_closed` hooks (§9.8.8).
- **The server document** (§9.8.12). `ServerHarness(document="server.ari")` runs it as the relay
  does (`pycvc.ServerDocumentRuntime`: its `init:`, its programs, its world in a holon), and
  `publish` defaults to its `server: publish:`. `host.entities` reaches its world, and
  `harness.step_world(n)` runs that world exactly `n` quanta, then one step of the document, and
  returns the world clock's tick. The world's entities are not sent to the harness's clients.

#### 9.8.7 Another chat system in the room: bridged users

A program can bridge another chat system into the relay's room: an NMDC hub's users, say, listed in
the room's roster and chatting with its participants both ways ([roadmap/ARIADNE_CHAT.md](roadmap/ARIADNE_CHAT.md),
"Bridged users"). The relay keeps them and their messages; the program says who is there, posts
for them, and hears what the participants say:

```python
from pycvc.ariadne import Host

host = Host()
ROOM = host.room                      # the relay's --room

def joined(nick, description):        # the hub said a user joined
    host.room_presence(ROOM, nick, {"name": nick, "detail": description}, via="nmdc")

def said(nick, text):                 # the hub's main chat
    host.room_chat_post(ROOM, text, sender_id=nick, via="nmdc")

@host.on_room_chat(ROOM)
async def to_hub(msg):                # a participant posted to the room
    await hub.say(f"<{msg.name}> {msg.text}")

@host.on_room_dm(ROOM)
async def to_user(msg):               # a participant wrote to a hub user
    await hub.private(msg.to, msg.name, msg.text)
```

- **`host.room_presence(room, user_id, info=None, *, via="bridge")`**: user `user_id` of system
  `via` is in the room, shown as `info["name"]` (the id without one) with `info["detail"]` (a line
  about them, optional). A repeat updates them. It returns the user's pid, `bridged_pid(user_id,
  via=via)`: `_<via>_` and the id with each byte that is not an ASCII letter or digit written `_xx`.
  `via` is a lowercase letter, then up to 15 lowercase letters and digits.
- **`host.room_absent(room, user_id, *, via="bridge")`**: the user left (nothing when it was not
  there). `host.room_bridged(room)` lists the users the program has said are present.
- **`host.room_chat_post(room, text, *, sender_id, name=None, via="bridge", to=None)`**: post as
  the user: to the room, where the relay stamps it, keeps it and pushes it to every participant
  marked with `via`, or with `to` (a participant's pid) a direct message from a present user. A
  sender need not be present to post to the room (a hub's own messages); `name` overrides the name
  its presence gave. The text is cleaned and limited as a participant's post is (2000 bytes), but not
  rate-limited.
- **`@host.on_room_chat(room)`** hears every message a participant posts to the room, and
  **`@host.on_room_dm(room)`** every direct message a participant sends a bridged user, each as a
  `RoomChatMessage`: `room`, `seq`, `pid` (the sender's), `name`, `text`, `t`, and for a DM `to` (the
  user's id), `to_pid` and `via`. A hook may be sync or async and runs on the loop, in order;
  several are allowed. The program never hears its own posts. Without an `on_room_dm` hook the relay
  refuses a DM to a bridged user. The events are JSON, so they need no pycvc beside arisrvx.
- **The room.** In arisrvx the room is the relay's (`host.room`, its `--room`); another raises
  `ValueError`. The calls are queued and the relay applies them on its next room steps, in order
  (at most 128 a step, so a hub's login burst of thousands drains over a second), and a post after
  a `room_presence` shows the name it gave. What the relay would refuse raises at the
  call: a bad `via`, a blank id or one over 128 bytes, a name over 128 or a detail over 256 bytes,
  an empty or too long post, a DM from an absent user or to a participant who is not there, more
  than 10000 bridged users. A refusal the program could not see (the participant left meanwhile)
  is logged by the relay.
- **Clients.** `(room-roster ROOM "all")` lists them after the participants, marked `bridged`;
  `room_users.ari` shows them in rows of their own; their messages carry `via`, which `chat.ari`
  shows after the name (§5.16). Bridged users linger as absent nodes, as participants do, until the
  relay restarts.

#### 9.8.8 Who streams to whom: `host.stream_admit` and `host.stream_closed`

A program can decide which byte streams (§10.9, `room-stream-open`) the relay carries, cap their
rate, and count their bytes ([roadmap/RELAY_STREAMS.md](roadmap/RELAY_STREAMS.md) §3). It never
sees what they carry:

```python
@host.stream_admit
def admit(principal, from_pid, to_pid, tag):   # sync or async
    offer = offers.get(tag)                    # tag: the opener's room-stream-open "tag"
    if offer is None or (offer.holder, offer.downloader) != (from_pid, to_pid):
        return {"allow": False, "reason": "no such offer"}
    return {"allow": True, "rate": 8 << 20}    # admitted, at most 8 MiB a second

@host.stream_closed
def closed(stream_id, from_pid, to_pid, nbytes, code):
    relayed[from_pid] += nbytes
```

- **When it is asked.** Once the relay's own check has passed: both ends are joined in its room
  and connected, and the opener is within the relay's limits (`--stream-*`). The open waits for
  the answer. The relay's other work goes on meanwhile. A yes goes through the relay's own check
  again, since either end may have left the room while it waited.
- **What it gets.**
  - `principal` is the opener's, as a call's `ctx.principal` is: the dict `host.authenticate`
    gave, or `{"id": from_pid, "roles": []}` without that hook.
  - `tag` is the plain admission tag the opener gave (`room-stream-open`'s `tag` option), `""`
    without one. Unlike `META`, it stays readable on an encrypted stream.
- **The verdict.**
  - `True`, or `{"allow": True}`, admits the stream. A `rate` beside it caps the stream at that
    many bytes a second, from 1 to 2**40 (0, or none, is no cap).
  - `False`, `None` or `{"allow": False, "reason": why}` refuses it. So does a dict without
    `"allow": True`: `{"reason": why}` refuses. The opener's `room-stream-open` raises with `code`
    `refused` and the `reason` (`the relay's program refused it` without one). The receiver hears
    nothing.
  - A hook that raises, answers anything else, or has no answer within `--auth-timeout` seconds
    (5) refuses the stream with `the relay's program could not judge it`, and the program logs
    why.
- **The refusal is the relay's.** It is marked `by_relay`, so a client sends the open once more
  300 ms later, and the hook is asked again. Open with `(dict "retry" #f)` for a single answer.
- **The cap.** The relay passes the receiver's credit on to the opener no faster than `rate`, a
  second's worth at once, so the opener sends no faster and the relay holds no more bytes. The
  credit that carries the encryption handshake goes whole, since it is the room for the opener's
  first message, and it counts against the cap. So a low cap delays an encrypted stream's start
  by about 4 KiB over the rate: a second at 4 KiB a second. Below about 80 bytes a second the
  delay outlasts the opener's wait (about 50 s), and its open fails.
- **`stream_closed`** hears each stream the relay carried as it ends:
  - `stream_id`: its handle, `rs:` and its id in hex, as both ends name it;
  - `nbytes`: the bytes the relay passed on to the receiver, encrypted and so a little more than
    the plaintext. When the opener closes the stream, with any code, what was still queued for the
    receiver follows the close and is counted. When it ends any other way (the receiver's close,
    the relay's, or a connection gone), the queued bytes are dropped and not counted;
  - `code`: `done`, `refused` (the receiver's, or no first credit in 30 s), `flow`, `gone`,
    `limit` or `error`.
  - An open that was refused, or that its opener took back while it waited, is not a stream.
  - The hook may be sync or async. One that raises is logged.
- **Rules.** One of each per program, declared before it serves. Their events are lists of str, so
  they need no pycvc beside arisrvx. `ServerHarness` does not model streams.

#### 9.8.9 Call rooms: `arisrv --call-keys`

A relay can hold short-lived call rooms beside its main room, for end-to-end encrypted calls of up
to 8 that TX.WTF rings (docs/roadmap/ARIADNE_CALLS.md §2, CR1). Stock arisrv does it, with no
program:

```bash
arisrv --room standup --call-keys /etc/arisrv/call-keys.json \
       --call-issuer https://tx.example.com --call-audience wss://tx.example.com/relay
```

- **The keys.** `--call-keys` is a JWK Set of TX.WTF's Ed25519 call keys (`kty: OKP`, `crv:
  Ed25519`, `x`, `kid`), as TX.WTF serves it at `GET /calls/keys`. The deploy writes the file; the
  relay reads it again on SIGHUP and when it changes (checked each 10 s), and keeps the keys it
  had when a new file doesn't parse. A set with no key is one: every token is refused under it,
  so a key is revoked by leaving it out.
- **The token.** TX.WTF signs one for each member who accepts a call: an EdDSA JWT
  (`typ: cvc-call+jwt`) naming the call, the member (`sub`, `name`, `guest`), its device key for
  this relay (`dk`), the call's cap (`max`, 2 to 8), what it may send (`media`: `audio` or
  `video`), and at most 5 minutes of life (`iat`, `exp`, `jti`). A client presents it as gRPC's
  `authorization: Bearer cvc-call.<jwt>` or the WebSocket subprotocol `cvc-call.<jwt>`.
- **Admission.** Before anything is sent the relay checks the token's form, `alg` (EdDSA, from the
  key), `kid`, signature, `iss` (`--call-issuer`), `aud` (`--call-audience`), `exp` and `iat`
  (30 s of skew), and that its `jti` is new. After the Hello, the device must prove the key `dk`
  names; its pid must be an identifier of at most 64 bytes, no other connection's, and not another
  member's in that room until the grace has removed it; and the room must have space
  (`--call-max-members`, 8, or the token's `max`), or the relay space for another room
  (`--call-rooms-max`, 64). A connection that has not joined in 10 s is closed. A refusal closes
  it with `expired`, `full` or `refused` (an HTTP 401's body before the WebSocket upgrade, a close
  reason after it; a gRPC status message), and the relay logs the call, the `sub` and why, never
  the token. Under arisrvx the authenticate hook never sees a call token.
- **The room** is `conf.rooms.call-<call>`, made at its first member's join and dropped
  `--call-grace-s` (30) after its last member left. A call connection reads that subtree and
  nothing else, and writes only its own participant there; no other connection reads any call
  room. The relay writes each member's `call.sub`, `call.guest`, `profile.name`, `call.token` (the
  token, for the other members to check) and `presence.joined`, its `net.relay`, and its `device`
  tag and `device.key` (the key its device proved, its token's `dk`); the member writes only
  `voice.talking`, `video.off`, `call.hello`, and one entry each of `call.keys.<pid>` and
  `call.acks.<pid>`. A member gone `--call-grace-s` is removed from the
  tree. With `--call-keys`, `--room` may not be a `call-*` name.
- **Media and streams** stay in the room: a member's frames go to the room's other members only,
  with no area of interest and no rungs (they are end-to-end encrypted, CR3), and only `mic`, and
  `camera` when its token says `video`, at most `--call-kbps-max` (1500) kbit/s in. A relay
  byte stream (docs/roadmap/RELAY_STREAMS.md) between members names the room. Under arisrvx,
  `@host.stream_admit` and `@host.stream_closed` (§9.8.8) never see a call room's streams, as
  `@host.authenticate` never sees a call token; a later `@host.call_admit` would be where a program
  has a say. There is no chat or `room-call` in a call room: a call's text chat is TX.WTF's.
- **An admin** (§9.8.1's rcon) sees the members in `server.clients` (`call`, `sub`, `guest`) and
  `server.kick` works on them; `server.calls` lists the live rooms (`id`, `members`, `present`,
  `age_s`, `bytes_in`, `bytes_out`).
- Without `--call-keys` the relay is as it was.

#### 9.8.10 Links a document opens: `relay-open`

A call's relay URL and token come from TX.WTF while the document runs, so the document opens
that link itself, beside the one its `relay:` block joined (ARIADNE_CALLS.md §3.1). Every host
that joins relays has these verbs (ari, arigl, arigl-web):

| verb | does |
|---|---|
| `(relay-device-key URL)` | this device's public key for the relay at URL, base64url, without connecting: the key its device proof shows there. The app sends it to TX.WTF as it accepts a call, and the token names it as `dk`. |
| `(relay-open URL OPTS)` | opens a link and returns its handle, `rl1`, `rl2`, ... OPTS: `call`, a call token, sent as `cvc-call.<jwt>`, the room `call-<call>`, with `call_keys` (TX.WTF's `GET /calls/keys` JWK Set, as text) and `call_issuer` (its base URL); or `token`, a room token, with `room` (default `standup`); and `name`, the start of its participant id. A room's link also takes `calls` and `subscribe`, to serve the opener (below). `world: #t` makes it a world link (below), which takes neither. |
| `(relay-close H)` | closes it: `#t` when it was open. |
| `(device-sign-challenge URL CHALLENGE)` | signs a TX.WTF instance's guest challenge with this device's key for URL, the instance's base URL, and returns `{key, signature}` in base64url. The signed bytes are built here: `txwtf-guest-v1`, a NUL, URL, a NUL and CHALLENGE as TX.WTF sent it, so a document can't sign anything else with the device's key. |

- **Where it stands** is under the document's root, at `relays.<H>`: `state` (`connecting`,
  `joined`, `ended` or `closed`), `error`, `pid` and `room`. A call's link is `joined` once the
  relay has written it into its room, which it does after the device proves the token's `dk`.
- **A link that serves its opener** (libcvc 4.0.22). A document that joins a relay when the user
  asks, rather than as it loads, opens a room's link with `calls` or `subscribe`:

  ```lisp
  (relay-open "grpcs://relay.example.com:7710"
              (dict "room" "rooms" "name" "app" "subscribe" (list "svc")))
  ```

  - `calls` `#t`: while the link is open, the opener's `room-call` and `room-run` go through it,
    not through its `relay:` block or the host's `--relay`. They answer `unavailable` until it
    joins. Its `relay.status` (§9.8.3) is the link's.
  - `subscribe`: published namespaces to mirror, a name or a list, linked read-only under the
    opener's root as a `relay:` block's are (§9.8.3). It implies `calls`.
  - One link serves a scope at a time: another `relay-open` with either option raises a
    `ValueError` until it is closed. A call's link takes neither.
  - `(relay-close H)` gives the calls back to the `relay:` block, or to none. A namespace it
    mirrored stays linked, with what it last held.
- **A call's link is one connection.** Its token is good for one, so once the relay refuses it or
  it is lost it has `ended`, with the relay's reason in `error` (`expired`, `full` or `refused`),
  and a new one takes a new token. A room token's link dials again as a `relay:` block's does.
- **A call's media is end-to-end encrypted** (ARIADNE_CALLS.md §4). `relay-open` refuses a call's
  link without `call_keys` and `call_issuer`: it fails closed.
  - A member checks each other member's `call.token` with those keys. They are TX.WTF's, which
    the app fetches from TX.WTF and never from the relay. It also checks that the token's `dk` is
    the relay's `device.key` for that member, and that the member's hello is signed by it.
  - Only then does it hand that member its sender key, and open that member's frames.
  - The relay carries the frames and the keys' wraps, and can open neither.
  - **The state, under `relays.<H>.call`:**
    - `e2ee`: `waiting` until another member verifies, then `on`; or `refused: ...` when this
      member's own token doesn't verify under `call_keys`;
    - `members.<pid>.{name, sub, guest, verified}`, from each member's verified token;
    - `safety`, the code to compare on the call.
  - **Each member's frames** are counted at `relays.<H>.media.<pid>.e2ee.{ok, failed, nokey}`.
  - Until this member holds a member's key, that member's frames are dropped, and nothing is sent
    in the clear.
  - **The known limit:** a member removed by TX.WTF can be readmitted by a misbehaving relay for a
    day after its token's `exp`, since members see no revocations.
- **The room verbs** take a link's handle as their room: `room-join` (on a call's link it only
  takes the handle, since the relay joined the member), `room-roster`, `room-bridged-rev` and the
  chat verbs, which send through the link (§5.16). A call room has no chat; its text chat is
  TX.WTF's conversation.
- **A link is its opener's.** Only the document or mounted application that opened it uses it or
  closes it, and it closes as that document loads again or that application closes.
- With more than one relay in the app, each link, and the `relay:` block's, sends only its own
  participant's subtree and takes only its own room's.
- **A sandboxed application** calls these only when its shell entry grants them by name (SH12).
  Even then it never signs with this device's keys or learns them (`device-sign-challenge`,
  `relay-device-key`), and `relay-open` reaches only a relay its own network does (a `net.origin`
  grant), as its `relay:` block does.
- **A world link** (`world: #t`; ARIADNE_WORLDS.md §18.11) hands the user who walks the document's
  world alone to the relay's room, and `relay-close` hands them back:

  ```lisp
  (state-set "t.h" (relay-open "grpc://relay.example:7700" (dict "room" "park" "world" #t)))
  ...
  (relay-close (state-get "t.h"))   ; the user walks the document's world again
  ```

  - **Who has one.** arigl, where it walks the user alone in the document's world (its `world:`
    has `avatars:`, or `--walk`). Elsewhere, and with no user walking, `relay-open` refuses it.
    One link holds the user at a time, and never a call's link.
  - **Joining.** arigl first asks the relay's port off the frame's thread, while the user walks
    locally and the link's `state` is `connecting`; a relay that does not answer within 8 s ends
    the link, with why, and no frame waits for it. Then the user leaves the local holon, and
    arigl joins the room as them (`name`, else `CVC_ARIADNE_NAME`, else `guest`), as its
    conference mode would. The relay places them at one
    of its spawns, or where they stood when the relay runs the same document (the room's
    `world_source` has the document's SHA-256) and its `spawns:` allow it (`near:`, below). The
    link's `state` is `joined` once the relay has placed them.
  - **The document's own world.** When the room runs the same document, the document's world
    pauses (its pause key, as its pause button does) until the user is back. Otherwise it runs on.
    The room's scene, avatars and vehicles are drawn as a conference draws them.
  - **Leaving.** `relay-close`, the document loading again, or the link ending puts the user back
    in the local holon: where the relay last had them when the room runs the same document, else
    at one of the document's spawns. A link the relay has been gone from for 20 s has `ended` (it dials again
    meanwhile).
  - **Not yet.** With the same document, the document's own scene and vehicles are still drawn
    under the room's (paused, so they hold still).

#### 9.8.11 Media on a link: `link:`

A document sends its mic and camera on a relay link, and shows the other members' cameras from
it, by naming the link (ARIADNE_CALLS.md §3.2). H is a handle its `relay-open` returned, or
`"relay"` for its `relay:` block:

| verb / widget | with `link: H` |
|---|---|
| `(stream-capture-audio TOKEN (dict ... "link" H))` | the capture is sent on H as this member's mic |
| `(stream-capture-camera TOKEN (dict ... "link" H))` | ... as its camera |
| `(stream-set-muted TOKEN M (dict "link" H))` | on H too: the camera's `video.off`, or the mic's chunks not sent |
| `type: stream_view` with `link: H`, `peer: PID` | that member's camera on H |

- **Nothing is sent without `link:`.** Without it the verbs work as they always have: in arigl's
  conference mode the conference sends the document's camera and mic, and otherwise a capture is
  local, and nothing sends it. A document with a camera or mic preview never starts sending them
  to a room unless it says so.
- **Only on a link it holds.** A document sends on its own `relay:` block's link, or on a link its
  own `relay-open` opened. A mounted application that shares its host's connection holds no
  `"relay"` link, and no application can send on another's handle: the verb answers `ok: #f`, and
  why.
- **A link takes in media once the document first names it** (a capture, a mute or a
  `stream_view` with `link: H`): from then on the members' voices play through the host's one
  output, and their cameras are streams. Until then the relay's media frames for it are dropped,
  as they always were for a `relay:` document.
- **What it shows**, under the link's state (`relays.<H>`, or `relay` for the `relay:` block):
  `media.<pid>.camera`, the stream token for that member's camera (a `stream_view` can bind it);
  `media.<pid>.talking`; `media.<pid>.jb.*` and `audio.*`, its jitter buffers, as the conference's
  are (cvc://components/audio_buffers.ari); and `publish.camera` and `publish.mic`, the tokens it
  sends. The document sets `peer.<pid>.vol` (a gain, 1 at unity) and `peer.<pid>.muted` there for
  this host's own mix of each member.
- **It stops at once** when the capture's stream closes (a camera then shows as off to the others),
  or when the link closes: what it sent stops, its members' voices leave the mix, and its state
  goes.
- **One output.** Every link's voices, and arigl's conference's, mix to one device. A call and the
  conference can both be open: in arigl's conference mode a document has `relay-open` too, and once
  a link is open the conference sends only its own participant and takes only its room, as each
  link does. Muting the conference during a call is the call components' job.
- **A stream has room for each link it is sent on.** Each link a capture is sent on, and arigl's
  conference, is one subscriber of its stream. Open it with `expected_subscribers` for them all,
  and a mic with `subscriber_depth` 8. Otherwise the capture verb with `link: H` answers
  `ok: #f`, and why, and nothing is sent on H.
- **In a browser page** (arigl-web, single-threaded):
  - the mic and camera are the browser's default devices;
  - one clock on the page's audio steps the conference's audio and every link's, so the voices go
    on with the tab hidden;
  - the camera pauses while the tab is hidden, since the browser runs no camera frames there. A
    `stream_view` with `link:` and `peer:` shows that member's last frame dimmed, marked "paused",
    once none has come for 2 s;
  - the threaded page (wasm-mt) has no relay links.
- **Not on links yet:** the fast lane (a link's media rides its connection) and the room's
  distance fade (a link's members play at their volume).

---

#### 9.8.12 The server document's world: `host.entities`

A server document with a `world: vehicles:` block (§14) has its world run by the relay. The relay's
holon steps it on the relay's thread, at the room's clock, and sends its entities to every client.
arisrvx's program reaches that world through `host.entities`, a `pycvc.WorldEntities`, the same
object a drawn host's `pycvc.ari.Host.entities` is:

```python
from pycvc.ariadne import Host

host = Host()

async def convoy():
    ents = host.entities
    i = ents.spawn("humvee", name="ALPHA 1", controller="nav@1", team=1, at=(-300.0, 0.0, 0.0))
    ents.set_goal(i, 400.0, 0.0)
    ents.set_intent(i, force=(0.0, 1.5))     # a push (m/s^2, world frame) the navigator adds
    for d in ents.list():                    # each entity's pose, speed, goal, body, ...
        ...
```

- **Holding the world.** Each call holds the world between two of the relay's steps. Arisrv holds
  it while its holon steps the world, while the document's step runs, and while it reads the world
  to send its entities. A vehicle spawned or pushed here is the room's at the next step, and a
  `list()` is one step's.
- **From any thread.** Calls work from `host.loop` and from a worker thread (`asyncio.to_thread`).
- **No server document.** Without `--doc`, `host.entities` raises a RuntimeError. With a document
  that runs no world with vehicles, `available()` is False.
- **Waiting functions.** The document's step holds the world while it runs. A Python function the
  document calls and waits for, rather than parks on, must not reach `host.entities`: the call
  would wait for that step, and the step for it.
- **Testing.** Under plain `python`, `ServerHarness(document=)` runs the document and its world
  (§9.8.6).

## 10. Async and networking

### 10.1 Registering Python work as DSL functions

`pycvc.Exec` offers three registration modes
([`pycvc_exec.h`](../bindings/pycvc/pycvc_exec.h)):

- **`register_fn(name, callable)`** — *synchronous*. The callable runs inline on the
  `run()` thread with the GIL held and blocks the DSL program until it returns. Use for
  fast pure functions.
- **`register_async_fn(name, callable)`** — an *async function*
  ([STATE_EXEC_EXCEPTIONS.md](STATE_EXEC_EXCEPTIONS.md) section 3): runs a **blocking**
  callable on the app's background task pool and **parks** the calling DSL program until it
  finishes, so the scheduler stays live. The callable runs on a pool thread with the GIL
  acquired for the call, so `urllib`/`requests` or a GIL-releasing numpy compute runs truly
  concurrently. It gets copies of its arguments. If it raises, the call raises a
  `PythonError` (its `python_type` names the Python exception), which a `try` can catch;
  uncaught, `Exec.run` re-raises the Python exception. `(name-async ...)` returns a future
  for `(await f [seconds])` or `(await-all (list f ...))`. The call is charged to the
  program's budget: its run time against `max_time`, its CPU time as steps.
  `register_async_fn(name, callable, True)` passes the call's `pycvc.async_call` first,
  before the arguments: `call.cancelled()` says whether to stop (the program was killed or
  ran out of budget), and `call.post(value)` sends progress to `"<name>.progress"`.
- **`register_async_coro(name, coro_fn)`** — registers an `async def`. Calling it
  schedules the coroutine on an asyncio loop the `Exec` owns and parks the DSL program.
  Unlike `register_async_fn`, the coroutine runs **on** the `run()` thread, cooperatively
  stepped one bounded slice per pump iteration, so it and the DSL march along together and
  its `await asyncio.sleep(...)` / `aiohttp` progress between DSL slices. A raise raises a
  `PythonError` at the call, as for `register_async_fn`.

> **The coroutine must yield.** The slice is cooperative — asyncio cannot preempt a
> running step — so a coroutine that does CPU-bound work without awaiting holds the
> `run()` thread and wedges the pump. Put blocking or CPU-bound work in
> `register_async_fn` (the pool), not in a coroutine. Passing an `async def` to
> `register_fn` / `register_async_fn` is rejected and steered to `register_async_coro`.

An async call parks at any depth, the whole program included: the call's frame waits on the
stack (the `await_call` phase) until its result is delivered.

```python
ex = pycvc.Exec(app)

async def poll(url):
    async with aiohttp.ClientSession() as s:
        async with s.get(url) as r:
            return await r.text()

ex.register_async_coro("poll", poll)
ex.run('(state-set "page" (poll "http://localhost:8080/status"))')
```

### 10.2 The DSL network verbs

In an Ariadne document's action lane, the network verbs are (from
[`net_intrinsics.cpp`](../src/cvc/ariadne/net_intrinsics.cpp)):

- `http-get` / `http-get-async`, `http-request` / `http-request-async` (a general
  `METHOD` verb), and the scheme-agnostic `fetch` / `fetch-async`.
- Options are a dict: `query`, `headers`, `body`, and `form` (form is url-encoded with a
  default `Content-Type`). Query values are url-encoded for you; there are `url-encode` /
  `url-decode` core builtins if you need them directly. `auth`, `capture_auth` and credential
  values (`(dict "credential" NAME)` in a form or headers dict) use the host's credentials
  (§10.3).
- **`max_bytes`** (an int of 1 or more) caps the reply's body, for a document that wants a small
  file from a server it doesn't know (a `.well-known` JSON):
  - A body longer than it fails the reply: `ok` is `#f`, `error` says the body is longer than
    `max_bytes`, `status` and the headers are as they came, and `body` is empty.
  - The host stops reading there and drops the connection. A `Content-Length` past it is
    refused before any of the body is read.
  - The count is of the body as the document gets it. Natively the host asks for gzip and
    deflate and decodes them, as a browser does, where its libcurl has zlib (one without asks
    for no encoding and passes a body through as it came), so a small compressed reply that
    inflates past the cap is refused too.
  - In the browser the host stops reading the fetch's stream at the cap; what had come in stays
    the browser's.
  - It is never above the host's own cap of 64 MiB, which holds without it. `http-upload` takes
    it for its reply.
- The reply is a dict with every key present:

  | key | what |
  |---|---|
  | `ok` | the transport worked (a reply came back), whatever its status |
  | `status` | the HTTP status, `0` when no reply came |
  | `body` | the body, as bytes |
  | `url` | the URL the reply came from |
  | `headers` | the reply's header lines (`"Name: value"`), in order |
  | `header_map` | the same as a dict, lowercased name → value (repeats joined with `", "`) |
  | `content_type` | the `Content-Type` header, `""` when there is none |
  | `captured` | whether `capture_auth` kept a credential from this reply |
  | `error` | why the request failed, or why `capture_auth` kept nothing; `""` otherwise |

- They are async functions on the app's exec scheduler (`app::exec_async_host()`,
  [STATE_EXEC_EXCEPTIONS.md](STATE_EXEC_EXCEPTIONS.md) section 3): the request runs on the
  app's background task pool and the calling program parks at the call, at any depth, so the
  action lane never blocks the frame. The `-async` verbs return a future you `await`
  (optionally with a timeout in seconds) or pass to `await-all`.
- A failed send is still a reply with `ok` `#f` and `error` set, not an exception; so is a
  request the host's policy refuses. A killed or reaped program's call is cancelled.
- They are I/O calls (`async_options::io`, STATE_EXEC_EXCEPTIONS.md 3.8): a call is charged
  one step, not the request's wall time or the transport's CPU. One HTTPS request takes a
  100-300 ms round trip and about 16 ms of CPU (the TLS handshake and the CA store, some
  130,000 steps), while an action's default budget is 5000 steps and 0.1 s
  (`ariadne.limits.*`, §2), so charged like other calls no action could make one. The
  transport's own timeouts (10 s to connect, 30 s in all) and its 64 MiB reply cap bound a
  request instead.
- **In a browser build without threads** (the single-threaded wasm pages: `ari.html`, arigl's
  page) there is no background pool to wait on: its jobs run on the page's main thread, between
  frames. There the verbs start the request instead of sending it
  (`cvc::net::HttpClient::start`, a browser fetch) and return to the frame loop at once. The
  calling program parks as it does natively, frames keep drawing and taking input, and the
  fetch's callback posts the reply to the scheduler, which resumes the program on a later
  frame. So a spinner (or a document's own progress bar between `(await f 0.05)` slices)
  animates while a request is out. The contract is the same as natively: the reply dict, the
  host's policy, `auth` / `capture_auth` and credential values (the token goes in and comes out
  in C++ as the reply arrives), a 30 s timeout (the reply's `error` says it timed out), the 64
  MiB cap (enforced as the body arrives), and a killed or reaped program aborts its fetch.
  `fetch` of an `http(s)` URI is started the same way, through the http handler's non-blocking
  form (`register_uri_async_handler`, `resolve_async` in [`uri.h`](../inc/cvc/ariadne/uri.h)); a
  host that registers its own `http` handler in its place gets the blocking call for it. Two
  things still wait in place in that build: a call where the program can't park (a generator's
  body, a recursive evaluator), which runs the request inline as natively; and the loads the
  host makes itself, outside any program: an `https` `import:`/`load:` while the document loads,
  and a scene's `source:` mesh or texture URL when the scene is realized
  (`resolve_to_file`). Those use the blocking `cvc::net::send()`, which yields to the browser
  under Asyncify but holds the frame that called it. (The browser pages fetch a document's
  relative imports themselves before it loads.) In builds with threads (native, wasm-mt) the
  request runs on the background pool as before.

### 10.3 The host's network: the allowlist and credentials

A document reaches the network only when its host turns it on. `ari` and `arigl` take the same
flags before the document path ([`host_cli.h`](../inc/cvc/ariadne/host_cli.h)), with the
same meaning in every mode: `ari` with either terminal backend (FTXUI, or `--backend tvision`),
`arigl` in a window, `arigl --terminal`, and both in a browser. So a launcher script gives a
document the network without any code of its own, and the same document runs in a terminal
(over SSH too: the credential store is then the remote user's) or a window:

```sh
ari run --net-allow https://tx.wtf --credential-store nicotina share/nicotina/main.ari
ari run --backend tvision --net-allow https://tx.wtf --credential-store nicotina share/nicotina/main.ari
arigl run --net-allow https://tx.wtf --credential-store nicotina share/nicotina/main.ari
```

The flags hold for `run`, `snapshot`, `check` and `info` alike. With the network on, `ari
snapshot` and `arigl snapshot` (in a window or with `--terminal`) keep running after their
frames until the document is idle, no request in flight, no program step waiting (a program
parsing one reply before it sends the next is not idle) and no dataset loading (`data:`, its own
or a mounted document's: `DataStore::loading`), for three steps running, at most 10 s
(`--settle S` sets another limit, for a slow server or a slow build). A frame can start work of
its own (a `mounts:` entry opens, a request to open a document is answered, and what opens loads
its datasets and runs its `init:`), so the wait goes on after a frame that left work behind.
So one frame shows what a document that signs in and fetches brought back, and CI can render it
against a local test server. `ari snapshot` prints the programs' warnings after the frame, as
`arigl snapshot` does.

| flag | what |
|---|---|
| `--net` | turn the network on (off by default); in a browser the page's own origin is allowed |
| `--net-allow ORIGIN` | allow requests to `ORIGIN`, `scheme://host[:port]` (repeatable; implies `--net`); `https://*` allows any https origin at public addresses only (below); a socket's is `tcp://host:port` or `tcps://host:port`, or the wildcard `tcp://*` or `tcps://*` (§10.10) |
| `--net-policy FILE` | read `allow`, `credential`, `user-links` and `media-relay` lines from `FILE` (repeatable; implies `--net`) |
| `--credential-store S` | keep credentials across runs in `S` (implies `--net`; not in a browser) |
| `--credential-env N=V` | credential `N` is the token in environment variable `V`, for this run (repeatable; a policy `credential` line must bind `N`; not in a browser) |
| `--e2ee-store S` | keep end-to-end encryption keys in `S`, a name or a path, for the `e2ee-*` verbs (§10.8; implies `--net`; not in a browser) |
| `--oidc-issuer ISSUER` | documents may sign in (§10.5) with `ISSUER` only; allows its origin (repeatable; implies `--net`) |
| `--oidc-client I=ID` | sign in to issuer `I` as client `ID`, the launcher's registration (repeatable; pins `I` too) |
| `--oidc-redirect-uri U` | the redirect URI a browser page registers (§10.5; default: the page's own URL) |
| `--no-browser` | never open the user's browser: sign-in shows a device code, `open-url` shows the URL |

Without them a document has no `http-get` or `http-request`, and an `http(s)://` URI does not
resolve. With them the host ([`net_host.h`](../inc/cvc/ariadne/net_host.h), `enable_net`):

- **checks every request against the allowlist.** An origin is a scheme, a host and a port.
  A request whose URL's origin is not on the list is not made: the reply has `ok` `#f` and an
  `error` naming the origin. Redirects are followed by the host, not the transport, and each
  hop is checked the same way; a hop to another origin drops `Authorization`, `Cookie` and
  `Proxy-Authorization`. URLs are parsed strictly: only `http` and `https`, no user info, no
  backslash, space or control byte, and an ASCII host (punycode for an international name).
  In a browser the browser follows redirects, so only the first URL is checked there; CORS
  and the browser's own rule of dropping `Authorization` on a cross-origin hop bound the
  rest.
- **registers the verbs and the `http(s)://` URI handler** with that allowlist, so
  `import:` of an https URL and `(fetch "https://...")` are checked too. The handler is the app's
  HTTP cache (below).
- **keeps a credential store** ([`credentials.h`](../inc/cvc/net/credentials.h)) of bearer
  tokens by name. A document never holds one:
  - `(http-get url (dict "auth" "txwtf"))` has the host add `Authorization: Bearer <token>`
    for credential `txwtf` as the request is sent, if the credential is bound to the URL's
    origin. Otherwise the request is not sent and the reply's `error` says
    `no credential 'txwtf' for <origin> (sign in first)`. Any copy of the token the reply
    echoes is replaced with `[redacted]`. `auth` and an `Authorization` header together are
    an error.
  - `(http-request "POST" url (dict "form" ... "capture_auth" (dict "name" "txwtf" "field"
    "token")))` has the host take the JSON string at `field` (object keys joined by `.`;
    `token` by default) from a 2xx reply, keep it as credential `txwtf`, and put
    `"[redacted]"` in its place in the body, every other byte as it was. `captured` says
    whether it was kept. `capture_auth` also takes a list of such dicts, one credential each,
    for a reply that carries several tokens (an access and a refresh token). Each is blanked
    wherever the reply carries it. A dict with `"optional" #t` names a field the reply may lack:
    a refresh reply need not rotate the refresh token.
  - A **credential value**, `(dict "credential" NAME)`, as a value in the `form` or `headers`
    dict, has the host put credential `NAME`'s token there as the request is sent: percent-encoded
    in a form, as is in a header (`X-Api-Key`, say). It goes only to an origin the credential is
    bound to, like `auth`, and echoes are blanked. A `query` refuses one, since URLs are logged.
    So a document refreshes its session (RFC 6749 section 6) without seeing either token:

    ```lisp
    (http-request "POST" "https://registry.example/v1/auth/token"
      (dict "form" (dict "grant_type" "refresh_token"
                         "refresh_token" (dict "credential" "svc.refresh"))
            "capture_auth" (list (dict "name" "svc" "field" "access_token")
                                 (dict "name" "svc.refresh" "field" "refresh_token"
                                       "optional" #t))))
    ```
  - A request with any of these options does not follow redirects.
  - `(net-auth-has? NAME [URL])` asks whether the host has the credential (for URL's origin),
    `(net-auth-forget NAME)` drops it (from the file too) and `(net-auth-clear)` drops them
    all. `(net-allowed? URL)` asks whether a request to URL may be made.
  - A credential is bound to the origin it was captured from, unless the policy binds its
    name to a list of origins (below). A token is a bearer token as RFC 6750 writes one,
    16 to 4096 characters, so it can never split a header line.
  - So a token reaches neither the document's variables nor the state tree (which a state
    transport replicates), and no error message or log line quotes one.
- **takes tokens it was handed with `--credential-env NAME=VAR`** (an API token, a CI secret):
  the token in environment variable `VAR` becomes credential `NAME` for this run. A policy
  `credential NAME ORIGIN...` line must bind it, so the launcher, not the document, decides where
  it may go. It is held in memory, ahead of any token the store file has for `NAME`, and never
  written; a capture of `NAME` replaces it. An unset or empty variable supplies nothing, so a
  launcher can always pass the flag; a value that is no bearer token stops the host (the error
  never quotes it). A browser has no environment, so it refuses the flag.
- **keeps credentials across runs with `--credential-store`.** A plain name (`nicotina`) is a
  file of that name in the user's config directory: `$XDG_CONFIG_HOME/cvc/credentials` or
  `~/.config/cvc/credentials`, `%LOCALAPPDATA%\cvc\credentials` on Windows. Anything else
  is a path. The file holds one `<principal> <name> <origin> <token>` line each (below; the
  principal percent-encoded, so a directory with a space in it stays one word), written
  owner-only (0600 in a 0700 directory) and replaced whole on each change; the host refuses to
  read one that another user owns or that others can read. A line of three words, as a file
  written before principals were kept holds, is the `local` principal's, and the next change
  writes it in the new form. In a browser credentials live in memory only.

**Per principal** ([`principal.h`](../inc/cvc/ariadne/principal.h); the shell, docs/roadmap/
ARIADNE_SHELL.md 4.12). Everything above is the launcher's, and belongs to the `local` principal:
the outermost document and what it loads. A document mounted in the shell runs as a principal
fixed when it is mounted, from where its bytes came: `local` for one the launcher or the catalog
named, `file:<its directory>` for another local file, `remote:<its origin>` for one fetched over
the network. The host checks each request against the principal of the program that makes it,
which the scope it runs in names, and binds its verbs to that principal's network:

| | allowlist | credentials | end-to-end keys | sign-ins |
|---|---|---|---|---|
| `local` | the launcher's | the launcher's store | the launcher's `--e2ee-store` | its own |
| a local application with a network of its own | its `net_policy` (else the launcher's) | its `credential_store` (in memory when it names only a policy) | its `e2ee_store` (else the launcher's) | its own |
| `remote:<origin>` | its origin, and the origins it was granted | its own, in the launcher's file under its principal | its own, in memory | its own |
| `file:<dir>` | only the origins it was granted | as `remote:` | as `remote:` | its own |

So a credential is kept as (principal, name, origin, token), and a request naming `txwtf` finds
only its own principal's: a document fetched from a post and mounted beside nicotina cannot post as
the reader by naming nicotina's credential, nor reach an origin nicotina may. `(net-auth-clear)`
clears its own principal's, `(net-allowed? URL)` answers for it, a WebSocket handle is its
opener's alone, and `(fetch URL)` of an http(s) URL is held to its own allowlist before the
launcher's. A picture, a video or a Save that a mounted document's widget names with `auth:` is
fetched with that document's principal's credential, on its allowlist. A sign-in kept under
another principal is not posted to `oidc#NAME`, which any program can read: it reports at its
status path and through `(oidc-status NAME)`. The shell gives a local application its own network
with `shell.apps.<as>.net_policy`, `.credential_store` and `.e2ee_store`, as `bin/nicotina` passes
`--net-policy fleet.policy --credential-store ...` today; a policy file that does not load refuses
the mount. A sandboxed principal may name none of them. `data:` entries are not split yet: they
read over the launcher's allowlist, into one store the documents share.

**The sandbox** ([`sandbox.h`](../inc/cvc/ariadne/sandbox.h); docs/roadmap/ARIADNE_SHELL.md 4.12,
SH12). A `file:` or `remote:` document is sandboxed, default deny, whatever it asks for:

- **Host verbs and functions.** It keeps the DSL's own builtins and intrinsics and a short list of
  host verbs that reach nothing beyond it (`sandbox_safe_verbs()`: `has?`, `notify` and
  `notify-clear-all`, the `raster-*` verbs, the mount verbs, which refuse for a mounted document
  anyway, `app-open` and `app-info`, which its shell answers only under `request.open` (§6.8),
  `app-request-view`, which its `request.main_view` token and the document's override
  answer (§5.31), and the network verbs above, bound to its own origin). Every other host verb or
  function raises a `PermissionError` naming it and the principal: `quit`, the `data-*` verbs,
  `file-pick`, `clipboard-set`, `open-url`, `http-upload`, `save-url`, the `oidc-*` and `e2ee-*`
  verbs, the feed's other verbs, anything a host or extension registered. `(has? NAME)` is false
  for them, and a required one in its `requires:` refuses the mount, named; an optional one does
  not. The shell grants one by name in the entry's `verbs`, or the user on its sheet (§6.8,
  *Opening documents from files and the network*); a mount inside a sandboxed document gets no
  verb that document lacks.
- **Processes.** `(ps)` and `(inspect)` show only its own processes: those under its own scope, in
  its own scheduler. `(kill)`, `(pause)`, `(resume)`, `(set-priority pid p)` and `(get-priority
  pid)` of another process its scheduler has raise a `PermissionError`. Of a pid its own scheduler
  does not have they give `#f` (`nil` for `get-priority`), as an unknown pid does, even when it is
  the document's own in another group, whatever `parallel_actions` says: the core verbs would pass
  it there (§2.5), as `kill`, `pause` and `resume` did before threaded Stage 3's S3d. In an
  `ari-sandbox` process (§6.8, *In a process of its own*) such a pid raises instead when it is
  outside the sandbox's range: the shell's or another application's. At most 64 of its processes may
  be live at once (`(spawn)` and `(fork)` past it raise). `(spawn-isolated)`, whose child would run
  in another group, outside that cap, raises a `PermissionError` ("spawn-isolated: not allowed in a
  sandbox"), whatever `spawn_groups` says, and `(has? "spawn-isolated")` is false.
- **Channels.** It names no `/`-global channel, and of the `#` channels, which are never scoped,
  only its own `on_tick:` channel and its own async calls' replies: `oidc#NAME`, the runtime's
  key, pointer and signal channels and another program's replies raise, from `msg-*`, `(await)`
  and `(await-all)` alike, and so does a channel future that names another scope's key. An async
  call's reply channel carries a random part of its own, so a program that sees its own reply
  channels cannot name the next one.
- **Files.** A `file:` document reads its own directory and below; a `remote:` one its origin and
  its fetched set; both read `cvc://` components and `cvcpkg://` packages. `file://`, `state://`,
  another origin and a path outside are refused before a byte is read: the document itself, its
  `load:`s and `import:`s, a colour table, a nested mount's document, its `data:` entries, its
  scene's files and its pictures and videos.
- **Formats.** It loads only what the shipped documents load: `.ari` and `.aria` documents, PNG
  and JPEG pictures, `.glb`, `.ply`, `.stl` and `.off` models (none of which names another file:
  not an `.obj`, whose `.mtl` a read from its bytes would still open from the disk, nor a
  `.gltf`), RawIV and MRC volumes, `.contour`, `.ser` and `.cvcc` contours, `.vgr` point
  classes, JSON, PDB molecules, MP4 video, and `cvcpkg://` packages, which the registry's SHA-256
  checks. A scene may build on the built-in Stanford bunny (a mesh
  source named `stanford.bunny`, or any `.bunny` path with no scheme), whose reader opens no file.
  A `data:` entry that names a generator refuses the mount (native code over its parameters); a
  granted `(data-generate)` runs, as it does for a local document: granting it trusts every
  registered generator, the files its parameters name and the work they ask for. A picture's or
  a video's fetched bytes must be PNG, JPEG or MP4 by their signature; an MP4 is a video brand's
  (`isom`, `mp41`, ...), so an AVIF or HEIC picture, which has the same `ftyp` box, is not one.
  A dataset or a scene file off the list refuses the mount, named (a heightfield's DEM among
  them); a picture or a video fails in its widget (arigl-web's player too), and the refusal is
  posted to the feed once.
- **What it fetched**, not only its URI. A dataset's bytes that are an archive or a compressed
  file (a `.glb` holding a zip) are not unpacked, and each file is checked again by the name it
  arrived under (a redirect's) before a decoder picks its reader by it. A model is read as a
  stranger's: no texture file it names is read, beside it or anywhere else on the disk, and an
  embedded texture is decoded only as PNG or JPEG, by its bytes, whatever its format hint says. A
  scene node whose state keys name a file at run time (`mesh_lab`'s and `fe_lab`'s `source.file`,
  which its programs may write) is checked as that file is read.
- **The app root.** It names nothing at the app root (a key beginning with `/`): a widget bound to
  `/shell.settings.theme` binds its own `/shell.settings.theme`, the node its programs reach by
  that key, never the shell's; a `state:` seed or a `load:`'s `link:` target there is left out,
  named; a scene node's bind there refuses the mount; and a lock key there raises a
  `PermissionError`, strict mode or not.
- **`python:`** refuses the mount, on every host. A `wasm:` block is allowed.
- **Its state** counts against its memory cap, with its processes' heap (below), and its `init:`
  runs within that cap too.

A policy file holds one directive a line, `#` starting a comment:

```text
allow https://tx.wtf
allow https://media.tx.wtf
credential txwtf https://tx.wtf https://api.tx.wtf   # where credential txwtf may go
user-links allowlist                                 # the links a user types keep to it too
media-relay https://hub.example/media/ txwtf         # what a page can't read, through the hub
```

Every origin a `credential` line names must also be allowed.

**Any public https server: `allow https://*`.** A document that reads a well-known file from any
server of a kind (`https://<host>/.well-known/<name>`, the host from a public list or from the
user) can't name each origin in advance. `allow https://*` (or `--net-allow 'https://*'`, or a
grant) lets the http verbs and `fetch` request any https URL, but only from **public**
addresses:
- **The check is on each address** the URL's host resolves to, made as the host connects there,
  for the first request and for each redirect hop. A public name that resolves to a loopback,
  private, link-local, shared (CGNAT) or cloud-metadata address is refused (`ok` `#f`), and the
  `error` names the line that would reach it.
- **A line naming an origin keeps its own reach:** `allow https://hub.lan` reaches whatever
  hub.lan resolves to, as before. A private address is reached through the wildcard never, but
  through a line naming it, as `allow https://192.168.1.5:8443`.
- **Not for credentials:** a `credential` line can't name `https://*`, and a request with `auth`
  or `capture_auth` needs its origin's own line, so a host's token never goes where only the
  wildcard reaches.
- **Not for everything else:** WebSockets, `open-url`, the shell's links and a relay need their
  origins' own lines.
- **Only for https:** there is no `http://*`.
- **The transport checks it,** as libcurl does natively, going direct, past any proxy. A
  transport that can't check addresses gets no such request.
- **In a browser,** whose page can't see the addresses, `https://*` admits nothing, and the host
  says so on the page's console.

A link the user types for the
shell's main window (§5.31) is fetched past the allowlist, as an address bar's is, with no
credential; `user-links allowlist` keeps it to the allowlist as everything else is, and
`user-links any` says the default. A line saying `allowlist` holds over one saying `any`.

In the browser such a link reaches only a server that sends CORS headers. `media-relay URL NAME`
names a relay on the hub's own origin that fetches the rest for a signed-in user
([ARIADNE_SHELL_SH18b.md](roadmap/ARIADNE_SHELL_SH18b.md) §8; the sublevels hub serves it). The
host asks `URL`ticket for a ticket (`POST` with `{"url": LINK}` and credential NAME's bearer
token), then loads the link the answer's `src` gives, on the relay's origin and with no header,
so a `<video>` element can load it too and seek. A signed-in user's link goes through the relay
when its origin is neither the page's nor allowed; any other user's link that fails as a reply
without CORS headers does is tried once more through it. A guest (no token for NAME) still reads
a server that sends CORS headers, and for one that does not the page says to sign in, without
asking the hub. Only in the browser (where the transport keeps the same-origin rule): natively a
link goes straight to its server. Not with `user-links allowlist`, and never a value a program
wrote. The relay's origin must be allowed and NAME bound to it; the host checks that, and one
relay is allowed. The relay should be on the page's own origin, so the page can read a video's
frames from it.
A document says it needs the network with the capability tokens `net` (the host turned it on),
`net.auth` (it keeps credentials) and `net.auth.persist` (it keeps them across runs), in
`requires:` or with `(has? "net")` (§5.7). `ari info` and `arigl info` show the allowlist and
where credentials are kept.

**The HTTP cache.** With the network on, the app keeps what it reads over http(s) in a cache
([`uri_http_cache.h`](../inc/cvc/ariadne/uri_http_cache.h)), so a large file the document asks
for again is not downloaded again. It holds the replies to:

- `import:`, `load:` and `source:` of an http(s) URL, and `(fetch ...)` of one;
- pictures: an `image:` or a `background:` with an http(s) `src`, and a button's `icon:` (§5.11);
- video and audio natively (`arigl` in a window, `ari-media`): the player downloads the whole
  file first (§5.13).

It does not hold the replies to `http-get`, `http-request` and the other verbs, which go to the
network every time. Nor does it hold a reply to a request with a credential: a picture or a video
with `auth:`, or a URI read the host's options provider adds headers to. In a browser, a video or
audio without `auth:` plays from its URL, so the browser's own HTTP cache keeps it; one with
`auth:` is fetched with `cache: 'no-store'`, so the browser keeps no copy of a signed-in user's
file under a URL another user may open in the same browser.

A reply with `Cache-Control: max-age` is served from the cache, with no request, for that long. A
reply with an `ETag` or `Last-Modified` and no `max-age` is asked about again each time: a `304`
from the server serves the kept copy. A reply with neither is fresh for `freshness_secs`.
`no-store` is never kept, and `no-cache` is always asked about again. An entry stays for
`retention_secs` at least, past its freshness. When the cache is over its budget, the entries used
longest ago go first. A cached reply is served only for a URL the allowlist allows: an entry kept
before a stricter `--net-allow` is not served past it.

The cache lives in the app's state tree, under `sys.net.http_cache`, where a widget binds it with
a leading `/` (§7.1). Its policy keys take effect at once, with no restart:

| key | default | what |
|---|---|---|
| `policy.enabled` | `1` | `0`: every read is a request and nothing is kept (what is kept stays) |
| `policy.max_bytes` | 256 MiB (48 MiB in a browser) | the budget, in bytes; lowering it drops entries at once |
| `policy.max_entry_bytes` | 64 MiB | the largest reply kept; a larger one is used but not kept. 64 MiB is also the most any reply may be |
| `policy.max_mib`, `policy.max_entry_mib` | | the same two sizes in MiB, for a slider: writing either form sets the other |
| `policy.freshness_secs` | 60 | how long a reply with no `max-age`, `ETag` or `Last-Modified` is fresh |
| `policy.retention_secs` | 3600 | how long an entry stays at least (for entries stored after a change) |

A key that is set before the network is turned on keeps its value. The cache writes what it holds
and has done to `stats.entries`, `stats.bytes`, `stats.hits` (reads with no request),
`stats.misses` (reads whose body came from the network), `stats.revalidated` (a `304` served the
kept copy), `stats.evicted` (entries dropped for the budget or their retention), and `stats.fill`
(bytes over the budget, 0 to 1) and `stats.used` (`12.5 MiB of 256 MiB`) for a progress bar.

To empty it, write any value to `sys.net.http_cache.clear` (the cache empties and the key goes
back to `""`), call `clear_http_cache(app)` from C++, or run the bare action `http_cache.clear`,
which every `AppRuntime` host handles. A document's programs write under their own prefix, so a
button uses the action: the shipped component `http_cache.ari` (§6.5) is the cache's settings
window, and arigl opens it from *Settings > Network cache...*. The counters keep counting across
a clear.

A host that wants every read to be a request sets `NetHostConfig::http_cache = false`, and gets
the plain handler.

A host of its own turns the network on with `AppRuntime::enable_net(NetHostConfig)` or
`AriRuntime::enable_net`, before `load()`; the runtime turns it off again when it is
destroyed. `register_net_intrinsics(app)` alone still registers unchecked verbs with no
credentials, for an embedding program that vouches for its documents.

**Which certificates https trusts.** Natively, the system's: the CA bundle libcurl was built with,
and on Windows the system's certificate store. A host or a test whose servers have a certificate
of their own gives the app a client that trusts its authority instead, with
`cvc::net::set_http_client(app, cvc::net::make_http_client({ca_pem}))`
([`http_client.h`](../inc/cvc/net/http_client.h), `HttpClientOptions`): those PEM certificates
alone, for that app alone; another app's client is not touched. `shell_remote_golden` serves
https this way from a localhost server whose certificate the test makes as it runs. In a
browser the browser decides, and `make_http_client` with certificates returns null.

### 10.4 JSON replies

A REST reply's body is text. Three verbs turn it into widgets
([STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md) §2, "JSON", has the details):

- `(json-parse text)` reads JSON into values: an object is a dict in document order, an array
  a list, a number without a fraction or exponent an int, `null` nil. Malformed text raises a
  `ValueError` with `line` and `col`, which a `try` can catch.
- `(json-encode value [indent])` writes values as JSON, for a request body.
- `(state-set-tree path value)` writes a parsed value as the subtree at `path`: a dict's keys
  and a list's indices name child nodes, and a scalar is a node's value. A list's node holds
  its length, so `repeat:` can count it. It replaces the subtree, removing what the value
  doesn't name, and it checks the whole value before it writes anything.

```yaml
init: |
  (state-set-tree "feed" (json-parse (get-attr (http-get "https://example.org/feed") "body")))
windows:
  - window: Feed
    children:
      - type: group
        repeat: (state-get "feed.items")     # the list's length
        children:
          - text: ""
            bind: feed.items.{i}.text         # each element's field
```

The request needs the host to allow its origin ([§10.3](#103-the-hosts-network-the-allowlist-and-credentials),
`ari --net-allow https://example.org`).
[`examples/ariadne/documents/json_feed.ari`](../examples/ariadne/documents/json_feed.ari) does
this with a JSON string in place of the request, so it runs anywhere, `ari` included. Its last
post has accented letters, CJK and an emoji: in both terminal backends a wide glyph takes two
columns and the window's edge stays straight. `ari_run_json_feed_ftxui` and
`ari_run_json_feed_tvision` check that on a real terminal: they run `ari run` in a tmux pane
(Linux, where tmux is installed) and compare the window's rows. `ariadne_ftxui_test`'s
`JsonFeed*` and `WideGlyphs*` tests check `ari snapshot` and the tvision backend's hosted layout;
until they did, `ari snapshot`'s plain text put a space after each wide glyph. All
three are data jobs: a large reply is parsed and written a slice per step, so it doesn't stall
a frame. `json-parse` and `json-encode` are pure, so reactive expressions may use them too.

### 10.5 Signing in: OAuth 2.0 and OpenID Connect

A document signs its user in with any OpenID Connect provider (Keycloak, Authentik, Google, a
txwtf instance, ...) from two public facts: the provider's **issuer** URL and the **client id** of
a public client registered with it. The host ([`oidc_host.h`](../inc/cvc/ariadne/oidc_host.h))
reads the provider's discovery document (`/.well-known/openid-configuration`), runs the whole flow
and keeps every token in its credential store (§10.3) under a name the document chose. The
document then names that credential on its requests, as it does any other:

```lisp
(oidc-sign-in (dict "issuer" "https://id.example/realms/demo" "client_id" "my-app"
                    "scopes" (list "openid" "profile" "email") "credential" "me"))
;; ... later, once oidc.me.phase is "signed_in":
(http-get "https://api.example/v1/me" (dict "auth" "me"))
```

Nothing in libcvc is specific to a provider. The verbs exist wherever the network is on with an
HTTP backend (every `ari` and `arigl`, in a terminal, a window and a browser page):

| verb | what |
|---|---|
| `(oidc-sign-in OPTS)` | start a sign-in, or resume one kept from before; returns `"started"` at once (or `"in_progress"`) |
| `(oidc-cancel NAME)` | stop a sign-in in progress; `#t` if there was one |
| `(oidc-sign-out NAME [OPTS])` | forget the tokens; revoke them where the provider can (`"sent"` or `"no"`) |
| `(oidc-status NAME)` | the sign-in's status as a dict: the keys of the table below, `claims` a dict |
| `(open-url URL)` | open an http(s) URL the host allows in the user's browser (§10.6) |

`oidc-sign-in`'s options (an unknown one is an error):

| option | what |
|---|---|
| `issuer` | the issuer URL, exactly as the provider's discovery document writes it (required) |
| `client_id` | the public client (required unless the launcher gives one with `--oidc-client`, which wins) |
| `credential` | the credential to keep the sign-in under (required; 1-56 of `A-Z a-z 0-9 . _ -`) |
| `scopes` | a list of scopes or one space-separated string; default `openid` (`openid` asks for an ID token, and so for the claims) |
| `params` | a dict of extra authorization parameters: `prompt`, `login_hint`, `acr_values`, `audience`, ... (never one the host sets: `state`, `nonce`, `redirect_uri`, `code_challenge`, ...) |
| `flow` | `auto` (default), `loopback`, `device` or `redirect` |
| `interactive` | `#f`: only resume a kept sign-in (or complete a browser page's return); start nothing new. Default `#t` |
| `status` | the state path the progress goes to, under the document's root; default `oidc.<credential>` |
| `client_secret` | for a provider that gives installed apps a non-confidential "secret" (Google's desktop clients); never a confidential client's |
| `port`, `redirect_path` | the loopback flow's port (default 0: any free one) and path (default `/callback`) |
| `redirect_uri` | the redirect flow's redirect URI (default: the page's own URL; `--oidc-redirect-uri` wins) |
| `timeout` | seconds to wait for the browser's redirect (default 300) |

**Progress** goes to the state tree, so a widget shows it with a `bind:` or a `visible_when:`,
and to the channel `oidc#<credential>`, which gets the final status dict when a sign-in ends
(signed in, error, cancelled, signed out), so a program can wait with
`(msg-recv "oidc#me")`. None of it is secret:

| key under `oidc.<credential>` | what |
|---|---|
| `phase` | `signed_out`, `discovering`, `waiting_for_browser`, `redirecting`, `device_code_shown`, `exchanging`, `refreshing`, `signed_in`, `error`, `cancelled` |
| `signed_in` | `true` or `false` |
| `flow` | `loopback`, `device`, `redirect`, or `stored` (a sign-in kept from before) |
| `issuer` | the issuer |
| `error`, `error_description` | a short code (the provider's OAuth error, or `state_mismatch`, `invalid_token_reply`, `unsupported_flow`, `discovery_failed`, `timeout`, `network_error`, `session_expired`, ...) and a sentence for the user |
| `user_code`, `verification_uri`, `verification_uri_complete`, `code_expires_at`, `interval` | the device flow's code and where to enter it |
| `browser_url`, `browser_opened` | the authorization URL, and whether a browser was opened at it (show the URL when not) |
| `expires_at`, `has_refresh` | when the access token expires (Unix seconds, `0` unknown), whether there is a refresh token |
| `claims.sub`, `.iss`, `.name`, `.email`, `.preferred_username`, `.exp` | the signed-in user, from the ID token |

**The flows.** `flow: auto` picks per host; a flow the host or the provider cannot run fails with
`unsupported_flow` and says why (a provider without `device_authorization_endpoint` cannot run the
device flow). All of them check the provider's reply against the request: the authorization code
flows send PKCE S256 (RFC 7636), a random `state` and a `nonce`, check the `state` (and `iss`,
RFC 9207, when the provider sends it) of the reply, and check the ID token.

| host | auto picks | how |
|---|---|---|
| `ari` (FTXUI, tvision) or `arigl --terminal` on a machine with a desktop, `arigl` in a window | `loopback` (RFC 8252) | listens on `127.0.0.1` on a free port, opens the system browser at the authorization endpoint, takes the one redirect back and shows the tab "you can close this tab" |
| the same over SSH, with no display, or `--no-browser` | `device` (RFC 8628) | shows `user_code` and `verification_uri` (the document shows them; `verification_uri_complete` carries the code in the URL) and polls the token endpoint every `interval` seconds, `slow_down` adding 5; `access_denied` and `expired_token` end it |
| the arigl-web page and the `ari.html` (xterm.js) page | `redirect` | navigates the page to the authorization endpoint; the PKCE verifier, `state` and `nonce` wait in `sessionStorage` (this tab's, this origin's) meanwhile. When the provider sends the page back, the document's `oidc-sign-in` (run again as the page loads, `interactive` `#f` will do) exchanges the code, removes the record and takes `code` and `state` out of the address bar with `history.replaceState`. A page can also run `device` |

With no browser and no device flow at the provider, `auto` still runs `loopback` and shows the
authorization URL (`browser_url`) for the user to open on the same machine. A host that cannot open
a browser prints the URL on stderr, except while a full-screen terminal UI owns the screen, where
the document shows it.

**Capability tokens** (`requires:`, `has?`, §5.7): `oidc` (the verbs are here), `oidc.loopback`
(native hosts), `oidc.device` (every host), `oidc.redirect` (a browser page) and `browser` (a
browser can be opened here: not over SSH, not with `--no-browser`).

**Tokens** never reach the document. The access token is credential `NAME`, bound to the issuer's
origin and to any origins a policy `credential NAME ...` line names (so an API on another origin
gets it when the launcher says so). The refresh token is `NAME.refresh`, bound to the token
endpoint's origin, and the ID token `NAME.id`. The host:

- refreshes the access token (RFC 6749 6) before it expires, while the document is idle and before a
  request that names it, and once more when a request is answered 401, then sends the request again;
- with `--credential-store`, keeps the sign-in across runs: the next `oidc-sign-in` (`interactive`
  `#f` is enough) refreshes it and reports `flow` `stored`, or, when the provider has ended the
  session (`invalid_grant`), forgets it and reports `signed_out` with `error` `session_expired`;
- on `(oidc-sign-out NAME)` forgets all three and revokes the refresh token (RFC 7009) where the
  provider has a `revocation_endpoint` (`"revoke" #f` skips it). `"end_session" #t` also ends the
  provider's own session in the browser (RP-initiated logout at `end_session_endpoint`, with
  `post_logout_redirect_uri` when given).

The ID token's `iss`, `aud` (and `azp`), `exp`, `iat` and `nonce` are checked (OIDC Core 3.1.3.7);
a refreshed one must name the same `sub`. Its signature is not checked against the provider's
JWKS: the host takes ID tokens only from the token endpoint, over TLS, which 3.1.3.7 (6) allows in
place of the signature, and libcvc has no RSA/EC verification in every build (OpenSSL is optional,
and absent from the browser builds). An unsigned token (`alg` `none`) is refused.

**Which issuers.** By default a document may sign in with any issuer whose origin the host allows
(§10.3), and the provider's endpoints must share the issuer's origin. A launcher pins it, gives
the client id, or lets endpoints live elsewhere with flags or policy lines:

```sh
ari run --oidc-issuer https://id.example/realms/demo --oidc-client https://id.example/realms/demo=my-app \
    --credential-store demo app.ari
```

```text
oidc https://id.example/realms/demo                      # sign in with this issuer only
oidc https://accounts.google.com https://oauth2.googleapis.com   # its endpoints are also there
oidc-client https://accounts.google.com 1234.apps.googleusercontent.com
credential me https://api.example                        # the access token may go to the API too
```

Naming an issuer in either form allows its origin (and the endpoint origins listed) and pins
sign-in to the issuers named. An endpoint that is not https (http only for a loopback issuer, as a
local provider and the tests use), or is at an origin the policy does not list for its issuer,
fails the discovery: the host never contacts it. In a browser page the same flags go in the page
config's `flags` (`ariadne.config.json`):

```json
{"flags": ["--net", "--oidc-issuer", "https://id.example/realms/demo",
           "--oidc-client", "https://id.example/realms/demo=my-app"]}
```

**What a provider must allow** for a public client:

- the authorization code grant with PKCE S256 and no client secret (a "public" client); the
  device grant (`urn:ietf:params:oauth:grant-type:device_code`) for terminals over SSH;
- for the loopback flow, the redirect URI `http://127.0.0.1/callback` with any port (RFC 8252
  7.3), or a fixed `port` the document asks for;
- for a browser page, the page's URL as a redirect URI, exactly (with its query, e.g.
  `?src=app.ari`, or pin the page's document with `src_param: false` so it has none), and CORS for
  the page's origin on the discovery document and the token, device authorization and revocation
  endpoints (the page calls them with `fetch`), and the page's own Content-Security-Policy must list
  the provider's origin in `connect-src` (the arigl-web and `ari.html` pages run under a strict
  one);
- refresh tokens if sessions should outlive the access token (some providers want the
  `offline_access` scope, or a parameter such as Google's `access_type=offline` in `params`);
- a `post_logout_redirect_uri` registered, if a document uses one.

**What stays where.** The authorization URL holds no secret (the PKCE verifier never leaves the
host; a leaked `state` cannot complete a sign-in without it), so it may go to the state tree. A
browser page keeps its tokens in memory, like every credential there (§10.3): a reload signs in
again, which the provider's own session cookie usually makes a redirect there and back. The
loopback listener binds `127.0.0.1` only, takes one redirect, answers anything else 404, and
closes.

[`examples/ariadne/documents/oidc_sign_in.ari`](../examples/ariadne/documents/oidc_sign_in.ari)
signs in to a provider given on its command line and shows the claims:

```sh
ari run --oidc-issuer https://id.example/realms/demo examples/ariadne/documents/oidc_sign_in.ari \
    --issuer https://id.example/realms/demo --client my-app --api https://api.example/v1/me
```

The tests run every flow against a stub provider: `net_oidc_test` (the protocol pieces),
`ariadne_runtime_test` `AriadneOidc.*` (the flows, a redirect included, refresh, sign-out, a forged
`state` or `nonce`, the policy), `ari_net_test` `AriOidc.*` and `ari_oidc_hosts` (`ari` with FTXUI
and tvision and `arigl --terminal` in tmux, `arigl` in a window: no token in any screen, stdout or
stderr), and the wasm ari under node (ci.yml: the redirect flow there and back, the device code).
[`src/ari/tests/stub_oidc_provider.py`](../src/ari/tests/stub_oidc_provider.py) is a stub provider
to try a document against by hand.

### 10.6 Opening the user's browser: `open-url`

`(open-url URL)` opens an http(s) URL in the user's web browser
([`browser.h`](../inc/cvc/net/browser.h)): natively with `$BROWSER` when it is set, else
`xdg-open`, `open` or `ShellExecute`, its output thrown away; in a browser page with
`window.open`. It returns `#t` when a browser was asked to open it and `#f` where there is none
(over SSH, no display, `--no-browser`): the host then prints the URL, outside a full-screen terminal
UI, and the document should show it. The URL's origin must be one the host allows (§10.3), since a
page opened in a browser carries whatever its URL says; anything else, and a scheme other than
http(s), raises. One URL a second at most. It needs the network on, like the other verbs here.

### 10.7 The clipboard and the window: `clipboard-set` and `fullscreen`

Two verbs a document's programs call on the host's surface, for a "Copy link" button or a full
screen view. The backend answers them, so they work the same in every host built on it.

```yaml
- button: Copy link
  visible_when: (has? "clipboard-set")
  on: (clipboard-set (state-get "post.url"))
- button: Full screen
  visible_when: (has? "ui.fullscreen")
  on: (fullscreen (not (fullscreen)))
```

- **`(clipboard-set TEXT)`** puts TEXT on the system clipboard and returns `#t`, or `#f` when the
  host refused. `(has? "clipboard-set")` says whether the host has a clipboard at all. The verb is
  only bound where it does. The backends:
  - **ImGui** (`arigl`): `cvc::gl::clipboard::set`, which is SDL's clipboard (Wayland included),
    or the platform's under VTK's own window.
  - **The arigl-web page**: `navigator.clipboard.writeText`. The browser writes only within a user
    activation: the click (or key) that ran the action has one, since an action runs a frame
    after the click and the activation lasts longer than that. Safari is the strictest. The write
    is asynchronous, so `#t` means it was asked for.
  - **FTXUI** (`ari`): an OSC 52 escape (`ESC ] 52 ; c ; base64 BEL`), written after the drain
    that ran it. The terminal does the copy, so over SSH it lands on the user's own clipboard.
    Most terminals take it: kitty, WezTerm, foot, Alacritty, iTerm2, Windows Terminal, and
    xterm with `allowWindowOps`. tmux needs `set -g set-clipboard on`. A terminal that ignores it
    says nothing, so `#t` means the escape was sent. More than 1 MiB of text is refused (`#f`).
    `FtxuiBackend::take_clipboard()` hands the escapes to a headless driver.
  - **The ari.html page** (xterm.js): the page answers the escape with
    `navigator.clipboard.writeText`, as arigl-web does.
  - **tvision** (`ari run --backend tvision`): tvision's `TClipboard`. On Windows that is the
    system clipboard. On Unix it uses `wl-copy`, `xsel` or `xclip` when there is a display, else an
    OSC 52 escape.
- **`(fullscreen ON)`** makes the window cover the screen (`ON` truthy) or not, and returns `#t`
  when the host did, or asked the browser to. **`(fullscreen)`** says whether it covers the screen
  now. In a GL window it is the OS window, borderless at the desktop's mode. In the browser it is
  the canvas, and only within a click's user activation, as above. A terminal has no such window:
  both forms return `#f` there, and `(has? "ui.fullscreen")` is false. The verb is bound
  everywhere, so a program can call it without asking first. The whole document stays as it is,
  only larger. For one picture or video shown alone, use `fullscreen: true` on it (§5.13).
- `ariadne_ftxui_test`'s `ClipboardSetIsAnOsc52Escape`, `cvcgl_imgui_fullscreen` and
  `MediaPlayer.AFullscreenVideoIsShownAloneAndComesBack` check them.
- The user copies and pastes with the context menu every host has on text (§5.28), with nothing
  in the document. Its Paste reads the clipboard; a document's programs cannot.

### 10.8 Picking and sending files: `file-pick` and `http-upload`

A document attaches a file in two steps. `(file-pick)` asks the user for one and gives the program
a handle. `(http-upload URL H ...)` then sends the file the handle names. The program never holds
the file's bytes or its path, and the state tree never does either. So a document can send only
what the user chose, and it reads nothing from the disk itself.

```lisp
(set picked (file-pick (dict "accept" (list "image/*" "video/*") "multiple" #t)))
(for f picked
  (set r (http-upload "https://tx.wtf/social/files" (get-attr f "handle")
                      (dict "auth" "txwtf" "progress" "compose.progress")))
  (if (get-attr r "done")
      (state-set "compose.last_id" (get-attr (json-parse (get-attr r "body")) "id"))))
```

**`(file-pick [OPTS])`**, and `file-pick-async`. The program waits (parks) until the user picks or
cancels, and the frames go on meanwhile. The wait is an I/O call: it costs one step, however long
the user takes. It returns a list with one dict per file, `{handle name size type}`, and an
empty list when the user cancelled. `name` is the file's own name, without its folder. `type` is
its MIME type: the browser's, or else guessed from the extension (`application/octet-stream`
when unknown). The options (an unknown one is an error):

| option | what |
|---|---|
| `accept` | what may be picked, as an HTML `<input accept>` lists it: a list (or one comma-separated string) of `".ext"`, `"type/subtype"` and `"type/*"`. Default: any file |
| `multiple` | `#t`: the user may pick more than one (the composed window below picks one at a time) |
| `title` | the picker's title: the composed window's (default `Open file`), and the system dialog's where it shows one (default: the system's own, in the user's language). A browser's picker has none |
| `dir` | the folder the picker starts in. The composed window's default is the working folder; the system dialog's is the system's own choice, usually the folder last used there. A browser's picker starts where the browser chooses |

One picker is open at a time: a second `file-pick` while one is open raises. Call it from an
action (a button's `on:`), not from `init:`. A browser opens its picker only within a user's
gesture, and an action that a click or a key ran has one. A killed program closes the composed
window. The host asks the user in this order:

- **The host's own picker** (`Backend::pick_files`). In `arigl` this is the system's file dialog,
  through SDL: Windows' and macOS' own dialog, and on Linux a desktop portal or zenity. `accept`
  becomes its file filter.
- **In a browser page** (arigl-web's canvas, `ari.html`'s terminal): the page's
  `<input type=file>`. The File stays on the page, and a read takes slices of it. A browser that
  sends no `cancel` event for a closed dialog (Safari before 16.4) leaves the program waiting;
  use `file-pick-async` with an `(await f SECONDS)` there.
- **Anywhere else** (`ari`'s FTXUI and tvision backends, a GL window without SDL): the Runtime
  draws an **Open file** window with the backend's own widgets, over the document. It shows the
  folder, a name field that has the keys (type a name or a path, then Enter), and the folder's
  listing: `..`, the subfolders, then the files `accept` takes. Hidden files are left out, and
  at most 500 entries are listed. The window also has Open and Cancel. A folder opens, and a
  file is picked. `~` is the home folder. A name that `accept` doesn't take, or one that isn't
  there, says so and keeps the window open. Cancel or the window's close box cancels. In
  tvision it is one of the desktop's windows.

**`(file-info H)`** returns the dict again, or `nil` for a handle the app doesn't hold.
**`(file-forget H)`** lets the file go and returns `#t` if the app held it. Handles last until
then, or until the app ends, and an app holds at most 256. A handle reads the file as it is when
it is sent. A file that changed size since it was picked is not sent (`the file changed since it
was picked`).

**`(http-upload URL FILE [OPTS])`**, and `http-upload-async`. It sends the file `FILE` names (a
handle; anything else, a path included, is an error) with the http verbs' rules (§10.2, §10.3).
The URL and each request must go to an origin the host allows. `auth` and credential values in
`headers` put the host's token in each request, renewed after a 401 where the host can, and an
echo of the token is blanked. `query` and `headers` work as for `http-request`. Its `as` option
says how the file goes:

- **`multipart`** (the default): one `POST` (`method` to change it) of `multipart/form-data`. The
  file is the part named `field` (`file`), with `filename` (the file's name) and `content_type`
  (its type). The `form` dict holds the other parts, in order. A credential value can't be one
  of them, so send it in a header. This is what an HTML form, and most upload endpoints, take.
- **`body`**: one request whose body is the file as it is (`POST`, or `method` `PUT`), with its
  type as the `Content-Type` unless `headers` gives one.
- **`chunks`**: the file a `chunk_size` at a time (default 8 MiB, 1 KiB to 64 MiB), each in its
  own `PATCH` (`method`) to URL. Each chunk carries `offset_header` (`Upload-Offset`, `""` for
  none) set to the chunk's first byte, and with `content_range` `#t` also `Content-Range: bytes
  a-b/size`. Its `Content-Type` is `application/octet-stream` unless `headers` gives one.
  - **The server's offset.** After a 2xx, the next chunk starts where the server says it has
    data up to: its reply's `offset_header`, else a top-level `"offset"` number in a JSON body,
    else the bytes sent. A `409` with the server's own offset (txwtf's and tus' resync) goes on
    from there.
  - **Retries.** A dropped connection, `408`, `425`, `429` or `5xx` is tried again, up to
    `retries` times (3, at most 10) a chunk. The tries wait 0.5 s, then 1, 2, 4, up to 8 s
    apart. Before each one the host asks `status_url` (a `GET`, with the same headers and
    `auth`), when given, how much the server has. Any other status ends the upload.
  - **Resuming.** `offset` starts at a byte the server already has, which resumes an upload
    that failed. A protocol's own start and finish (creating the upload, completing it) are the
    document's `http-request`s, so the same verb serves txwtf, tus and the like.

The other options are `timeout`, a request's seconds (default 300), and `progress`, a state path
under the document's root (`"compose.progress"`). The host writes the fraction sent there, 0 to
1, as each chunk is confirmed (for one request: 0, then 1 when its 2xx comes). A `progress:`
widget bound to that path shows it while the program waits. The reply has `http-request`'s keys,
from the last request, and three more:

| key | what |
|---|---|
| `done` | the server has the whole file: a 2xx came for one request, or it confirmed the last byte of the chunks |
| `offset` | the bytes the server has: for chunks, the offset it last confirmed (pass it as `offset` to resume); else the size when `done`, or 0 |
| `size` | the file's size |

Like the other http verbs, a failure is a reply (`ok` `#f`, or a status, with `error`), not an
exception. A misused option is an error at the call. One request sends at most 64 MiB, so a
bigger file goes in chunks. The file is read a slice at a time, so a chunked upload holds one
chunk in memory. In a browser build without threads (§10.2), each slice is read from the page's
File and each request is started rather than sent. Each answer, from the browser's event loop,
starts the next, so the frames go on while the file goes out, and a killed program aborts the
request in flight. The answers are the browser's own events (the slice's promise, the request's
reply), not a timer's, so an upload keeps its pace in a background tab, where the browser runs
timers about once a second. Natively the upload runs on the background pool.

txwtf, for example, takes a small file as `multipart` at `/social/files`, and a big one in
chunks at the URL its `/social/files/resumable` call returns:

```lisp
(set s (json-parse (get-attr (http-request "POST" (str-concat base "/social/files/resumable")
         (dict "auth" "txwtf" "headers" (dict "Content-Type" "application/json")
               "body" (json-encode (dict "filename" name "total_size" size "mime_type" type))))
         "body")))
(set url (str-concat base "/social/files/resumable/" (get-attr s "upload_id")))
(set r (http-upload url h (dict "as" "chunks" "chunk_size" (get-attr s "chunk_size")
                                "auth" "txwtf" "status_url" url "progress" "compose.progress")))
(if (get-attr r "done")
    (http-request "POST" (str-concat url "/complete")
                  (dict "auth" "txwtf" "body" "{}" "headers" (dict "Content-Type" "application/json"))))
```

`(has? "file-pick")` is true wherever the document has a backend (and so somewhere to ask), and
`(has? "http-upload")` wherever the network is on. `ariadne_files_test` checks both verbs. It runs
the picker over a mock, a real FTXUI terminal and tvision's hosted layout, and the uploads blocking
and started, with a 409, a 503 and a lost reply. `ari_run_file_pick_upload_{ftxui,tvision}`
pick and send a file in tmux.

The other way, `(save-url URL)` saves what a URL names to a file the user keeps, as a picture's
context menu does (§5.29).

`(file-dialog [OPTS])` takes the same options and gives the same answer, from the Runtime's own
file dialog in every backend (never the system's): a listing within the document's file access,
and in a browser page the page's private files with its picker (§5.32). `(data-open NAME H)`
reads the file a handle names into a dataset (§5.17).

---

### 10.5 WebSockets

The `ws-*` verbs keep a WebSocket client open across ticks, for a server that pushes changes
(a live feed) instead of being polled. Natively they use libcurl's WebSocket support (built with
`ws` and `wss`, as the deps' libcurl is); in the browser build, the browser's own `WebSocket`
(link with `-lwebsocket.js`, which the `cvc` target adds for Emscripten executables). A host
without either has no `ws-*` verbs, so a document asks `(has? "ws-open")` and polls otherwise.

| verb | what |
|---|---|
| `(ws-open URL [OPTS])`, `ws-open-async` | connect to a `ws://` or `wss://` URL; reply `{ok handle url error}` |
| `(ws-send H MESSAGE)` | send a text message: a string as it is, a dict or list as JSON; `#t`, or an error when `H` is closed |
| `(ws-poll H)` | the next message already in, or `nil`; never waits |
| `(ws-recv H [SECONDS])`, `ws-recv-async` | the next message, waiting up to `SECONDS` (30); `nil` when none came |
| `(ws-open? H)` | whether `H` is still open |
| `(ws-close H [CODE])` | close `H` (code 1000) and forget it; `#t` if it was open, never an error |

- `H` is a handle string (`"ws:3"`), so a program can keep it in state and use it on later
  ticks. A host keeps at most 64 open.
- A message is a dict `{type data code}`: `type` is `"text"` (`data` a string, ready for
  `json-parse`), `"binary"` (`data` bytes), `"close"` (`code` the peer's close code, 1005 when it
  sent none and 1006 when the connection dropped; `data` its reason) or `"error"`. A close or
  an error is the last message; `ws-open?` is `#f` from then on. Fragmented messages arrive
  whole; one longer than 16 MiB is an error and closes the connection.
- `OPTS` takes `query`, `headers`, `auth` and credential values as the HTTP verbs do (§10.2,
  §10.3), plus `timeout`, the seconds to connect (15), `protocols` and `auth_protocol` (below).
  A browser's `WebSocket` can't send request headers, so there `headers` and `auth` are
  refused; a server that wants a token takes it as a subprotocol (`auth_protocol`) or in a
  message (`ws-send`), and either way the document never holds it.
- `protocols` is a list of subprotocols to offer (`Sec-WebSocket-Protocol`), each an HTTP token
  (letters, digits and ``!#$%&'*+-.^_`|~``). The server must pick one of those offered, or the
  connect fails: browsers require that, and the native client checks it too.
- `auth_protocol`, `(dict "credential" NAME ["prefix" P] ["encoding" "raw"|"base64url"])`,
  offers the host's token for `NAME` as one more subprotocol, `P` followed by the token. This is
  the one handshake credential a browser can send. A token holding `/` or `=` (token68 may)
  can't be a subprotocol as it is, so use `"encoding" "base64url"` (unpadded, RFC 4648 §5),
  as Kubernetes does:

  ```lisp
  (ws-open "wss://k8s.example/api/v1/watch"
           (dict "protocols" (list "v4.channel.k8s.io")
                 "auth_protocol" (dict "credential" "kube"
                                       "prefix" "base64url.bearer.authorization.k8s.io."
                                       "encoding" "base64url")))
  ```

  The server should pick the real subprotocol, not the credential one. The token is fetched
  for the URL's origin, as for `auth`, and is never in the reply or an error. No credential
  ever goes in the URL: a query refuses one.
- `ws-send` sends a dict or a list as JSON, compact (`json-encode`'s rules: a value JSON lacks
  is an error). A credential value in it, `(dict "credential" NAME)` at any depth, is sent as
  the token the host keeps for `NAME`, a JSON string, so a document signs in to a live feed the
  one way a browser allows, in a message:

  ```lisp
  (set r (ws-open "wss://tx.wtf/ws/events"))
  (ws-send (get-attr r "handle") (dict "type" "hello" "token" (dict "credential" "txwtf")))
  ;; the server gets {"type":"hello","token":"<the host's txwtf token>"}
  ```

  The token is fetched for the connection's origin (its URL's `http(s)` twin, as for the
  policy), so a credential bound to other origins (§10.3) is not sent, and is put in on the
  host just before the message goes; no value, state node, error or log line holds it. A name
  with no token there is an error and sends nothing; so is a credential value on a host that
  keeps no credentials. As with HTTP replies, a token a connection has sent (in its handshake
  or a message) is blanked to `[redacted]` in what `ws-recv` and `ws-poll` return, should the
  server echo it (in its raw spelling, or in base64url as an `auth_protocol` sends it). A string
  is sent as it is: a document can't put a token in one.
- The host's policy (§10.3) checks the URL as its `http(s)` twin: `--net-allow
  https://example.org` allows `wss://example.org/...`.
- `ws-open` and `ws-recv` are async I/O calls like the HTTP verbs: the connect, or the wait,
  runs on the background pool and the program parks. `ws-poll` is the one to call from an
  `on_tick` that also does other work: it takes what has arrived and returns.
- In a browser build without threads (`ari.html`, arigl's page) they are started instead, as the
  HTTP verbs are (§10.2): `ws-open` creates the browser's `WebSocket` and returns to the frame
  loop, and its open, error or `timeout` resumes the program; `ws-recv` waits on the socket's
  next message from its callbacks, with a timer for `SECONDS`. Frames keep drawing meanwhile. A
  killed or timed-out program abandons its connect (the socket is closed) or drops its wait
  (`cvc::net::ws_start`, `WsConnection::recv_async` in
  [`ws_client.h`](../inc/cvc/net/ws_client.h)). A page may close a socket only with code 1000
  or 3000-4999, so there any other `CODE` is sent as 1000.

### 10.8 End-to-end encrypted DMs: the `e2ee-*` verbs

These verbs seal and open TX.WTF's end-to-end encrypted direct messages: X3DH, then a Double
Ratchet, over libsodium, byte-compatible with TX.WTF's own web client.
- **Who holds the keys.** The host does. A document names an account's handle and a conversation,
  gives the verbs what the server sent, and sends what they give back with `http-request`. It never
  holds a key: every dict below has public keys, ciphertext and plaintext only, and no error quotes
  a key.
- **When they are there.** A host has them with `--e2ee-store SPEC` (a name in the user's config
  directory, or a path), on a build with libsodium.
- **Where they are not.** Not in a browser yet, and never on a relay.
- **More.** docs/E2EE.md has the design, the key storage, and the cross-check against e2ee.js.

| verb | what |
|---|---|
| `(e2ee-status)` | `{ok persistent error}`: whether the verbs below are here (the store may not open: no libsodium, a browser, another process holds it), and whether the keys outlive this run |
| `(e2ee-identity H)` | the handle's public keys `{identity_key_ed25519 identity_key_x25519 registration_id fingerprint one_time_prekeys publish}`, or `nil`; `publish` is the `POST /e2ee/keys` body |
| `(e2ee-create H [N])` | make the handle's identity with N one-time prekeys (20); the same dict |
| `(e2ee-prekeys H N)` | N more one-time prekeys: the `POST /e2ee/keys/one-time` body |
| `(e2ee-forget H)` | drop its identity, sessions and cached plaintext |
| `(e2ee-session? H CONV)` | whether a session for conversation CONV is held here |
| `(e2ee-seal H CONV PEER TEXT [BUNDLE])` | `{ok need_bundle error body}`: `body` is the `POST /e2ee/dm/conversations/{CONV}/messages` body for user PEER. A first message needs BUNDLE (`GET /e2ee/keys/{username}`); without it `need_bundle` is `#t` and nothing changed |
| `(e2ee-seal-group H CONV TEXT MEMBERS)` | one body, a key per member (`grp-dr-v1`); MEMBERS are user ids or `(dict "user_id" ID "bundle" B)`; `need_bundles` lists the ids that need one |
| `(e2ee-sent H MSGID TEXT)` | keep our own send's text under the server's id (a sender cannot open what it sent) |
| `(e2ee-open H CONV MESSAGE)` | `{ok status text attachments error}` for one listed message; status `ok`, `cached`, `own`, `locked`, `no-session` (its session is on another device) or `failed` |
| `(e2ee-backup H PASSPHRASE)`, `-async` | the `PUT /e2ee/backup` body (Argon2id, about a second): `{ok error body}` |
| `(e2ee-restore H BLOB PASSPHRASE)`, `-async` | take the identity from a `GET /e2ee/backup` reply: `{ok error identity}` |
| `(e2ee-fingerprint KEY)` | a key people can compare: 40 hex digits in groups of 5 |

Things to know:

- **Order matters.** Open a conversation's messages in the order they were sent (ascending id).
  A message opened once comes back `cached`; the ratchet never sees it twice.
- **A tampered or forged message changes nothing.** It fails, and the session is as it was.
- **A session is this device's.** Where another device holds a conversation's session, its
  messages come back `no-session`. A document must not start a new one there: the other side
  would ignore it, and its copy would break.
- **The passphrase passes through the document.** It comes from a password field, so it is in
  state for that one action. Clear the field in the same handler.
- **The store is locked to one process.** A second host on the same `--e2ee-store` file gets no
  verbs, and `(e2ee-status)` says it is in use.
- **Tests.** `e2ee_test` replays vectors written by TX.WTF's own e2ee.js and compares every byte;
  `ariadne_e2ee_test` runs the verbs in a document. `tools/e2ee/interop.sh` makes a live round
  trip with e2ee.js.

### 10.9 Byte streams to another participant: the `room-stream-*` verbs

A document whose host has joined a relay (arigl's conference mode, or a `relay:` block, §9.8.3)
can send bytes to another participant of the room through the relay: a file's range, say, which
is too big for a room-call. The relay forwards what the receiver has granted credit for and no
more, so a slow receiver slows its sender rather than filling the relay. The design, the frames
and the relay's limits are in
[RELAY_STREAMS.md](roadmap/RELAY_STREAMS.md) §1; `cvc::ariadne::conference::room_stream_client`
([`room_streams.h`](../inc/cvc/ariadne/conference/room_streams.h)) is the host's side.

- **One way.** A stream carries bytes from the participant that opens it to one other. For a
  request and its answer, ask with a room-call and have the holder open the stream.
- **Handles.** `H` is a stream's handle, `"rs:"` and 32 hex digits: the stream's id, the same at
  both ends. An ended stream's handle still answers `room-stream-status` until 64 more streams
  have ended on that host.
- **Who may stream.** Stock arisrv lets two participants stream when both are in the room's
  roster (they joined it). It reads the roster about five times a second, so an open sent just
  after either end joined can be refused. An open the relay refuses as it comes is sent once more,
  300 ms later. A receiver's own refusal is final, and so is the relay's refusal of an offer that
  went unanswered. In arisrvx the program may decide too, by the stream's tag, and cap its rate
  (§9.8.8).
- **End to end.** A host with a device key (`state_device_key.h`; every build with
  OpenSSL and libsodium, a browser's included) encrypts each stream it opens, and refuses any offer
  that is not encrypted. The relay carries only ciphertext, sizes and timing. The tag stays plain,
  for the relay's program, and both ends sign it, so a relay that changes it fails the handshake.
  `META` travels encrypted, and the receiving program still gets it as it was, before it decides.
  On a plain stream the tag is not authenticated: a receiver must not trust it there.
  - Each end checks the other's handshake against the device key the relay publishes for that
    participant (`conf.rooms.<room>.participants.<pid>.device.key`). It waits up to 5 s for that
    key to arrive. A key that does not match ends the stream with `error`.
  - A relay that publishes its own key for both ends could still sit in the middle. To rule that
    out, the two users compare `(room-stream-fingerprint H)`, which is the same at both ends only
    when no one is between them.
  - An encrypted stream's first frame holds its meta, so `max_chunk` must hold 24 + 17 bytes and
    the meta. An encrypted window is at least 1 KiB. A stream's keys are wiped when it ends.
  - A host without a device key streams in the clear (`e2ee` `#f` in the status), and a host with
    one takes none of its streams. RELAY_STREAMS.md §2 has the design.

| verb | what |
|---|---|
| `(room-stream-open PID [META [OPTS]])`, `-async` | open a stream to the participant `PID` and wait for its answer: the handle once it accepts, else an error (below). `META` is any value that crosses as a room-call's arguments do, and the receiver gets it as it was. `OPTS`: `tag`, a plain admission tag for the relay's program; `max_chunk`, the largest frame this end sends (64 KiB; the relay refuses an open over its `--stream-chunk-max`, 256 KiB by default); `retry` `#f`, no second try. The meta and the tag take at most 4 KiB |
| `(room-stream-send H DATA)` | send what credit allows of `DATA` (bytes, or a string's UTF-8) and return how many bytes it took. 0 means the window is full: wait for `room-stream-writable` |
| `(room-stream-writable H [SECONDS])`, `-async` | wait until `H` has credit (`#t`), or has ended, or `SECONDS` pass (`#f`) |
| `(room-stream-close H [CODE [REASON]])` | end `H`. `CODE` is `done`, `refused`, `flow`, `gone`, `limit` or `error`. The opener's default is `done`, which follows its data. A receiver's default is `refused` before it accepts and `done` after. `#t` when `H` was open |
| `(on-room-stream F)` | take the oldest stream offered to this host and return `(F H FROM-PID META)`; `nil` when none is waiting. `F` accepts with `room-stream-accept` or refuses with `(room-stream-close H "refused")`. An offer still unanswered after 30 s is refused (by the relay, or for an encrypted stream by this host, counting from its handshake), and a host keeps at most 32 waiting |
| `(room-stream-accept H [WINDOW])` | accept `H`, granting its first `WINDOW` bytes (1 MiB; at least 1 KiB for an encrypted stream). Reads grant more as they take bytes |
| `(room-stream-read H [MAX])`, `-async` | wait until bytes have come (at most `MAX` of them) or the stream has ended. At the end it returns `nil` after `done`, and raises after any other end |
| `(on-room-stream-data H F)` | `(F H BYTES)` with the bytes waiting, `(F H nil)` once at a `done` end, and `nil` when there is nothing to take. Any other end raises each time, as a read does |
| `(room-stream-file-send H FILE OFFSET LENGTH)`, `-async` | send `LENGTH` bytes of the picked file `FILE` (a `file-pick` handle, §10.8) from `OFFSET` as credit comes, and return how many it sent. The program never holds the bytes. Its progress (0 to 1) is posted to the call |
| `(room-stream-status H)` | `{handle peer role state code reason sent received credit waiting window unsent tag e2ee}`, or `nil`. `state` is `opening`, `offered`, `open` or `ended`. `unsent` is what this host's transport has queued and not yet written, for all its streams. `e2ee` is `#t` for an encrypted stream |
| `(room-stream-fingerprint H)` | what the two users compare to know no relay sits between their devices: 40 hex digits in groups of 5, the same at both ends. `nil` for a plain stream |
| `(room-stream-list)` | the status of each stream this host holds |

- **An end is never mistaken for a whole stream.** A stream whose other end left (`gone`), or
  that the relay closed (`limit`, `flow`, `error`), raises where it is read, with `code` and
  `reason` fields. Only a `done` from the opener ends a read with `nil`.
- **Errors.** `room-stream-open` raises a `RuntimeError` with `code` `refused`, `limit`, `gone` or
  `error` and the `reason` the receiver or the relay gave. A handle this host does not hold
  raises with `code` `unknown`. A host that has joined no relay raises with `unavailable`.
- **Before quitting.** Frames are written by the transport after `room-stream-send` returns. A
  sender that quits right after its close can lose the end of its stream, so it waits until
  `unsent` in `room-stream-status` is 0.
- **In a browser** (arigl-web), the frames go over the page's relay WebSocket, and a picked file
  is read a slice at a time from the page's event loop, as `http-upload`'s is.

```lisp
; The holder: open, send a picked file's range, close.
(set h (room-stream-open peer (dict "tth" tth "start" 0 "length" n) (dict "tag" offer-id)))
(room-stream-file-send h file 0 n)
(room-stream-close h)

; The downloader, in on_tick: take an offer, then read what has come.
(on-room-stream (lambda (h from meta)
  (if (= (get-attr meta "tth") (state-get "want.tth"))
      (begin (room-stream-accept h) (state-set "rx.h" h))
      (room-stream-close h "refused"))))
(if (state-get "rx.h")
    (on-room-stream-data (state-get "rx.h")
      (lambda (h data) (if data (keep data) (state-set "rx.done" 1)))))
```

`ariadne_room_streams_test` runs the hosts' stream clients through a relay's own stream table and
the verbs in two documents, with relays that lie: one that publishes another key, drops a stream's
last message or a chunk, or strips the handshake. `relay_stream_e2ee_test` runs the handshake and
the cipher natively and, as a page would, in a wasm build under node. The ctests `arisrv_stream_arigl_grpc` and `arisrv_stream_arigl_ws` run
two arigl clients through stock arisrv (`src/arisrv/tests/stream_arigl.ari`).

---

### 10.10 TCP and TLS sockets: the `net-*` verbs

The `net-*` verbs keep a TCP connection open across ticks, plain (`tcp://host:port`) or TLS
(`tcps://host:port`), to a server that speaks a line or binary protocol with no HTTP in front of
it: an NMDC hub, IRC, a mail server for a test. They run on a connection engine of the host's own
(ARIADNE_NET_ENGINE.md N4), made the first time a program connects, with one I/O thread of its
own, so a program only queues and takes. Native hosts have them; a browser has no sockets, so
`(has? "net-connect")` is false there.

| verb | what |
|---|---|
| `(net-connect URL [OPTS])` | a handle (`"tcp:3"`) at once; it connects in the background, and its first event says how |
| `(net-poll H [MAX])` | a list of the events in, at most `MAX` (all by default); never waits |
| `(net-recv H [SECONDS])`, `net-recv-async` | the events in, waiting up to `SECONDS` (30) for one; an empty list when none came |
| `(net-send H DATA)` | queue `DATA`, bytes or a string (as UTF-8), to go out; `#t`. Sends before `connected` go out once it is. An error once `H` is closed |
| `(net-set-framing H FRAMING)` | `H`'s framing from the next byte not yet split; `#t` |
| `(net-close H [FLUSH])` | close `H` (what is queued goes out first unless `FLUSH` is `#f`) and forget it; `#t` if it was open, never an error |
| `(net-status H)` | `{state url peer local tls_version tls_peer_keyprint sent received unread reason message}`, or `nil` for a handle not there; `state` is `connecting`, `open` or `closed` |
| `(net-open? H)` | whether `H` is connected and not closed |

- An event is a dict:
  - `{type "connected" info}`, where `info` is `{peer local tls_version tls_cipher tls_sni
    tls_peer_sha256 tls_peer_keyprint}`;
  - `{type "frames" data}`, `data` a list of bytes, one a frame;
  - `{type "closed" reason message}`, the last. `reason` is one of the engine's:
    `peer_closed`, `program`, `error`, `frame_too_long`, `resolve_failed`, `connect_failed`,
    `connect_timeout`, `tls_handshake`, `tls_verify`, `pin_mismatch`, `address_refused`, ... and
    `unread` when more than 16 MiB came that the program did not take.
- `OPTS`:
  - `framing`: `"raw"` (each read as it comes, the default), `(dict "delimiter" "|")` (frames
    end at that byte, which they keep; NMDC's), or `(dict "length" 2)` (a 1-, 2- or 4-byte
    big-endian length before each frame). The host splits the frames, so a program never joins
    reads;
  - `max_frame`: a longer frame closes the socket (`frame_too_long`); 65536 by default, at most
    16 MiB;
  - `timeout`: seconds to resolve and connect (10);
  - `tls`, for `tcps://` only: `(dict "sni" NAME "pin" KEYPRINT "verify" V "ca" PATH)`.
    `verify` is `"system"` (the default: the system's roots, and the host's name),
    `"ca_file"` (the roots in `ca`, a file the document may read; `ca` alone means it) or
    `"none"`. `pin` is a keyprint, `SHA256/` and 52 base32 digits (ADC's KEYP): the server's
    certificate must have it, as well as passing `verify`. So `(dict "verify" "none" "pin" KP)`
    trusts a self-signed server by its keyprint. Another key in `tls` is an error.
- `H` is a handle string, so a program can keep it in state. An app has at most 64 open; a
  socket's handle stays until `net-close`, even once it has closed.
- **The policy.** A socket's origin needs its own `allow` line, or its scheme's wildcard
  (`allow tcp://*`, `allow tcps://*`), and then each address its host resolves to is checked
  before the host connects there:
  - a wildcard, or a line naming a host, reaches public addresses only;
  - a loopback, private, link-local, shared (CGNAT) or cloud-metadata address is reached only by
    a line naming that very address and port: `allow tcp://192.168.1.5:411`, `allow
    tcp://[::1]:411`. `allow tcp://localhost:411` reaches no local hub, since localhost is
    private.

  A line that names a host never reaches a private address, whatever the name resolves to, so a
  hub on the LAN is allowed by its address, `allow tcp://192.168.1.5:411`, not by the hub's name.
  So a name can't lead a socket somewhere its line didn't say. A refused address closes the
  socket with `address_refused`, and its message names the line that would allow it.
- Not sandbox-safe: a sandboxed document needs the verbs granted by name (the shell entry's
  `verbs:`), and its principal's network allowing the origin.

## 11. Caveats — what is not yet wired

State plainly so authors are not misled. Each item cites the code; the roadmap items
below (G17–G21 in the internal gap report) are tracked for reconciliation.

- **The scripting hosts are partial** (§9.6,
  [roadmap](roadmap/ARIADNE_SCRIPTING_HOSTS.md)). Only the top document's `python:` block runs: a
  `load:`ed module's is not run yet. A Python program runs in a window, offscreen or in `arix`, not
  under `ariglx --terminal`, and its embedded `Host.load()` from inside a frame raises (load before
  `run()`). `ariglx-web` (the browser) has numpy as its one C-extension package, and its
  `host.run()` returns at once. There is no `arisrvx` yet. The `arix` and `ariglx`
  packages are Linux-only, where `pycvc-cp312` and `pycvc-gl-cp312` are; elsewhere build them
  in-tree with the bindings (`-DCVC_BUILD_PYCVC=ON`).

- **Sign-in checks an ID token's claims, not its signature** (§10.5): the token comes straight from
  the token endpoint over TLS. A sign-in kept in a `--credential-store` file is picked up only when
  the document calls `oidc-sign-in` again (with `"interactive" #f`); until then its access token is
  sent but not refreshed.
- **`http(s)://` resolves only where the host turned the network on** (§10.3). `ari` and
  `arigl` register the handler, checked against their allowlist, when given `--net` or its
  kin; otherwise `import:` / `load:` over http and `fetch("http://…")` fail with an
  unknown-scheme error.
- **The HTTP cache (§10.3) holds reads, not the verbs' requests.** `enable_net` registers it
  (`register_cached_http_uri_handler`,
  [`uri_http_cache.cpp`](../src/cvc/ariadne/uri_http_cache.cpp)) with the host's allowlist, and
  `import:` / `load:` / `source:`, `fetch`, pictures and native video and audio go through it.
  The `http-get*` and `http-request` verbs go straight to `cvc::net::send` and bypass it. It keys
  an entry by its URL only: it does not read `Vary` or `Cache-Control: private`, which is why a
  request with a credential bypasses it, and it does not use `Expires` (a reply with neither
  `max-age` nor a validator is fresh for `policy.freshness_secs`). It keeps entries in memory,
  in the app's state tree, so a new run starts empty. In a browser build without threads, two
  reads of one URL at once make two requests (natively they share one).
- **The network verbs are not reachable from `pycvc.Exec`.** They live in the Ariadne
  Runtime action lane; `AriRuntime` and `AppRuntime` reach them through `enable_net`. A pycvc
  author registers a `register_async_fn` HTTP wrapper instead.
- **`fetch` / `source:` / `import:` cannot see `Content-Type`.** `UriResult` is
  `{ok, content, canonical, error}` ([`uri.h`](../inc/cvc/ariadne/uri.h)); the cache
  stores the content type but the resolver path drops it. The `http-get` / `http-request`
  verbs give `content_type` and `header_map` (§10.2).
- **Assets still load by filename** — there are no in-memory / bytes-blob read overloads
  yet, so a scene `source:` over a non-`file` scheme spills to a temp file via
  `resolve_to_file`, and a remote `source:` blocks the first frame synchronously
  ([`scene_realize.cpp`](../src/cvcGL/ariadne/scene_realize.cpp)). The decoders support
  memory (stb, ImageMagick `Blob`, assimp `ReadFileFromMemory`); exposing that is a
  planned follow-up.
- **AriRuntime document-level `on_key` / `on_pointer` residents need a host to feed them.**
  The `post_key` / `post_pointer` forwarding is wired, and `arigl` feeds it from SDL3. On
  Windows, Linux (X11 and Wayland), macOS and in the browser cvcGL's onscreen window is SDL's:
  SDL makes the window and its OpenGL context (in the browser the page's canvas, filling its
  container, and WebGL2), VTK renders into it, and the window's interactor turns SDL's events
  into VTK's (the camera and ImGui see them as before) and hands the same events to
  `cvc::gl::SdlInput::attach`, keys and pointer alike. `$CVCGL_SDL_WINDOW=0` (in the browser,
  the page's `ENV`) keeps VTK's own window; the documents then get VTK's key events, renamed as
  SDL names them, and no pointer, and in the browser SDL listens on the page for the keys typed
  into VTK's canvas (a hidden canvas of SDL's own). arigl hands the
  document neither the keys typed into an ImGui field nor the clicks on a window. A host on
  AriRuntime's stock loop that does not attach an `SdlInput` gets no key or pointer residents
  ([`AriRuntime.h`](../inc/cvc/gl/ariadne/AriRuntime.h), [`SdlInput.h`](../inc/cvc/gl/SdlInput.h)).
- **OS signals reach `on_signal` only where a host routes them.** `ari` and `arigl` do, in
  both of `arigl`'s modes (§9). `AriRuntime::post_signal` is the seam for other GL hosts;
  the `ariadne_hello` example routes none, and an embedding host that skips the
  `RunOptions` hooks gets FTXUI's default for SIGTERM (restore the terminal, exit).
- **The libcvc terminal backends render no scene by themselves.** `ari` drops a `scene:`
  with a warning; cvcGL's `TerminalScene` (§9.2, `arigl --terminal`) is what draws one, so a
  scene needs a cvcGL build and a GL that works offscreen (X, EGL or OSMesa). On a Kitty terminal a
  scene that keeps moving sends a frame per change (up to `max_image_pixels`), and on a Sixel one
  every frame, so a remote session is better off with half-blocks (`--graphics color`).
- **`load:` `prefix:` / `reload:` are not yet parsed** at the loader
  ([`loader.cpp`](../src/cvc/ariadne/loader.cpp)). A loaded document keeps its scene, datasets and
  keys (§6.3) and its `world:` block (its vehicles, at its sub-prefix), but its `keys:` are bound
  only where the mount holds `delegate.keys` (SH7), and its scene is drawn only by a host whose
  scene adapter draws mounted scenes (arigl's window and the other cvcGL windowed hosts);
  elsewhere its world runs undrawn. A repeated `load:`'s instances' scene windows are not listed in
  the Windows menu, and none of them can be in the main view. A node type that reads `app.world_clock()` itself rather than
  `cvc::scene_clock(app, its prefix)` times a mounted scene by the document's clock: cvcGL's
  water, weather, L-system, world, swarm and vehicle nodes look theirs up, and so does a
  `nav_swarm` node's own navigator (`scene_swarm.cpp`).
- **No DSL-visible future from the pycvc async layer.** Both `register_async_fn` and
  `register_async_coro` self-park; there is no gather/join to launch *N* Python async
  calls concurrently from one process (the net verbs' `-async` futures do offer this).
- **Documents in groups of their own gain nothing in the shipped hosts yet** (§2.5). `ari` and
  `arigl` drive one document each with `drain()`, and an arigl document stays on the frame's
  thread: its camera, touch, lighting, HUD and settings subscribers sit under its prefix and assume
  the render thread ([STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) 4.8). One more limit, for a
  host that makes several documents: `AppRuntime` has no way to mark a host verb as safe off the
  host thread, so a host that wants one registers its own provider as `any` (§9.1). Each
  `AppRuntime` binds its host verbs and functions into its own document's programs alone
  (`Runtime::add_program_intrinsics`), and the providers `register_action_intrinsics` adds are the
  app's, so a document never reaches another document's verbs.

---

## 12. Golden-image tests

`cvcgl_ari_golden` ([`cvcgl_ari_golden.cpp`](../src/cvcGL/test/cvcgl_ari_golden.cpp)) checks
what the ImGui/VTK backend actually draws (roadmap §16.6, phase 1). Every `.ari` in
[`src/cvcGL/test/golden/`](../src/cvcGL/test/golden/) is loaded through `AriRuntime`, rendered
offscreen at 960 x 720 with the overlay visible, and its frame is compared with the PNG of the
same name. The comparison code is
[`golden_util.h`](../src/cvcGL/test/golden_util.h), for reuse by other render tests.

A capture is made repeatable by:

- the UI font pinned to `golden/fonts/LiberationSans-Regular.ttf` (OFL; never a system font);
- UI scale 1, touch mode off, the show/hide button hidden, panels open;
- ImGui's frame delta pinned (`ImGuiOverlay::setFixedDeltaTime`);
- at least 4 frames at a fixed dt before the capture;
- where a custom node has work in flight (a request waiting, a job or a sliced task running, a
  result not drawn yet), more frames until it is done, then 4 more with none in flight so the
  windows show what it published. A node type says so through `RealizedScene::pending_work`, a
  probe per node (mesh_lab registers one: its skeleton, its colour jobs; contour_lab one: its
  tile). The skeleton and contour tiler goldens wait for their runs this way. A job the
  document's own program started (`(<op>-start ...)`, a sliced task with no node to probe) is
  work in flight too, while `cvc::sliced_jobs_running` counts it: the material_classes golden
  waits for its classifier so;
- where the document has work no node knows of (a DSL job it started with a `-start` form, a
  dataset it waits on first), the same, for as long as its own `golden.wait` key is `1`: it sets
  the key in `init:` and clears it in `on_tick:` once the result is shown. The volume_filters
  golden waits for its filter job this way;
- where the scene has `volren` nodes, more frames until each shows a finished raycast.

The test then renders one more frame and requires it to be identical, so a UI that is still
changing fails as unsettled rather than as a flaky mismatch.

To tell the UI from the rasterizer, each of the two frames is fingerprinted with what ImGui
handed GL: its draw lists (vertices, indices, commands, clip rects, texture ids) and every
texture's size and pixels. The settle line says whether the UI was the same both times, and
names the first differing pixel.

macOS CI's Apple Software Renderer sometimes draws the same UI two ways in a process's first
frames. It has only ever hit the first document. In 2026-10 it moved 8 pixels by 1 between
frames whose fingerprints were identical. So when the UI is identical and only pixels differ,
the later frame becomes the capture and the test renders another, up to 10 times, until two
frames agree exactly. The log says how many extra frames that took. A UI that changed fails at
once, as does a rasterizer that never settles.

**Comparing.** A pixel mismatches when a channel differs by more than 40. A document passes
while at most 0.002% of its pixels (13) mismatch. The goldens are made under Mesa llvmpipe, the
rasterizer of the Linux CI job (Xvfb + cvcpkg's `mesa`). These limits were measured:

- another Mesa version's llvmpipe and an NVIDIA GPU leave no pixel beyond 40;
- one step of a slider's value (64 to 65) leaves 144 pixels beyond 40, so it fails;
- a window moved down by one pixel leaves 12,167, so it fails.

A rasterizer that needs its own pictures gets platform goldens, `<name>.<variant>.png`. They are
used instead of `<name>.png` when present. The variant comes from `CVC_GOLDEN_VARIANT`, and
defaults to `macos` on Apple. Each comparison prints its largest channel difference and how many
pixels differ by more than 0 / 8 / 24 / 40, so a CI log shows a platform's spread even when it
passes.

Measured in CI (2026-10-20):

- Windows' llvmpipe (mesa-dist-win 26.1.7) is within 1 of the goldens everywhere.
- macOS CI renders with the Apple Software Renderer, which is deterministic but draws edges and
  shading a little differently. Against the llvmpipe goldens, windows, menus and grid had 3 to 6
  pixels beyond 40 (they pass), widgets had 40 and scene 467 (they fail).
- With the window chrome's close and maximize glyphs (2026-11-14), menus had 7 and windows 12
  (they pass) but grid 15 (it fails).
- The orthoslicer (2026-11-17) had 1,149 pixels beyond 40, all four macOS jobs the same to the
  byte (it fails). Its nearest-sampled slices' texel edges and the volren's edges land a pixel
  apart.
- The mesh and volume documents added from 2026-11-20 to 11-24 had 366 to 4,889 pixels beyond
  40, all four macOS jobs the same to the byte (they fail). They are contour_tiler, skeleton,
  molecule_skeleton, volren_views, volume_grid, volume_grid_quad, volume_grid_contours and
  volume_grid_segment. The skeleton strands, tiled contours, translucent surfaces and boxes draw
  their edges differently, and the volume grids' texel edges land a pixel apart. On
  volume_grid_quad the Probe tab's Min/Max text differs too: the bunny SDF's range is one float32
  ulp apart on the arm64 runner (`-26.27533721923828` against llvmpipe's `-26.275339126586914`).
- scene_windows (2026-11-27) had 759 pixels beyond 40, at the edges of the shapes and of the
  volren in its two windows.
- molecule (M0b's scene nodes on 1GRL) and molecule_view (4HVP, 2026-12-01) had 7,849 and 1,090
  pixels beyond 40, the release and debug jobs the same to the byte: the cartoon ribbons' and the
  impostor spheres' edges.
- material_classes (V11b, 2026-11-30) and volume_filters (V0, 2026-12-01) had 185 and 245 pixels
  beyond 40: the axial slice's texel edges, and the edges where the three slice planes cross.
  They merged without macOS goldens, so master's package-macos jobs failed on them until
  2026-12-04. Their goldens are the release jobs' frame. The debug job's material_classes is 19
  pixels apart, none beyond 23.
- protein_features (T5b on 1GRL, 2026-12-04) had 4,969 pixels beyond 40, the release-grpc and
  release-grpc-static jobs the same to the byte. Not only edges: on the arm64 runner PocketTunnel
  finds 30 pockets to llvmpipe's 29, the largest tunnel has 14 mouths to 13, and the shown features
  have 7,192 boundary facets to 7,188 (`pt.info.triangles`, not the blurred surface's triangles).
  The 20 helices and 2 sheets are the same.
- So `widgets`, `scene`, `grid`, `orthoslicer`, `view_stacking`, those eight, `scene_windows`,
  `molecule`, `molecule_view`, `material_classes`, `volume_filters` and `protein_features` have
  `<name>.macos.png` goldens, and macOS compares them against its own renderer.

To make or refresh a macOS golden, take `<name>.actual.png` from the failing macOS job's
`ari-golden-macOS-<lane>` artifact, look at it, and commit it as `<name>.macos.png`.

**On a failure** the test writes `<name>.actual.png` and `<name>.diff.png` to
`build/src/cvcGL/ari_golden/`. In the diff, mismatches are red (brighter = larger), differences
within the tolerance are dark blue, and the golden is a dim grey underneath. The log line gives
the count, the fraction and the bounding box of the mismatches. CI prints every document's
numbers in its "Ariadne golden-image numbers" step, pass or fail. When a job fails, CI uploads
that directory as the `ari-golden-<OS>-<lane>` artifact.

**Adding a test.**

1. Add `src/cvcGL/test/golden/<name>.ari`. Declare `meta.min_libcvc`. Fix every value with
   `init:` and place every window with `pos:`. A window with no `size:` fits its content
   (§5.8), which the pinned font keeps the same from run to run. The test requires a document to
   load without warnings.
2. If the picture needs input, such as an open menu or a tooltip, add a pointer script for
   `<name>` to `kCases` in the test: a move, press or release before a given frame, in ImGui
   pixels from the top left.
3. Write the golden under llvmpipe and look at it:

   ```bash
   CVC_UPDATE_GOLDEN=1 LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe DISPLAY=:99 \
     build/bin/cvcgl_ari_golden src/cvcGL/test/golden build/src/cvcGL/ari_golden <name>
   ```

   Run it under cvcpkg's `xvfb` and `mesa`, as CI does (`cvcpkg install xvfb mesa --prefix P`,
   start `P/bin/Xvfb :99`, and put `P/lib` on `LD_LIBRARY_PATH` if VTK's libglvnd is not in
   `P`). Writing `<name>.png` from any other renderer is refused. With `CVC_GOLDEN_VARIANT` set,
   the run writes that platform's golden instead.
4. Commit the `.ari` and the `.png` together. After a deliberate rendering change, regenerate
   the affected goldens the same way, and review the new pictures in the PR. A document with a
   `<name>.macos.png` needs that one refreshed too, from the macOS CI artifact (above).
5. Run it on macOS before it merges. Pull requests skip the macOS package lanes, the only CI
   jobs that run this test on macOS, so a new document's first macOS comparison would otherwise
   be master's run. Push the branch to `ci/full/<name>`. If its macOS jobs fail on the new
   document, commit the `<name>.macos.png` they upload. Every document with a 3D view (a mesh,
   lines, a volume) checked so far has needed one. The eight documents added from 2026-11-20 to
   11-24 merged without one, so master's macOS package lanes, and those of the v4.0.3 to v4.0.8
   tags, failed on them.

`cvcgl_shell_remote_golden` ([`cvcgl_shell_remote_golden.cpp`](../src/cvcGL/test/cvcgl_shell_remote_golden.cpp))
is one more golden with the same setup and tolerance, for a picture no `.ari` alone can make:
the real shell opens a signed archive from a localhost https server when the test clicks a link
in a feed with ImGui's pointer (ARIADNE_SHELL.md 4.12, SH15), and the opened application's
scene window is compared with `golden/shell_remote.png`, its work area only (its title carries
the server's port). It writes its `.actual` and `.diff` PNGs beside this test's, and refuses to
write a reference golden from anything but llvmpipe; `CVC_GOLDEN_VARIANT` works as here. macOS
compares with `golden/shell_remote.macos.png`, the package-macos jobs' own render (Apple Software
Renderer, 2026-12-02): against the llvmpipe golden it had 139 pixels beyond 40, all on the
silhouettes of the sun and the planets.

The test skips in a build without ImGui (`CVC_ENABLE_IMGUI`) or the YAML loader, without a GL
that rasterises, or where ImGui's GL backend cannot start on VTK's context (VTK's EGL fallback
with no X display). With `CVC_REQUIRE_RENDER=1`, as in the Linux CI job, each of those fails
instead. CI installs `imgui` from cvcpkg for this; before that, every CI build of cvcGL had the
ImGui overlay compiled as inert stubs.

**Gaps the goldens step around (2026-10-19):**

- The embedded schema rejects the `size: {hint, min, max}` map and `"50%"` strings that the
  loader accepts. (A `layout: {kind: horizontal}` row with no `col_widths` drew as one column in
  ImGui until 2026-10-30; it now draws its cells side by side, §5.8.)

---

*Cross-references:* [`STATE_API.md`](STATE_API.md),
[`STATE_EXEC_DEVELOPER_GUIDE.md`](STATE_EXEC_DEVELOPER_GUIDE.md),
[`APP_API.md`](APP_API.md), and the normative spec
[`roadmap/CVCGL-UI-DSL-ROADMAP.md`](roadmap/CVCGL-UI-DSL-ROADMAP.md).

---

## 13. Testing a document: `quit`, `assert` and `ari test`

Three pieces let a document test itself, and a CI job run those tests with no terminal.

**`(quit [code])`.** A host verb every stock host registers (`AppRuntime::register_quit()`:
`ari`, `arigl` in a window and with `--terminal`). It asks the host to close, with `code` (an
integer 0..255, default 0) as its exit status. `ari run`, `snapshot` and `check` and `arigl`'s
commands exit with that code. The first request's code stands, a later `(quit)` does not change
it, and the program that called it keeps running to its end. A code that is not an integer is a
`TypeError`, and one outside 0..255 a `ValueError`; neither closes anything. A menu item's
`on: quit` is the same request with code 0. `(quit 3)` in `init:` makes `ari check` exit 3,
since `check` runs `init:`. An `init:` that fails (an uncaught error, or a cap it ran into)
makes `ari check` and `arigl check` exit 1, or with its `(quit code)` if it quit with one first,
and say `its init: failed` after the error, as `arisrvx check --doc` does: the document does not
start as written. `snapshot` stops at the frame in which the document quit.

**`(assert cond [message [data]])`.** A state_exec builtin, in every lane that has the builtins
(not the read lane's reduced environment). It returns nil when `cond` is truthy and otherwise
raises an `AssertionError` (a subclass of `Exception`, not of `RuntimeError`) with the message
`assertion failed` or `assertion failed: <message>`, and `data` as its data. `try` catches it
like any exception. Uncaught, its report ends with the `(assert ...)` form that failed, from the
exception's traceback:

```
AssertionError: assertion failed: one and one (at (assert (= (+ 1 1) 3) "one and one"))
```

**The `tests:` block.** A map of test name to program, run by `ari test` and `arigl test` and
ignored by every other host:

```yaml
meta: {min_libcvc: 3.7.5}
init: |
  (state-set "query" "zlib")
root:
  - text: (state-get "query")
tests:
  reads_init: |
    (assert (= (state-get "query") "zlib") "init: ran first")
  fetches: |                            # a test may wait: (await), (sleep), a request
    (set r (http-get "http://127.0.0.1:8080/ping"))
    (assert (= (get-attr r "status") 200) (get-attr r "error"))
```

Each test runs as an `on:` action program would, chrooted to the document's prefix, with the
document's host verbs, functions (§6.6) and limits, save time. A running app gives a program 0.1 s
(`ariadne.limits.action_max_time`). Under `ari test` every program may run as long as the run's
`--timeout`, so a Debug build or a slow CI runner doesn't kill one that is merely slow, while the
step cap still stops a runaway. `--action-time S` sets it: `0.1` holds a document to what an app
allows, and `0` lifts it.

The step cap is an app's too: 5000 steps (`ariadne.limits.action_max_steps`, §7.4), which a
document cannot raise for its actions. A test that needs more (a long computation checked in one
go, where an app would spread it over its ticks) says so itself, with the map form of its entry:
its program in `run:` and its cap in `max_steps:` (a whole number, `0` for none):

```yaml
functions: |
  (defun basel (n)
    (set s 0.0)
    (for k (range 1 (+ n 1)) (set s (+ s (/ 1.0 (* k k)))))
    s)
tests:
  the_basel_sum:
    max_steps: 100000          # 2000 terms: more than an action's 5000 steps
    run: |
      (assert (< (math.abs (- (basel 2000) 1.6444)) 1e-3))
  ten_terms: (assert (< (math.abs (- (basel 10) 1.5498)) 1e-3))   # the run's cap
```

A test's own `max_steps:` replaces the run's cap for that test, a lower one too, so the other
tests are still held to an app's. `--max-steps N` sets the run's cap (every program the run
starts: its tests, actions and `init:`'s children), and `0` lifts it. Neither changes what an
application allows: a document that does as much in an `on:` action fails there as it would
have. The tests run one at a time, in document order, starting
after `init:` and the first frame, and each starts once the one before has ended. A test fails
when it raises an exception it doesn't catch, or is killed (a step or time cap, a syntax error).
The rest still run. The loader's free-head check (§5.7) covers test programs too, in a run of the
tests (`set_test_run`, which `ari test` and `arigl test` turn on), so a test that calls a function
the host lacks fails the load. A host that skips the block doesn't check what it calls: `ari
check` doesn't, nor does a relay serving rules whose tests run in a client.

**`ari test [flags] doc.ari...`.** Runs each document in turn, headless: a fresh app and state
tree per document, laid out each frame by the FTXUI backend at `--width` x `--height` (100 x 30)
as `snapshot` does, but never drawn. There is no input but what a test types and clicks itself
(scripted input, below). A document runs until the first of:

- it calls `(quit code)`, or a scripted test runs an `on: quit`;
- its `tests:` have all ended;
- `--frames N` frames have run (default: no limit);
- `--timeout S` seconds have passed (default 30), which is a failure.

A document with no `tests:` therefore ends with `(quit code)`, from `init:`, `on_tick:` or a
program it starts, or runs a fixed number of frames with `--frames`.

A document **fails** when:

- its load fails, or warns (an unknown widget, no `meta.min_libcvc`, a failed `init:`, a free
  head the host lacks, ...). An `optional: true` entry of its `requires:` (or a module's) that the
  host lacks is not a failure: the document said it copes, and `(has? NAME)` tells its programs.
  The report lists each one as a `note:` line under the document's;
- a program raises an exception nothing catches (an `assert` included) or is killed: an `on:`
  action, a resident (`on_tick:`, ...), or a read-lane expression that fails. The run stops at
  the first such warning;
- a test fails;
- it quits with a non-zero code, or quits before all its tests have ended;
- it times out.

The network is as `snapshot`'s (§10.3): off unless `--net`, `--net-allow`, `--net-policy` or
`--credential-store` turns it on. A test that makes a request waits for its reply as any program
does. A document run for `--frames N` with the network on waits after its frames, as `snapshot`
does, until its requests have come back (at most 10 s, or `--settle S`), and a warning in that
time fails it too.
`--prefix`, `--component-path` and `--image` work as for `snapshot`. A document has no command
line of its own under `ari test`: an `args:` block's arguments take their defaults. Flags go
before the first document.

`--mounted` runs each document as an application instead: the one entry of a shell document made
for the run, whose `mounts:` slot grants it what it would hold alone (every `delegate.*` and
`extend.*` token and `net.origin`, §5.7). Its tests run in its scope, once it has opened; a
refusal, or a warning its load posts (other than an optional requirement's), fails it. A document that passes both ways runs the same in
a shell as on its own (ARIADNE_SHELL.md 4.5, `src/ari/tests/grants_component.ari`).

The output is one line per document, then what failed, one line each, then its notes, and a
summary:

```
ok   tests/semver.ari (3 tests, 0.02 s)
ok   tests/globe.ari (5 tests, 0.31 s)
     note: optional requirement gl.scene (scene: blocks are realized (a scene adapter is present)) is not available on this host
FAIL tests/search.ari (4 tests, 0.11 s)
     test 'bad' failed: AssertionError: assertion failed: one and one (at (assert (= (+ 1 1) 3) "one and one"))
     test 'raises' failed: RuntimeError: boom (at (error "boom"))
FAIL tests/tick.ari (0.01 s)
     on_tick: resident [ari#2:ui.docs.ari#tick] failed: AssertionError: assertion failed (at (assert (= 1 2)))
ari test: 3 documents, 2 failed
```

Each failure line names its program: `test '<name>'`, `init:`, `on_tick:` (or another
resident's lane), or for an `on:` action its text in brackets at the end (§2.4). `--tap` prints
TAP version 13 instead: the plan, `ok N - doc # detail` or `not ok N - doc # detail`, and each
failure as a `# ` line and each note as a `# note: ` line, with no summary.

There is no skipped test. A test that needs what the host may lack checks `(has? NAME)` and
checks what it can without it, as the document's own programs do (the earth's tests read the
scene's matrices only `(if (has? "gl.scene") ...)`), and the notes say what the host lacked. The
report has a line per document, not per test, so a skip would only be a count, and a test the
host cannot run at all belongs in a run on a host that can (`arigl test`).

A document's own `(print ...)` output goes to stdout between the lines. `ari test` exits 0 when
every document passed, 1 when any failed, and 2 on a usage error.

**Stubbing host verbs: `cvc://testing/stubs.ari`.** A document's code calls host verbs that a test
cannot use as they are: `ari` has no relay for the room and chat verbs, and a test of what a
document does with a reply must choose the reply. A test plays such a verb with a function of its
name (§6.6), and the stub library, which it imports, does the rest: the function's body is
`(stub-call VERB ARGS)`, which records the call and answers what the test said.

```yaml
meta: { min_libcvc: 4.0.19 }
import: cvc://testing/stubs.ari
functions: |
  (defun http-get (&rest a) (stub-call "http-get" a))   ; (&rest a): all the arguments, a list
  (defun check-version ()
    (state-set "latest" (get-attr (http-get "https://example.org/version") "body")))
tests:
  reads_the_version: |
    (stub-reply "http-get" (dict "status" 200 "body" "4.0.19"))
    (check-version)
    (assert (= (state-get "latest") "4.0.19"))
    (assert (= (stub-count "http-get") 1))
    (assert (= (stub-last "http-get") (list "https://example.org/version")))
  offline: |
    (stub-raise "http-get" "network is off")
    (assert (= (try (check-version) (catch (RuntimeError e) (get-attr e "message")))
               "network is off"))
```

A function the document defines replaces a host verb of the same name in its programs, so the stub
plays the verb for every program of the document: its actions, its residents and its imported
components' functions, as well as its tests. What a stub answers, at each call, is the first of:

| set by | answer |
|---|---|
| `(stub-replies VERB LIST)` | `LIST`'s values, one per call, for the calls made after it is set |
| `(stub-raise VERB MESSAGE)` | a `RuntimeError` with `MESSAGE` |
| `(stub-reply VERB VALUE)` | `VALUE`, every call |
| `(stub-call-or VERB ARGS DEFAULT)` in place of `stub-call` | `DEFAULT`: a fake that answers from a model of its own |

and with none of them, `stub-call` raises a `RuntimeError` that says no reply is set.
`stub-reply` and `stub-raise` replace each other. A reply goes through `json-encode` (§10.4): it is
nil, a bool, a number, a string, a list or a dict, never bytes or a function. The calls are
recorded whatever the stub answers: `(stub-count VERB)` is how many there were, `(stub-calls VERB)`
their argument lists, oldest first (the last 100), and `(stub-last VERB)` the last one's, or nil.
An argument JSON cannot hold is recorded as its printed form. `(stub-reset VERB...)` forgets what
the verbs answer and were asked, and with no verb, every stub.

A document's programs are processes that share no values, so the stubs keep what they are told and
asked in the state tree, under `stubs.<verb>` below the program's prefix: a test, the document's
actions and its residents share it, and a call takes its number with `state-incr`, so two programs
that call at once each record their own. The library's forms count toward the calling program's
step cap (an action's is 5000, §2.2). Measured under `ari test`, a call costs about 110 steps when
the default answers it and 200 when a test set the reply; `stub-reply` costs about 140,
`stub-count` 60, and `stub-calls` 35 per call it returns, so a test that reads a full window of 100
spends most of its steps on it. The read lane (`bind:`, `visible_when:`) has no functions, so a stub
cannot play a verb a reactive expression calls.

**Only a test run imports it.** `stubs.ari` is a test-only library: its `meta:` says
`test_only: true`. `ari test` and `arigl test` import such a library; any other run (`ari run`,
`snapshot`, `check`, an app that loads the document) skips the import with a warning, its functions
and units with it, so a stub never plays a verb in an application. A repository's own fake can say
`test_only: true` too, and a test-only library may import another (`room.ari` imports
`stubs.ari`). A C++ test that loads a document to run its tests turns the same switch on
with `set_test_run(app, true)` ([`loader.h`](../inc/cvc/ariadne/loader.h)).

**The fake room: `cvc://testing/room.ari`.** The chat and roster verbs of §5.16 as stubs over a
room the test builds, with no relay. `(room-fake-message CH NAME TEXT)` posts NAME's message on a
channel (`""` the room, or a peer's pid), `(room-fake-held-from CH SEQ)` makes the client hold a
channel's messages from SEQ on (and with 0, the older page `chat-more` asked for arrives),
`(room-fake-dm PEER NAME)` makes a conversation, and `(room-fake-join ENTRY)`, `room-fake-leave`,
`(room-fake-bridge ENTRY)` and `room-fake-unbridge` fill the roster. The verbs answer from that
room, and each is a stub: `stub-reply` and the others replace the room's answer, as
`(stub-reply "room-bridged-rev" 7)` holds the bridged users' rev while the room changes.
`chat-post` and `chat-more` record every call (`(stub-last "chat-post")` is what the document
posted). The reads (`chat-rev`, `chat-info`, `chat-messages`, `chat-conversations`, `room-roster`,
`room-bridged-count`, `room-bridged-rev`), which a document calls every frame, record theirs only
once a test sets their answer or calls `(stub-watch VERB)`: unset, a read costs about 35 steps more
than the room's answer, where a recorded call costs about 85. A library of fakes of its own does the
same with `stub-at` and `stub-read-at` (see `stubs.ari`).
[`src/ari/tests/chat_component.ari`](../src/ari/tests/chat_component.ari) tests the chat and users
components on it, and [`src/ari/tests/stubs_library.ari`](../src/ari/tests/stubs_library.ari) tests
the library. Both libraries are installed beside the components (`share/libcvc/ariadne/testing`).

**`arigl test [flags] doc.ari...`.** The same run on the GL runtime, for a document whose tests
need its scene: a `volume_grid`'s segmentation, a `mesh_lab` or `fe_lab` request, a `contour_lab`
tile, a `volren` node, a `viewport` widget. Each document runs offscreen in a window of its own at
`--width` x `--height` (1024 x 768), as `arigl run` would run it, with no input: its scene
realized (`requires: gl.scene` holds), its nodes serviced and its ImGui widgets drawn every frame.
The frames move the camera and the scene clock by the wall time, as `run`'s do, and go on between
the steps of the document's programs, so a test can start a node's job and wait for its result:

```yaml
meta: {min_libcvc: 4.0.16}
requires: [gl.scene]
data:
  ball: ball.rawiv
  seeds: seeds.vgr
scene:
  nodes:
    - node: grid
      type: volume_grid
      source: { data: ball }
      points: { data: seeds }
tests:
  segments: |
    (set g "graphics.root.children.grid.grid.")
    (while (!= (state-get "data.ball.status") "ready") (sleep 0.02))
    (state-set (str-concat g "request") "segment")      ; held until the volume is there
    (while (or (!= (state-get (str-concat g "request")) "")
               (!= (state-get (str-concat g "busy")) "0"))
      (sleep 0.02))
    (assert (> (int (state-get (str-concat g "segment.info.labelled"))) 0)
            (state-get (str-concat g "status")))
```

What a test is, when a document fails, the flags (`--tap`, `--mounted`, `--timeout`, `--frames`,
`--action-time`, `--max-steps`, `--net`...) and the report are `ari test`'s: both hosts run a
document through [`host_test.h`](../inc/cvc/ariadne/host_test.h)'s `DocumentTest`, and the report's
summary names the host (`arigl test: 2 documents, 0 failed`). `--terminal`, `--png`, `--mp4` and
`--shell` are refused with `test`. A job that takes longer than 30 s wants a longer `--timeout`. The
released `arigl` package runs it, so an application that lives in its own repository (arirov in
transfix/volrover) tests its tools on the stock host; it needs a GL context, as `snapshot` does
(llvmpipe on a CI runner). `src/arigl/arigl_test_command_test.cpp` covers it.

**Registering a document's tests with ctest.** libcvc's build registers documents' `tests:`
blocks with [`CMake/AriDocumentTests.cmake`](../CMake/AriDocumentTests.cmake):

```cmake
ari_add_document_tests(GLOB tests/*.ari ../../examples/ariadne/documents/*.ari
                       EXCLUDE ../../examples/ariadne/documents/hls_surface.ari
                       ARGS --component-path "${CMAKE_CURRENT_SOURCE_DIR}/../cvc/ariadne")
```

adds a ctest for each document the patterns match that has a top-level `tests:` block. It runs
`<HOST> test <ARGS>... <document>` (`HOST` defaults to `ari`) and is named `<host>_<stem>`
(`ari_chat_component`), or as `PREFIX` or `NAME` say. Documents with no `tests:` are skipped, so
a pattern may take a whole directory, and a document given `tests:` later is registered at the
next build. `src/ari/CMakeLists.txt` registers `src/ari/tests/` and `examples/ariadne/documents/`
this way. A document whose tests run some other way names the tests that run it:
`ari_document_tests_cover(tests/call_client.ari BY arisrvx_room_call_grpc)` (a relay pair, a
gtest). One that should not run says why: `ari_document_tests_exclude(<document> REASON "...")`.

Configure checks that every `.ari` file git tracks with a top-level `tests:` is taken by one of
the three, and fails naming each one that isn't. Document coverage (below) is measured over what
the registered tests run, so a document left out would drop out of the figure unnoticed. The
check reads the calls from the `CMakeLists.txt` files instead of running them, so it gives the
same answer whatever the build includes; their paths are relative to the directory, or start
with `${CMAKE_CURRENT_SOURCE_DIR}`. `cmake -DARI_DOCUMENT_TESTS_CHECK_ROOT=. -P
CMake/AriDocumentTests.cmake` runs it without configuring, and the ctest
`ari_document_tests_check` runs it on fixtures.

**Scripted input: a test's keys and clicks.** A `tests:` case written as a list of steps instead
of a program is input. `ari test` plays its keys, text and pointer clicks through the terminal UI,
a step a frame, as a person at a terminal would. A test can open a menu, work a dialog, fire a
group's `on_click:` and read what the screen shows, with no terminal and no tmux
(`src/ari/tests/scripted_input.ari`):

```yaml
tests:
  by_keys:
    - wait: {text: "log: nothing yet"}  # until the screen shows it
    - key: F10                          # the menu bar's first menu opens, its first item lit
    - key: Return                       # which runs: the dialog opens
    - wait: {id: card}                  # until the widget with id: card is drawn
    - key: [Tab, Return]                # the card takes the focus; Return fires its on_click:
    - wait: (= (int (state-get "ui.cards")) 1)
  by_pointer:
    - click: file                       # a widget by its id: (the File menu's title)
    - click: {text: Open dialog}        # where the screen shows that text
    - click: card
    - click: name                       # an input_text, then type into it
    - type: Grace
    - key: Return
    - click: ok
    - wait: {gone: A card to click, timeout: 2}
    - run: (assert (= (state-get "ui.name") "Grace"))
```

Each step is a map of one key:

| Step | What it does |
|---|---|
| `key: NAME`, `key: [NAME, ...]` | presses each key, one a frame. A name is `Tab`, `Return` (`Enter`), `Escape` (`Esc`), `Backspace`, `Delete`, `Insert`, `Left`, `Right`, `Up`, `Down`, `Home`, `End`, `PageUp`, `PageDown`, `Menu`, `F1` to `F12`, `Space` or one character, after any of `Shift+`, `Ctrl+` (with a letter) and `Alt+`: `Shift+F10`, `Ctrl+S`, `Shift+Tab`. Case does not matter in a name |
| `type: TEXT` | types the text in one frame, as a paste arrives; a newline in it is Return, a tab Tab |
| `click: TARGET`, `click: {TARGET, button: B}` | presses and releases a button (`left`, the default, `middle` or `right`) on the target |
| `hover: TARGET` | moves the pointer there |
| `wheel: {at: TARGET, down: N}` (or `up: N`) | turns the wheel N notches there (one down when neither is given) |
| `wait: N`, `wait: {frames: N}` | lets N frames go by |
| `wait: (EXPR)`, `wait: {until: EXPR}` | until a read-lane expression (§4) is true |
| `wait: {text: TEXT}`, `{gone: TEXT}`, `{id: ID}` | until the screen shows TEXT, no longer shows it, or draws the widget whose `id:` is ID |
| `run: PROGRAM` | runs a program as a test does, and waits for it to end; one that raises fails the test |

A TARGET is a widget's `id:` (`click: ok`, or `{id: ok}`), `{text: TEXT}` (the first place the
screen shows it, row by row from the top; a click lands on its second cell, inside a label rather
than on its edge), or `{cell: [COLUMN, ROW]}` (or `[COLUMN, ROW]`, counted from 0 at the top
left). A widget's id stands for the first thing it draws: a button or field itself, a group's box,
a window's title bar, a menu's title in the bar, a menu item in an open menu. A context menu's
items have no id there: reach them by their text or by keys. A step with a target waits for it
first. A wait or a target gives up after `timeout:` seconds, in its map (`{id: ok, timeout: 2}`);
the default is 10. The run's `--timeout` still bounds the whole document.

Every event goes where a real terminal's does: into the FTXUI UI first (the focus, menus, fields,
buttons, a group's `on_click:`), and what the UI leaves to the document's `on_key:` and
`on_pointer:`, as `ari run` forwards it (`FtxuiBackend::deliver`, the same `route` its loop
calls). The steps run after each frame's drain and layout, so a step sees the screen as last laid
out, and what it did shows in the next frame. A wait that is met lets the next step go in the
same frame. `Ctrl+C` in a script is a key, not an interrupt. The case runs in its turn among the
document's tests, which share one state tree, so a later test sees what an earlier one typed.
Under `--mounted`, waits read the application's scope and `run:` runs in it. A script has no map
form, so no `max_steps:` of its own: its `run:` steps run under the run's cap (`--max-steps`).

A step that does not happen fails its test. The report gives the step (its number, and the step
as written; a `run:` step by its kind alone), why, and the screen as it was last laid out:

```
FAIL tests/counter.ari (1 test, 0.58 s)
     test 'never' failed at step 2, wait: {text: "count: 5", timeout: 0.5}: not on the screen after 0.5 s
     the screen:
     | count: 1
     | [ Add ]
     | Name: []
```

The other reasons are `still false`, `still on the screen`, `no widget with that id on the screen`
and, for a `run:` step, the program's exception. A document that times out during such a test
names the step it was at and shows the screen too. Under `--tap` each of those lines is a `# `
line. A step that does not parse (a misspelt key, a map of two steps) is a load warning, which
fails the document: `ari: tests: 'typo' step 1: 'Entr' is not a key (Tab, Return, Escape,
Shift+F10, Ctrl+S, a, ...) — ignored`. `arigl test` plays no scripted input yet: a test written as
steps fails there with `this host takes no scripted input`.

**`ari snapshot --input FILE`** plays the same steps (a YAML list, in FILE or, for `-`, on stdin)
after the document's first frames and any `--click`, and prints the frame after the last step,
once what the steps started has come back (as after a `--click`). A step that fails prints the
frame it failed on, then `ari snapshot: --input FILE: step N, ...: why` on stderr, and exits 1.
A script that cannot be read or does not parse exits 2 before any frame. `--input` is for
`snapshot` only: `ari test` takes its input from the `tests:` block.

**Document coverage: `--coverage DIR` and `ari coverage report`.** Any host's `--coverage DIR`
(`ari test`, `arigl test`, `snapshot`, `run` ...), or `CVC_ARI_COVERAGE=DIR` in its environment for
a host started some other way, measures which parts of the documents a run used. The variable is
read once per app, as its first document loads or its runtime is made; off, which is the
default, every hook is one null check, and a browser build never turns it on. Each app writes one
shard when it is destroyed: `DIR/<host>-<pid>-<seq>.json`, format `ari-coverage/1`, keyed by file, line, column and kind,
never by address. A sandboxed application in a process of its own (ARIADNE_SHELL_SH17.md) is
passed the variable and writes its own shard, its programs counted at the lines the shell
loaded them from. A shard has three layers:

- `parse`: each element the loader read (a block, a widget, an `include:`/`load:`/`mounts:` site,
  a scene node, a `use:`, a `data:` or `import:` entry, a `functions:` form, a key of a settings
  block such as `meta:`);
- `runtime`: what the run realized: a widget drawn past its `visible_when`, a window, menu or
  dialog opened, a context menu's items drawn as it opens, a mount opened, a scene node built
  (`arigl`), a `data:` entry's load ended (ready or failed); each `visible_when`, `enabled_when`
  and `disabled_when` seen truthy and seen falsy; and each document program (`init:`, an `on:`
  handler, a resident, a `tests:` case) started, ended ok, raised, killed (a cap, a syntax error)
  or parked at least once. A program is found by its text; text written in more than one place
  counts at each (`--strict` in the report counts it at none);
- `dsl`: what the state_exec code ran, where it is written: each code form (`hits`), each arm a
  decision took (`branch`, counters `0`, `1`, ...: `if`'s then and else, `and`/`or`'s deciding
  operand, `while`/`for`/`try`/`with-lock`'s), and each function called (`function`, `calls`, at
  its `defun` or `lambda`). `<-`, `<<-` and `ref` (and `@path`, at its `@`) are forms like any
  other; a place under `<-` (`(nth ...)`, `(get-attr ...)`, `(ref ...)`) is never run as itself,
  so it is no form, but its operands are. It counts every lane: the app's exec scheduler, each document's group
  with its action and spawn groups, `init:`, and the predicates' read lane. A program the runtime
  joins of several texts (its scope's `functions:` ahead of it, a resident's body inside its loop)
  is credited text by text, each where it is written; a form it built itself is anonymous (the
  shard's `anonymous` count), and one no program parsed (a list a program made and `eval`ed, a
  macro's expansion) is `unmapped`.

`ari coverage report --code-base FILE --shards DIR --lcov OUT.info [--summary OUT.md]
[--map FROM=TO]... [--strict] [--root DIR]` adds the shards up over a code base
(`tools/ari_coverage/code_base.txt`: `gate`, `report` and `exclude` lines of globs under the root)
and walks each of its files as the loader reads it, so a file no run loaded counts at 0 %. A line
is covered by the strongest rule for what starts on it: a realizable element (a widget, a site, a
scene node, a mount, a `data:` entry) when it was realized, else any element when it was read.
A line a DSL code form starts on is covered when the most any form on it ran is above 0; the
report finds those forms, each decision's arms and each function by parsing the document's DSL
text as a run does (`state_exec/coverage_report.h`), so a form never run counts at 0. The lcov has
`DA` for those lines, `BRDA` for each predicate's two arms and each DSL decision's arms (`-` for
a decision never reached), and `FN`/`FNDA` for each document program (by its key path) and each
DSL function (by its name; a name used twice in a file gets `@line:column`, as each `lambda`
does). The summary leads with the gated areas' document %, then parsed %, realized %, branches,
functions and programs by area and by file. Until a shard has the DSL layer, a DSL line gets no
`DA` and no DSL branch or function is listed: it is not measured, so neither covered nor
uncovered. `--map` rewrites the files the shards name (an installed path to the source tree's). `src/ari/ari_coverage_test.cpp` and `src/cvc/tests/ariadne_doc_coverage_test.cpp`
cover it.

State_exec scripts are measured the same way (ACV-3). `cvc exec -f SCRIPT.sx --coverage DIR`, or
`cvc exec` with `CVC_ARI_COVERAGE=DIR`, writes a shard of host `cvc` with the `dsl` layer alone,
each form keyed where the script has it (an `-e` expression is anonymous). The report takes a code
base's `.sx` files beside its `.ari` files, each parsed whole as `cvc exec` parses it, so a script
no run ran counts at 0 %; such a file has DSL lines, branches and functions only. `cvc coverage
report` is the same command as `ari coverage report`, for a tree with `cvc` and no `ari`.
`src/cvc-cli/cvc_coverage_test.cpp` covers it, with `lcov --summary` and `genhtml` reading the
output where they are installed (CI's coverage lane).

Each document test is a context of its own (ACV-8). While `ari test` (or `arigl test`) runs a
`tests:` case, from the frame its program starts in to the one it ends in, every lane's DSL hits
and the runtime layer's counts are credited to that test as well as to the totals. A scripted case
(above) is credited the same way from its first step to its last: what its keys and clicks set
off, its waits and its `run:` steps. Each `run:` step is a document program of its own in the
report (`tests.<case>[i].run`); a `wait:` expression is a predicate, never a program. The shard keeps
each test's part in its `tests` list (the document's file, the test's name and the same layers),
and a shard with no tests has no such list. The report then gives each file one lcov record under
`--test-name` for what ran outside every test, with every line, branch and function (at 0 what
nothing else ran), and one more per test that ran any of it, under `TN:<document>__<test>` (each
character but `[A-Za-z0-9_]` as `_`), with what that test ran alone. lcov adds a file's records
up, so every figure is as without tests, and `genhtml --show-details` lists the tests that ran each
line. A hit on another thread near the moment a test starts or ends can land on either side of
it. A sandboxed application's own process knows no tests, so what it runs is credited outside
them.

In libcvc's CI, `package-linux / libcvc-release` runs its tests with `CVC_ARI_COVERAGE` set
(the heavy suites of a push run aside). `tools/ari_coverage/ci_lane.sh report` then writes the
strict report: `ari-coverage.txt`, a plain-text table of the gated figure and each file's path,
area, lines covered of its lines and document % (the summary's figures, printed in the job's log),
the lcov, genhtml's pages and the Markdown summary, which also goes into the job's summary. All of
them are the artifact `ari-coverage-html`; no coverage service is involved (Joe, 2026-12-17: our
own tooling, not Codecov). `ci_lane.sh gate` fails the job when the gated document % is below
`ARI_COVERAGE_MIN`; while that is empty the lane only reports. The script holds no libcvc path, so another repository with
documents gets the same lane from the reusable workflow `.github/workflows/ari-coverage.yml`
(`workflow_call`): its test job runs its document tests as before with `CVC_ARI_COVERAGE` set
(any host from libcvc 4.0.19 on writes the shards) and uploads that directory as the artifact
`ari-coverage-shards` (several jobs: `ari-coverage-shards-<job>` each, all counted), and a job that `uses: transfix/libcvc/.github/workflows/ari-coverage.yml@master`
with its own `code-base:` installs a released `ari` and lcov from cvcpkg, runs `ci_lane.sh` over
the shards, and uploads the text report, the lcov and the pages; `min:` is its `ARI_COVERAGE_MIN`.
A repository whose CI runs no document test yet calls it alone with `allow-no-shards: true`
(`ci_lane.sh report --allow-empty`): the lane passes and reads 0 %, every file of its code base
listed at 0 %, until document tests write shards. Without it, a run with no shard fails.
The header of the workflow shows a caller, and `ari-coverage-selftest.yml` runs it on a few of
libcvc's own documents.

What only a real terminal shows is still tested by driving `ari run` in tmux, as
`src/ari/tests/run_in_tmux_test.sh` (transfix/libcvc#883) does: the escape sequences a terminal
sends for its keys and mouse, the tvision desktop (whose menus, dialogs and windows are its own),
and a screen's live size. File descriptors as state channels are on the agenda
(transfix/libcvc#894).

---

## 14. Validating a document: the `.ari` schema and `ari validate`

### 14.1 The schema

The `.ari` schema is a JSON Schema
([`src/cvc/ariadne/schema/ari.v1.schema.json`](../src/cvc/ariadne/schema/ari.v1.schema.json)):
every top-level block, every built-in widget type and scene node, and the keys and values each
takes, each described. It is the definition of a document's structure; where this guide and the
schema disagree, the schema (with the loader beside it) is right. Its other half, what each block
means and when it acts, is [`ARIADNE_SPEC.md`](ARIADNE_SPEC.md). The library carries it
compiled in (`cvc::ariadne::ari_schema_json()`; `ari schema` prints it), and an install puts it
at `share/libcvc/ariadne/schema/ari.v1.schema.json`, so an editor can check a document as it is
written. With the YAML language server (VS Code's YAML extension), a modeline does it:

```yaml
# yaml-language-server: $schema=../../src/cvc/ariadne/schema/ari.v1.schema.json
```

What the schema holds a document to:

- **Every map is closed.** A key it does not list is an error: a misspelt key (`bnd:`), a
  misspelt widget type (`slider_itn:`), a key on the wrong widget (a `commit:` on a button), a
  misspelt block (`widnows:`). Three things stay open: a key that starts with `x-`, anywhere,
  which is the author's or a tool's own; the own keys of a custom widget or scene node type the
  schema has no entry for (`type: gauge`), which are its handler's; and a top-level block an app
  registered (`register_ari_block`) or the document declares in `customs:`. The custom types
  libcvc bundles have their entries and are closed as the built-in ones are: cvcGL's scene node
  types (`type: water`, `type: generated_world`, ..., §5.4) as `n_<type>`, and its widget types
  (`type: viewport`, `type: stream_view`, ...) as `w_<type>`. A host gives its own types and
  blocks entries with `register_custom_schema` (§14.5).
- **Every value has its type**: a number where the loader reads one, one of the values an enum
  key takes (`commit: live | release`), a colour in one of the forms §5.26 lists, `[x, y, z]`
  for a position.
- **A widget's type is its first type key**, in the loader's order
  (`builtin_widget_types()`): a `progress:` with an `overlay:` caption is a progress. Two type
  keys that are not such a pair are an error: in `{button: Go, text: x}` the text wins, and the
  `button:` is an unknown key.
- **What it cannot see**: inside a program (`on:`, `init:`, `visible_when:`, ...) it checks
  only that it is text, and a `bind:` the same; the own keys of a custom type without an entry
  not at all. The loader and the runtime check the rest (a program that does not parse, a state
  key no one writes).

The schema is version 1, its file `ari.v1.schema.json`. A document says which version it is
written to with `meta: { schema: 1 }` (none written is 1); a build refuses to load one written to
a version it does not have (`kAriSchemaVersion`), as it does a too-new `min_libcvc` (§5.2),
since it cannot check it.

Flags take every spelling the loader reads (`true`/`false`, `yes`/`no`, `on`/`off`, `1`/`0`).
A value written in YAML as `1.5` is a number, and `"1.5"` too: the schema types scalars as the
loader reads them, not by their quotes.

### 14.2 When a document is checked

A build with the validator (json-schema-validator over nlohmann-json; `have_jsonschema()`,
`ari info`'s *json_schema*) checks every document it loads:

- the document itself, right after the `min_libcvc` gate (§5.2) and before anything else reads
  it. A document too new for this build is refused unchecked, since it may use keys this
  build's schema does not know;
- each library it `import:`s, and each fragment it `load:`s (after the mount's `args:`);
- each `include:` expansion, as a widget, after its args are substituted and its slots filled.
  A problem there is reported in the unit's own file and line, with the context
  `include <unit>`;
- each `use:` expansion, as a scene node: the prototype with its args filled in (and the using
  node's `type:`, when it gives one), once for each set of args. A problem there is reported at
  the prototype's line, with the context `use <prototype>`.

Each of these is checked down to `kMaxSchemaDepth` levels of YAML, 128 (§6.7). One that goes
deeper is not checked, and its one issue, at its first value past that depth, says so.

Each problem is a warning, `ari: schema: <file>:<line>:<column>: <context>: <pointer>:
<message>`, and a `SchemaIssue` in `LoadResult::schema_issues`. The load goes on: the loader is
lenient, and a host decides how strict to be. `ari test` fails a document that warns, so a
tested document is a valid one.

`validate_string(app, yaml)` and `validate_file(app, path)` check a document without loading
it: its structure, each of its own `units:` instantiated with the args it declares, and each of
its `prototypes:` likewise, as a node (a `{name}` token only an include site or a `use:` fills is
not checked). They resolve nothing.

A build without the validator checks nothing: `validate_*` say so (`checked` is false) and
loads report no schema issues. CI's libcvc lanes fail when their configure did not find it.

### 14.3 `ari validate`

```
ari validate [--structural-only] [--strict] [--json] doc.ari...
ari validate -              # a document on stdin
ari schema                  # print the schema
```

`ari validate` checks each document: its structure and units (`validate_file`), then a load
without running anything (no `init:`, no frame, no network), which checks what the load reaches
and lists the loader's own warnings. Each problem is a line of its own, file first, as a
compiler writes them:

```
doc.ari:11:5: /windows/0: unknown key 'closeable'
doc.ari:14:9: /windows/0/children/0: unknown key 'bnd'
doc.ari:16:13: /windows/0/children/0/hi: 'fast' is the wrong type here
doc.ari: warning: ari: slider_int 'Speed' has no bind: — it will not read or write state
```

- `--structural-only`: the document and its units alone, nothing resolved (no imports, no
  fragments): what an editor or a pre-commit hook wants.
- `--strict`: a loader warning fails the document too.
- `--json`: the findings as JSON, an entry a document with its schema issues (source, line,
  column, context, pointer, message), its load error and its warnings.

A load error the loader can place is reported there, as the schema's are. A document nested
deeper than the loader goes (§6.7) is one, at its first widget past the limit, which may be in a
library or a fragment:

```
deep.ari:514:9: error: a widget nested deeper than 256 levels, the most a document may (each
widget, include: and load: a level; docs/ARIADNE.md §6.7), with 128 include: and 0 load: on the way
```

In `--json` its place is `load_error_source`, `load_error_line` and `load_error_column`.

The load is the host's: `ari validate` checks against `ari`'s own registrations (its blocks,
the `cvc://` component library, `--component-path`). A document for arigl may name widget types
`ari` does not have (`viewport`); the load warns about them, and the document is still valid.
Their keys are checked all the same: the schema has the entries of the types libcvc bundles.
The exit code is 0 when every document is valid, 1 for a schema problem, 2 when a load fails
(or warns, with `--strict`) or on a usage error, 3 when the YAML does not parse, and 4 when this
`ari` was built without the validator.

### 14.4 Changing the schema

A key the loader reads goes in the schema in the same change: the test that every shipped
document is valid (`ariadne_schema_test`'s `EveryShippedDocumentIsValid`) fails until it does.
The schema keeps to what json-schema-validator implements (draft 7's keywords: no
`unevaluatedProperties`, no `prefixItems`, no assertion beside a `$ref`), which
`KeepsToWhatTheValidatorImplements` checks. A map whose every value has a schema (`keys:`,
`data:`, ...) says so with `patternProperties: {"^.*$": ...}`, never a schema-valued
`additionalProperties`: the validator reports an error in such a value as one message at the
map, with no pointer into the value. `additionalProperties` is only ever `false`, closing a map.
A widget type's schema, `w_<type>`, lists its own
keys and takes the shared ones by the one pattern every type carries
(`EveryWidgetTakesTheSharedKeys`); a new widget type also needs its link in `short_widget`, in
the loader's order, and its entry in `typed_widget` (`EveryBuiltinWidgetTypeHasItsSchema`).
A new top-level block also needs its entry in [`ARIADNE_SPEC.md`](ARIADNE_SPEC.md) §8, saying
what it means and when it acts (`AriSpec.EveryTopLevelBlockHasItsEntry`).

A custom type libcvc bundles has its entry in the same shape. A scene node type cvcGL registers
(`register_scene_node_type`) is `n_<type>`: its own keys, the shared ones by reference to
`node_custom` and by the one pattern of their names, and `x-`
(`EveryCustomTypeEntryIsDispatchedToAndTakesTheSharedKeys`), with its case in `node_typed`. A
bundled custom widget type is `w_<type>`, with its case in `custom_widget`. A new node type in
cvcGL without its entry fails `cvcgl_ariadne_schema`, and a new key on one fails
`EveryShippedDocumentIsValid` once a shipped document uses it, as a built-in's does.

### 14.5 Custom types' schemas

A host that adds a widget type, a scene node type, a top-level block or a data generator can
describe its keys too, so a mistake on it is found as one on a built-in is:

```cpp
namespace ari = cvc::ariadne;
ari::register_widget_type(app, "gauge", emit_gauge);
ari::register_custom_schema(app, ari::CustomSchemaKind::Widget, "gauge", R"({
  "description": "type: gauge: a dial that shows a state value.",
  "properties": {
    "bind": {"$ref": "#/$defs/string"},
    "max": {"type": "number", "description": "The value at full scale (default 1)."},
    "needle": {"$ref": "#/$defs/color"}
  }
})");
```

- **A widget or node type**: `properties` lists the type's own keys. The shared ones (a widget's
  `id:`, `title:`, `visible_when:`, ...; a node's `transform:`, `source:`, `material:`, ...) and
  `x-` keys are added, and the map is closed as a built-in type's is, unless the schema says
  `"additionalProperties": true`. A widget's `bind:`, `on:`, `children:`, `items:` and
  `context_menu:` are its own keys here: list the ones it takes. The schema may use the `.ari`
  schema's definitions (`#/$defs/flag`, `#/$defs/vec3`, `#/$defs/program`, ...) and keeps to its
  subset (§14.4).
- **A data generator** (`CustomSchemaKind::Generator`, `register_data_generator`): `properties`
  are the `params:` a `data:` entry with `generate: <name>` takes, with `x-` keys, closed as a
  type's are. The bundled ones have theirs (`p_generated_world`, `p_sdf`, `p_mesh`, which
  `data_generate` dispatches to); any other generator's params stay open.
- **A block**: the schema is the whole block's, used as it is; close its maps yourself.
- A schema for a type or generator libcvc bundles (`viewport`, `water`, `sdf`, ...) replaces the
  bundled entry: a host that replaces the handler, realizer or generator describes the keys its
  own one reads.
- It is the app's: another app's checks do not see it. The app's schema is compiled at its first
  check and again after each registration, so register at start-up, beside the type.
  `ari_schema_json(app)` is the schema the app checks with, its entries merged in: what to give
  an editor for that host's documents.
- `register_custom_schema` refuses, and says why, a schema that is not a JSON object, a
  `properties` that is not one, a name with a character other than a letter, digit, `_`, `-` or
  `.`, and a built-in type or block. A schema that parses but does not compile makes each of the
  app's checks report that the `.ari` schema does not compile, with the validator's reason. A
  build without the validator keeps the schema and checks nothing.

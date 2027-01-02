# Ariadne stdio: stdin, stdout, stderr, descriptors and OS programs

*Design and plan, 2026-12-19. Code was read at master 53886c791, and still held at da31fea7c the
same day; the revision for `tee:` and `proc-run` read master 7f36b8ddf. Line numbers are
53886c791's, and 7f36b8ddf's in that revision: implementers re-check each one before editing.
Nothing here was run, and where a claim rests on reading alone, it says so. Section 11 says how
the facts were gathered.*

*Joe answered its decisions on 2026-12-19 (section 8, last column): IO-Q1 to IO-Q16, then
`proc-run`'s IO-P1 to IO-P7 (8.1) and IO-P8 to IO-P10 (8.2). Two answers went past the
recommendations: a DSL `tee:` (IO-Q9, designed in 5.5.1) and an OS `proc-run` now (IO-Q15, 5.10).
Section 9 adds their phases. Nothing about `proc-run` is open. IO-0 is #1987 and #1988, and this
document is IO-0c. On 2026-12-24 Joe chose IO-Q14 (b): IO-1's scheduler part now, its codec part
after MC.9-MC.11. The scheduler part (`msg-close`, `capacity:` and `full:`, the parked sender,
`msg-stats`) is built ([ARIADNE.md](../ARIADNE.md) §8.3,
[`channel_flow.h`](../../inc/cvc/state/state_exec/channel_flow.h)); until the codec part, a move
refuses a process or family with channel state. IO-1b's first part, `tee:` on `channels:`, is
built too ([ARIADNE.md](../ARIADNE.md) §8.4, 5.5.1's last item); its second, copies on link holes,
waits for Joe. IO-2's core is built too: the binding
([`stdio_binding.h`](../../inc/cvc/state/state_exec/stdio_binding.h)), `spawn-opts` and
`spawn-isolated-opts` (IO-Q1 (a)), `(stdio)`, `print` and `eprint` through it, `read-line`, and the
scheduler-thread core of an edge ([`stdio_pump.h`](../../inc/cvc/state/state_exec/stdio_pump.h);
[ARIADNE.md](../ARIADNE.md) §8.5). Its open questions took the recommended defaults
(`stdio-defaults-2026-12-25`), which Joe may still change. The `cvc exec` and pycvc edges are
IO-2b and IO-2c. IO-3 gives a document's own processes their binding, 5.1's first bullet: IO-3a is
the edge's part, IO-3b `ari run --headless` and the full-screen rule ([ARIADNE.md](../ARIADNE.md)
§9.9), IO-3c the other hosts (arigl's window, §2.4; arisrv's log, §9.7; arix's Python, §9.6; ari's
page). The prior-art survey is
[ARIADNE_STDIO_CATALOGUE.md](ARIADNE_STDIO_CATALOGUE.md). The plan is tracked in the
`ariadne-stdio` workstream.*

## 0. What is asked

Joe, 2026-12-19:

> One thing that we should pin down on the roadmap is access to stderr, stdout and file
> descriptors in general. But in particular for stderr and stdout, can we use ariadne stream or
> message relay functionality so we can pipe in and out of the process and also internally pass
> these I/O streams to components and sub apps? We should scope this out.

Later in the same session: "try to lean on our existing API as much as possible for this".

The questions, then:

1. What a DSL program, a component and a sub-app can do with stdio and descriptors today.
2. Whether stdout, stderr and stdin can be Ariadne streams or relayed messages, so that a process
   pipes in and out, and so that it hands them to components and sub-apps: inheritance,
   redirection, capture, tee.
3. How descriptors in general (files, sockets) fit in later.
4. The constraints: the async stackless scheduler and MC migration, WASM guests under
   `poll(budget)`, back-pressure, EOF, Windows against POSIX (six systems: Linux, macOS, FreeBSD,
   OpenBSD, NetBSD and Haiku), and security, including what a relay's clients may reach.

## 1. The answer in one screen

- **Yes, and mostly with what exists.** The existing message channels can carry stdio:
  `msg-send`, `msg-recv` and `msg-pending`.
  - They are chrooted per document.
  - A mount grants them to a sub-app as a link hole.
  - Pending messages already migrate with a family (MC.6).
  - The state_exec developer guide already gives `(msg-send "console.stdout" ...)` as "the
    idiomatic way to implement print" (STATE_EXEC_DEVELOPER_GUIDE.md, "Host Receiving DSL
    Output").
- **What stdio would be.** A process's stdin, stdout and stderr become three channel names it
  inherits at spawn, as an Erlang process inherits its group leader.
  - Redirecting is pointing a name at another channel.
  - Handing stdio to a sub-app is the mount's existing `channels:` grant, written as a `stdio:` key
    shaped like Node's `stdio` option.
  - Capture is a receiver on the channel.
- **Three things the channels lack.** Each is borrowed from the relay byte streams
  (`room-stream-*`, ARIADNE.md §10.9), which already have all three:
  1. **an end (EOF):** a close with `done`/`error` codes;
  2. **flow control:** a capacity, and a writer that parks when the channel is full;
  3. **direction on a grant:** send-only or receive-only.
- **The host edge.** One new piece sits where the outermost document meets the OS: a reader
  thread from fd 0 and a writer thread to fds 1 and 2. A full-screen terminal UI owns the tty, so
  there the edge writes to the log instead.
- **Not chosen as the carrier: the media streams** (`stream-*`, `inc/cvc/ariadne/stream/`). They
  are fixed-size frames with no EOF and no back-pressure toward the producer: frames drop at the
  source. They suit cameras, not text.
- **Later, through the same names:** WASM guests' WASI fds 0-2, out-of-process sub-apps (SH17),
  and piping to another participant through the relay.
- **Tee (Joe: observers, and a DSL `tee:`).** A channel's declaration, or a name on `stdio:`, can
  list channels that each get a copy of every message.
  - The primary keeps its own reader and policy.
  - A copy is one hop. It parks the sender only if its channel is declared `wait` (5.5.1).
- **OS programs (Joe: `proc-run` now).** `(proc-run ...)` runs a program the host allows, its
  stdin, stdout and stderr on channels with the same values as a sub-app's `stdio:`.
  - It is off unless the host turns it on, as the network is. By default the host names
    programs with argument patterns; any program needs `--proc-allow-any`.
  - A sub-app gets it from its parent, a sandboxed document from the user on its sheet (run in
    the shell), and a relay's server document from arisrv's lines.
  - Relay clients' programs and WASM guests never get it (5.10, IO-9).
- **Descriptors in general** (files, sockets) come later. They will be capability handles bound to
  the same verbs, never fd numbers.
- **Two security gaps found while surveying** (section 2.11, F1 and F2). Both are worth fixing
  before any of this, as phase IO-0 (merged 2026-12-21: transfix/libcvc#1987, #1988):
  - Any document's `print` writes raw control characters to the user's terminal, under `ari`'s
    full-screen UI too, and a sandboxed remote document can do it.
  - A read-only channel grant is not enforced.

## 2. What exists

### 2.1 The DSL: one output verb, no input, no descriptors

- **`print` is the only output builtin.**
  - It is registered at `src/cvc/state/state_exec/builtins.cpp:1164` and implemented at 913-935.
  - It writes one line to `std::cout` under the C library's stdout lock (`write_print_line`,
    906-910; `stdout_lock`, 883-904). There is no lock on wasip1.
  - A compound argument is first rendered as a sliced data job (921-925).
  - There is **no sink or hook**: `execute_options` has no output field
    (`inc/cvc/state/state_exec/scheduler_base.h:52-100`).
  - The spec says it "writes one line to the host's standard output", and a string prints quoted
    (ARIADNE_SPEC.md §11, "Print").
- **No input of any kind.**
  - No DSL verb reads stdin, environment variables or files by path: no `read-line`, `getenv`,
    `read-file` or `load`. The searches are listed in section 11.
  - `stdlib.cpp` holds only string, bytes, math and collection functions.
- **No descriptor type.**
  - `value_t` (`types.h:183-186`) has nil, bool, int, float, string, symbol, list, closure, dict,
    native function, `data_object`, generator and bytes. It has no port, fd or stream type.
  - Native resources are held two ways:
    - string handles in host tables, each capped and released by a verb or at the scope's end:
      - `file:N`, `files.h:126-147`, 256 a host;
      - `ws:N`, `net_intrinsics.cpp`, 64;
      - `rs:<hex>`, the relay streams;
    - `document_scope` slots, which a document's teardown clears (`intrinsics.h:88-150`).
      `stream-open` uses these.
  - The sandbox process caps handles at 1024 (`kSandboxHandlesMax`, `sandbox_calls.h:44`).
- **The sandbox does not remove `print`.** A sandboxed program "keeps the DSL's own builtins and
  intrinsics" (`inc/cvc/ariadne/sandbox.h:10-11`). The read lane and a relay client's `room-run`
  programs do lack it: neither has it in `kReadLaneBuiltins` (`src/cvc/ariadne/ariadne.cpp:944-975`).

### 2.2 Where output goes today, host by host

| Host | A program's `print` | The host's own stdio |
|---|---|---|
| `cvc exec` | `std::cout`, then the result (`src/cvc-cli/main.cpp:3326-3458`) | plain |
| pycvc `Exec` | C++ `std::cout` (fd 1), not Python's `sys.stdout`: `pycvc_exec.cpp` routes nothing | Python's |
| `ari run` (FTXUI, tvision) | the same `std::cout` the full-screen UI draws frames to (`ftxui_backend.cpp:6153, 6221-6255`), so a print lands inside the screen; nothing redirects it (no `dup2`, `freopen` or `rdbuf` in `src/ari` or `src/cvc/ariadne`) | warnings go to `--log`, to stderr when stderr is not a terminal, or are held to the exit summary (`host_warnings.h:1-60`, ARIADNE.md §2.4) |
| `ari test`, `ari snapshot` | stdout, between the result lines (ARIADNE.md §13) | headless (`DocumentTest`, `src/ari/main.cpp:400-456`) |
| `ari` in a browser | xterm.js (`src/ari/web/ari-web.js:187-200`) | the page |
| `arix`, `ariglx` (Python) | as `ari` | Python's `sys.stdout` is the process's, the TUI's terminal; a `console: true` document installs per-thread streams that capture each cell up to 64 KiB, with `input()` at EOF (`src/ariadne_python/ariadne_console.py:8-21, 115-124`) |
| `arisrv --doc`, `arisrvx` | the relay's stdout, which journald collects | Python logging to stderr as `[arisrvx] ...` (`ariadne_server.py:2751-2760`) |
| `ari-sandbox` (SH17) | its fd 1, which is the log pipe | see 2.8 |
| WASM guests | WASI fd 1 and 2 take every byte and drop it; fd 0 is at its end (`src/ariadne_wasm/wasi_preview1.cpp:254-276`) | — |

- The exec console component shows each entry's value, not what the entry prints: the print goes
  to the host's stdout (`components/dev/exec_console.ari:21-24`). That is the plainest case for
  per-process capture.

### 2.3 Message channels (`msg-*`)

**Verbs** (ARIADNE_SPEC.md §11, "Messages and waiting"; `intrinsics.cpp:1900-1998`):

- `(msg-send ch payload [content-type])` sends text or bytes.
  - Receivers get `{status path content_type payload}`, with the payload's type kept.
  - The sender gets `{status path}`, or `{status "error" reason "ingress full"}` when the key's
    home, in another group, refuses it (S2-Q10).
- `(msg-recv ch)` **parks the process** (`park_on_channel`, 1988). It also takes an async call's
  future.
- `(msg-pending ch)` counts what is queued.

**Delivery** (`async_scheduler.cpp:1575-1612`):

- A message wakes every process parked on its key.
- With no receiver waiting, it queues on the key, at most `max_pending_messages` (1024).
- **A message past that is dropped and counted (`pending_dropped`).** There is no credit and no
  flow control.
- A post across threads goes through the ingress, capped at 65536 (`async_scheduler.h:393-397,
  610-619`).

**Two buses** (`intrinsics.cpp:1914-1957`):

- `msg-send` calls the state node's `sendMessage` with a hop budget of 64. This is the
  `state_message` bus: a cluster shard's `message_bus().subscribe(prefix, cb)` sees every
  message, and the transports carry it (the `Message` frame).
- It also delivers to the scheduler's receivers.
- The developer guide's print pattern uses the first bus: a C++ host subscribes to `console` and
  collects `console.stdout` and `console.stderr`.

**Scoping** (ARIADNE.md §8):

- `name` resolves to `<root>.channels.<name>`.
- A name containing `#` is a runtime channel (tick, key, pointer, async replies).
- A leading `/` is app-global, and only for a channel declared `global: true`.
- A `channels:` block is declared, and both a load-time lint and a runtime backstop check it
  (`loader.cpp:7154`, `intrinsics.cpp:1873-1898`).

**Grants:**

- A `load:`'s `channels:` grant (`local: parent` or `{to, mode}`) lowers to a transparent link at
  `channels.<local>` (`loader.cpp:4707-4730`).
- `resolve_channel` follows that link's target string (`intrinsics.cpp:1844-1865`).
- `mounts:` entries have no `channels:` or `link:` fields (ARIADNE.md §6.8).

**Residents:** `on_tick`, `on_key`, `on_pointer` and `on_signal` are loops around
`(msg-recv "<chan>")` (ARIADNE.md §2.3). Channels are the runtime's own event path, not a side
feature.

### 2.4 Relay byte streams (`room-stream-*`)

ARIADNE.md §10.9; RELAY_STREAMS.md §1; `room_streams.h`.

- **What it is:** a one-way byte stream from one participant to another, through the relay.
- **Handle:** `"rs:<32 hex>"`.
- **Credit:** the receiver grants a window, 1 MiB by default.
- **Sending:** `room-stream-send` returns the bytes it took, 0 when the window is full, and the
  sender parks in `room-stream-writable`.
- **Reading:** `room-stream-read` parks until bytes come. It returns nil after a `done` end and
  raises after any other end (`refused`, `flow`, `gone`, `limit`, `error`).
- **Status:** `room-stream-status` gives credit, `unsent` and the end code.
- **Files:** `room-stream-file-send` sends a picked file's range without the program holding the
  bytes.
- **Limits:** 8 streams each way, 256 KiB chunks, a 4 MiB window, 16 MiB queued per connection.
- **Encryption:** end-to-end where both hosts have device keys.
- **Not local:** it works only through a relay, addressed by participant id.
- **The same shape again:** RG8 plans channels and streams between residents, with a window of 8
  chunks and a send into a full window refused (ARIADNE_RESIDENT_GUESTS.md §9a).

### 2.5 Media streams (`stream-*`)

`inc/cvc/ariadne/stream/`; STREAMING.md.

- **Frames:** fixed-size bytes with a format: video, PCM or sensor (`frame.h:19-79`,
  `stream.h:67, 89-91`).
- **Fan-out:** a `stream_channel` fans out to N subscribers (`stream_channel.h:25-121`).
  - `latest` mode keeps one slot.
  - `ring` mode drops the oldest.
- **Producer:** `frame_pool::acquire` never blocks; when it fails, the frame drops at the source
  and is counted (`frame_pool.h:31-69`).
- **Ends:** there is no end-of-stream event. Only `live` and `closed` are posted
  (`stream.cpp:142, 298`).
- **Ownership:** streams belong to the opening document's scope, and quit or unmount closes them
  (`close_scope_streams`, `stream_intrinsics.h:131-139`, from SH17d-7c).
- **The DSL's reach:** it opens, inspects and closes a stream, and sees its `seq`/`evt` events
  through `msg-recv`. No DSL verb reads or writes frames.

### 2.6 The process model

`inc/cvc/state/state_exec/process.h:116-360`.

**The record:**

- pid, name, status, priority, uid, gid, root_path (the chroot), owner;
- the evaluator state, whose `global_env` is the process's environment;
- its waits (`recv_path`, `recv_seq`, `recv_deadline`, `wake_time`);
- signal and watch handlers, `parent_pid`, `keep_alive`, `account`, `rebind`, `on_end`.

**No stdio, fd or stream field.** No mailbox is used either: `inbox` is unused (THREADED td 4.20),
and messages wait in the scheduler, keyed by channel.

**Spawn** (`intrinsics.cpp:989-1054`; `async_scheduler.cpp:548-586`):

- The child gets identity, owner, chroot, priority and the parent's account.
- Through `spawn_context` (`intrinsics.h:262-282`) it also gets the environment, `keep_alive`, the
  channel policy and `document`.
- It does not get gid, limits or signal handlers.
- `fork` copies limits, handlers and scopes.
- `spawn-isolated` exchanges values "only by messages and through the state tree".

**No join:** a child reports by message (THREADED 3854).

**Parking and waking:**

- An async native call replies on a `<name>.async#...` channel, and the caller parks on it
  (`async_host.cpp:564-582`).
- A wake comes through `wake_notifier`, and a driver waits in `wait_for_work`
  (`async_scheduler.h:312-321, 637`).

**Budget:**

- `slice_steps` is the steps per pick.
- `exec_group::pump(pump_budget{steps, seconds})` runs a group.
- Guests run under `Call::poll(gas)`, which ends `done`, `sliced`, `waiting` or `trapped`
  (`guest_runtime.h:110-127`); an async import parks through `PendingImport`.
- No function named `poll(budget)` exists yet. It is the contract W-1 unifies (state-exec-lang
  D11).

**`(ps)` and `(inspect)` rows** (`intrinsics.cpp:1445-1618`):

- `waiting_on` is `msg <channel>`, `lock`, `sleep` or `frame`.
- No row shows a handle, stream or fd.

### 2.7 Migration

**Group moves** (Stage 3) are pointer moves. `move_refusal` (`async_scheduler.h:110-131`) refuses:

- an async call in flight;
- data work;
- watches;
- a lock wait;
- `on_complete`;
- a shared account or a shared object.

Ariadne's children are not movable, because their natives capture the host.

**Snapshots** (Stage M, `state_value_codec.h:97-139`):

- What a snapshot carries:
  - the process's park state (MC.3);
  - a family's pending messages on channel keys (MC.6).
- What it leaves out or refuses:
  - Natives are not written; the host rebuilds the environment on restore (`restore_env`).
  - A family with a call in flight, data work, a lock, or an object shared with an outsider is
    refused (`family_check`).

**Host resources never travel.** Natives, `keep_alive` and `document_scope` all stay with the
host that made them. The code says nothing about descriptors.

**SH17f** (moving a running application into its own process) forwards only `kill` for a moved pid
(ARIADNE_SHELL_SH17.md 5.6).

**MC.9-MC.11** are approved and next in state-exec-perf, after S2c (merged 2026-12-18). They are
SM2.md's PRs C, D and E:

- the coordinator's migrate with pending messages and "moved to" forwarding;
- locks L7;
- the FM and MG tests.

They edit `state_value_codec.*`, `async_scheduler.cpp` and `exec_coordinator.*`.

### 2.8 Sandbox processes (SH17)

**Launch on Windows** (`sandbox_process.cpp:955-1090`):

- Three pipes and a NUL handle, inherited only through `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`.
- `STARTF_USESTDHANDLES`: stdin is NUL; stdout and stderr are the log pipe.
- `DETACHED_PROCESS`; a job with `KILL_ON_JOB_CLOSE`.
- The lockdown token when confined (SH17e-1).

**Launch on POSIX** (1200-1339):

- A socketpair, a log pipe and `/dev/null`, all close-on-exec.
- `fork` and `execve`, then `dup2`: /dev/null to 0, the log to 1 and 2, the socket to 3.
- `close_range(4, ...)` on Linux (a loop elsewhere), a fresh session, `PR_SET_PDEATHSIG` on Linux.

**The log pipe:**

- A logger thread splits lines (4096 bytes at most) and keeps 100 a second (`log_rate`). It
  counts the rest as dropped, and holds the last 200 (`log_lines`) (`sandbox_process.h:172-173,
  256-258`; `.cpp:399-415, 1481-1515`).
- A sandboxed program's `print` lands there, and so does `av_log`.
- `SandboxProcess::log()` has no caller outside tests: see F3.

**The wire** (`state_transport_pipe.h`):

- A 4-byte length, then a protobuf `Frame` of at most 4 MiB.
- Control messages run on `@sandbox.<kind>`.
- More than 4 MiB queued kills the process.
- Credit exists only for players: 6 pictures and 1 s of sound.

**Messages across the pipe:**

- The shell can post into the child: the `post` kind, used by SH17f to forward messages sent on a
  moved family's keys (`sandbox_programs.cpp:806-823`).
- I found no route back. A sandboxed program's `msg-send` stays in its own process. It reaches the
  shell only through state it writes and calls through the call gate.

**The call gate:** 32 calls in flight, 100 a second, 64 KiB arguments, 8 WebSockets
(`sandbox_calls.h`).

**Confinement** (SH17 4.7, 5.7):

- Once confined, the child may only read and write its pipes, allocate, make threads and read the
  clock. On Linux, `RLIMIT_NOFILE` is 16.
- Only Windows is built (SH17e-1, transfix/libcvc#1942). Linux (#1943) and macOS are open.

**The terminal:** a child's output never reaches it, and a Ctrl-C reaches the shell alone (SH17
4.12).

### 2.9 Components and sub-apps

**Components** (`include:` and `import:`, the shipped `cvc://components/...` library) share the
including document's scope (ARIADNE.md §6.1-6.2, §6.5). Whatever stdio a document has, its
components have.

**Sub-apps** are isolated modules:

- `load:` mounts one at `includes.<as>` (§6.3).
- `mounts:` mounts one on demand (§6.8).
- Either is an application when it has a menubar (§5.25).

**What a parent gives a sub-app:**

- `link:` holes for state (`ro` or `rw`; ARIADNE_SPEC.md §7.3);
- `channels:` grants;
- `functions:` grants;
- `grants:` tokens, such as `delegate.keys`, `delegate.pointer` and `{delegate.signals: [...]}`;
- `argv:`, the module's own command line (§5.6).

The rule for raw input is the one stdin needs: "Raw input and signals belong to the document, not
to whatever it mounts" (§6.3). A module gets keys only through `delegate.keys`. A module's
command line "needs no grant: the parent chooses what to pass".

**UI for text:**

- `text_view:` is a following log view.
- `message_input:` is a field that sends.

Together they make a console (§5.15). `components/dev/` has `exec_console` and `py_console`.

### 2.10 Programs the OS runs

No DSL verb starts an OS process. The launchers in libcvc are:

- the sandbox launcher;
- `cvc::process::spawn_detached` (`src/cvc/core/process.cpp:127-156`), which inherits no handles
  and is called only by arigl's Demos gallery;
- `cvc::net::open_url` (`open-url`, http(s) only, allowlisted, once a second);
- cvcMedia's `ffmpeg` writer, which only the CLI reaches (`arigl snapshot --mp4`).

### 2.11 Found while surveying

Each was found by reading only; none has been run.

**F1. A document can write terminal control sequences to the user's screen.**

- How:
  - `print` renders a string between quotes with its characters raw (`data_job.cpp:132-135`).
  - String literals take `\xNN` and `\uXXXX` (STATE_EXEC_GRAMMAR.md), so a document can print
    ESC, BEL and the C1 controls.
  - Under `ari run`, `print` writes to the same `std::cout` as the full-screen UI.
  - The SH12 sandbox leaves `print` in place, so a `remote:` document running in process can do
    it. That is the default where the platform can't confine a process; where it can,
    `processes.own` defaults to `confined` (#2019), and the document runs in its own.
- What it gives an attacker:
  - corrupting the screen;
  - terminal title changes;
  - OSC 8 links;
  - an OSC 52 write to the clipboard, where the terminal allows it.
- Out of process (SH17) the line goes to the log ring instead.
- Unverified: which terminals this repository's users run, and what each honours.

**F2. A read-only channel grant is not enforced.**

- The loader parses `{to, mode: ro}` into `writable = false` (`loader.cpp:4719-4724`).
- `resolve_channel` follows any transparent link and never reads it (`intrinsics.cpp:1844-1865`).
- So a module granted a parent's channel `ro` can still `msg-send` on it. That probably also
  means it can take messages meant for the parent, because a receive consumes the message.
- Unverified: whether anything else stops it. Confirm with a test first.

**F3. The SH17 child's log has no reader.**

- `SandboxProcess::log()` and `log_dropped()` are called only by tests.
- ARIADNE.md §6.8 says a sandboxed application's stdout and stderr "go to its own log in the
  shell", but no view shows them.
- Two small stale details as well: `sandbox_process.h:18-19` and SH17 5.1 still say
  `CREATE_NO_WINDOW`, where 5.7 explains the switch to `DETACHED_PROCESS`.

**F4. The exec console cannot show what an entry prints.** This is section 2.2's last bullet. It is
a gap, not a bug.

## 3. Requirements

- **R1. Pipe through a document.** `producer | ari run --headless filter.ari | consumer`, and
  `cvc exec script.lisp < in > out`, work on Windows and the six POSIX systems of 6.5 (tested
  on Linux, macOS and Windows).
  - Bytes pass through unchanged.
  - The end of input reaches the program as an end, not a hang.
- **R2. Hand stdio to sub-apps and processes.** Each of these works with the same few verbs:
  - inherit;
  - redirect to a channel the parent reads;
  - capture into a view;
  - discard;
  - send to two places (tee).
- **R3. Bounded.** No writer can grow a queue without bound.
  - A slow reader slows its writer.
  - Where a writer must never wait (errors from untrusted code), the excess drops and is
    counted.
- **R4. Survives migration.** A process that moves (group, family snapshot, SH17f, MC.9)
  keeps writing to the same place.
- **R5. Same in guests.** A WASM guest's WASI fds 0-2 reach the same endpoints, within its
  `poll(budget)` step.
- **R6. Confined.** A sub-app, a sandboxed document, a guest or a relay client reaches only the
  stdio it was handed.
  - No terminal control sequences from anyone but the trusted outermost document.
  - No fd numbers in the DSL, ever.
- **R7. No change for existing documents.** A document that does nothing new produces the
  same bytes on the same fds as today (except where F1's fix changes it on a terminal).
- **R8. Cheap when unused.** The `msg-send` and `msg-recv` paths of undeclared channels are
  unchanged, measured by A/B.

## 4. Options for the carrier

| | A. Message channels (`msg-*`), extended | B. Byte streams (`room-stream-*` verbs on a local transport) | C. Media streams (`stream-*`) | D. A new port or fd type |
|---|---|---|---|---|
| Exists today | verbs, parking receive, chroot, grants, lint, a C++ subscriber bus, migration of pending messages (MC.6) | verbs, handles, credit, writable-wait, `done`/error ends, status; relay only | fan-out, scope ownership, caps; frames only | nothing |
| EOF | **new**: close | yes | no | new |
| Back-pressure | **new**: capacity and a parked sender (today it drops past 1024) | yes, credit | no (drops at the source) | new |
| Names or handles | names, resolved per scope: they migrate | handles in a host table: they don't move without that table | handles | handles |
| Handing to a sub-app | existing `channels:` grant | new | new | new |
| Unit | a message (text or bytes) | bytes | a fixed-size frame | bytes |
| Fits WASI | as a stream of chunks | yes | no | yes |
| New API | 3 small additions (section 5.3) | a local transport, and new verbs or a second meaning for `room-stream-*` | a byte codec, EOF, back-pressure, verbs | all of it |

**Recommendation: A, borrowing B's semantics.**

- A's names are what Ariadne already uses to cross scopes and processes. They migrate, the
  loader and lint already know them, and the runtime's own residents are built on them.
- B has exactly what A lacks: an end and credit. The additions to A take B's codes and B's
  writable-wait shape, so the two read alike.
- A channel can later be bridged to a room stream (phase IO-7).
- C is wrong for text: fixed frames, no end, frames dropped under load.
- D is the most new API for the least reuse.

## 5. The design (recommended)

### 5.1 Three names per process

- **The names.** Each process has a binding for `stdin`, `stdout` and `stderr`: three channel
  keys, already resolved.
  - A host-made process (`init:`, an action, a resident) is bound to its document's channels:
    `<root>.channels.stdin`, `.stdout` and `.stderr`.
  - So by default a document's processes share their document's stdio, as threads of one Unix
    process share fds 0-2.
- **Inheritance.** `spawn`, `spawn-isolated` and `fork` copy the parent's binding.
  - A spawn option overrides it, per name: `stdout` pointing at another channel, or at `null`.
    Its form is IO-2's to settle: an options dict, as `room-run-opts` takes, or a `spawn-opts`
    verb.
  - The binding sits beside the identity fields that `child_options` already copies
    (`intrinsics.cpp:989-1054`). It is a value of the process, so it travels with it (R4).
- **Why per process, not only per document.** The exec console's case needs it: entry N's prints
  go to entry N's scrollback while the document's go elsewhere. This is Erlang's group leader
  (catalogue §4).
- **`(stdio)`** returns the binding as a dict, for a program that passes it on.

### 5.2 Writing and reading

- **`print`** goes to the process's `stdout` binding instead of `std::cout`.
  - At the top the host edge writes it to fd 1 unchanged, so `cvc exec` and `ari test` print the
    same bytes (R7).
  - It keeps its printed forms: a string prints quoted, so `print` stays the debugging print.
- **`(msg-send "stdout" text)`** writes raw text or bytes. It is what a filter uses.
  - `"stdout"` resolves through the binding first, then the usual chroot.
  - `stdin`, `stdout` and `stderr` become reserved channel names. No `.ari` document or DSL text
    on master sends or declares a channel by those names (checked with `git grep`).
- **Two small conveniences**, if Joe wants them (IO-Q3):
  - `(eprint x ...)`: `print` to `stderr`;
  - `(read-line)`: `msg-recv` on `stdin`, giving the payload, or nil at a `done` end.
  - Everything else is the existing `msg-*`.
- **Framing.**
  - A message is a chunk: a string (UTF-8) or bytes. The edge writes strings and bytes as they
    are.
  - From the OS, stdin arrives as lines by default. Each message keeps its `\n`, so the bytes
    rejoin exactly.
  - `stdio: {stdin: bytes}` asks for chunks instead, 64 KiB at most.
  - `content_type` says which: `text/plain` or `application/octet-stream`. Both exist today.

### 5.3 What channels gain (the only new mechanism)

Each of the three is opt-in per channel. A channel that uses none behaves exactly as today (R8).

**1. An end.**

- `(msg-close ch [code [reason]])`, with `room-stream-close`'s codes.
- A receiver drains what was queued.
- After a `done` close, `msg-recv` gives nil. After any other code it raises, with `code` and
  `reason`, as `room-stream-read` does.
- A close wakes every process parked on the key.
- A send to a closed channel gives `{status "error" reason "closed"}`. That is EPIPE. Nothing in
  the DSL is a signal.
- Closing a channel for writing and keeping it for reading is not needed, because every channel
  is one way by use.

**2. A capacity and a policy**, declared in the existing `channels:` block:

```yaml
channels:
  - {channel: stdout, capacity: 64KiB, full: wait}   # a pipe
  - {channel: stderr, capacity: 64KiB, full: drop}   # a log: drop and count
  - {channel: jobs, capacity: 256, full: refuse}     # messages, counted; a send returns full
```

- `wait`: a sender parks, as `room-stream-writable` waits, until a receive makes room or the
  channel closes. Its `ps` row shows `waiting_on` as `send <channel>`.
- `refuse`: the send returns `{status "error" reason "full"}`, the shape "ingress full" already
  has.
- `drop`: today's rule, with the cap and a count readable from `(msg-stats ch)`.
- The defaults for the three stdio names:
  - `stdin` and `stdout`: `wait`, 64 KiB.
  - `stderr`: `drop`, 64 KiB. Errors from untrusted code must never stall it, as with journald
    (catalogue §11).
- Undeclared channels keep 1024 messages and `drop`.

**3. Direction on a grant.**

- A grant gains `mode: send` and `mode: recv`.
- Today's `ro` means `recv` and `rw` means both. F2's fix makes `ro` true first.
- A sub-app gets `stdout` and `stderr` as `send`, and `stdin` as `recv`. A module handed the
  parent's stdout can't read what the parent writes.

**4. The sender's scope, on channels with a policy.**

- The runtime adds the sending process's scope to the envelope, beside `status` and `path`. The
  text can't set it.
- The edge uses it to label lines (S10) and to decide what is escaped (S3).
- Channels without a policy keep today's envelope.
- **Built in IO-3a**, as the envelope's `scope`. `stdio_edge_sink` compares it with the outermost
  document's scope: that document's own text goes out as it is (raw toward a terminal only with
  the raw option), and any other's is split, labelled and escaped. A message with no scope (a
  host's post) is treated as another document's. A mount's own keys are always labelled, whatever
  scope a message there claims.

### 5.4 The host edge: where channels meet the OS

Only the outermost document's (or `cvc exec`'s script's) three channels touch OS descriptors.

| Host | stdin (fd 0) | stdout, stderr (fds 1, 2) |
|---|---|---|
| `cvc exec` | read on a thread into `stdin`, lines by default, closed `done` at EOF | written by a thread, in order; a write that fails (EPIPE, a closed pipe) closes the channel `gone` |
| pycvc `Exec` | nothing by default; `Exec.run(..., stdin=iterable)` feeds it | `sys.stdout` and `sys.stderr` by default, or a callback: fixes print going to C++'s `std::cout` under Python |
| `ari run --headless` (new: `DocumentTest`'s loop without tests) | as `cvc exec` | as `cvc exec` |
| `ari run`, `arigl --terminal`, `arix` (full-screen UI owns the tty) | nothing. FTXUI and tvision read their input from fd 0 and draw to fd 1, tty or not, so both belong to the UI; piping needs `--headless` | **stdout is never written to fd 1.** Its lines go to the run's log and to a console view if the document has one, and the exit summary says how many, as warnings do now (host_warnings). stderr is written to fd 2 when fd 2 is not a terminal (`ari run doc.ari 2>err.txt`), as warnings already are |
| `arigl` (a window) | as `cvc exec` when fd 0 is not a tty | written |
| `arisrv --doc`, `arisrvx` | nothing | the relay's log, each line labelled with its document (and, for a guest, its module) |
| Browser builds | the page's input, if it has any | xterm.js or the console |
| `ari-sandbox` | its OS stdio stays the log pipe (2.8); its DSL stdio is section 5.6 | |

- **Threads, not non-blocking fds.** Setting `O_NONBLOCK` on an inherited tty changes it for the
  user's shell too, and Windows can't wait on anonymous pipes with sockets. So the edge reads and
  writes on threads of its own and posts to the scheduler (`post_message`, the ingress), as
  SH17a's logger does.
- **The edge is the only reader of `stdout` at the top.** A program that wants to capture its own
  output rebinds a process or a mount. It doesn't race the edge.
- **Built in IO-3b** ([ARIADNE.md](../ARIADNE.md) §9.9): `--headless` is a flag of `ari run`, not a
  command. The runtime binds each scope's programs as they start and empties the scope's channels
  into the host's sink at the drain (`Runtime::set_stdio`), so the two full-screen hosts and the
  headless one differ only in the sink. `print`'s capture (`PrintQueue`, `take_print_lines`) is
  gone: a flood waits for the drain rather than losing its oldest lines.
- **Built in IO-3c**, the other hosts, each a sink of `Runtime::set_stdio`:
  - `arigl`'s window has an edge of its own, before the document loads. It never sends raw bytes to
    a terminal. A reader that leaves closes neither the window nor the document's `stdout`: what is
    written there after it is dropped (`stdio_edge_sink_options::drop_when_gone`). Closing the
    channel made every later `print` raise, which stopped an `on_tick:` that prints for good.
  - A server document has `StdioLog`: a room step writes 100 lines or 64 KiB, and the rest are
    dropped and counted. A server's rules may not wait for their own log, so R3 gives way to S5
    here. The labels start at `init:`, in `arisrvx check` too.
  - Python's `sys.stdout` and `sys.stderr`, in `arix` and `ariglx`, go through
    `Runtime::stdio_writer`: the same sink, labelled `python`. The interpreter is the process's, so
    its lines name no document. Bytes that C code writes to fd 1 are not caught.
  - ari's page hears each line of `stdout` and `stderr` (`Module.ariadneStdout`,
    `Module.ariadneStderr`). A page has no stdin to give and refuses `--headless`; its edge would
    run inline, as every Emscripten and WASI build's does.
- **Mounted modules until IO-4** are drained by the same edge, labelled with the mount and escaped:
  to the log under a UI, to fds 1 and 2 under `--headless`. IO-4's `stdio:` replaces that default.
- **`on_stdin:`** is not built. A spawned `(read-line)` loop does the same.

### 5.5 Components and sub-apps

**Components** share the document's scope, and so its stdio. Nothing to do.

**Sub-apps** get a `stdio:` key, on `load:` and on `mounts:` entries alike. Its shape is Node's,
per name:

```yaml
- load: tool.ari
  stdio:
    stdout: inherit            # the parent's stdout (a send-only grant)
    stderr: {to: tool_errors}  # a channel of the parent's, which the parent reads
    stdin: null                # a closed, empty stdin
  grants: [delegate.stdin]     # needed for stdin: inherit
```

- **The four values:**
  - `inherit`: the parent's own binding;
  - `own`: the module's private channels;
  - `null`: discarded, and stdin at its end;
  - `{to: channel}`: a channel in the parent's scope.
- **How it lowers.** Each value lowers to the existing `channels:` grant: a transparent link at
  `channels.stdout` in the module's scope, with the direction of 5.3. The loader, the lint and
  `resolve_channel` stay as they are.
- **The default is `own`** (IO-Q8), for `load:` and `mounts:`:
  - the module's output goes to its application's log in the shell, as an SH17 child's already
    does;
  - the parent chooses what to pass, as with `argv`.
- **stdin needs a grant.** `inherit` for stdin needs the `delegate.stdin` token, for the same
  reason keys need `delegate.keys`: what is typed belongs to the outermost document.
- **Capture:**
  - The parent receives on `tool_errors` in a resident and appends to a state path. A
    `text_view:` bound there shows it.
  - Phase IO-4 ships a `components/dev/console.ari`: a `text_view:` that follows a channel, and a
    `message_input:` that sends to another.
  - With it, `exec_console` shows each entry's prints, by spawning entry N with `stdout` bound to
    its own channel.
- **Tee** (IO-Q9): observers and a DSL `tee:`, both. See 5.5.1.

#### 5.5.1 Tee (IO-Q9: observers, and a DSL `tee:`)

Joe chose both: observers stay, and documents get a `tee:` key now.

- **Observers, unchanged.** The state bus's subscribers already see every message without taking
  it (2.3). The shell's log view, the relay and a test keep using them. They need no declaration
  and can't slow a sender.
- **A tee is a primary plus copies.** The same rule holds wherever it is written:
  - **On `channels:`.** A channel's declaration lists the channels that get a copy of each
    message delivered on it. The channel keeps its own queue, reader and `full:` policy, as
    before:

    ```yaml
    channels:
      - {channel: stdout, tee: [stdout_log]}        # the edge still reads stdout
      - {channel: stdout_log, capacity: 256KiB, full: drop}
    ```
  - **On `stdio:`.** On a sub-app's `stdio:`, and on `proc-spawn`'s (5.10), a name takes
    `{tee: [v1, v2, ...]}`, each value one of 5.5's four. The first value is the primary, and
    the rest get copies:

    ```yaml
    - load: tool.ari
      stdio:
        stdout: {tee: [inherit, {to: tool_log}]}    # the parent's stdout, and a copy to tool_log
    ```
- **How it lowers.**
  - The primary lowers as 5.5 says: a link hole to one target.
  - The copies go:
    - on a link hole, as a list beside its target (`LinkHole` gains `copies`);
    - on a declared channel, into its policy record beside `capacity` and `full:` (IO-1).
  - Delivery gains one loop, and only on keys that declare a policy or sit behind such a hole.
    An undeclared key's path doesn't change (R8).
  - `resolve_channel`, the loader's grant lowering and the lint stay as they are. They check
    each copy as they check a target.
- **A copy is one hop.** A copy lands in its target's queue and is not copied on from there,
  even when the target declares a `tee:` of its own.
  - So a tee can't loop or multiply, and needs no cycle check.
  - A primary has at most 8 copies, and the loader refuses more.
- **Back-pressure: the primary decides, and `wait` copies join it.**
  - The sender gets the primary's answer. It parks, is refused or drops, as the primary is
    declared.
  - **A copy into a `wait` channel parks the sender too.**
    - The send is admitted when the primary and every `wait` copy have room, all at once, so
      a message never reaches one and misses the other.
    - It is Unix `tee`'s rule: the slowest reader paces the writer.
  - **Other copies never park or refuse the sender.** That is a copy into a `drop` or
    `refuse` channel, or into one with no declaration (1024 messages, `drop`). When its channel
    is full, the copy is dropped and counted in that channel's `(msg-stats)`. So a log copy
    can't stall a pipe.
  - So a copy for watching is left `drop`, and a second pipe is declared `wait`.
- **Ends.** A `msg-close` on the primary does not close the copies.
  - Each target has its own writers and its own end. A Unix process that closes its stdout
    also leaves open the file it tee'd to.
  - A sub-app's quit closes its `own` channels (6.4), not its copies' targets.
- **Direction and scope (S2).** Each copy's target must be one the declaring scope may send on:
  its own channel, or a grant with `send` (IO-1's modes).
  - The loader and lint check it, and delivery checks it again.
  - A sub-app's own `tee:` resolves in its own scope. Copies into the parent's channels are
    written by the parent, in its `stdio:` entry.
- **Labels.** The sender's scope (5.3, item 4) is on every copy, so a log fed by copies still
  labels its lines.
- **Cost.** Each copy is a copy of the message's value, so a tee of large `bytes` messages
  doubles their memory until both are read. IO-1b measures it.
- **Migration.** The copies are part of the declared policy, which the family snapshot carries
  beside the pending messages (6.2).
- **Phases.** `tee:` on `channels:` is IO-1b, after IO-1's policies. The `stdio:` form joins
  IO-4 (section 9).
- **Built: IO-1b's first part** (`tee:` on `channels:`, [ARIADNE.md](../ARIADNE.md) §8.4). It
  follows the rules above, with these choices (the defaults of 2026-12-25, each Joe's to change):
  - A copy is made only when the primary takes the message. A message the primary drops or
    refuses, or a send to a closed primary, makes none.
  - A host's post, or a send from another exec group, can't park: with a full `wait` copy, the
    primary takes it as IO-1 says, and the copy is dropped and counted.
  - A `wait` copy homed in another exec group never paces the sender: it gets its copy there as a
    routed send, one hop, and takes or drops it by its own policy. A routed copy that its home's
    ingress refuses is counted there, as any routed send is.
  - A bad `tee:` (more than 8, the channel itself, a `#` channel, not a list) warns and is ignored
    whole. Each target is checked again when the document starts, as a program's send to it is,
    whatever the lint: an undeclared one is left out and named, and so is a sandboxed document's
    `/x` (S2: the declaring scope's check, made once there). A program that sends on the channel,
    a sandboxed module through a grant included, gets the copies; its send is never refused for
    one.
  - `msg-stats` gives the primary's `copies`; a copy's drops are its target's `dropped`. A sender
    parked for a copy counts in the primary's `waited`.
  - Not yet: copies on link holes (a mount's grants); grant direction, which waits for them; a
    mounted or `load:`ed document's `channels:`, which the loader doesn't read (its `capacity:`
    and `full:` neither), so its `tee:` does nothing; and the codec, so a move still refuses a
    document with a policy, copies included.

### 5.6 Out-of-process sub-apps (SH17)

A sandboxed application's processes resolve their stdio names in its own process. The
application's `stdio:` binding points at the shell's channels.

- **Child to shell (new).** A message on a channel the binding marks as the shell's crosses the
  pipe as a new `@sandbox.` control kind, `out`.
  - The shell's gate checks it as it checks calls: the channel is in the binding, bytes and
    rates are capped, and nothing else crosses.
  - It lands in the shell's scheduler through `post_message`.
  - `wait` channels get credit across the pipe, as players already have (6 pictures, 1 s of
    sound): the child holds a window and the shell tops it up as its receiver drains.
- **Shell to child.** stdin uses the `post` kind that SH17f already has.
- **The child's OS stdout and stderr stay the log pipe.** That is what native code writes (av_log,
  fprintf), and it is not the application's DSL stdout. F3's fix gives the log ring a reader: the
  application's log view and `ari`'s Windows > Applications.

### 5.7 WASM guests

- WASI fd 1 and fd 2 go to the activation's `stdout` and `stderr`, and fd 0 comes from `stdin`.
  The binding is the calling process's.
- **Writes.** `fd_write` takes what the channel's capacity allows. If it takes none (`wait`), the
  import parks through `PendingImport`, and `Call::poll` returns `waiting`. That is the W-1
  `poll(budget)` contract unchanged: the guest yields to the loop and never blocks it.
- **Reads.** `fd_read` returns what is queued, parks when nothing is, and returns 0 (EOF) after a
  `done` close.
- **Metering.** Bytes are charged as now: a step per 256 bytes (`wasm_engine.h:87-103`).
- **A relay's guests.** This is the arisrvx plan of ARIADNE_SCRIPTING_HOSTS.md §8.6.1 ("stdout and
  stderr go to the relay's log, a line at a time, labelled with the module"), built on the same
  channels.

### 5.8 The relay and its clients

- **Clients' programs get no stdio.** `room-run` programs keep the read lane's builtins and five
  writers, with no `print` and no `msg-*` (ARIADNE.md §9.7.1). That stays.
  - A client that wants its program's output puts it in the program's value, which is already
    capped.
  - A client's guest (`client_guests:`) gets `null` stdio, as today's stubs give it.
- **The server document's stdio** is the relay's log, labelled. Its stdin is `null`.
- **Pipes to another participant are a bridge, later (IO-7).**
  - `(room-stream-pipe H ch)` would copy a channel into a room stream: credit from the stream's
    window, `done` from the channel's close. The reverse copies a stream into a channel.
  - With it a document can watch another participant's tool run, under the stream's end-to-end
    encryption and the relay's limits. Neither end gets anything it didn't already have.

### 5.9 Descriptors in general, later (IO-8)

- **The rule.** A descriptor is a capability the host holds and the program names by a string
  handle. It is never a number.
  - It is released by a verb, and at its scope's end (`document_scope`, `close_scope_streams`).
  - It is counted against a cap, as `file:N` (256), `ws:N` (64) and the sandbox's 1024 handles
    are.
- **Files.** `(file-open-read H)` on a `file-pick` handle gives a channel the file's bytes flow
  into, with an end. Files and stdin then read the same way.
  - Writing goes to a host-granted place only: the save dialog's handle, or a WASI-style preopen
    (`--wasi-dir`'s ceiling).
- **Sockets.** `ws-*` exist, and transfix/libcvc#1989 (N5, open) adds `net-*` TCP and TLS
  verbs. IO-8 would put them on channels, under the network allowlist (ARIADNE.md §10.3).
- **OS child processes.** Joe asked for them now (IO-Q15): see 5.10, and phases IO-9a and
  IO-9b.

### 5.10 OS programs: `proc-run` (IO-Q15, IO-9)

Joe, IO-Q15: "Also OS proc-run now": a DSL verb that runs OS programs with piped stdio. Nothing in
libcvc does this for a document today (2.10).

This section is the design, revised for Joe's answers to IO-P1..IO-P10 (8.1 and 8.2).

**What a program sees.** There are two forms, the first a subset of the second, so the first can
ship before channels gain ends and back-pressure (IO-P1: "Run to completion first").

- **To completion (IO-9a):**

  ```lisp
  (proc-run "git" (list "status" "--short") (dict "stdin" "" "timeout" 30))
  ;; => {code 0, stdout "...", stderr "", truncated #f, signal nil, timed_out #f, ms 41}
  ```

  - The caller parks as for any async host call: a reply on its `.async#` channel (2.6). So it
    never blocks the loop.
  - `stdin` is a string or bytes. It is written to the program, then closed.
  - stdout and stderr are captured, each capped (1 MiB by default, IO-P6). `truncated` says
    whether either was cut.
  - It is Python's `subprocess.run(capture_output=True)`, and `room-run`'s shape: one call, one
    capped value.
- **Streaming (IO-9b):**

  ```lisp
  (set p (proc-spawn "tool" (list "--watch")
                     (dict "stdio" (dict "stdout" "own" "stderr" (dict "to" "tool_errors")))))
  ;; p => {handle "proc:3", stdin "proc.3.stdin", stdout "proc.3.stdout", stderr nil,
  ;;       exit "proc.3.exit"}
  (msg-send (get-attr p "stdin") "input line\n")
  (msg-close (get-attr p "stdin"))      ; the program reads EOF
  (msg-recv (get-attr p "stdout"))      ; a chunk; nil after its done
  (msg-recv (get-attr p "exit"))        ; {code 0 signal nil ms 812 stopped #f}, once
  (proc-kill (get-attr p "handle"))     ; SIGTERM, then SIGKILL after 2 s (IO-P6)
  ```

  - **`stdio`** takes 5.5's values per name, and 5.5.1's `tee:`:
    - `own`, the default: fresh channels under the caller's scope,
      `channels.proc.<N>.stdin`, `.stdout` and `.stderr`, named in `p`;
    - `inherit`: the calling process's binding (5.1). The program's output goes where the
      caller's `print` goes: through the edge and its escaping (S3), never to the host's fd 1
      directly;
    - `null`: NUL, or `/dev/null`;
    - `{to: channel}`: a channel in the caller's scope;
    - `{tee: [...]}`: a primary and copies, on stdout and stderr. Built in the program's own
      driver, which differs from 5.5.1's rules for a channel in two ways:
      - It sends to one place at a time and reads the program's next output once every one is done
        with the message. So a slow `wait` copy still paces the program, but the others have the
        message meanwhile. No message reaches one and misses another.
      - A copy gets what a `drop` primary dropped. A program's own stderr is `drop`, and a copy to a
        `wait` log is how a document keeps every byte of it.
  - **Verbs.** Everything else is the existing `msg-*`, with IO-1's ends and policies. The only
    new verbs are `proc-run`, `proc-spawn` and `proc-kill`. `(has? "proc-run")` answers
    whether the host allows them.
  - **Ends and the exit.**
    - The host's reader closes a stdout or stderr channel `done` at the pipe's EOF.
    - A `msg-close` on the stdin channel closes the pipe, which the program reads as EOF.
    - A send after the program exited gives `{status "error" reason "closed"}`: EPIPE (5.3).
    - The exit status arrives once, on the `exit` channel, after both output channels have
      ended. So a reader that drains stdout and then reads `exit` has seen all the output.
  - **The host's ends of a channel** are `scheduler_base::host_send` and `host_receive`, on both
    schedulers ([STATE_EXEC_DEVELOPER_GUIDE.md](../STATE_EXEC_DEVELOPER_GUIDE.md), "A Host's Ends
    of a Channel").
    - A host send on a full `wait` channel parks in the same FIFO as the programs' sends. It is
      known by a ticket of its own, never by a pid, so no prune of dead senders drops it.
    - It is told once, when the channel took the message or closed. So the host closes an output
      channel only after its last chunk was taken, and no chunk is lost to the close.
    - Once nothing of the program runs, its last chunks go to its own channels past their capacity
      (`admit_host_send`): a pipe's room at most, and 1 MiB whatever holds the pipe. So the exit
      comes whether or not anyone reads. On a channel of the document's they wait for room, as its
      policy says, until `proc-kill`.
  - **What ended programs leave unread** is bounded for the document, all of them together: 16 MiB
    and 256 programs (defaults of this phase, not flags). The oldest program's is released first. A
    scope that ends releases its own.
  - **Back-pressure, end to end.** stdin and stdout are `wait`, 64 KiB, by default. stderr is
    `drop`, 64 KiB, and counts what it dropped in `(msg-stats)` (Joe, 2026-12-31): with `wait`, a
    document that waits for `exit` and never reads stderr would hang. One that wants every byte of
    it gives `{to: channel}`, with a channel it declared `wait`.
    - Output: when a channel is full, the host's reader stops reading the pipe. The OS pipe
      fills, and the program blocks in its own write.
    - stdin works the other way: the writer thread blocks on a full pipe, the channel fills,
      and the DSL sender parks.
    - A document that never reads an `own` stdout stalls its program, as a shell pipeline
      does. The scope's end still stops it.

**Who may run what (Joe's IO-P2..IO-P6).**

- **It is off unless the host turns it on**, as the network is (ARIADNE.md §10.3). Without a
  `--proc-*` flag that allows a program, the `proc-*` verbs are not bound, and
  `(has? "proc-run")` is false.
- **The host's list: programs and their argument patterns** (IO-P2: "named and argument patterns
  by default"). Each line is a program and the arguments it may take:

  ```sh
  ari run --proc-allow 'git status --short' --proc-allow 'git log --oneline -n {int}' doc.ari
  ari run --proc-policy tools.policy doc.ari
  ```

  ```
  # tools.policy
  allow git status --short
  allow git log --oneline -n {int}
  allow convert {path} -resize {int}x{int} {path}
  allow tool --check {text}...
  env LANG
  env TOOL_MODE=fast
  max-live 4
  ```

  - **The program,** the first word, is a name found on `PATH` when the host starts, or an
    absolute path. Either is fixed to its absolute path at startup. A document names it by the
    name as written.
  - **Each later word** is either a literal the argument must equal, or a placeholder (IO-P10):
    - `{int}`: an optional `-` and 1-18 digits;
    - `{word}`: letters, digits, `.`, `_` and `-`, not starting with `-`;
    - `{path}`: a relative path that stays under the working folder. It has no `..` segment, is
      not absolute, and doesn't start with `-`. It ends its word, and only literal text with no
      `/` or `\` (nor, on Windows, `:`) may come before it (`--out={path}`, `out_{path}`; on
      Windows `png:{path}` is refused when the line is read, since from each place in it
      `g:out.png` names a drive). It is checked again after it
      is resolved, from each place in that literal text, so whichever part the program opens
      stays under the folder (`check_path_under`);
    - `{text}`: any text without control characters, not starting with `-`.

    A placeholder may sit inside a word (`{int}x{int}`). `{text}...` as the last word takes any
    number of further arguments. No placeholder matches an argument that starts with `-`, so a
    document can't slip in an option the line didn't write.
  - **Where a path leads is checked again at the call,** for each `{path}` and for the folder a
    call names (`"cwd"`, a folder under the host's working folder):
    - no `..` component at all, since after a link the system climbs from where the link led
      while Windows drops `x\..` as text before it opens anything;
    - text that is UTF-8, on every platform;
    - on Windows, no component that ends in a space or a dot, which Windows drops from some
      components and not others, and none that holds `:`. A `:` names a drive or a stream, and
      `j::$INDEX_ALLOCATION` opens the folder `j` itself, so where a junction `j` leads, while a
      check that joins it as a path reads `j:` as a drive;
    - on Windows, no component that names a device (`CON`, `PRN`, `AUX`, `NUL`, `COM0`-`COM9`,
      `LPT0`-`LPT9`, `CONIN$`, `CONOUT$`, with any extension), as written or as a program with a
      C `main()` reads it in the code page (`ＣＯＭ３` is `COM3` in 1252): the program would open
      `COM3` as the serial port, not as a file in the folder;
    - each component that is there is resolved, links and junctions followed, and must stay
      under the folder. On Windows the lookups go through `\\?\`, since a path joined to where a
      link led can pass MAX_PATH, which Windows would read as not there, while the program
      opens its own shorter text through the same links. The text is first rewritten as Windows
      rewrites it without the prefix (`/` as `\`, `.` and doubled separators dropped), since a
      `cwd` is joined as written (`assets/icons`). A link to something not there is refused,
      since the program would create it wherever it leads.

    The check holds when the call is made. A link made under the folder afterwards, by another
    program the policy allows (`git checkout`, `tar`, `unzip`, `ln`), is followed when the
    program opens the path. So a policy should not allow a line that makes links beside one that
    writes through a `{path}`.
  - **On Windows the checks are made on the text a program reads wide** (`wmain`, or
    `CommandLineToArgvW`). A program with a C `main()` reads its command line in the ANSI code
    page, which Windows makes by best-fit conversion: in code page 1252 U+FF0F arrives as `/`,
    U+FF0D as `-` and U+FF02 as `"` (the "WorstFit" class). So where a line bounds the arguments,
    an argument holding a character the code page would turn into ASCII punctuation or a space is
    refused (`best_fit_ascii`). Other characters the code page lacks still reach such a program
    as `?` or a near letter: `Ł` as `L`, and fullwidth letters as plain ones. They are let
    through, since refusing them would refuse every accented name under code page 932. So such a
    program may read a `{path}` as the name of something else that is there, a link out of the
    folder among them (`ｌｎ/id` as `ln/id`, where `ln` is a junction). A line for a program with
    a C `main()` should not take a `{path}` where links out may be.
  - **A host's own `--proc-*` flags are checked against its wide command line.** A host's `main()`
    gets its arguments in the ANSI code page, split by the C runtime's rules (a partly quoted
    program path, `""` inside quotes). The host splits its wide command line by the same rules,
    so each argument has its wide form at the same place:
    - a `--proc-allow` or `--proc-env` value is read from its wide argument. Where two arguments
      read the same in the code page and differ wide, the host refuses to start, since which one
      it was can't be told;
    - a host whose own arguments hold a `--proc-*` flag refuses to start when its C runtime read
      them differently from the wide ones: U+3000 or U+FF02 splitting an argument (a space, a
      `"`), or U+FF0D making an argument read as a `--proc-*` flag (`－－proc-allow-any`), which
      could make a flag of text a caller passed as something else.

    The flag names are still read from the narrow argv, as are the hosts' other arguments.
  - **A call is allowed when one line matches it:** the same number of arguments, each matching
    its word.
    - The matcher walks each argument once, in linear time. It is not `std::regex`, whose
      matching recurses and can overflow the stack on a long input. The relay's `let` crash was
      that kind of bug: client-shaped input on a recursive host path (transfix/libcvc#1929).
    - The matcher is fuzzed (`fuzz_proc_pattern`).
  - **A line whose only argument word is `*`** allows any arguments for that program.
    - Only the operator writes one, program by program. It is never a default.
    - Every host warns of it at start, arisrv included (below, and IO-P8: "Operator may
      enable").
  - **A bare name** (`allow git`) allows the program with no arguments.
  - **Types and sizes come first.** Before any matching, the call's arguments must be a list of
    strings: at most 256 arguments, at most 32 KiB in all (Windows' command line holds 32,767
    characters), and no NUL. Anything else is a `TypeError` or `ValueError`, never a crash.
- **Any program: `--proc-allow-any`** (IO-P2: "allow any program if the user requests it").
  - **Only that command-line flag turns it on.** It is off by default and has no short form. It
    can't be a `--proc-policy` line, an environment variable, a document key, a shell setting or a
    sheet answer. So a policy file shipped beside a document set can't turn it on.
  - **What it allows.** The outermost local document may run any program, with any arguments.
    So may arisrv's server document, when its operator passes the flag (IO-P8).
    A name is looked up on the host's `PATH` at the call. Everything else still holds:
    - no shell;
    - batch files refused on Windows;
    - a clean environment;
    - the limits;
    - the stop at the scope's end.
  - **Who it never reaches.**
    - A sub-app's `proc.run` grant still names lines.
    - A sandboxed document's sheet still grants lines.
    - Relay clients' programs and guests: their environments refuse `proc-*` outright.
  - **How it is shown, and a `*` line too.** Every host says the same things. arisrv's forms are
    in its own part below.
    - At start, one warning for the flag, and one for each `*` line:
      - `ari: --proc-allow-any: <document> may run any program on this computer, with any
        arguments`
      - `ari: --proc-allow 'tool *': <document> may run tool with any arguments`

      They go to the log and, outside a full-screen UI, to stderr. The exit summary repeats
      them.
    - While the document runs, arigl's window title ends with `(runs any program)`. `ari`'s
      full-screen UI shows the same on its notice line (`LiveWarnings::notice`).
    - `(has? "proc.any")` is true, so the document can show it too.
    - Every start is logged with the program's path, the line it matched and its argument count.
      On a local host the arguments themselves are not logged, since they may hold the user's
      data. The exit summary counts the starts.
- **The limits are host flags from the start** (IO-P6: "proposed limits but make them host flags
  now"). With their defaults:

  | Flag | Policy line | Default | What it bounds |
  |---|---|---|---|
  | `--proc-max-live N` | `max-live N` | 8 | live programs per document |
  | `--proc-timeout S` | `timeout S` | 30 | IO-9a's longest run, in seconds. A call may ask for less, never more |
  | `--proc-max-output BYTES` | `max-output BYTES` | 1MiB | each captured stream in IO-9a. `truncated` says when one was cut |
  | `--proc-channel-capacity BYTES` | `channel-capacity BYTES` | 64KiB | each of IO-9b's channels, which are `wait` |
  | `--proc-kill-grace S` | `kill-grace S` | 2 | from SIGTERM to SIGKILL on POSIX. Windows stops the job at once |
  | `--proc-rate N` | `rate N` | 60 | starts per minute per document. Not one of Joe's limits: it was added here for arisrv's churn, and is a default he can change in review |

  - Sizes take the suffixes that `channels:` takes (`64KiB`, `1MiB`).
  - A flag overrides a policy file's line.
  - A host can lower a limit for one document. Nothing raises a limit past its flag.
- **The environment** (IO-P5: "Clean env").
  - It is a short clean list: `PATH`, `HOME` or `USERPROFILE`, `SYSTEMROOT`, `TEMP` or
    `TMPDIR`, `LANG` and the like.
  - The host adds names with `--proc-env NAME`, passed from the host's environment, or with
    `--proc-env NAME=VALUE`, set to that value.
  - A call may choose some of those names (`"env" (list "LANG")`), but never sets a value: every
    value comes from the host. So nothing a document holds, and nothing a client sent it, reaches
    a program's environment.
- **Hosts** (IO-P3: "Also arisrv").
  - **With the flags:** `cvc exec`, `ari run` (and `--headless`), `ari test`, `arigl`, and
    `arisrv --doc`.
    - Under `ari test` without an allowing flag, the verbs are unbound, as anywhere else. A
      document's tests stub them with `cvc://testing/stubs.ari`, so they run no programs.
  - **Never:**
    - `arisrvx`: not asked about. It runs the operator's own Python beside the relay, and that
      can start programs itself;
    - browser and WASI builds: `spawn_detached` already returns false there;
    - `ari-sandbox`: its job allows one process (`ActiveProcessLimit = 1`,
      `sandbox_confine.cpp:243`).
- **Documents:**
  - **The outermost local document** gets what the host allows.
  - **A local mounted document** (`load:`, `mounts:`) gets it only with a grant from its parent,
    such as `{proc.run: [git, "convert {path} -resize {int}x{int} {path}"]}`.
    - Each entry is either a program, meaning all of the host's lines for it, or one of the
      host's lines, written the same.
    - The grant is shaped like `net.origin` (`grants.h`).
  - **A sandboxed document** (`file:`, `remote:`) gets programs only from the user, on its sheet
    (below).
  - **A relay's server document** gets what arisrv allows, under the client-input rules below.
  - **Never:**
    - relay clients' programs and guests;
    - WASM guests. A guest's activation runs in a process of its own, marked so that it has no
      `proc-*` verb and `has?` says false for them, and every child it spawns gets the mark. An
      exported call runs the guest's calls in the calling program's own process instead, so
      there `spawn`, `spawn-isolated` and `fork` are refused by name, as the `proc-*` verbs are
      (a fork child would be a copy of that process, going on with the program's code). A
      function of the document's that runs a program, which the guest may call (its
      `imports:`), still runs it there. So does a document's Python console (`console: true`),
      which is such a function.

**A sandboxed document: the user's grant on its sheet** (IO-P4: "Also user-granted sandbox").

This reverses one rule of the first draft: the `proc-*` verbs can now be granted to a sandboxed
document. They still can't be granted by name alone.

- **The document asks** in `requires:`, as for network origins:
  `{name: proc.run, programs: ["git status --short"]}`. Each entry is a program or a line, as for
  a sub-app's grant.
  - The ask holds the entry on the sheet. `asking` lists each one as `proc:<line>`.
  - The sheet says in words: "Run programs on this computer: git status --short".
- **What the user can grant.**
  - Only lines the host itself allows. An entry naming a program or line the host doesn't allow
    is shown struck out and can't be granted.
  - Never a host `*` line or `--proc-allow-any`: they can't be shown as a bounded thing.
- **Where the grant lives.** With the sheet's other answers, at `ariadne.grants.<id>.allowed`
  (SH9), listing the lines.
  - The application's *Permissions...* shows them and takes them back.
  - Taking one back stops that document's live programs.
- **A grant by name alone is still refused.**
  - `verb:proc-run` in a shell entry's `verbs`, or a bare `proc-run` among the sheet's answers,
    grants nothing.
  - `sandbox_verb_allowed` lets `proc-*` through only for a principal holding `proc.run` lines,
    and the verb checks each call against those lines.
  - `ScopePrincipal` gains the lines, beside `host_verbs`.
- **A later open: like other grants** (IO-P9: "Like other grants"). The user's grant is kept, a
  publisher the user trusts carries it, and a shell entry can grant it. Each of these is the
  user's own act. A document can't grant programs to itself or to another document.
  - **Kept.** The sheet's answer stays at `ariadne.grants.<id>.allowed`.
    - The same document opens again with those lines, and no sheet.
    - If it asks for a line it wasn't granted, the sheet asks for that line alone.
  - ***Always trust this publisher*.**
    - Ticked on a sheet that asked for `proc:` lines, it writes those lines into the
      publisher's row, `opening.trusted.<i>.asks`, beside the row's other asks.
    - A later document signed with that publisher's key, asking no more than the row holds,
      opens without the sheet and with those lines.
    - It is offered only for a signed document whose signature verifies, as now.
  - **A shell entry:** `shell.apps.<id>.proc_run`, with a child per line (`proc_run.0`,
    `proc_run.1`, ...), since a line holds spaces.
    - It grants those lines to the entry's sandboxed document as it opens, without the sheet,
      as `verbs` grants verbs.
    - Only what writes the shell's own state writes it: the shell's document or its launcher.
      `app-open` writes only an entry's `uri`, `requested_by` and `from`, so a document can't
      grant another one programs.
  - **What none of them can grant:**
    - a line the host doesn't allow at that open. It is dropped, with a warning naming it;
    - a `*` line;
    - any-program.
  - **Shown and taken back the same way, whatever the source.**
    - The badge says "runs programs".
    - *Permissions...* lists the lines, and where each came from: the sheet, the publisher or
      the shell entry.
    - Taking a line back stops the document's programs. A publisher's row keeps its lines until
      the user edits the row.
- **Where the program runs: always in the shell,** never in the sandbox.
  - **In process** (`processes.own` off, or its default where the platform can't confine a
    process), the verb is bound with the principal's
    lines, as SH12 binds the network verbs to the principal's origin.
  - **Out of process** (SH17), the sandbox child does nothing new: `proc-run` is one more host
    verb bound to SH17's call stub (ARIADNE_SHELL_SH17.md 4.5, part 2).
    - The child sends `call {verb proc-run, args}`.
    - The shell's call gate checks the verb against the principal's grants, as for every verb,
      with its 64 KiB argument limit and its limit of 32 calls in flight.
    - The shell runs it as `(proc-run args...)` at the caller's scope, bound to the principal.
      So the lines are checked in the shell, not in the child.
    - The child must never start a program itself. On Windows it can't: its job allows one
      process. SH17e's Linux and macOS sandboxes are meant to forbid it too (open as #1943 and
      #1969, unverified here).
  - **The working folder** is the document's own files (`sandbox_files_root`), as for its file
    dialog, never the host's.
    - `{path}` resolves there.
    - A document with no files of its own can't be granted a line with `{path}`.
  - **The reply** carries IO-9a's captured value back through the pipe.
    - Whether 1 MiB per stream fits SH17's reply frames is unverified (section 10).
    - If it doesn't, IO-9c lowers the cap for a sandboxed caller.
  - **Streaming.** IO-9b's streaming for a sandboxed document needs IO-5's `out` and `post`
    kinds, so it joins IO-5.
- **The badge.** A document holding `proc.run` lines says "runs programs" in its badge (§6.8).

**arisrv: no client input reaches a program unchecked** (IO-P3).

Anything a server document holds may have come from a client: a participant's state, a message,
a `room-call`'s arguments. So under arisrv:

- **Clients' own code never reaches `proc-*`.**
  - `client_programs:` and `client_guests:` run in default-deny environments: the read lane's
    builtins, five writers and `args`, "nothing that spawns" (ARIADNE.md §9.7.1). They hold none
    of the document's own functions.
  - IO-9a adds `proc-*` to a list that the client environment's builder refuses outright. So a
    later change that widens that environment can't add them.
  - A relay test sends a client program that names `proc-run` directly, through `apply` and as a
    string. It checks that each is refused and that the relay keeps running. The ACV-9 relay
    probe gains the same cases.
- **Every argument is checked at the call,** against the operator's lines, whatever its source.
  A client's text can reach a program only through a placeholder the operator wrote.
- **Unchecked only when the operator says so** (IO-P8: "Operator may enable").
  - arisrv accepts a `*` line and `--proc-allow-any` only when its operator passes them.
  - Both are off by default, and a policy file can't turn on the flag.
  - Through either one, a client's text can reach a program unchecked. So arisrv says so where
    an operator looks, in the form of its own lines:
    - **At start,** on stderr before its `relay up` line, one warning each:
      - `[arisrv] WARNING: --proc-allow-any: the server document <path> may run any program
        on this host, with any arguments; text that clients send can reach them unchecked`
      - `[arisrv] WARNING: --proc-allow 'tool *': the server document <path> may run tool
        with any arguments; text that clients send can reach them unchecked`
    - **In the `relay up` line,** a new field. It reads `programs=off`, `programs=<N> lines`,
      `programs=<N> lines, <M> unbounded`, or `programs=any`.
    - **At shutdown,** the `shutting down (...)` line gains `<K> programs run, <U> through
      unbounded lines`. The start warnings are printed once more if any were given.
    - **For each start,** one line on stderr:

      `[arisrv] proc:<N> start <absolute path> (<count> args) by <scope> pid <pid> via <line>`

      Then, when it ends:

      `[arisrv] proc:<N> exit <code or signal> after <ms> ms (<bytes> out, <bytes> err)`

      - A start through a bounded line logs the line it matched, not the arguments.
      - A start through a `*` line or `--proc-allow-any` also logs its arguments. Each is
        escaped (S3) and cut at 256 bytes, and the whole line at 4 KiB. It is the only record of
        unchecked text that reached a program on a server.
    - **A refused call** is logged too:

      `[arisrv] proc refused: <program> (<count> args) by <scope>: <reason>`

      At most 10 such lines a second are written per document, and the rest are counted.
- **The server document's warnings** go to the log one to a line, escaped as the `proc` lines
  are (`log_line_text`): an uncaught refusal can carry a program name a client sent, and it must
  not start a line of its own.
- **The environment takes no value from the document** (above), so no client input reaches it.
- **No path is the client's.** The program is fixed at startup, and a `{path}` stays under the
  working folder.
- **The checks can't crash the relay.**
  - Types, sizes and NUL are checked before the matcher.
  - The matcher is linear and fuzzed.
  - Every refusal is an exception the server document can catch.

  This is the lesson of the client-sent `let` that crashed a relay (transfix/libcvc#1929).
- **Churn is bounded:** at most 8 live programs and 60 starts a minute per document, both flags.
  `--proc-rate` is not one of Joe's limits. It was added here, and is a default he can change in
  review.

**Spawning: IO-9a builds it once, for both forms.**

- **Where the code comes from.** It starts from SH17a's launcher: `sandbox_process.cpp:955-1090`
  on Windows, `:1266-1330` on POSIX.
  - It is copied into `cvc/core/process.{h,cpp}`, beside `spawn_detached`, and
    `sandbox_process.cpp` is not edited. Six open PRs edit that file: SH17e-2 (#1943), SH17e-3
    (#1966), SH17e-4 (#1969), the SH17e media lockdown (#1976), SH17e-5 (#1990), and IO-0a
    (#1987).
  - The sandbox can move onto the shared code after they merge. That is a follow-up.

| | POSIX | Windows |
|---|---|---|
| The program | the absolute path fixed at startup, passed to `execve`; never a shell | the absolute path as `lpApplicationName`, so nothing searches the host's folder, the current folder or `PATH`. `.bat` and `.cmd` are refused, since `cmd.exe` parses their arguments again (CVE-2024-24576's class) |
| Arguments | an `argv` array, as given | one command line, quoted the way `CommandLineToArgvW` reverses, built by one helper and fuzzed against it. `spawn_detached`'s quoting, which assumes no quotes, moves onto it |
| Descriptors | `pipe2(O_CLOEXEC)` where there is one (else `pipe`, then `FD_CLOEXEC`), then after `fork` `dup2` onto 0-2, the report pipe to 3, and everything from 4 closed: `close_range` on Linux, `closefrom` on the BSDs, a loop on macOS and Haiku (6.5.1), as SH17a does | three pipes, inherited only through `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, with `STARTF_USESTDHANDLES`, as SH17a does |
| Signals | the child's mask cleared, and SIGPIPE back to its default: the hosts ignore it, and an ignored signal stays ignored across `exec` | no console of its own: `CREATE_NO_WINDOW`, `CREATE_NEW_PROCESS_GROUP` |
| Its group | `setsid()`: a terminal's Ctrl-C reaches only the host, and `kill(-pid)` stops the program's own children too | a job object per program, `KILL_ON_JOB_CLOSE`: it stops the program's children too |
| If the host dies | Linux: `PR_SET_PDEATHSIG`, as SH17a; FreeBSD 11.2: `procctl(PROC_PDEATHSIG_CTL)`. macOS, OpenBSD, NetBSD and Haiku have no equivalent: a crashed host leaves its programs running (section 10) | the job closes with the host |
| Environment | a clean one (IO-P5, S13) | a clean `CREATE_UNICODE_ENVIRONMENT` block |
| Working folder | the host's working folder, or one under it that the call names (IO-P5) | the same |
| Reaping | the thread that runs the program polls `waitid(WNOHANG \| WNOWAIT)` on its own pid every 20 ms, so its group is stopped before its pid is freed, then reaps it with `waitpid`. No SIGCHLD handler: that is process-wide state (libcvc's singleton rule), and it would race the hosts' own. A host that ignores SIGCHLD has its programs reaped by the kernel: the exit status is lost, and the call raises rather than read it as 0 | the thread waits on the process handle |

- **Threads, not the loop**, as at the edge (5.4).
  - Each program has a reader for stdout and stderr, a writer for stdin, and a waiter.
  - In IO-9a they fill the reply.
  - In IO-9b they belong to a `cvc::process::Stream` (`cvc/core/process.h`), which knows no
    scheduler and no channel: it calls its owner's handlers, and the owner posts to its scheduler.
    - **Every queue in it is bounded, both ways (S5).** An output is read only against credit its
      owner grants, so with none the pipe fills and the program blocks in its write. Input is taken
      one message of any size, and more behind it up to 64 KiB. `input_written` says when a message
      has reached the program, so the owner takes the next one from a channel only then: a full
      pipe leaves the channel full, and its sender parked.
    - **The order of the end.** Every byte a program wrote is handed over, however slowly the owner
      grants credit, before that descriptor's `output_end`; and both of those come before `exit`.
    - **`stop()` never waits**, so a scope that ends stops all its programs at once. Only the
      destructor waits.
    - **A stop's grace is the whole group's (POSIX).** What the program started has it too when the
      program itself ends sooner, as a shell does, for as long as one of them holds one of its
      outputs. With none held nothing shows whether they run, so the group gets its SIGKILL at the
      program's end.
    - **Something that left the group** (a daemon's `setsid`) may hold an output for ever. An output
      that is quiet for 2 s after the program's end is given up; after a stop, each ends once what
      it held is read.
    - **`gone` says that nothing of the program runs**, however long its output is unread. Its
      owner then makes room for the rest, so `exit` follows, and with it the program's place among
      the live ones.
    - POSIX: one thread for each program, which polls its pipes and is also what forked it (Linux's
      parent-death signal fires when that thread ends). Windows: a blocking thread for each pipe
      that is open and one for the process, since an anonymous pipe has no overlapped I/O.
- **A table per app, as for `ws:N`** (`net_intrinsics.cpp:1569-1900`).
  - Handles are `proc:N`, at most 8 live per document (IO-P6).
  - A handle belongs to the calling document's scope. When the scope ends (a quit, an unmount, a
    reload), its programs are stopped, and forgotten at once, so none names a scheduler that goes
    with the scope (a load may place the document in another group):
    - POSIX: SIGTERM, then SIGKILL after 2 s;
    - Windows: `TerminateJobObject` at once.
  - The streams' `close_scope_streams` is the precedent.

**The scheduler.**

- **IO-9a** is an async host call, so the caller parks on its reply.
  - The call's `timeout` (30 s by default, capped by the host) stops the program, and the reply
    says `timed_out #t`.
  - Killing the caller (`kill`, or its scope's end) stops the program.
- **IO-9b's** waits are IO-1's: a receive on an output channel, a parked send on stdin.
  - `(ps)` shows them as `msg <channel>` and `send <channel>`.
  - `(ps)` gains a column, `os`, with the `proc:N` handles a process started.
- **Never on the read lane:** reactive reads have no host verbs that act.

**Migration (IO-P7).** An OS program is a host resource, so it can't travel (2.7).

- **Group moves** (`move_refusal`).
  - IO-9a needs nothing new: a running `proc-run` is an async call in flight, which is already
    refused.
  - IO-9b adds a refusal, `os_process`: a process that started a `proc:N` that is still live.
- **Snapshots** (`family_check`): the same refusal, and one more, by the program's channels: a
  family is refused while a live program's channel lies under what it would take, whoever started
  the program. An action often starts one and ends, and it is the channels a snapshot would leave
  behind. A program that has exited no longer counts; what is left in its channels does, as any
  channel's messages do.
- **SH17f** (moving an application into its own process): refused while the application has a live
  program. It already refuses a call in flight.
- **Not proposed:** leaving the program with the host and forwarding its channels to the moved
  process. That needs MC.9's "moved to" forwarding for keys homed in another host, which is
  unverified (6.2).

**Coverage entries (ariadne-coverage).**

- **`ariadne_proc_test` (gtest).** It covers:
  - spawning, and the Windows quoting round trip;
  - EOF both ways, exit codes and signals;
  - the timeout and the caps;
  - the stop at the scope's end;
  - the sandbox's refusal even when the verb is granted by name;
  - the grant token's rule that its programs are on the host's list.

  It runs a small helper built in the tree, `proc_echo`, instead of `cat` or `sh`, so it runs
  the same on Windows. `proc_echo` echoes stdin, writes N bytes, exits with a code, or sleeps.
- **Document tests:** `ari_proc_run` and `ari_proc_spawn` (`tests/*.ari`, ACV-8's discovery) run
  `proc_echo` under `ari test --proc-allow`.
- **Stubs:** `proc-run` and `proc-spawn` stubs in `cvc://testing/stubs.ari` (ACV-8, #1927), so a
  document's own tests can stub them without running programs.
- **Fuzzing:**
  - `fuzz_win_cmdline` checks the quoting helper against `CommandLineToArgvW`;
  - `fuzz_proc_pattern` covers the policy parser and the argument matcher.
- **arisrv:**
  - A relay test in which a client program names `proc-run` directly, through `apply` and as a
    string. Each is refused, and the relay keeps running. The ACV-9 relay probe gains the same
    cases.
  - A test reading arisrv's stderr for:
    - the start warnings and the `programs=` field;
    - the per-start and refusal lines, with arguments only for an unbounded start;
    - the shutdown count.
- **Sandboxed documents (IO-9c):**
  - the sheet's `proc:` rows;
  - a grant by name alone refused;
  - taking a grant back stops the programs;
  - out of process, the gate refusing a line that wasn't granted, and the child unable to start
    a program itself;
  - a kept answer, a trusted publisher's row and a shell entry's `proc_run` each granting lines
    without the sheet;
  - `app-open` unable to set `proc_run`;
  - a line the host no longer allows dropped, with its warning.
- **Listings:** the verbs in ARIADNE_SPEC's verb table and in `ari-coverage.txt`'s counts, as for
  every verb.
- **CI:** Linux and Windows on every PR, macOS on master or with the `macos` label, since the spawn code differs on each. The BSDs build at a release tag only, and Haiku not yet (6.5.2).

**Size.** IO-9a is 11-15 engineer-days, IO-9b 5-7, and IO-9c 5-7 (section 9).

## 6. Constraints

### 6.1 The async stackless scheduler

- **New scheduler state.** A parked sender (`wait`) is a new park kind beside `recv_path`. A
  receive that makes room wakes the senders in FIFO order. Both schedulers need it: the sync
  `scheduler` too, since `cvc exec` and the coordinator use it.
- **Cost when unused.** The new work is one lookup in the channel's declared policy, made only for
  keys with a policy. Undeclared keys take today's path (R8).
  - Per state-exec-perf's rules, IO-1 needs an A/B run of the msg rows in a quiet window before it
    merges.
- **The read lane is unaffected.** It has no `msg-*`, and `print` isn't on it.
- **Actions.** An action's `print` to a full `stdout` parks the action, as a `msg-recv` would.
  - The action lane's time cap still applies, so a parent that never reads its child's output
    stops the child with the cap's error, not with a hang.

### 6.2 Migration (MC, SH17f)

- **The binding travels.** It is three strings in the process record, written by the codec
  (MC.3's park state is the precedent).
- **What a family snapshot gains:**
  - a channel's closed flag and policy, beside its pending messages (MC.6);
  - a parked sender's wait.
- **The host edge never moves.** It belongs to the host process. A moved process's sends to the
  outermost document's `stdout` reach it the way MC.9's forwarding sends messages home: the key
  has a home. Unverified: MC.9 is not built, so check it then.
- **SH17f** refuses a move while a sender is parked on a channel homed in the shell. It already
  refuses a call in flight, the same case.
- **OS programs** (5.10, IO-P7).
  - `move_refusal`, `family_check` and SH17f refuse a family that started a live `proc:N`.
  - IO-9a's calls need nothing new: a call in flight is already refused.
- **Sequencing.** These edit `state_value_codec.*` and `async_scheduler.cpp`, which MC.9-MC.11
  are about to change. So IO-1 and IO-2 start after MC.9-MC.11 merge, or take only the
  scheduler part first and the codec part after (IO-Q14). Joe chose the scheduler part first
  (IO-Q14 (b), 2026-12-24). IO-1's scheduler part goes ahead of MC.9-MC.11, and the two snapshot
  items above come with its codec part, after them. Until then a move refuses a process or family
  with a channel policy, an end or a parked sender.

### 6.3 WASM guests under `poll(budget)`

- A guest never blocks the host thread. A full or empty channel is a `PendingImport`, the
  activation returns `waiting`, and the scheduler wakes it when the channel changes (5.7).
- The step charge for bytes stays (a step per 256 bytes).
- IO-6 comes after W-1, so the activation contract it extends is the shared one.

### 6.4 Back-pressure, buffering, EOF and close

| | stdin | stdout | stderr | other channels |
|---|---|---|---|---|
| Unit | a line (or a 64 KiB chunk) | what was sent | what was sent | what was sent |
| Capacity | 64 KiB | 64 KiB | 64 KiB | 1024 messages, or declared |
| Full | the edge's reader waits | the writer parks | drop, counted | declared (`drop` by default) |
| End | `done` at the OS's EOF | the edge closes it `gone` on EPIPE | as stdout | `msg-close` |
| Edge buffering | none (a line is a message) | line-buffered to a tty, 64 KiB blocks to a pipe or file | unbuffered | — |

- **Exit.** At a document's quit the edge drains `stdout` and `stderr` before the host exits:
  bounded by 2 s, then counted as lost, as `finish_signals(2.0)` bounds signals.
  `stdio_edge::finish(limit)` (IO-3a) is that bound. On Windows it cancels the write that is
  stuck. On POSIX nothing ends a blocked write but its reader, so the writer thread is left behind,
  holding only its own state: it writes nothing more and never calls the host.
  - The host's own last lines, and those of a library in it, would wait for the same reader.
    `stdio_edge::drop_stuck()` points the descriptor finish gave up on at the null device, and the
    other output's where the two are one pipe (`2>&1`). ari's exit lines go through an edge of their
    own, with the same bound (`LiveWarnings::say`).
  - The two outputs share one writer thread, so a reader of `stderr` that stopped reading holds
    `stdout` up behind it, and the reverse. A thread for each would need a rule for `2>&1`, whose
    order the one thread keeps.
- **A sub-app's quit** closes its `own` channels `done`.

### 6.5 Windows and POSIX

POSIX here means six systems: Linux, macOS, FreeBSD, OpenBSD, NetBSD and Haiku.

- **What is published.** libcvc publishes the first five. The three BSDs are built by the cvcpkg.org fleet at a release tag (`publish-cvcpkg.yml` `fleet-bsd-haiku`).
- **Haiku is declared, not built.** libcvc and ari have Haiku recipe rows, but nothing builds them yet (`publish-cvcpkg.yml:278-280`).
- **One code path.** All six take `process.cpp`'s `#else // POSIX` path.
- **Haiku counts as POSIX for this design.** It is not certified, and its headers claim POSIX.1-2008 without XSI. But every call below is in its libroot and behaves as POSIX says. Where Haiku or a BSD differs, 6.5.1 says how.
- **No processes in the browser or WASI builds.**

| | POSIX | Windows | What the edge does |
|---|---|---|---|
| Is it a terminal | `isatty`, on all six | `_isatty` is true for NUL too; use `GetFileType` plus `GetConsoleMode` | one helper, `host_info`'s, extended |
| Writing text to a terminal | bytes | `WriteConsoleW` (UTF-16), or `SetConsoleOutputCP(CP_UTF8)`; the CRT translates `\n` in text mode | the console path for a console; `_O_BINARY` on pipes and files so bytes pass unchanged (R1) |
| Reading input | `read` on a thread | `ReadFile` on a thread for a pipe or file; `ReadConsoleW` for a console (Ctrl-Z is EOF) | a reader thread on both |
| Waiting | `poll` would work, but `O_NONBLOCK` on an inherited tty leaks to the user's shell | anonymous pipes can't be waited on with sockets | threads (5.4) |
| A reader that left | `SIGPIPE`, then `EPIPE`. Which thread gets the signal differs by system (6.5.1) | `ERROR_NO_DATA` / `ERROR_BROKEN_PIPE` | the hosts ignore SIGPIPE; a process-wide `SIG_IGN` holds on all six. Close `stdout` `gone` |
| Handing fds to a child | `O_CLOEXEC` and `dup2`, then the rest closed: `close_range` on Linux, `closefrom` on the BSDs, a loop on macOS and Haiku (6.5.1) | `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` | SH17a already does both, with a loop off Linux; nothing new |
| Running a program (5.10) | `fork`, `setsid`, `dup2`, the rest closed, then `execve` of an absolute path. It dies with the host only on Linux (`PR_SET_PDEATHSIG`) and FreeBSD (`procctl(PROC_PDEATHSIG_CTL)`) | `CreateProcessW` with `lpApplicationName`, the handle list and a job per program; batch files refused | one helper in `cvc/core/process`, from SH17a's code |
| Ctrl-C | SIGINT to the group | `CTRL_C_EVENT` to the console group | `host_signals` and `on_signal:`; on Windows a console control handler gives a host that traps signals SIGINT for Ctrl-C and Ctrl-Break and SIGTERM for a close, a log-off or a shutdown (IO-3a) |
| Browser and WASI builds | — | — | xterm.js or the page console; under node, WASI fds. `proc-*` is refused, since `can_run()` is false |

#### 6.5.1 The six POSIX systems

These were read from each system's sources on 2026-12-24:

- FreeBSD: `main` and the release tags from 9.1 to 15.2;
- OpenBSD: `master` (8.0 is current);
- NetBSD: `netbsd-10` and `netbsd-11` (11.1 is current);
- Haiku: R1/beta5, R1/beta6 (released 2026-08-26) and `master`.

None of it has run on a BSD or Haiku host (6.6).

| | Linux | macOS | FreeBSD | OpenBSD | NetBSD | Haiku |
|---|---|---|---|---|---|---|
| CI today | every PR | master, or a PR with the `macos` label | the fleet at a tag, tests off | the same | the same | not built |
| Close-on-exec pipes | `pipe2` | `pipe`, then `FD_CLOEXEC`: a window (below) | `pipe2` (10.0) | `pipe2` (5.7) | `pipe2` (6.0) | `pipe2` from R1/beta6; beta5 has the window |
| The rest closed in the child | `close_range`; where it fails (a kernel before 5.9, a seccomp filter), each fd `/proc/self/fd` lists, else a loop to 65536 | a loop to `min(_SC_OPEN_MAX, 65536)` | `closefrom` (8.0) | `closefrom`; `EBADF` means nothing was open | `closefrom`, which is `fcntl(F_CLOSEM)` | a loop to `_SC_OPEN_MAX`, the fd table's size (256 by default, at most 8192). That covers every fd |
| Dies with the host | `PR_SET_PDEATHSIG`, tied to the forking thread, which waits for the program anyway | no | `procctl(PROC_PDEATHSIG_CTL)` (11.2), on the host process's exit | no | no | no: orphans move to the kernel team |
| A program's own children | `kill(-pid)` | the same | the same | the same | the same | the same. Killing a team doesn't kill its child teams, so only the group reaches them |
| SIGPIPE from a pipe write | goes to the writing thread | `F_SETNOSIGPIPE` | goes to the writing thread; no `F_SETNOSIGPIPE` | goes to the writing thread; no `F_SETNOSIGPIPE` | **goes to the whole process**; `F_SETNOSIGPIPE` | goes to the writing thread; no `F_SETNOSIGPIPE` |
| Reaping: `waitid(WNOHANG \| WNOWAIT)` | yes | yes | since 9.2 | since 7.3 (by commit date) | in 10 and 11 | since R1/beta5. Leaves the info untouched when nothing is ready, so it is zeroed first |
| The loader's path variable | `LD_LIBRARY_PATH`, not passed | `DYLD_*`, not passed | `LD_LIBRARY_PATH`, not passed | the same | the same | `LIBRARY_PATH`, set at boot (below) |
| ptys, for IO-3's tests | `posix_openpt` | the same | the same | the same | the same | the same; `openpty` only in libbsd |
| Limits a future flag could use | `RLIMIT_AS`; cgroups | `setrlimit` (`RLIMIT_AS` unverified) | `RLIMIT_AS` | `RLIMIT_DATA`; there is no `RLIMIT_AS` | `RLIMIT_AS`; `RLIMIT_DATA` covers only `sbrk` | none: only `RLIMIT_NOFILE` works, and its hard limit can't be lowered |
| Oldest release that works | glibc 2.35 (the build floor) | 13.0 (the deployment target) | 10.0; 11.2 with `procctl` | 7.3 (the fleet builds 7.7) | 10 | R1/beta5 through the fallbacks; R1/beta6 recommended |

**The calls every column shares:**
- `fork` in a threaded process: the child has one thread, and may make only async-signal-safe calls until `execve`.
- `execve` of an absolute path.
- `F_DUPFD_CLOEXEC`, `dup2` and `setsid`.
- `sigaction`, `pthread_sigmask` and `sigwait`.
- `kill(-pid)`, `waitid` and `poll`.

`kill(-pid)` still reaches the group after its leader has exited but before it is reaped. FreeBSD removes the leader from its group only when it is reaped. Haiku keeps a group as long as it has live members.

**`poll`, read the same way everywhere.**
- `POLLIN`, `POLLHUP` or `POLLERR` means read now. `POLLOUT`, `POLLERR` or `POLLHUP` means write now.
- How each system reports an end:
  - OpenBSD and Haiku may report the end of a pipe as `POLLHUP` alone.
  - Haiku's write end reports `POLLERR` once the reader has gone, never `POLLHUP`.
  - FreeBSD's write end reports `POLLOUT` and `POLLHUP` together.
- `O_NONBLOCK` gives `EAGAIN`, which equals `EWOULDBLOCK` on all six.
- `select` is never used: NetBSD's `FD_SETSIZE` is 256.
- Nothing relies on `PIPE_BUF`, which is 512 on FreeBSD and 4096 on Linux and Haiku, because each pipe has one writer.

**The pipe window.**
- Where there is no `pipe2` (macOS, and Haiku R1/beta5), the code calls `pipe` and then sets `FD_CLOEXEC`. In between, a fork in another thread can keep a copy of a pipe end.
- If that copy is the stdin write end, the program never sees its input end, and runs until its timeout.
- The code picks `pipe2` with a configure check (`check_cxx_symbol_exists`), not a list of systems, so Haiku gets it from R1/beta6 on.
- Never test `B_HAIKU_VERSION >= B_HAIKU_VERSION_1_BETA_6`. Beta5 doesn't define that constant, so the test is true there.

**Closing the rest.**
- The child moves the report pipe's end to fd 3, marks it close-on-exec, and closes everything from fd 4 up, as SH17a does:
  - Linux: `close_range(4, ~0)`. Where it fails (`ENOSYS` before 5.9, `EPERM` from a seccomp filter), each fd that `/proc/self/fd` lists, read with `open` and `getdents64` into a buffer on the stack (async-signal-safe), and only if `/proc` can't be read, the loop;
  - the three BSDs: `closefrom(4)`, where a configure check finds it;
  - everywhere else: the loop.
- The loop stops at 65536 on macOS and Linux. On macOS an fd above the cap would be inherited, so this states that bound. On Linux the loop is the last resort, and a container's limit can be 2^30: a billion `close` calls per start, with the host waiting for the exec.
- On FreeBSD the per-process fd limit grows with memory, and past about 2.3 GiB it is above 65536. So the loop meant about 65,000 `close` calls per start there.
- Haiku keeps the loop, which covers every fd there. Its `closefrom` is only in libbsd, which needs `-lbsd` and `_DEFAULT_SOURCE`, and libcvc's `CMAKE_CXX_EXTENSIONS OFF` hides it. So the check is turned off on Haiku explicitly.

**Dying with the host (S14).**
- Linux and FreeBSD kill the program when the host dies. FreeBSD's signal fires when the host process exits, not one of its threads, and an exec of a set-uid program clears it.
- macOS, OpenBSD, NetBSD and Haiku have no such call. A host that crashes leaves its programs running under init (on Haiku, the kernel team).
- No SIGHUP arrives either: after `setsid`, the program's group has no parent in its session from the start, so the terminal's hangup rule never fires.
- Section 10's advice applies to all four: a program that must not outlive the host should watch its stdin for EOF.

**SIGPIPE.**
- The hosts set `SIG_IGN`. That is process-wide, and it holds everywhere.
- `run()` and each IO-9b `Stream`'s thread also block SIGPIPE in their own mask and take back any that arrives.
- That works where a pipe write signals only the writing thread: Linux, FreeBSD, OpenBSD and Haiku.
- NetBSD signals the whole process, so another thread that has SIGPIPE unblocked would die of it. There, what protects the host is `F_SETNOSIGPIPE` (or `pipe2`'s `O_NOSIGPIPE`) on every write end the host owns.
- NetBSD only defines `F_SETNOSIGPIPE` under its default `_NETBSD_SOURCE`, which any `_POSIX_C_SOURCE` turns off. So no libcvc file defines `_POSIX_C_SOURCE`, and the NetBSD build fails outright if `F_SETNOSIGPIPE` is missing.

**Haiku's teams.**

A Haiku process is a team. Its pid is its team id, and also its main thread's id. `fork` makes an ordinary child team, and `setsid`, process groups and `kill(-pgid)` work as POSIX says. The differences:
- Killing a team with the native `kill_team` kills none of its child teams. They move to the kernel team and keep running. Only the process group stops them, which is what `kill(-pid)` does.
- A team killed that way ends with `SIGKILLTHR` (21), which `signal_name` names.
- Its signal numbers, wait-status bits and errno values (which are negative) are not Linux's. The code uses only signal names, the `W*` macros and `strerror`, and never passes an errno on as an exit code.
- `load_image`, Haiku's native way to start a program, is not used. It takes no file actions and can't give the program a session of its own.
- `posix_spawn` has two problems:
  - its `POSIX_SPAWN_SETSID` flag is broken in R1/beta5;
  - in R1/beta6, its `vfork` path can deadlock in `malloc` when the host has other threads.

  `spawn_detached` passes no file actions or flags, which takes the `load_image` path instead. Its child starts with every signal at its default, an empty mask, and the caller's group.
- There is no `/proc`; `self_path` walks `get_next_image_info` instead. There is no `epoll`, and `kqueue` is only in libbsd.

**Haiku's environment.**
- Haiku's loader finds libraries through `LIBRARY_PATH`. Haiku's boot script sets it to include `~/config/lib` and `~/config/non-packaged/lib` (`data/system/boot/SetupEnvironment:31`).
- Haiku's fixed list doesn't name `LIBRARY_PATH` yet: whether it should, with the host's own value (which a call can't set), is open (IO-Q20). Until then a Haiku host whose programs need those folders passes `--proc-env LIBRARY_PATH`.
- Haiku's default `PATH` begins with `.` (`:30`). Whether the `PATH` a program gets should drop empty and relative entries, on all six systems, is open (IO-Q21); today it is passed as the host has it. `find_program` already skips them when the host looks up a program's name.

**`posix_spawn`.**
- Only `spawn_detached` uses it.
- The BSDs have no `POSIX_SPAWN_SETSID`, so `run()` stays on `fork`.
- OpenBSD's `posix_spawn` returns 0 even when the exec fails, so `spawn_detached` there can't tell a missing program from one that started.
- NetBSD's reports a missing or unloadable program at once.

**OpenBSD's `pledge`.**
- No libcvc host calls `pledge`.
- A host that did would need the `proc` and `exec` promises for `run()`.
- Its programs would start unpledged unless it set exec promises.

**The limits (IO-P6).**
- IO-9a's six limit flags are counters and clocks the host keeps: live programs, starts per minute, the timeout, the kill grace, the output cap and the channel capacity.
- None uses `setrlimit`, so all six hold the same on every system.
- No POSIX build bounds a program's memory, CPU time, descriptors or number of processes.
- A later flag that did would use:
  - `RLIMIT_AS` on Linux, FreeBSD and NetBSD;
  - `RLIMIT_DATA` on OpenBSD;
  - nothing on Haiku. There the host refuses the flag at startup and says why, rather than ignoring it.
- `RLIMIT_NPROC` counts processes per user, not per program, everywhere it exists, and Haiku has none.

**Terminals (IO-3).**
- `isatty`, `termios` and `TIOCGWINSZ` are on all six, and `host_info` and `term_graphics` use only those.
- A program never gets a tty (S12).
- IO-3's tests that need a pty open one with `posix_openpt`, `grantpt`, `unlockpt` and `ptsname`. Every C library here has them, Haiku's included, and the tests set `FD_CLOEXEC` themselves.
- `openpty` is not used, because its header and library differ on each system:
  - `<pty.h>` on Linux;
  - `<util.h>` on macOS, OpenBSD and NetBSD;
  - `<libutil.h>` with `-lutil` on FreeBSD;
  - libbsd on Haiku.
- A third-party run passed 65% of its pty tests on Haiku R1/beta5, so expect skips there.
- tvision is a stub on OpenBSD and Haiku.

#### 6.5.2 What each system gets

| | `proc-run` (IO-9a) | arisrv's programs | Sandboxed documents (IO-9c) | WASM guests (IO-6) | Tested by |
|---|---|---|---|---|---|
| Linux | all of 5.10 | yes | out of process; confined once SH17e lands (#1943) | wasmtime | every PR |
| Windows | all of 5.10 | yes | out of process, confined (SH17e-1) | wasmtime | every PR |
| macOS | all of 5.10 except S14's clause about a host crash (section 10) | yes | out of process; confinement still open | wasmtime | master, or the `macos` label |
| FreeBSD | all of 5.10; S14's clause about a host crash from 11.2 (`procctl`) | yes | out of process, not confined (`sandbox_confine.h:66-69`); memory figures read 0 | WAMR | a release build; no tests |
| OpenBSD | the same as macOS; also `spawn_detached` can't tell a missing program | yes | out of process, not confined; memory figures read 0 | WAMR | a release build; no tests |
| NetBSD | the same as macOS | yes | out of process, not confined; memory figures read 0 | WAMR | a release build; no tests |
| Haiku | the same as macOS | no: arisrv needs gRPC, which Haiku doesn't have | in process only: there is no protobuf, so no sandbox processes, and `sandbox_verb_allowed` is the only gate | none: arix has no Haiku row | nothing yet |
| Browser, WASI | refused: "this build cannot run programs" | — | — | the page, or node | every PR |

### 6.6 Measured or checked, and not

- Nothing in this document was run.
- F1 and F2 need a test each before anything else, and IO-0 starts with those tests.
- The A/B runs IO-1 needs are listed in 6.1.
- 6.5.1's BSD and Haiku columns were read from each system's sources, not run: no CI job runs
  libcvc's tests on a BSD or Haiku host, and nothing builds the Haiku rows yet.
- Linux's `/proc/self/fd` walk runs in CI only because a test asks for it
  (`RunRequest::close_by_listing`, in `ItInheritsNoDescriptorButItsThree`, which needs no raised
  descriptor limit and holds an inheritable fd at 64, above the child's report pipe at 3; the child
  exits rather than fall back to its loop if the walk fails). No CI
  job has a kernel before 5.9 or a seccomp filter that refuses `close_range`, and GitHub's runners
  can't raise the limit past 65536, so the case of an fd above it skips there.
- The best-fit mapping (5.10) was checked on Windows with code page 1252, by a test that reads
  `proc_echo`'s arguments as a C `main()` gets them, and by `ari_proc_run`, whose `--proc-env`
  values read `caf\xe9 ??` and `Leczyca` in a narrow argv. The `cvc_exec_proc_*` ctests check a
  host's own command line on Windows: a batch file's quoting, a flag only in the code page, a
  value two arguments read alike, and an argument the code page splits. The last three are added
  only where the build machine's code page best-fits that way (874 and 1250-1258; 1250, 1252 and
  1254 for the split), read from its registry when CMake runs. Other code pages, the DBCS ones
  above all, were not run.

## 7. Security

Anything that exposes I/O to clients gets a security section. This libcvc is used in more
critical settings now, and a relay was recently found crashable by any client: under
`client_programs:`, one malformed `let` brought it down (transfix/libcvc#1929, fixed in 4.0.20).

**Who could reach stdio, and what each gets:**

| Principal | stdin | stdout and stderr | Terminal |
|---|---|---|---|
| The outermost local document (trusted) | the OS's, except under a full-screen UI | the OS's | escaped; raw with the host's `--stdio-raw` (IO-Q11) |
| A component | its document's | its document's | as its document |
| A sub-app (`load:`, `mounts:`) | only with `delegate.stdin` and `stdin: inherit` | `own` unless the parent passes more | never raw |
| A sandboxed document (`file:`, `remote:`), in or out of process | `null` unless granted | its application's log | never raw (F1) |
| A WASM guest | its caller's binding, or `null` | its caller's binding | never raw |
| A relay client's program or guest | none | none: results only | never |
| A relay's server document | `null` | the relay's log, labelled | never |

**OS programs (5.10).**

- **Who may run them:**
  - the outermost local document, when the host allows it;
  - a local sub-app granted `proc.run` lines;
  - a sandboxed document granted lines by the user on its sheet, run in the shell;
  - a relay's server document, with arisrv's lines.
- **Who never may:** relay clients' programs and guests, and WASM guests, by any grant.
- **Terminal output.** A program's output reaches a terminal only through a channel and the edge,
  so S3 and S4 hold for it too.

**The rules:**

- **S1.** No fd numbers, and no paths, reach the DSL. A descriptor is a host-held capability
  named by a handle (5.9).
- **S2.** A name resolves only within the process's chroot and its grants. The rest of the
  channel layer already does this.
  - F2 must be fixed first, or a send-only stdout grant would also be readable.
- **S3.** Control characters reach a terminal raw only from the outermost document, and only
  when the host runs with `--stdio-raw`.
  - Otherwise, when the destination is a terminal, the edge escapes C0 and C1 controls as `\xNN`:
    everything but `\n`, `\t`, and `\r` before `\n`. That covers ESC, BEL, OSC, CSI and DCS. It is
    what F1 needs today, for `print` too.
  - Toward a pipe or a file, bytes pass unchanged (R1): the user built that pipeline, and its
    consumer decides.
- **S4.** A full-screen UI's tty is never written by a program (5.4). Its lines go to a log, and a
  log is always labelled and escaped: `--stdio-raw` never applies there.
- **S5.** Every queue is bounded (5.3, 6.4).
  - stderr drops, so error output from untrusted code never stalls a host.
  - The SH17 log keeps its 100 lines a second.
  - The relay's log labels each line and caps bytes per frame.
- **S6.** A writer that blocks forever is ended by the lane's own caps: an action's time cap, a
  guest's gas, the sandbox's "stopped reading" kill. Never by a hang in the shell.
- **S7.** stdin is raw input. Only the outermost document gets it, and modules get it by
  `delegate.stdin`, as keys and signals work now. A password typed on a piped stdin is
  then no more exposed than one typed into a field.
- **S8.** Relay clients reach no stdio. `client_programs:` and `client_guests:` keep their
  default-deny environments. Output comes back only as the program's capped result.
- **S9.** The new parsers face untrusted input: the `out` kind on the SH17 pipe and the edge's
  line splitter. Both join `fuzz_sh17_pipe` and a new `fuzz_stdio_edge`.
- **S10.** Labels can't be forged.
  - A sub-app's or guest's lines in a log carry their source, added by the host and never taken
    from the text.
  - A line can't end early and fake the next label, because the escaping in S3 covers `\r`.
  - Escaping alone was not enough: S3 leaves `\n` as it is, so a message with a newline in it
    could start a line that looked like another source's. `each_stdio_line` (IO-3a) splits labelled
    output at every newline and labels each piece. A piece is at most 4 KiB, and the rest of a
    longer line follows as the next. Labelled output is escaped toward pipes and files too, and
    covers what a log's reader may take for a line's end or a change of direction (U+2028, U+2029
    and the bidi controls), as `proc-run`'s log lines do.
  - A label is escaped too, `]` included, so a mount's name can't end its own label.
- **S11. No shell, and only the programs and arguments the host named.**
  - `proc-run` takes an argument list, never a command line to parse.
  - The program must be on the host's list, fixed to an absolute path at startup. On Windows,
    batch files are refused.
  - Every argument must match one of the operator's lines, checked by a linear matcher. No
    placeholder matches a leading `-`.
  - A `*` line takes any arguments for its program. Only the operator writes one, and every host
    warns of it.
  - Any program, with any arguments, needs `--proc-allow-any` on the command line. Only the
    outermost local document gets it, or arisrv's server document when its operator passes it.
    The host shows it from start to exit.
- **S12. A program gets three pipes or NUL, and nothing else.**
  - No other handle is inherited: Windows uses the handle list, POSIX uses CLOEXEC and closes
    every descriptor from 4 up in the child (`close_range`, `closefrom` or a loop, 6.5.1). On
    macOS the loop stops at 65536, so an fd of the host's above it that is not close-on-exec
    would be inherited there. On Linux the loop is the last resort, after `close_range` and
    `/proc/self/fd`, and stops there too: where both fail (a kernel before 5.9 or a seccomp
    filter, and no `/proc`), such an fd is inherited as on macOS.
  - It gets no tty. Its output reaches a terminal only through a channel and the edge, so S3 and
    S4 hold for it.
- **S13. A clean environment, every value from the host.**
  - The host's environment carries tokens: `--credential-env` reads them from it (ARIADNE.md
    §10.3).
  - So a program gets a short fixed list and the host's `--proc-env` names. A call may choose
    among those names, but never sets a value (IO-P5).
- **S14. A program never outlives what started it.** It is stopped:
  - at its scope's end;
  - when its grant is taken back;
  - when the host exits (the job; PDEATHSIG on Linux; `procctl` on FreeBSD; the gap on macOS,
    OpenBSD, NetBSD and Haiku is in section 10);
  - at its timeout.

  The number live per document and the starts per minute are bounded. All the limits are host
  flags (IO-P6).
- **S15. Who gets programs, and how.**
  - The outermost local document, when the host allows them.
  - A local sub-app, through `proc.run` lines from its parent.
  - A sandboxed document, through lines the user grants (IO-P9): on its sheet, kept as other
    grants are, carried by a publisher the user trusts, or written in a shell entry. Never by a
    verb's name alone, never by a document for itself or another, and never `*` or any-program.
    Its programs run in the shell, never in the sandbox.
  - A relay's server document, through arisrv's lines (S16).
  - Never: relay clients' programs and guests, and WASM guests.
- **S16. Under arisrv, client input reaches a program only through a checked placeholder,
  unless the operator turned on an unbounded line.**
  - Clients' code runs in environments that refuse `proc-*` outright.
  - `*` lines and `--proc-allow-any` are off by default (IO-P8). An operator who passes them
    gets:
    - arisrv's warnings at start, in `relay up` and at shutdown;
    - a log line for every start through them, with its arguments.
  - Environment values never come from the document.
  - Types and sizes are checked before the linear matcher, which is fuzzed. A refusal is a
    catchable exception, never a crash (transfix/libcvc#1929's lesson).

## 8. Decisions

Joe answered all sixteen on 2026-12-19, one by one, through the coordinating session. His choice
is in the last column. Fourteen are the recommendation. IO-Q9 and IO-Q15 go further: see 5.5.1,
5.10 and 8.1.

| # | Question | Options | Recommendation | Joe's answer |
|---|---|---|---|---|
| **IO-Q1** | What carries stdio | (a) message channels, extended; (b) byte streams on a local transport; (c) media streams; (d) a new port type | **(a)**, borrowing (b)'s end codes and writable-wait (section 4) | (a) |
| **IO-Q2** | Where the binding lives | (a) per process, inherited at spawn, defaulting to the document's channels; (b) per document only | **(a)**: the exec console's per-entry capture needs it, and it is how Erlang does it | (a) |
| **IO-Q3** | New verbs | (a) none: `print` plus `msg-*`; (b) `eprint` and `read-line` only; (c) a full set (`write`, `read`, `read-bytes`, ...) | **(b)**. Raw writes are `msg-send` | (b) |
| **IO-Q4** | What `print` does | (a) stays on `std::cout`; (b) goes to the process's `stdout`, and the edge writes it to fd 1 unchanged | **(b)**: same bytes when nothing redirects (R7) | (b) |
| **IO-Q5** | An end | (a) `msg-close` with `room-stream-close`'s codes: nil after `done`, a raise after the rest; (b) an in-band end message | **(a)** | (a) |
| **IO-Q6** | Back-pressure | (a) per-channel `capacity` and `full: wait / refuse / drop` in `channels:`, defaults in 6.4; (b) `refuse` only, with a `msg-writable` wait; (c) none | **(a)** | (a) |
| **IO-Q7** | Direction on grants, and F2 | (a) fix F2 now (`ro` = receive only, with a test), then add `send` and `recv`; (b) only the new modes | **(a)**: F2 is a gap whether or not stdio is built | (a) |
| **IO-Q8** | A sub-app's default | (a) `own` (to its application's log), passed by `stdio:`; (b) `inherit`, as Unix does | **(a)**: the parent chooses, as with `argv`; SH17 children already behave this way | (a) |
| **IO-Q9** | Tee | (a) observers on the state bus only; (b) also a DSL `tee:` | **(a)** now, (b) when asked | **(b)**: observers, and a DSL `tee:` now (5.5.1) |
| **IO-Q10** | stdout under a full-screen UI | (a) to the log and a console view, counted at exit; (b) held and printed at exit; (c) written anyway | **(a)** | (a) |
| **IO-Q11** | Terminal control characters (F1) | (a) escape them toward a terminal unless the outermost document runs with `--stdio-raw`, and pass bytes unchanged to pipes and files; (b) escape them toward a terminal always; (c) leave them | **(a)**, and as IO-0, before the rest | (a) |
| **IO-Q12** | WASM guests | (a) WASI fds 0-2 on the binding, parking as a `PendingImport`, after W-1; (b) keep the stubs | **(a)** | (a) |
| **IO-Q13** | Relay | (a) clients get none; the server document's goes to the labelled log; a stream bridge later (IO-7); (b) also let clients read a server document's stdout | **(a)** | (a) |
| **IO-Q14** | Order against MC.9-MC.11 | (a) IO-1 and IO-2 after MC.9-MC.11 merge; (b) the scheduler part now and the codec part after; (c) ahead of them | **(a)**, since Joe's order puts MC.9-MC.11 next | (a), moved to **(b)** on 2026-12-24: "Start IO-1 now" |
| **IO-Q15** | Descriptors in general | (a) capability handles bound to channels, files and sockets later, no OS child processes; (b) an OS `proc-run` now | **(a)**, sized when asked | **(b)**, with (a) for files and sockets later: `proc-run` now (5.10, 8.1) |
| **IO-Q16** | Where it is tracked | (a) this new workstream, `ariadne-stdio`; (b) inside state-exec-lang or libcvc | **(a)** | (a) |

### 8.1 What `proc-run` raises

Joe's IO-Q15 answer opened these, and he answered them on 2026-12-19. His answer is in the last
column: quoted where he wrote his own, otherwise the option's letter. Three answers are the
recommendation (P1, P5, P7). P2, P3, P4 and P6 changed the design (5.10).

| # | Question | Options | Recommendation | Joe's answer |
|---|---|---|---|---|
| **IO-P1** | Which form first | (a) to completion first (IO-9a: one call, its output captured and capped), right after IO-0, with none of IO-1..IO-3 needed; streaming (IO-9b) after IO-3; (b) streaming only, after IO-3 | **(a)**: useful months earlier, and IO-9b reuses all of its spawn code | (a) |
| **IO-P2** | What the host allows | (a) named programs (`--proc-allow`, `--proc-policy`), with any arguments; (b) also an argument pattern per program; (c) any program, once a `--proc` flag is on | **(a)**, and (b) when asked | "named and argument patterns by default but allow any program if the user requests it": (b) by default, and (c) on the user's request (`--proc-allow-any`) |
| **IO-P3** | Which hosts take the flags | (a) `cvc exec`, `ari` (run, `--headless`, test) and `arigl`; never arisrv, arisrvx, browser or WASI builds, or `ari-sandbox`; (b) also arisrv's server document | **(a)**: a server document acts on what clients send | **(b)**: "Also arisrv" |
| **IO-P4** | Who, below the outermost document | (a) a local mounted document granted `{proc.run: [...]}` by its parent; never a sandboxed principal, not even by the user on its sheet; (b) only the outermost document; (c) as (a), and the user may also grant a sandboxed document a program on its sheet | **(a)** | **(c)**: "Also user-granted sandbox" |
| **IO-P5** | Environment and working folder | (a) a clean environment, plus the names the call passes from a list the host allows. The clean environment is a short fixed list: `PATH`, `HOME` or `USERPROFILE`, `SYSTEMROOT`, `TEMP`, `LANG` and the like. The working folder is the host's, or one under it; (b) the host's whole environment and any folder | **(a)**: the host's environment holds tokens (S13) | (a) |
| **IO-P6** | Limits | (a) 8 live programs per document; IO-9a: a 30 s timeout and 1 MiB per captured stream; IO-9b: 64 KiB `wait` channels; a stop is SIGTERM, then SIGKILL after 2 s (Windows: the job at once); (b) other numbers | **(a)**, each a host flag later if needed | "proposed limits but make them host flags now" |
| **IO-P7** | Migration | (a) refuse to move a family that started a live program (group moves, snapshots, SH17f); (b) kill the program on a move; (c) leave it with the host and forward its channels (needs MC.9) | **(a)** | (a) |

`tee:`'s rules in 5.5.1 were recommendations too, though not a separate question:

- a copy is one hop;
- `wait` copies pace the sender, and other copies drop.

Joe can change them in review.

### 8.2 What the IO-P answers left open

Joe answered all three on 2026-12-19. His choice is in the last column, and two go past the
recommendation (5.10 carries them). Nothing about `proc-run` is open now.

| # | Question | Options | Recommendation | Joe's answer |
|---|---|---|---|---|
| **IO-P8** | arisrv and the unbounded lines (IO-P2's "any program" meets IO-P3's "Also arisrv") | (a) arisrv refuses `--proc-allow-any` and `*` lines at startup; (b) the operator may turn on either, with the same warning | **(a)**: a server document's data can come from clients, and those two pass it through unchecked | **(b)**: "Operator may enable" |
| **IO-P9** | Whether a sandboxed document's program grant is asked again | (a) kept with the sheet's other answers and taken back in *Permissions...*, but never carried by *Always trust this publisher* and never granted by a shell entry: the sheet asks on the first open; (b) the sheet asks on every open; (c) as other grants: kept, carried by a trusted publisher, and grantable by a shell entry | **(a)** | **(c)**: "Like other grants" |
| **IO-P10** | The argument pattern language | (a) literals and typed placeholders (`{int}`, `{word}`, `{path}`, `{text}`, and `{text}...` last), none matching a leading `-`; (b) a glob per argument; (c) regular expressions on a linear-time engine | **(a)**: it says what each argument is, refuses options by construction, and needs no regex engine | (a): "Typed placeholders" |

One addition was not a question: `--proc-rate` (60 starts a minute per document) is a limit Joe
didn't list. It is there for arisrv's sake, and is a default he can change in review.

## 9. Phases

Sizes are engineer-days, for ordering and comparing, as in SH17 and SCOPING.md of state-exec-lang.

| Phase | Content | Needs | Size |
|---|---|---|---|
| **IO-0** | The two gaps, two PRs. (a) F2: a test that a module granted a channel `ro` can't send on it, then `resolve_channel` honours the mode. (b) F1: a test that a document's `print` of ESC under `ari run` reaches the screen, then the S3 escaping on a terminal and print routed to the log under a full-screen UI (IO-Q10, IO-Q11). Also F3's two stale lines | IO-Q7, IO-Q10, IO-Q11 | 2-4 |
| **IO-0c** | The spec: this design as `docs/roadmap/ARIADNE_STDIO.md` in libcvc, with each answer to section 8 | Joe's answers | 1-2 |
| **IO-1** | Channels gain `msg-close`, capacity and `full:` policies, the parked sender in both schedulers, `msg-stats`, and the codec carrying them. A/B of the msg rows | the codec part only: MC.9-MC.11 (IO-Q14 (b), 2026-12-24) | 6-9 |
| **IO-1b** | `tee:` on `channels:` (5.5.1): copies on declared channels and on link holes; `wait` copies admitted with the primary; per-target drops in `msg-stats`; the 8-copy cap; the codec carrying the list. It needs no A/B of its own if the undeclared path is unchanged, which review checks. Part 1, declared channels, is built (5.5.1's last item); part 2, link holes, waits for Joe; the codec waits with IO-1's | IO-1 | 2-3 |
| **IO-2** | The per-process binding: spawn inheritance and options, `(stdio)`, `print` to `stdout`, `eprint`, `read-line`. The `cvc exec` and pycvc edges (pycvc's `print` to `sys.stdout` falls out). Tests: `cvc exec` filters bytes unchanged, gives EOF, and handles EPIPE, on Linux and Windows | IO-1 | 5-7 |
| **IO-3** | The Ariadne edge: `ari run --headless`; reader and writer threads; the full-screen rule; the arigl, arix and arisrv labels; the Windows console and pipe paths; browser builds. CI: `printf ... \| ari run --headless cat.ari \| ...` on the three platforms | IO-2 | 6-9 |
| **IO-4** | Sub-apps: `stdio:` on `load:` and `mounts:`, lowered to grants with direction; `delegate.stdin`; the schema, `ARIADNE_SPEC.md` and lint; `components/dev/console.ari`; the exec console's per-entry capture; `stdio:`'s `{tee: [...]}` (5.5.1) | IO-2 and IO-1b; after state-exec-lang's T1-4b (#1956), which edits the same loader and schema | 7-9 |
| **IO-5** | Out of process: the `out` kind and stdin `post` across the SH17 pipe, through the gate, with credit; F3's log view; `fuzz_sh17_pipe` extended; IO-9b's channels for a sandboxed caller | IO-4; after SH17e (Linux, macOS) and SH17g | 6-9 |
| **IO-6** | WASM guests: WASI fds 0-2 on the binding under `poll(budget)`; arisrvx's labelled guest log | IO-2; W-1 | 4-6 |
| **IO-7** | The bridge: `room-stream-pipe`, both ways | IO-1 | 4-6 |
| **IO-8** | Descriptors in general: `file-open-read` and granted writes as channels; sized when asked | IO-2 | ~10-15, indicative |
| **IO-9a** | OS programs, to completion, for local documents and arisrv (5.10): `proc-run`. The spawn helper in `cvc/core/process`, from SH17a's code: Windows quoting, the batch-file refusal, the handle list and a job; POSIX `fork`, `setsid`, closing the rest (`close_range`, `closefrom` or a loop) and dying with the host where the system can (6.5.1). The policy: `--proc-allow` lines with argument patterns, `--proc-policy` and `--proc-env`; the linear matcher. `--proc-allow-any` and `*` lines, with their warnings, title and notice line. arisrv's warnings, its `programs=` field, its shutdown count, and its per-start and refusal log. The six limit flags. `host_cli` for `cvc exec`, `ari`, `arigl` and arisrv. The `proc.run` grant for sub-apps, and the client environment's refusal. The timeout, the caps, the stop at a scope's end. `ariadne_proc_test`, `proc_echo`, `fuzz_win_cmdline`, `fuzz_proc_pattern`, the relay tests, the stubs and the docs. CI on Linux, Windows and macOS (6.5.2) | IO-0; Joe's go | 11-15 |
| **IO-9b** | OS programs, streaming: `proc-spawn` and `proc-kill`; the `stdio` values and `tee:`; the reader, writer and waiter threads with IO-1's ends and `wait`; the `exit` channel; `(ps)`'s `os` column; the three migration refusals. `ari_proc_spawn`, and a `cvc exec` pipeline test | IO-3, and IO-1b for `tee:` | 5-7 |
| **IO-9c** | OS programs for sandboxed documents (5.10): `requires:`'s `proc.run`; the sheet's rows and their grants (SH9); *Permissions...*; the kept answers, the trusted publisher's `asks` and `shell.apps.<id>.proc_run` (IO-P9); `ScopePrincipal`'s lines and `sandbox_verb_allowed`; the badge. The call through SH17's gate, run in the shell, with `sandbox_files_root` as the working folder. Tests in and out of process | IO-9a; SH17d-8a (#1959) edits `sandbox_programs.cpp` | 5-7 |

- **Total for IO-0 to IO-7 and IO-9:** 64-93 engineer-days, plus two A/B runs. Before Joe's
  answers it was 39-59. His answers add:
  - `tee:`: IO-1b, 2-3, and 1 more in IO-4;
  - `proc-run`: IO-9a, 11-15; IO-9b, 5-7; IO-9c, 5-7; and 1 more in IO-5.

  Of IO-9a's 11-15, his IO-P answers added 4-5: the patterns and their fuzzer, the limit flags,
  `--proc-allow-any`, and arisrv.
- **IO-0 merged 2026-12-21** (transfix/libcvc#1987, #1988).
- **IO-9a is in review** (Joe's go, 2026-12-20), in four PRs that stack in this order:
  - #2050: the spawn helper and the host's lines;
  - #2053: the `proc-run` verb, its `--proc-*` flags and the hosts;
  - #2057: a local mount's `proc.run` grant;
  - #2060: arisrv's warnings, its `programs=` field and log lines, and a client's
    refusal.
  - A downstream relay probe gains the same client cases; that is tracked elsewhere.
  - It touches no channel code.
  - On 2026-12-19 no open PR edited `cvc/core/process.*`, `sandbox.cpp` or `grants.*`.
    `host_cli.*` is in #1939, and `sandbox_programs.cpp` (IO-9c's) is in #1959.
- **IO-9b is being built** (Joe's go, 2026-12-31), in five PRs that stack in this order:
  - the streaming child in `cvc/core/process` (`Stream`), which needs only master;
  - a channel's host ends: a send that waits its turn and a receive, on both schedulers;
  - host handles: `(ps)`'s `os` column and the refusals for a live program;
  - `proc-spawn` and `proc-kill`;
  - `{tee: [...]}` on a program's stdout and stderr.

**Work in flight this must not collide with:**

- **state-exec-perf.** MC.9-MC.11 come next, in `state_value_codec.*`, `async_scheduler.cpp`
  and `exec_coordinator.*`. IO-1's scheduler part goes ahead of them and its codec part waits for
  them (IO-Q14 (b), 2026-12-24); IO-2 follows IO-1. Locks L5-L7 follow and touch
  `lock_home.*`, which this doesn't.
- **SH17 (shell).**
  - Open: SH17d-8b (#1960), SH17e-1 (#1942) and SH17e-2 (#1943), then SH17g.
  - IO-5 edits `sandbox_programs.cpp` and `ari-sandbox/main.cpp`, so it waits for SH17e and
    SH17g.
  - IO-0(b) edits `print`'s path, and IO-3 `ari`'s main and the backends. Neither is in those
    PRs today. Check again when starting.
  - IO-9a copies SH17a's launcher instead of editing `sandbox_process.cpp`, which six open PRs
    edit (5.10). It does edit `sandbox.cpp`'s `sandbox_verb_allowed`: the `proc-*` verbs pass
    for no principal but a local one (#2053), and IO-9c lets through one holding `proc.run`
    lines. No open PR touched that file on 2026-12-19.
- **state-exec-lang.**
  - T1-4b (#1956) changes `loader.cpp`, the `.ari` schema and `ARIADNE_SPEC.md` §8; T1-5a (#1962)
    changes `printer.*`.
  - IO-4 follows #1956. IO-2 doesn't touch the printer.
  - The clew dialect needs nothing: stdio is verbs and channel names.
- **ariadne-coverage.**
  - New verbs (`msg-close`, `msg-stats`, `eprint`, `read-line`, `stdio`) need ACV's coverage
    entries.
  - The `.ari` `stdio:` key needs a document coverage test.
  - `proc-run`, `proc-spawn` and `proc-kill` need 5.10's entries: a gtest, two document tests,
    stubs and a fuzzer.
- **ariadne-scripting.** G6's WASI plan (§8.6.1) and RG8's channels share IO-6's ground.
  Tell that workstream when IO-6 starts.

## 10. Open questions and what is unverified

- F1 and F2 are from reading. Each needs its test (IO-0).
- Whether a receive on a granted channel really takes messages meant for the parent (F2's second
  half).
- Whether MC.9's "moved to" forwarding covers channel keys homed in another host (6.2).
- Which terminals the users run, for F1's reach (OSC 52 is off by default in some).
- Whether `wait` should be the default for `stdout` of sandboxed applications too, or `drop` as
  for `stderr`. The recommendation is `wait` with the action caps as the backstop (S6). A
  sandboxed application whose shell-side reader is slow would then slow down, rather than lose
  output.
- **`proc-run` on macOS, OpenBSD, NetBSD and Haiku.** These have no parent-death signal, so a
  host that crashes leaves its programs running. Nothing proposed fixes it. A program that must
  not outlive the host can watch its stdin for EOF. NetBSD also sends a pipe write's SIGPIPE to
  the whole process, not the writing thread; `F_SETNOSIGPIPE` on the host's write ends is what
  protects it there (6.5.1).
- **Console programs on Windows.** Whether one started with `CREATE_NO_WINDOW` behaves when it
  asks the console for its size or mode. IO-9a checks it on Windows.
- **SIGPIPE.** Whether every host already ignores it (6.5 assumes they will). IO-9a's writer
  thread must not die of it in a host that doesn't: it blocks SIGPIPE in its own mask and
  consumes a pending one.
- **`tee:`'s cost** on large `bytes` messages (5.5.1), measured in IO-1b with `state_exec_bench
  msg.tee` (2026-12-25, Windows, Release, on a machine busy with other builds: 3 reps, the fastest
  kept, so a first look, not an A/B). Each copy has its own reader. Sending and reading 2000
  messages with no copy took 31-33 ms at 16 B and 41-58 ms at 64 KiB. Each copy added about
  6-10 us a message at 16 B (8 copies: 121 ms sync, 185 ms async) and about 11 us at 64 KiB
  (8 copies: 215 ms and 237 ms). The channel and its copies were `capacity: 64, full: wait`, so
  at most 64 messages a channel were held. A text or bytes payload is copied with each copy (a
  value holds its string or bytes), so held copies hold their own payloads until they are read.
- **A sandboxed caller's reply.** Whether IO-9a's captured output (1 MiB per stream) fits SH17's
  reply frames. If it doesn't, IO-9c lowers the cap for that caller.
- **A sandboxed child starting programs.** That the SH17e sandboxes on Linux and macOS forbid it
  (open as #1943 and #1969). On Windows the job's one-process limit is on master.
- **The action lane's time cap.** Whether it counts the time a parked call waits. If it does, it
  bounds `proc-run`'s timeout below the 30 s default for actions; check in IO-9a.

## 11. How this was made

- **Tracker reads first:**
  - libcvc's SH17 entries (SH17a-SH17g, the in-flight SH17d-8 and SH17e PRs);
  - state-exec-lang (D11's `poll(budget)`, W-1);
  - state-exec-perf (MC.9-MC.11, SM2.md);
  - ariadne-coverage, and the relay probe that found the `let` crash;
  - ariadne-scripting (G6).
- **Code read:** with `git show` and `git grep` on `origin/master`, never a checkout. Three
  read-only surveys ran in parallel (the DSL and guests, streams/channels/relay, processes and
  SH17), and their key claims were checked by hand:
  - `print` and `to_string`;
  - `msg-send` and `msg-recv`;
  - `resolve_channel` and the loader's grant;
  - the sandbox's builtin rule;
  - the pending cap;
  - the `post` kind;
  - the read lane's list.
- **Searches with no hits:**
  - `read-line`, `std::cin`, `getenv` exposed to programs;
  - `dup2|freopen|rdbuf` in `src/ari` and `src/cvc/ariadne`;
  - a DSL `run`/`exec`/`system`/`popen` verb;
  - `spawn-in`;
  - Lua hosts;
  - a port, fd or stream type in `value_t`.
- **Prior art:** from the systems' documentation, in [ARIADNE_STDIO_CATALOGUE.md](ARIADNE_STDIO_CATALOGUE.md).
- **The 2026-12-19 revision, for Joe's answers.** `tee:` and `proc-run` were designed from code
  read at master 7f36b8ddf:
  - SH17a's launcher (`sandbox_process.cpp`, `sandbox_confine.cpp`);
  - `spawn_detached` (`core/process.cpp`);
  - the sandbox's verb rules (`sandbox.h`);
  - the `ws:N` table (`net_intrinsics.cpp`);
  - the network flags (ARIADNE.md §10.3) and the grant tokens (§5.7).

  Open PRs touching those files were listed with `gh pr list` the same day.

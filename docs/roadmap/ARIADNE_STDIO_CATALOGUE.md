# Prior art: stdio, descriptors and streams in other systems

Companion to [ARIADNE_STDIO.md](ARIADNE_STDIO.md). Each entry says what the system does, then what Ariadne
takes from it (or why it doesn't). Written from the systems' documentation as of 2026; nothing here
was prototyped.

## 1. Unix: descriptors, pipes, `dup2`, inheritance

- **What it is.** A process holds a table of small integers (fds). 0, 1 and 2 are only conventions.
  `fork` copies the table; `exec` keeps every fd without `O_CLOEXEC`. A shell builds a pipeline by
  `pipe()`, then `dup2()` onto 0/1 in each child before `exec`. Redirection (`>`, `2>&1`, `<`) is
  `open` plus `dup2`.
- **Back-pressure** is the kernel pipe buffer (64 KiB on Linux): a full pipe blocks the writer, or
  returns `EAGAIN` when non-blocking. **EOF** is a read of 0 bytes once every write end is closed.
  A write with no reader left raises `SIGPIPE`/`EPIPE`.
- **Leaks.** Inheritance by default is the classic hole: any fd without `O_CLOEXEC` reaches every
  child. Modern code opens everything close-on-exec and passes an explicit list.
- **Take:** the vocabulary (inherit, redirect, `2>&1`, a pipeline), EOF as "every writer closed",
  and the lesson that inheritance must be an explicit list, not a default.

## 2. Windows: handles and `STARTUPINFO`

- **What it is.** A child gets three standard handles from `STARTUPINFO.hStd*` when
  `STARTF_USESTDHANDLES` is set, and inherits only handles marked inheritable. Since Vista,
  `PROC_THREAD_ATTRIBUTE_HANDLE_LIST` limits inheritance to a named list (what SH17a uses).
- **Differences that matter here:** anonymous pipes can't be waited on with the same call as
  sockets (no `select` on pipes); async pipe I/O needs named pipes opened `FILE_FLAG_OVERLAPPED`
  and IOCP or a reader thread. A console is not a pipe (`WriteConsoleW` vs `WriteFile`, UTF-16 vs
  bytes); ConPTY gives a child a pseudo-console. Text-mode CRT translates `\n` to `\r\n` unless
  `_setmode(_O_BINARY)`.
- **Take:** keep OS handles at the edges, read them on a thread of their own (as SH17a's logger
  already does), and never promise the DSL "an fd number".

## 3. Plan 9 and Inferno

- **What it is.** Everything is a file in a per-process namespace. `bind` and `mount` rearrange
  what a name means for a process and its children; `rfork` chooses what is shared (namespace,
  fd table) and what is copied. `/dev/cons` is the console, whatever the window system made it.
  Inferno's Limbo adds typed channels (`chan of string`) beside files, and `sys->pipe`.
- **Take:** the closest match to Ariadne. A mount's `link:` holes are `bind`; a channel name
  resolved per document root (ARIADNE.md section 8) is a per-process namespace. Stdio as *names*
  rebound per mount, not as handles copied into a child, is Plan 9's answer, and it migrates,
  because a name means something wherever the process lands.

## 4. Erlang/OTP: the group leader and ports

- **What it is.** Every process has a *group leader*, a pid. `io:format/1` sends an I/O request
  message (the I/O protocol: `{io_request, From, ReplyAs, Request}`) to the group leader, which
  does the output. `spawn` inherits the group leader. A shell, a remote node or a test framework
  redirects a process's output by setting its group leader (`group_leader/2`), so output from a
  process on another node comes back to the console that started it. Capturing output in tests
  (`ct:capture_start`) is a group leader that records.
- **Ports** wrap an OS process or driver as a process-like object that sends and receives
  messages; `{packet, N}` and `{line, L}` framing; `port_command` can block on a busy port, which is
  the back-pressure.
- **Take:** the model to copy for processes. Stdout is "a destination the process inherited at
  spawn", resolved by name, writable by message, and it follows the process across nodes. That
  fits a stackless scheduler that already parks on `msg-recv`, and MC's migration, which already
  carries pending messages on channel keys.

## 5. Racket and Scheme ports

- **What it is.** R7RS has input and output ports, `current-output-port` and friends, and
  `with-output-to-string`. Racket makes the current ports *parameters*: `parameterize` rebinds them
  for a dynamic extent and for threads created inside it. `make-pipe` gives a bounded in-memory
  pipe (a `limit` makes writes block). Custodians close every port a group of threads opened when
  the group is shut down. Ports are synchronizable events (`sync`, `read-bytes-evt`).
- **Take:** dynamic rebinding for capture (`with-output-to-string` is the most-asked-for case in
  tests), bounded pipes with a limit, and custodians: close what a scope opened when the scope ends
  (Ariadne already does this for streams: `close_scope_streams`).

## 6. Tcl channels

- **What it is.** One channel abstraction for files, sockets, pipes and the console, with
  `fconfigure -blocking`, `-buffering none|line|full` and `-translation` (line endings, encoding).
  `fileevent readable/writable` runs a callback in the event loop; `chan create` makes a channel
  implemented in Tcl (a reflected channel), and `chan push` stacks transforms (compression,
  encoding) on one. Interpreters pass channels to child interpreters with `interp share` and
  `interp transfer`.
- **Take:** one verb set for every kind of endpoint, buffering as a property of the channel, and
  explicit share or transfer of a channel to a child interpreter (Ariadne's mounts).

## 7. Go: `io.Reader`, `io.Writer`, `os/exec`

- **What it is.** Two one-method interfaces carry everything. `io.Pipe` is synchronous (a write
  waits for a read), `io.MultiWriter` is tee, `io.TeeReader` copies as it reads. `exec.Cmd` has
  `Stdin`, `Stdout` and `Stderr` fields that take any reader or writer; `nil` means the null
  device; `cmd.StdoutPipe()` makes a pipe. Closing the write end is EOF.
- **Take:** the smallest surface that works. Redirection is "assign a writer"; tee is a writer that
  writes to several. An Ariadne endpoint should be that small.

## 8. Node.js streams and `child_process`

- **What it is.** Readable and Writable streams with a `highWaterMark`; `write()` returns `false`
  when the buffer is past it and the writer waits for `'drain'`; `pipe()` and `pipeline()` wire
  back-pressure end to end. `child_process.spawn`'s `stdio` option takes, per fd, `'pipe'`,
  `'inherit'`, `'ignore'`, a stream, or an fd number, and extra entries make fds 3 and up.
- **Take:** the per-fd spawn option (`pipe | inherit | ignore | <endpoint>`) is the right shape for a
  `load:` or `mounts:` entry's `stdio:` key. `write` returning a count and a "writable" wait is
  what `room-stream-send` and `room-stream-writable` already do.

## 9. WASI

- **What it is.** Preview 1 gives a module fds 0-2 and *preopened* directories, all granted by the
  host: a module can open nothing it wasn't handed (capability-based). Preview 2 (the component
  model) replaces fds with `wasi:io/streams` `input-stream` and `output-stream` resources and
  `pollable`s. Its output stream has `check-write` (how much may be written now), `write`, `flush`
  and `subscribe` (a pollable that is ready when it can take more): non-blocking with explicit
  back-pressure, and a host that never blocks the guest. `wasi:cli/stdout` hands a component its
  stdout as such a stream.
- **Take:** the guest side of this plan. A guest's stdout is a stream the host hands it, checked
  and written in the same `poll(budget)` step as everything else. `check-write`, `write` and a
  pollable are the room-stream verbs under other names (`room-stream-status`'s credit,
  `room-stream-send`, `room-stream-writable`).

## 10. Python and Rust: `subprocess` and `Stdio`

- **What it is.** Python's `subprocess` takes `PIPE`, `DEVNULL`, `STDOUT` (merge stderr into
  stdout), a file or an fd per stream; `contextlib.redirect_stdout` rebinds `sys.stdout` for a
  block. Rust's `std::process::Stdio` is `inherit()`, `piped()` or `null()`, or a file.
- **Take:** the four modes everyone ends up with: inherit, pipe, null, merge (`2>&1`). Plus
  "capture for a block" (redirect_stdout, `with-output-to-string`).

## 11. Logging systems: systemd's journal, Android's logd

- **What it is.** A service's stdout and stderr go to a socket the journal reads, each line a
  record with its priority, unit and timestamp; rate limits per service (`RateLimitBurst`) drop
  the excess and log how much was dropped.
- **Take:** stderr from an untrusted child is a log, line by line, rate limited, with a count of
  what was dropped. SH17a already does exactly this for `ari-sandbox` (`log_lines`, `log_rate`).

## 12. What none of them give us

- **Migration.** Only Erlang's group leader and Plan 9's names survive a process moving to another
  machine. Every handle-based design (Unix fds, Windows handles, Go writers, Node streams) pins the
  process to where its descriptor lives.
- **A step budget.** None of them meters the reader or the writer. Ariadne must count a stdio write
  as steps (or bytes against a cap) for the same reason it counts every other verb.
- **A trust boundary inside one process.** Plan 9's namespaces and WASI's capabilities come
  closest: a module reaches only what it was handed. Ariadne's mounts already work that way for
  state and channels.

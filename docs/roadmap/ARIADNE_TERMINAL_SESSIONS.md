# Ariadne terminal sessions: a shell over a pty, ssh, and serial links

*Design and plan, 2026-12-31. Code was read at master 8872362c4, and `cvc::process::Stream` at the
head of transfix/libcvc#2207 (branch `tfx/stdio-io9b-stream`); line numbers are those, and #2207's
are marked as its. Implementers re-check each one before editing. Nothing here was built or run.
Where a claim rests on reading alone, or on a library's or Microsoft's documentation, it says so,
and section 10 lists what is unverified. Section 11 says how the facts were gathered. Section 8
marks the questions Joe has answered. Revised three times:*

- *The same day, Joe asked that the terminal widget lean on existing implementations that the
  licence policy allows. So 4.2 surveys them against that policy.*
- *On 2027-01-01 Joe answered TS-Q16 and TS-Q1: port tvterm's adapter with its notice, and take
  tvterm, libghostty-vt and a Zig toolchain as cvcpkg dependencies. 4.2.3 now builds the widget on
  those, as a reading of the two answers that it states. cvcpkg facts are from its master,
  cy-pca/cvcpkg@592e7cdc (2026-12-31), except where 2.3 says otherwise. The first reading was of a
  local checkout 478 commits behind master.*
- *Later on 2027-01-01 Joe took the recommendations for TS-Q17 and TS-Q18, fallbacks included.
  cvcpkg moves `zig` to 0.17.1. Ghostty 1.4.0 needs GTK 4.18 and libadwaita 1.7, which cvcpkg
  lacks, so TS-Q17's fallback applies from the start: `ghostty` stays at 1.3.1 on Zig 0.15.2
  until cvcpkg's GTK stack moves. libcvc links a `ReleaseSafe` libghostty-vt with SIMD, or
  `ReleaseFast` if TS-4 finds that too slow, and its CPU-feature caches are an exception to the
  policy (4.2.3). cvcpkg's master was then e885243d, seven commits past 592e7cdc, with no change
  to `zig`, `ghostty`, `tvision`, `llvm`, `llvm20` or the GTK recipes, and no open pull request
  touched any of them.*

## 0. What is asked

Joe asked whether clew or Ariadne can run CLI shell sessions, ssh, or a direct serial link to a
device through a terminal component, and whether clew can control OS processes asynchronously, with
streamed stdio and signals.

The answer on master is: partly for processes, and not yet for terminals, ssh or serial.

- `proc-run` runs a program to completion (IO-9a).
- `proc-spawn` is being built in five PRs (IO-9b). The first is transfix/libcvc#2207, which has
  pipes only.
- Nothing parses a terminal's output into a screen, and nothing opens a device or speaks ssh.

This document designs the rest: a **terminal component**, an Ariadne widget that runs an
interactive session with one of three things:

1. a local shell, over a pty (ConPTY on Windows);
2. a remote host, over ssh;
3. a device, over a real serial link.

Clew code drives a session without blocking. Everything stays inside the project's rules:

- grants and host allow-lists decide who reaches what (ARIADNE_SPEC.md §11.9);
- sandboxed documents, relay clients and guests are refused or narrowed as for `proc-run`;
- browser and WASI builds refuse each kind of session, and say so;
- no singletons: every table is the app's;
- a library fix goes in its cvcpkg recipe, never as a process-wide workaround in libcvc.

Two exceptions that Joe took are written beside the licence policy (4.2.3): libghostty-vt and
tvterm miss wasm-mt for now (TS-Q1), and libghostty-vt keeps CPU-feature caches (TS-Q18).

## 1. The answer in one screen

- **One session shape for all three.** Three openers give the same dict:

  ```clew
  s <- proc-spawn "bash" (list "-l") (dict "tty" (dict "cols" 100 "rows" 30))
  s <- ssh-open "build"                     ; a host the host's --ssh-allow line names
  s <- serial-open "bench-uart" (dict "baud" 115200)
  ; => {handle "proc:4", kind "tty", stdin "proc.4.stdin", stdout "proc.4.stdout",
  ;     exit "proc.4.exit"}
  ```

  - `stdin` and `stdout` are IO-9b's channels. A terminal has one output, so there is no `stderr`.
  - Four verbs take any session: `tty-resize`, `tty-signal`, `tty-screen` and `tty-expect`. A fifth,
    `tty-close`, ends it.
- **A pty mode for `proc-spawn`, in `cvc::process::Stream` (TS-1).**
  - POSIX: `openpty` (or `posix_openpt`), a new session with the pty as its controlling terminal,
    `TIOCSWINSZ` for the size.
  - Windows: a ConPTY pseudoconsole, `ResizePseudoConsole` for the size.
  - Signals are sent as typed by default (`^C` through the line discipline), so job control works
    as in a real terminal. A `direct` form sends to the foreground process group on POSIX.
- **The widget, `terminal:` (TS-3, TS-4, TS-10), built on existing code: libghostty-vt, tvterm and
  a Zig toolchain, as cvcpkg dependencies (Joe's answers to TS-Q1 and TS-Q16; 4.2.3).**
  - The emulator is **libghostty-vt** (MIT), Ghostty's parser and screen. It has its own
    scrollback, selection and search, and encoders for keys, the mouse and paste. Its C ABI has
    been stable since vt-1.0.0.
  - It builds with Zig 0.17, and cvcpkg's `zig` recipe is 0.15.2. TS-3 moves `zig` to 0.17.1
    (Joe's answer to TS-Q17). `ghostty` 1.4.0 needs GTK 4.18 and libadwaita 1.7 first, so until
    cvcpkg has them, `ghostty` 1.3.1 keeps Zig 0.15.2 (TS-Q17's fallback).
  - libcvc links a `ReleaseSafe` build with SIMD, so an index out of bounds or an overflow in its
    Zig code panics instead of being undefined behaviour. The C++ inside it has no such checks.
    If TS-4 finds `ReleaseSafe` too slow, the recipe falls back to `ReleaseFast` (Joe's answer to
    TS-Q18).
  - In `ari --backend tvision`, a window whose body is one terminal shows it in **tvterm**'s
    view (MIT). tvterm's libvterm adapter is ported onto libghostty-vt, with tvterm's notice.
    tvterm links tvision, so it comes only where tvision does.
  - It draws cells in ImGui (arigl, arigl-web) and FTXUI (ari, tvision's other windows, ari in a
    browser), and falls back to a text form in any other backend. Where libghostty-vt doesn't
    build (Haiku), the widget is refused.
  - Keys typed into it go to the session, never to a document's programs.
  - The emulator is also the filter: no byte of a session ever reaches the real terminal or the
    clipboard.
- **ssh, in two steps.**
  1. First, `ssh` under a pty (TS-5). It is one policy line, such as
     `allow-tty ssh -o BatchMode=yes build-box`. It uses the user's own `~/.ssh`, agent and
     `known_hosts`, and adds no crypto to libcvc.
  2. Later, when asked, an embedded **libssh2** client (BSD-3-Clause; TS-7). It is for sandboxed
     documents and for hosts that must hold the policy themselves:
     - host-key pins and a `known_hosts` file of the host's own;
     - the agent for keys;
     - passwords typed into a prompt the host draws;
     - the TCP connect checked by the network policy.
- **Serial (TS-6).**
  - The host names each device: `--serial-allow 'bench-uart=/dev/serial/by-id/usb-FTDI_...'`, or
    `COM3`. A document names it by that name and never sees a path.
  - The I/O is Boost.Asio's `serial_port`, which the connection engine's library already has.
    The native handle does what Asio lacks: an exclusive open, custom baud rates, mark and space
    parity, and the modem lines.
- **Who gets sessions.** Each kind has an allow-list and a grant token, each shaped like
  `proc.run`:

  | Kind | Host flag | Grant token |
  |---|---|---|
  | pty | `--proc-allow-tty` | `proc.tty` |
  | ssh (embedded) | `--ssh-allow` | `ssh.open` |
  | serial | `--serial-allow` | `serial.open` |

  - A sandboxed document gets a session only from the user, on its sheet (after IO-9c). By
    default it gets it **view-only**: the user types, and the document's programs neither read
    nor write it.
  - Relay clients' programs and WASM guests never get a session. The three places that refuse
    `proc-*` today refuse these verbs too.
- **Browser and WASI builds** refuse all three kinds: no programs, no sockets, no devices. In a
  browser the widget still works, on a session another participant shares through a room (TS-9).
  A WASI build has no widget.
- **Back-pressure.** Output is read only against credit (#2207's `grant`).
  - The emulator always takes what it is given, so a widget alone never stalls a session.
  - A document's `wait` copy paces the session, as a pipeline does.
  - ssh's channel window carries the same credit to the remote end.
  - A serial device has no credit unless RTS/CTS or XON/XOFF is on, so there a copy drops and
    counts rather than stalls.
- **Migration** is refused while a session is live, as IO-P7 refuses a live `proc:N`.
- **Size.** TS-1 to TS-10 are 62-93 engineer-days (section 9). A local shell and ssh in a widget,
  driven from clew, is TS-1 to TS-5: 27-42.

## 2. What exists

### 2.1 Programs: `proc-run` on master, `proc-spawn` in review

- **`proc-run` (IO-9a; #2050, #2053, #2057, #2060)** runs a program to completion.
  - The function is `cvc::process::run` (`inc/cvc/core/process.h:144-170`).
  - The verb parks its caller, and captures and caps the output
    (`inc/cvc/ariadne/proc_host.h:21-36`).
  - The host allows programs through `--proc-*` lines (`proc_host.h:8-19`), and a mount through
    its `proc.run` grant (`inc/cvc/ariadne/grants.h:27-30`).
- **A program never has a terminal.**
  - POSIX: the child calls `setsid()` (`src/cvc/core/process.cpp:1080`), so its new session has no
    controlling terminal. Then it gets three pipes by `dup2`, and everything from fd 4 is closed.
  - Windows: `CreateProcessW` with `CREATE_NEW_PROCESS_GROUP | CREATE_NO_WINDOW`
    (`process.cpp:701-704`), so a console program gets a hidden console of its own. It also gets a
    handle list and a job.
  - ARIADNE_STDIO.md's S12 makes this a rule: "It gets no tty" (`ARIADNE_STDIO.md:1618-1626`).
- **`proc-spawn` and `proc-kill` (IO-9b)** are being built in five PRs, in this order:
  1. the streaming child (#2207);
  2. a channel's host ends;
  3. host handles and the migration refusals;
  4. the verbs;
  5. `tee:`.

  This plan is in `ARIADNE_STDIO.md` section 9, as #2207 edits it.
- **#2207's `cvc::process::Stream`** (#2207's `process.h:174-293`):
  - `StreamRequest` has `StdioMode {pipe, null}` per stream (#2207's `process.h:178, 184-195`).
  - Output is read only against credit: `grant(fd, bytes)`. With none, the pipe fills and the
    program blocks.
  - Input: `write()` takes one message plus 64 KiB more, says `full` past that, and
    `input_written` reports each message that reached the program.
  - `close_input`, `close_output(fd)` and `stop()`, which is SIGTERM, then SIGKILL after the
    grace; on Windows, the job at once.
  - Handlers are called on the Stream's own threads, never under its lock (#2207's
    `process.h:208-227`).
  - **No pty mode, no signal but `stop()`, and no size.**
- **Browser and WASI builds:** `can_run()` is false and `run()` answers "this build cannot run
  programs" (`process.cpp:502-511`).

### 2.2 Terminals: Ariadne draws to them, but nothing draws one

- **Backends.**
  - `FtxuiBackend` (`inc/cvc/ariadne/ftxui_backend.h:70`) draws `ari` in a terminal.
  - `TvisionBackend` is an `FtxuiBackend` in hosted mode. tvision draws the windows' chrome, and
    FTXUI lays out each window's body (`inc/cvc/ariadne/tvision_backend.h:9-13`). tvision keeps
    process-wide state, so only one may run at a time (`tvision_backend.h:17-18`).
  - In a browser, ari's FTXUI build draws into xterm.js, whose bytes are ari's stdin
    (`src/ari/web/ari-web.js:2-10, 73, 184`).
  - `ImGuiBackend` (`inc/cvc/gl/ariadne/ImGuiBackend.h:39`) draws arigl, in a window and in a
    browser.
- **`fd_is_terminal`** (`src/cvc/state/state_exec/fd_terminal.cpp:21-38`) says whether a stream is
  a terminal. On Windows that is `GetFileType` plus `GetConsoleMode`, since `_isatty` is true for
  NUL.
- **`print` escapes control characters to a terminal** on purpose (F1 and S3,
  `ARIADNE_STDIO.md:415-431, 1582-1588`). A full-screen UI's tty is never written by a program
  (S4, `ARIADNE_STDIO.md:1589`).
- **No widget parses VT or ANSI sequences into a grid of cells.** The nearest are:
  - `text_view`, lines of text: the default is at `inc/cvc/ariadne/backend.h:1519-1537`, FTXUI's
    at `src/cvc/ariadne/ftxui_backend.cpp:6021`, ImGui's at
    `src/cvcGL/ariadne/ImGuiBackend.cpp:4644`;
  - `custom_widget` (`backend.h:1667-1682`), whose default draws nothing.
- **`term`, `term.kitty` and `term.sixel` are already capability tokens.** Each says the document
  is drawn in a terminal (`src/cvc/ariadne/requires.cpp:81-85`; ARIADNE_SPEC.md §11.9). So this
  design's names avoid `term*`, and its verbs are `tty-*`.
- **Keys in the terminal backends:** Ctrl-C is SIGINT for the document's `on_signal:`
  (`tvision_backend.h:22`).

### 2.3 Devices, ssh and byte streams

- **No verb opens a device file or a serial port.** IO-8, descriptors in general, is unsized
  (`ARIADNE_STDIO.md:794-808`, and its row at `:1739`).
  - `proc-run`'s path check refuses a Windows device name, `COM3` among them, so that a program
    can't be handed a serial port as a file (`ARIADNE_STDIO.md:924-927`).
- **No ssh client in libcvc.** cvcpkg packages OpenSSH's programs (read in the stale checkout's
  `recipes/` on 2026-12-31, and master's `openssh` again in the second revision), under the licence
  `SSH-OpenSSH`:
  - `openssh`, portable 10.4p1 (`upstream_version: "10.4.1"`): ssh, scp, sftp, the agent and sshd;
  - `openssh-win`, PowerShell/openssh-portable built with MSVC against cvcpkg's OpenSSL.

  On cvcpkg's master, no library recipe exists for libssh, libssh2, libvterm, libtsm, tvterm or
  libghostty-vt; crate-source entries for `libssh2-sys` and `libssh-rs-sys` are there, pinned for
  wezterm. A `zig` recipe does exist, at 0.15.2. It came with the `ghostty` recipe, which packages
  the Ghostty terminal program, not its library (cy-pca/cvcpkg#475 and #478; 4.2.3).
- **OpenSSL is linked, optionally** (`src/cvc/CMakeLists.txt:2545-2572`):
  - libcrypto for device keys;
  - libssl for the connection engine's TLS, native only.
- **TCP sockets:** the `net-*` verbs, on the connection engine (ARIADNE.md §10.10).
  - They are allowed by `tcp://host:port` lines.
  - A private, loopback or link-local address is reached only by a line that names that very
    address (`docs/ARIADNE.md:13172-13184`).
  - A browser has none.
- **Relay byte streams:** `room-stream-*` (ARIADNE.md §10.9) are one-way, with credit and ends.
  IO-7's `room-stream-pipe` is planned (`ARIADNE_STDIO.md:1738`).

### 2.4 Grants, and where the refusals live

- **The grant tokens** are listed at `grants.h:10-31`.
  - The outermost document holds `proc.run` for every program, and the host's lines decide
    (`grants.h:36-39`).
  - A grant never widens down the tree (`grants.h:42-45`).
- **`is_proc_verb`** (`src/cvc/ariadne/proc_host.cpp:964`) is the one list behind every refusal of
  the `proc-*` verbs:
  - a sandboxed principal: `sandbox_verb_allowed` (`src/cvc/ariadne/sandbox.cpp:191-200`), which
    also refuses a grant by the verb's name alone;
  - a relay client's program: `src/cvc/ariadne/server_document.cpp:449-451`;
  - a scripting engine's calls, a WASM guest's included: `starts_programs`
    (`src/cvc/ariadne/script_engine.cpp:58-67`);
  - `(has? ...)`'s answers (`src/cvc/ariadne/ariadne.cpp:11540, 17978-17985`).
- **IO-9c, not built:** the user grants a sandboxed document `proc.run` lines on its sheet. The
  grant is kept, carried by a trusted publisher, or written in a shell entry
  (`ARIADNE_STDIO.md:1064-1140`).

### 2.5 Credentials and keys

- **`cvc::net::CredentialStore`** keeps bearer tokens by name (`inc/cvc/net/credentials.h:4-31`).
  - Each token is bound to origins, and belongs to a principal.
  - The file holds one `<principal> <name> <origin> <token>` line each, owner-only, in the config
    directory (`credentials.h:147-151`).
  - A token is 16-4096 characters of RFC 6750's alphabet (`credentials.h:144-146`).
  - A document never sees one.
  - **An ssh private key is not a bearer token.** It fits neither the file's lines nor
    `valid_token`.
- **`--e2ee-store`** keeps end-to-end keys in a file of their own, named or a path
  (`docs/ARIADNE.md:12207`). It is the precedent for a second store beside the credential store.
- **The sandbox process holds no credentials.** The shell uses the principal's tokens on its
  behalf (ARIADNE_SHELL_SH17.md 4.9, `:1019-1020`).

### 2.6 Prior art

ARIADNE_STDIO_CATALOGUE.md covers stdio. Terminals add these lessons:

- **Vim's and Neovim's `:terminal`** embed libvterm, and draw its cells with their own renderers.
  Neovim bundles a copy in its own tree (`src/nvim/vterm`).
- **tvterm** (magiblot, MIT) is a terminal widget for tvision on libvterm, on Unix and on Windows
  10 1809 and later through ConPTY. Its core library keeps the scrollback lines libvterm hands
  out, and the user's selection, and copies text out of both. Its emulator sits behind an
  interface of its own, `TerminalEmulator`. 4.2.3 links tvterm in the tvision backend, and ports
  its adapter onto libghostty-vt.
- **VS Code's terminal** is node-pty (a pty or ConPTY) plus xterm.js. The pty and the emulator are
  separate layers, and the emulator answers the program's queries itself.
- **expect(1) and pexpect** drive an interactive program by sending text and waiting for text.
  That is `tty-expect`.
- **tmux and screen** keep a session alive apart from the window that shows it, and let it be
  reattached. That is section 6.2's alternative, not the proposal.

## 3. Requirements

- **TR1. Interactive.** A program in a session sees a terminal: `isatty` is true, and it has a
  size.
  - POSIX: the pty is its controlling terminal, with job control.
  - Windows: a console.
  - So full-screen programs work: vim, less, top, a REPL with line editing.
- **TR2. Driven without blocking.** Clew code sends input, reads the output or the screen, waits
  for text, resizes and signals. Each is a send, a receive, or an async call that parks only its
  own process.
- **TR3. One surface.** A pty session, an ssh session and a serial link differ only in how they
  are opened.
- **TR4. Bounded.** No queue grows without bound (S5). A slow reader slows a session, and a widget
  never stalls one.
- **TR5. Confined, as `proc-run` is.**
  - The host decides every target.
  - A mount needs a grant, and a sandboxed document needs the user's.
  - Relay clients' programs and guests never get a session.
- **TR6. Refused where impossible, with a reason.** Browser and WASI builds, and Windows before
  1809, refuse. `(has? ...)` is false there.
- **TR7. Safe drawing.** A session's bytes never reach a real terminal or the clipboard without
  the user (S3 and S4, extended).
- **TR8. Secrets stay with the host.** Keys, passwords and passphrases never reach a document, the
  state tree or a log.
- **TR9. No singletons.** Every table is on `cvc::app`. No process-wide handler is installed: not
  SIGCHLD, not SIGWINCH. That is libcvc's own code; a linked library's exceptions are in 4.2.3.
- **TR10. Every platform says what it gets** (6.3): Windows and the six POSIX systems of
  ARIADNE_STDIO.md 6.5.

## 4. Options

### 4.1 The pty layer

| | A. A pty mode in `cvc::process::Stream` | B. A library | C. A helper program (`script(1)`, winpty) |
|---|---|---|---|
| What | `StreamRequest` gains a `tty` mode beside `pipe` and `null`, and `launch()` a pty branch per platform | libuv has no pty spawning (its `uv_tty` is the host's own terminal). node-pty is Node's. portable-pty is Rust | a program that makes the pty and relays it over pipes |
| Reuses | #2207's credit, input room, stop, reaping, clean environment, close-the-rest and job | — | `proc-spawn`'s pipes |
| Cost | ~500-800 lines beside `launch()` | — | a relay to ship and sign on every platform; winpty is superseded by ConPTY |

**Recommendation: A.** Everything #2207 built about bounds and ends carries over. Only how the
child's descriptors are made differs.

### 4.2 The emulator

Joe's note for this section: lean on existing implementations that the licence policy allows.
So this section states the policy and surveys what exists against it. Joe then chose from the
survey (TS-Q16, then TS-Q1): libghostty-vt, tvterm and a Zig toolchain as dependencies, with
tvterm's adapter ported and its notice kept. 4.2.3 is that choice, worked out.

#### 4.2.1 The licence policy

libcvc is LGPL-2.1 (`LICENSE`). A third-party library it takes in meets the rules at
`docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md:269-276`:

- a permissive or file-level copyleft licence (BSD, MIT, Boost, MPL-2.0, Qhull's); never GPL or
  AGPL, and never "non-commercial";
- it builds for wasm-mt;
- it holds no mutable process-wide state, by the same scan as libcvc's own code;
- it has an entry in `THIRD_PARTY_NOTICES.md`, with its notice;
- it arrives as a cvcpkg package, never vendored into libcvc.

Three of these need a word:

- **The scan can't read a cvcpkg library.** `tools/singleton_scan/scan.py` reads only the objects
  of libcvc's own targets, `CMakeFiles/<target>.dir/**/*.o` (`scan.py:234-261`). A library's
  statics show up there only when its headers or templates put them into libcvc's objects, or
  when its sources are compiled into a libcvc target, as ImGui's backends are (`scan.py:83-90`).
  So a library from cvcpkg is checked by reading its sources, as 4.2.3 does for each one it
  takes. The rule itself is the same roadmap's §1.3, whose list includes static caches
  (`:305-317`). What may stay process-wide is its section 9, item 5 (`:1970-1977`), which Joe
  settled on 2026-11-14.
- **"Never vendored" is about libraries.** Code bundled or ported with its notice has precedent:
  XmlRpc++'s sources and kazlib's dictionary (`THIRD_PARTY_NOTICES.md:415, 490`).
  `ScreenEmulator`, ported from tvterm's adapter (4.2.3), is that case.
- **Some linked code had no entry.** tvision's archive is compiled into the shared libcvc
  (`src/cvc/CMakeLists.txt:2743-2756`), and into the static one for wasm (`:2719-2739`). Yet
  `THIRD_PARTY_NOTICES.md` at master 8872362c4 named neither tvision nor Borland. Nor did it name
  FTXUI, linked into `cvc` (`src/cvc/CMakeLists.txt:2702`), or Dear ImGui, whose OpenGL 3 backend
  is compiled into cvcGL (`src/cvcGL/CMakeLists.txt:313-314`); ImGui appeared only in its fonts'
  line (`:70`). These gaps were older than this design. transfix/libcvc#2231 (295fc6dce,
  2027-01-02) added the three entries.

Two more decisions bear on a terminal:

- **Apache-2.0 is taken only as a linked library,** never into libcvc's source, because the FSF
  flags Apache-2.0 against LGPL-2.1 (`docs/roadmap/CVCGL-UI-DSL-ROADMAP.md:4214`).
- **tvision is optional.** Its base is Borland's, under an "AS IS" notice rather than a clean
  grant, so it sits behind `CVC_ARIADNE_TVISION` (`src/cvc/CMakeLists.txt:2709-2716`;
  CVCGL-UI-DSL-ROADMAP.md:4269). Nothing that every build needs may depend on it.

#### 4.2.2 What exists

| | Licence | Within the policy | What it has | What stands in the way |
|---|---|---|---|---|
| **libvterm** (Paul Evans) | MIT | yes | A parser and a screen: damage, the alternate screen, reflow, and key, mouse and paste encoding (`vterm_keyboard_key`, `vterm_keyboard_unichar`, `vterm_keyboard_start_paste`, `vterm_mouse_move`, `vterm_mouse_button`). It hands each line that scrolls off to the embedder (`sb_pushline4`, with a continuation flag) and takes lines back on a resize (`sb_popline`). C99, with no dependencies. Vim, Neovim (a copy in its tree), emacs-libvterm, Qt Creator and tvterm embed it | It keeps no scrollback and no selection itself. 0.3.3 (2023-08) is its last release; `sb_pushline4` is on upstream's head (2024-07-16). Its build generates its encoding tables with Perl. Not taken: libghostty-vt has what it has, and the tvterm recipe builds without it (4.2.3) |
| **tvterm-core** (magiblot) | MIT | as tvision is: optional, behind `CVC_ARIADNE_TVISION`, after the recipe's patches; never for wasm-mt | A libvterm adapter, `source/tvterm-core/vtermemu.cc` (744 lines): up to 10,000 scrollback lines, each with its continuation flag; a selection in absolute rows across the scrollback and the screen, and its text; the wheel over the scrollback; keys to libvterm's; `TERM=xterm-256color` and `COLORTERM=truecolor` (`vtermemu.cc:249-250`). Behind an emulator interface of its own (`TerminalEmulator`, `termemu.h:249-284`): a tvision view with selection and a scroll bar, a window and a frame. A pty layer for POSIX and for ConPTY | Its types are tvision's (`TDrawSurface` and `TEvent` in `include/tvterm/termemu.h`, `TClipboard` in its sources), so it comes only with tvision. Its controller always makes its own pty and two threads; its pty layer keeps process-wide statics; it builds libvterm in. The recipe's patches remove those (4.2.3). No tags; its CI is two Ubuntu jobs |
| **libghostty-vt** (Ghostty) | MIT. Inside it: uucode (MIT and Unicode-3.0); highway (Apache-2.0 or BSD-3-Clause); simdutf and wuffs (Apache-2.0 or MIT); translate_c (MIT) (`deps/libghostty-vt-third-party.json`) | yes, but for wasm-mt, which is unproven (an exception, TS-Q1), and its CPU-feature caches (an exception, TS-Q18) | A parser and a screen with compressed scrollback, reflow, selection, search, key, mouse, focus and paste encoding, kitty graphics, a snapshot of the whole state, and a render state with dirty rows (`include/ghostty/vt/`). No threads, an allocator given per handle, and callbacks with a userdata per terminal. Its C ABI is stable from vt-1.0.0 (2026-11-06); vt-1.1.0 is of 2026-12-10. Its CI builds it for Windows (GNU's ABI and MSVC's), macOS, Linux, FreeBSD, Android and wasm32-freestanding | It needs Zig 0.17, and cvcpkg's `zig` is 0.15.2 until TS-3 moves it (TS-Q17). Upstream builds no archive for Emscripten. Some parts bring process-wide state: SIMD brings simdutf's and Highway's CPU-dispatch caches, kitty graphics a counter, `ghostty_sys_set` global hooks, and some aarch64 builds a `memset` cache. 4.2.3 builds kitty graphics out and never sets the hooks. The caches are an exception (TS-Q18) |
| **libtsm** (Aetf's fork, used by kmscon) | MIT, except its hash table: CCAN's, LGPL-2.1-or-later (`LICENSE_htable`) | not as it stands: LGPL is libcvc's own licence, but it is not on the list | A parser and a screen with scrollback and selection, and keys through xkbcommon's keysyms | Meson, not CMake. Its Windows build is unknown. The hash table would need replacing, or Joe's yes |
| **libtmt** (Rob King) | BSD-3-Clause | its licence, yes | One C file: a screen image, VT100 and part of xterm | Its README lists no scrollback. It decodes with the C library's multibyte functions, so by the process's locale, which is process-wide state. Unchanged since 2023 |
| **HexeTerminal** | MIT (from st) | its licence, yes | st's emulator with its globals made members, and an ImGui view as its reference | Marked work in progress, and unchanged since 2020-11. A second emulator beside libghostty-vt |
| **xterm.js** | MIT | yes, in a browser | VS Code's emulator, and ari's outer terminal in a browser (2.2) | JavaScript: it can't draw inside arigl's GL window or FTXUI's cells |
| **alacritty_terminal**, the **vte** crate | Apache-2.0; Apache-2.0 or MIT | linked only (Apache-2.0); the crate under MIT | Alacritty's emulator; a parser | Rust. cvcpkg has a `rust` recipe, but libcvc's build compiles no Rust, and a C interface would be ours to write |
| **VTE** (GNOME) | LGPL-3, with parts under GPL-3 (`COPYING.README`) | no: GPL-3, and LGPL-3 is not on the list | GNOME Terminal's emulator | A GTK widget besides |
| **ImGui-Terminal** (nealmick) | Business Source License 1.1, non-commercial use only | no: non-commercial | st behind an ImGui view | — |

Our own parser and screen would take 15-25 days: Paul Williams' DEC parser state machine is about
500 lines, and the screen's long tail (scroll regions, wide characters, SGR, the alternate screen,
reflow, the key and mouse encodings, the answers to queries, vttest conformance) is the rest. With
the code above allowed, it is not proposed.

#### 4.2.3 The choice: libghostty-vt for the screen, tvterm for tvision's windows

Joe gave two answers. To TS-Q16: port tvterm's adapter, with its notice. Then, answering TS-Q1 as
well: take tvterm, libghostty-vt and a Zig toolchain as cvcpkg dependencies. Read together, they
give three parts. That is a reading of the two answers; if it is wrong, the third part is what
changes.

- **libghostty-vt is the emulator,** behind `TerminalScreen`, in every backend and headless
  (5.4). Its scrollback, selection, reflow and encoders replace what the first plan took from
  libvterm and from tvterm's adapter.
- **tvterm is linked in the tvision backend only.** There, a window whose body is one terminal
  shows it in tvterm's view.
- **tvterm's adapter is ported onto libghostty-vt,** with tvterm's notice.
  - Its `VTermEmulator` becomes `ScreenEmulator`: a `tvterm::TerminalEmulator` over the session's
    `TerminalScreen`, keeping the adapter's structure, its key table and its colour conversion.
  - `ScreenEmulator` stays in libcvc, since it is built on libcvc's `TerminalScreen`. What can be
    offered upstream is its other form: an emulator over a libghostty-vt terminal of its own, fed
    by tvterm's `ClientDataRead` (`termemu.h:195`), for tvterm's own program. tvterm's README
    lists other emulators as not done yet (`README.md:61`).

Line numbers below are at libghostty-vt's `vt-1.1.0`, tvterm's `210eb235`, cvcpkg's master
`592e7cdc` and libcvc's master 8872362c4.

##### Zig (TS-Q17)

- **What cvcpkg has.** Its `zig` recipe is 0.15.2 (cy-pca/cvcpkg#475).
  - It repackages ziglang.org's binaries, pinned by hash, as `rust` and `go` repackage theirs.
    Their minisign signatures were checked when they were pinned.
  - Its one user is `ghostty` 1.3.1, the Ghostty program, which requires exactly 0.15.2
    (`recipes/ghostty/recipe.yaml:59-65`).
  - Its artifacts and build rows cover Linux, macOS, FreeBSD and Windows
    (`recipes/zig/recipe.yaml:46-63, 74-82`).
- **What libghostty-vt needs: 0.17.** Its build requires the same major and minor version
  (`build.zig.zon:7`; `src/build/zig.zig:5-18`). Zig 0.17.1 came out on 2026-11-02, with
  binaries for Windows, macOS, Linux, FreeBSD, NetBSD and OpenBSD. ziglang.org ships none that
  runs on Haiku.
- **How cvcpkg gets it: `zig` moves to 0.17.1** (Joe's answer to TS-Q17). The answer took the
  recommendation to move `ghostty` to 1.4.0 in the same change, as a comment in the zig recipe
  asks: bump it together with the recipes that build with it (`recipes/zig/recipe.yaml:4-7`).
  Ghostty 1.4.0 needs Zig 0.17.0 (`build.zig.zon:6` at `v1.4.0`).
  - But its build needs work first, so the answer's fallback, TS-Q17's (b), applies from the
    start. Ghostty 1.4.0's GTK front end refuses GTK older than 4.18 and libadwaita older than
    1.7 (`src/apprt/gtk/gtk_version.zig:18-29`, `adw_version.zig:19-30` at `v1.4.0`), and cvcpkg
    has 4.16.7 and 1.6.10 (`recipes/gtk4/recipe.yaml:4`, `recipes/libadwaita/recipe.yaml:8`).
    GTK 4.18 needs pango 1.56 and wayland-protocols 1.41 (its `meson.build:18, 27`), and cvcpkg
    has 1.54.0 and 1.38.
  - So TS-3 moves `zig` alone, and `ghostty` 1.3.1 keeps Zig 0.15.2: through a new `zig015`
    recipe, as `llvm20` stays beside `llvm`, or through its exact `==0.15.2` pin if that still
    installs the published package (section 10).
  - `ghostty` 1.4.0 follows once cvcpkg's GTK stack reaches 4.18, and then `zig015` goes. That is
    the cvcpkg group's work, off TS-3's path (section 9). Past the GTK floor, its recipe changes
    little but its pins: its GTK and libadwaita floors (`recipes/ghostty/recipe.yaml:89-94`), 37
    packages instead of 36, one new (`aro`) from Codeberg, and a static `libghostty-vt.a` to
    leave out.
- **The bump is more than six hashes and their signatures.** The recipe's test program writes
  through `std.fs.File` (`recipes/zig/test.sh:80`), which 0.17 replaced with `std.Io.File`. Its
  macOS arm64 workaround is for a 0.15.2 bug that 0.16.0 fixed
  (`recipes/zig/recipe.yaml:131-146`). Each of its six rows is built and tested again.
- **Zig 0.17.1 stays a repackaged binary,** as 0.15.2 is. 0.15.2's source build needs an LLVM 20
  with all 18 of the targets it names (its `cmake/Findllvm.cmake:86-93`), and cvcpkg's `llvm`
  builds three (`recipes/llvm/build.sh:45`). Zig 0.17's LLVM was not read.
- **What Zig puts into libghostty-vt** is its standard library and its compiler_rt, and in a
  static build, except on Windows, ubsan_rt too (`src/build/GhosttyLibVt.zig:276-283, 291-294`).
  In `ReleaseSafe` it also links std's debug machinery (`src/lib_vt.zig:467-478`). All are under
  Zig's MIT licence, though compiler_rt has files ported from LLVM's (section 10).

##### The libghostty-vt recipe (TS-3)

- **Source:** the release's source tarball and its dependency tarball, from
  `release.files.ghostty.org`.
  - Both are minisign-signed, as is their `SHA256SUMS` (`PACKAGING-LIBGHOSTTY.md:27-38, 59-61`).
  - The scripts fetch them, as `ghostty`'s do: that host answers 403 to cvcpkg's own downloader
    (`recipes/ghostty/recipe.yaml:29-31`).
  - Their hashes are pinned when the recipe is written. Neither was fetched for this document,
    which read GitHub's archive of the tag. That archive is not the release tarball: it has no
    `LIB_VERSION`, so its `build.zig` reads `1.1.0-dev` (`PACKAGING-LIBGHOSTTY.md:87-97`).
- **Build:** `zig build --system <deps> -Doptimize=ReleaseSafe -Dcpu=baseline`, offline (Joe's
  answer to TS-Q18). Upstream asks packagers for `ReleaseFast` instead
  (`PACKAGING-LIBGHOSTTY.md:117-142, 241-244`). Why libcvc's build keeps the safety checks is
  under "A panic", below.
  - `ZIG_GLOBAL_CACHE_DIR` is a new, empty directory: Zig 0.17's `--system` crashes on a cache
    that holds the archive of an optional package (`PACKAGING-LIBGHOSTTY.md:179-187`).
  - Windows names its ABI, `-Dtarget=x86_64-windows-gnu`, because the sources disagree on the
    default. The docs say Zig picks GNU's (`PACKAGING-LIBGHOSTTY.md:445-446`), while the build
    code picks MSVC's when none is asked for (`src/build/Config.zig:136-147`).
- **A shared library on every native platform.**
  - On Windows that is `ghostty-vt.dll` for GNU's ABI, upstream's one Tier 1 Windows target
    (`PACKAGING-LIBGHOSTTY.md:441`). An MSVC program links it through its import library
    (`dist/libghostty-vt/README-windows.md:9-10`), and upstream's CI builds and runs a Visual
    Studio program against it (`.github/workflows/test.yml:449-531`).
  - MSVC's ABI is the fallback. Its DLL needs the Windows SDK to build
    (`src/build/WindowsCrt.zig:4-57`), and upstream's CI builds a Visual Studio program against it
    without running it (`test.yml:420-447`).
  - With either ABI, Zig's heap is not the MSVC CRT's, so what the library allocates goes back
    through `ghostty_free` (`dist/doxygen/pages/memory.md:82-85`).
  - Its notice is a paragraph, as MuJoCo's is, with its licences in
    `share/licenses/libghostty-vt/` (`THIRD_PARTY_NOTICES.md:40-50`).
  - Linking it statically into libcvc would be worse, for three reasons:
    - its `ghostty_*` functions are exported with default visibility (`src/lib_vt.zig:195` on),
      so libcvc's ELF library would export the whole C API unless it hid an archive's symbols;
    - on every target but x86_64, Apple's and Windows', the archive carries a `memset` of its
      own, which would take over the host's (`src/quirks_memset.zig:1-3, 142-149, 173-190`);
    - a GNU-ABI archive doesn't link with link.exe (`README-windows.md:59-61`), and upstream
      links its SIMD archive with link.exe nowhere: its Visual Studio static example turns SIMD
      off (`example/c-vt-cmake-static/CMakeLists.txt:9`).
- **Options:** `-Dvt-features=-kitty-graphics` (below). SIMD stays on (TS-Q18).
  - Upstream asks a general-purpose package to keep SIMD and every feature
    (`PACKAGING-LIBGHOSTTY.md:268-269, 285`).
  - cvcpkg's prefixes are shared, so the recipe's notes say what it leaves out, that it is built
    `ReleaseSafe`, and why.
  - It keeps the library's debug info (no `-Dstrip`, `PACKAGING-LIBGHOSTTY.md:255-258`), and on
    Windows it ships `bin/ghostty-vt.pdb` beside the DLL (`dist/libghostty-vt/README-windows.md:15,
    25-26`), so a panic's stack trace names its functions.
- **Platforms:**
  - Linux, macOS, FreeBSD and Windows come first. Upstream builds all four
    (`test.yml:918-935, 1486`).
  - NetBSD and OpenBSD are tried, since Zig has binaries for them. That adds their rows to the
    zig recipe. libghostty-vt's tiers don't list them (`PACKAGING-LIBGHOSTTY.md:439-443`).
  - Where it doesn't build there is no emulator: on Haiku, where no Zig runs, and on NetBSD or
    OpenBSD if the try fails. There `(has? "tty-screen")` and `(has? "tty-expect")` are false,
    the widget is refused, and a session is its byte stream alone (6.3).
- **The policy, checked by reading, not by a scan:**
  - **Licences.** Nothing inside is GPL or LGPL, and nothing is under Apache-2.0 alone: highway
    offers BSD-3-Clause, and simdutf and wuffs MIT (`deps/libghostty-vt-third-party.json:15-62`).
    translate_c (MIT) is linked too (`:34-43`). So the notices that join libghostty-vt's are
    uucode's MIT and Unicode-3.0, translate_c's, Zig's (above), and highway's and simdutf's,
    which SIMD brings. The manifest describes the default build; which entries an option drops
    is read from `src/build/GhosttyZig.zig:196-213`.
  - **`ghostty_sys_set`** installs process-wide hooks (a PNG decoder, logging, secure random),
    and is not thread-safe (`include/ghostty/vt/sys.h:18-25`). Their storage is in every build
    (`src/terminal/c/sys.zig:91`). libcvc never sets them: kitty pictures are built out, and with
    no log hook the library's messages are dropped (`sys.h:234-236`).
  - **Kitty graphics** keeps a process-wide atomic counter
    (`src/terminal/kitty/graphics_storage.zig:21-32`), and brings wuffs
    (`GhosttyZig.zig:196-208`). It is built out: the widget draws no pictures (5.4), and
    decoding them from a remote host is attack surface with no use.
  - **CPU-feature caches.**
    - SIMD brings simdutf's chosen implementation (`pkg/simdutf/vendor/simdutf.cpp:11346-11359`,
      at file scope as this build compiles it, `:10559-10565`), and Highway's chosen target and
      its masks (`pkg/highway/src/cpp/targets.cpp:44-52, 70-73`).
    - On aarch64 the library's own `memset` caches `dc zva`'s block size
      (`src/quirks_memset.zig:353-354, 378, 501-520`). There is none on Apple's systems, for
      MSVC's ABI, or where the library forwards to a shared glibc (`:173-180, 281-296`). That
      forwarding needs libc, which SIMD links (`GhosttyZig.zig:178`). So libcvc's build has the
      cache on none of the zig recipe's rows (`recipes/zig/recipe.yaml:46-63`): arm64 Linux
      forwards to glibc, macOS is Apple's, and the rest are x86_64. An aarch64 FreeBSD, musl or
      Windows build would have it, as would NetBSD or OpenBSD on arm64, if tried.
    - Each cache is written once, from the CPU, and is the same in every app. Each is still
      mutable and process-wide, so they break 4.2.1's rule. Joe took them as an exception with
      TS-Q18.
    - Highway's warn and abort hooks (`abort.cc:36-50`), like `ghostty_sys_set`'s, are never set
      by libcvc, so they keep their first values. They are not part of the exception.
    - `ReleaseSafe` also brings Zig's debug machinery, which `ReleaseFast` leaves out
      (`src/lib_vt.zig:467-478`): the panic handler is `std.debug.defaultPanic` (`:485-486`), and
      std's debug I/O is `std.Io.Threaded.global_single_threaded` (`:508-509`). What state those
      keep is in Zig's standard library, which was not read (section 10). If it keeps any off the
      panic path, that goes to Joe with TS-Q18.
    - **Where the exception is written.** TS-3 adds the caches to the list of what may stay
      process-wide (`VOLROVER-LIBRARY-PORTS-ROADMAP.md:1970-1977`), which already names curl's,
      ImageMagick's, Jolt's, HDF5's and gRPC's global state, with why they stay, since §1.3
      forbids static caches (`:315`). It notes them under the ports' rules (`:269-276`), with
      TS-Q1's wasm-mt exception. The scan gets no allowlist line: it doesn't read the library
      (4.2.1), and it only counts third-party statics (`tools/singleton_scan/allowlist.txt:6`).
  - **The allocator.** `TerminalScreen` passes none, so the library uses its default: the C
    library's malloc, since SIMD links libc; without libc it would be Zig's SMP allocator
    (`src/lib/allocator.zig:64-78`; `GhosttyZig.zig:174-178`). Either is a heap, as malloc is,
    not an app's state. Screen and scrollback pages come from the system's page allocator,
    whatever is passed (`src/terminal/PageList.zig:579-599`).
  - **Callbacks** take a userdata per terminal (`GHOSTTY_TERMINAL_OPT_USERDATA`,
    `terminal.h:2036-2041`). So answers and titles reach their own session with no global.
  - **Threads.** It starts none. A terminal is used from one thread at a time
    (`dist/doxygen/pages/conventions.md:79-96`), which `TerminalScreen`'s lock gives.
- **A panic** ends the host. In `ReleaseSafe` the handler is Zig's `std.debug.defaultPanic`,
  which prints a stack trace (`src/lib_vt.zig:474-478, 485-486`). How it ends the process is in
  Zig's standard library, which was not read. `ReleaseFast`'s handler prints and traps
  (`:480-488, 529-551`).
  - `ReleaseFast` turns safety checks off (`PACKAGING-LIBGHOSTTY.md:241-242`). There an index out
    of bounds or an overflow is undefined behaviour, not a panic.
  - So libcvc's build is `ReleaseSafe` (TS-Q18), and the fuzz job links that same build (TS-S6).
  - Its checks stop at the C++ inside it. simdutf and Highway are built with
    `-fno-sanitize=undefined` on every target (`pkg/simdutf/build.zig:44-48`;
    `pkg/highway/build.zig:95-97`). libghostty-vt's own SIMD C++, which decodes the stream's
    UTF-8 through simdutf (`src/simd/vt.cpp:174-209`), turns UBSan off only on Windows
    (`src/build/SharedDeps.zig:990-997, 1004-1013`). Elsewhere it takes Zig's `ReleaseSafe`
    default for C, which was not read (section 10).
  - Upstream's CI builds `ReleaseSafe` only for two freestanding targets (`test.yml:975-1020`), so
    a hosted `ReleaseSafe` library is untested upstream. Upstream's packaging note for the Ghostty
    program prefers a safe build but finds it too slow today (`PACKAGING.md:118-122`). That note
    is about the whole program, renderer included, but it makes the fallback a real prospect.
  - **The fallback.** If TS-4's flood measurement shows `ReleaseSafe` can't keep a 64 KiB chunk
    within a frame's budget where `ReleaseFast` does, the recipe builds `ReleaseFast`, as
    upstream asks. Such a bug is then undefined behaviour again, and the fuzz job needs a
    `ReleaseSafe` build of its own: a second cvcpkg recipe that never shares a prefix with the
    first, as `llvm20` doesn't with `llvm` (`recipes/llvm20/recipe.yaml:147-153`).
- **Fuzzing.** `TerminalScreen` is fuzzed in the tree (`fuzz_tty_screen`, TS-S6).
  - libFuzzer likely sees no coverage inside a library Zig built, so it finds crashes there by
    volume (an inference, section 10).
  - Upstream gets coverage another way: AFL++ over Zig's libraries emitted as LLVM bitcode
    (`test/fuzz-libghostty/README.md:1-42`; `test.yml:2780-2818`). TS-3 can reuse that harness
    for the library's own parser.
- **A browser: a fork in TS-9, not a gate.**
  - Upstream builds wasm32-freestanding as a module of its own
    (`src/build/GhosttyLibVt.zig:47-108`), and installs a static archive for every target, wasm
    included (`build.zig:227-247`; read, not built). Emscripten is outside its tiers
    (`PACKAGING-LIBGHOSTTY.md:437-443`).
  - libcvc's pages would need a wasm32-emscripten archive. ari's pages are single-threaded
    (`src/ari/CMakeLists.txt:645-648`). arigl-web built for wasm-mt needs an archive with atomics
    and shared memory, since Emscripten can't mix pthread and non-pthread objects
    (`src/cvcGL/CMakeLists.txt:545-546`). Upstream's module already uses bulk memory
    (`PACKAGING-LIBGHOSTTY.md:500-503`). Zig 0.15.2 made wasm single-threaded by default; 0.17's
    default was not read.
  - Its licences would go beside the page, as ariglx-web's MuJoCo notices do
    (`THIRD_PARTY_NOTICES.md:44-50`).
  - That archive is a recipe patch, and unproven. TS-9 takes it if it works. Otherwise the page
    draws cells the host sends, and runs no emulator (5.9).
  - It is built as the native library is (`ReleaseSafe`, or `ReleaseFast` if TS-4 falls back), or
    TS-9 says why not.
  - So libghostty-vt misses 4.2.1's wasm-mt rule for now, and tvterm never meets it (below).
    Joe's answers take both anyway; TS-Q1's row in section 8 names the exception.

##### The tvterm recipe (TS-10)

- **Source:** magiblot/tvterm at `210eb235` (2026-08-14).
  - It has no tags, so the commit is pinned, as the `tvision` recipe pins tvision's
    (`recipes/tvision/recipe.yaml:4-6`).
  - GitHub's archive leaves its submodules empty. The recipe builds against cvcpkg's `tvision`
    (`TVTERM_USE_SYSTEM_TVISION`, `CMakeLists.txt:4`). That pin is 19 commits past tvterm's
    submodule, and contains it (`compare 6402631...b4831e2`: ahead 19, behind 0).
  - It is static, as tvision is. It goes into the shared libcvc beside the same tvision archive,
    so the process has one copy of tvision's state.
  - It is built position-independent. Its own build doesn't ask for that (`CMakeLists.txt:25`),
    and tvision's recipe does the same for tvision (`-fPIC`, `recipes/tvision/recipe.yaml:73, 77`).
- **Patches, upstream-ready, offered to magiblot:**
  1. **A controller over the embedder's connection.**
     - Today `tvterm::TerminalController::create()` always makes its own pty, and starts a reader
       thread and a writer thread, both detached (`source/tvterm-core/termctrl.cc:86-109`). The
       constructor that takes a pty is private (`include/tvterm/termctrl.h:51`), and the
       controller holds its `PtyMaster` by value (`termctrl.h:41`).
     - `PtyMaster`'s four methods, in `pty.cc`, are the controller's only pty seam: reading,
       hanging up, resizing and writing (`termctrl.cc:187, 164, 287, 311`). The patch makes that
       member an interface, with the pty as one implementation, and adds a `create()` that takes
       another.
     - The embedder pushes the client's data in, in place of the reader loop
       (`termctrl.cc:181-226`). The patch compiles that loop out, and its `static thread_local`
       buffer with it (`:183`). The writer thread stays (`:103-105`): it runs the emulator's
       events and `updateState` (`:262-274`).
     - Detaching a view becomes separate from hanging up. Today closing a view shuts its
       controller down (`termview.cc:28-31`), and the writer loop then disconnects
       (`termctrl.cc:162-165`), which through the interface would end the session.
  2. **A build without the pty layer.** It drops `pty.cc`, and the `util` lookup that `forkpty`
     needs (`deps/CMakeLists.txt:22-24`). The `pthread` lookup becomes `find_package(Threads)`,
     since the writer thread stays. With `pty.cc` go:
     - the process-wide `static ConPtyApi conPty` and `static bool conPtyAvailable`
       (`pty.cc:231, 309`);
     - the `LoadLibraryA("conpty")` search (`:235`);
     - the `sleep(1)` hang-up (`:132`);
     - the child's calls after `fork` that aren't async-signal-safe: `setenv`, `getenv`,
       `execvp`, `setbuf`, `fprintf` and `strerror` (`:46-61`).
  3. **A build without libvterm.** It drops `vtermemu.cc`, `debug.cc`'s `DebugCout` singleton
     (`debug.cc:18`), `debug.h`'s include of `vtermemu.h` (`debug.h:98`), and the `vterm` link
     and install lines (`CMakeLists.txt:37, 40`). With it, libvterm is no dependency at all.
  4. **tvision found through pkg-config on Unix,** where cvcpkg's tvision ships a `.pc` file and
     no CMake config. Its Windows and wasm packages ship one (`recipes/tvision/recipe.yaml:93-105`).
     Also a `tvterm-config.cmake` that finds tvision first.
  5. **A paste event.**
     - tvision delivers pasted text as keys flagged `kbPaste` (tvision's `tkeys.h:135, 151`; its
       `README.md:799`). `TerminalView` passes each key on as an event of its own
       (`termview.cc:114-121`), so the emulator can't see where a paste ends.
     - The patch has the view gather a flagged run with `TView::textEvent` (tvision's
       `README.md:803-822`), and send it as one paste event. tvterm has none today
       (`termemu.h:191-200`).
- **Its notice:** tvterm's `COPYRIGHT` (MIT, 2021 magiblot), as an entry compiled into libcvc, in
  the form Clipper2's takes (`THIRD_PARTY_NOTICES.md:302-334`). It covers `ScreenEmulator` too,
  which is derived from tvterm's adapter.
- **Platforms:**
  - It builds where libcvc builds tvision natively: Linux, macOS, Windows, FreeBSD and NetBSD
    (libcvc's own `cvcpkg/recipes/libcvc/recipe.yaml:218-219`).
  - Its CI builds neither Windows nor macOS, though its README says it supports Windows 10 1809
    and later (`README.md:11`). Those builds are first tried here.
  - In a browser, ari has a tvision desktop (`ari_tvision`, `src/ari/CMakeLists.txt:864-871`).
    tvterm there would need a wasm build of the recipe, the Emscripten libghostty-vt, and a
    threaded page for its writer thread, and ari's pages are single-threaded. So a browser's
    tvision windows draw a terminal in their FTXUI body (5.4).
- **Its statics** are a reading of its sources, not a scan: the ones named above, and the key
  table below.

##### tvterm in the tvision backend (TS-10)

- **Which windows.** A `terminal:` that is its window's whole body is drawn by a
  `tvterm::TerminalView` (the selection, the wheel, a scroll bar; `termview.h:19-58`), in place of
  the FTXUI body.
  - The window stays libcvc's `ContentWindow`, and handles `cmTerminalUpdated`. tvterm's
    `BasicTerminalWindow` (`termwnd.h:19-54`) isn't used, since libcvc's window does what the
    backend needs:
    - the Host keeps its windows as `ContentWindow`s, and finds them by cast
      (`tvision_backend.cpp:516, 583-592, 645, 1209`);
    - the document sets the title (`:667-673`), and closing goes through the document
      (`:1184-1187`);
    - the window routes the wheel (`:277-286`).
  - The window's title stays the document's. The program's title is in `tty-screen`, escaped
    (TS-S5).
  - `escape:` leaves a tvterm view as it leaves any terminal widget (TS-S3).
  - A terminal among other widgets stays in its window's FTXUI body. The hosted API hands out
    whole bodies as cell grids, with no rectangle per widget
    (`inc/cvc/ariadne/ftxui_backend.h:421-520`).
- **Its controller** runs over the session, through patch 1.
  - Writes go through 6.1's 4 KiB widget queue to the session's input, as other backends' keys
    do. Resizes go to `tty-resize`.
  - Closing the window detaches the view, and leaves the session.
- **Its emulator is `ScreenEmulator`, the ported adapter.** It is tvterm's `VTermEmulator`,
  aimed at the session's `TerminalScreen` instead of a libvterm of its own:
  - `updateState` copies the rows changed since its last call into the `tvterm::TerminalSurface`
    (5.4's damage by update number), with tvterm's colour conversion (`vtermemu.cc:156-193`). It
    also copies the cursor and its blink, the title (escaped, TS-S5), the scrollback's offset,
    its limit and whether it is on, and the mouse mode (`termemu.h:171-189`).
  - A key goes through tvterm's key table (`vtermemu.cc:34-69`), now to libghostty-vt's key
    events and its encoder.
    - The table is ported as a `constexpr` array. The adapter's is a namespace-scope
      `std::unordered_map` (`:34`), built at run time, which the singleton scan flags
      (`tools/singleton_scan/scan.py:6-7`).
    - libcvc never includes tvterm's `debug.h`, which defines a namespace-scope static
      (`debug.h:50`).
  - The mouse and the focus go through libghostty-vt's encoders. A scroll moves the screen's
    viewport.
  - The selection is `TerminalView`'s, in absolute rows across the scrollback
    (`termview.h:25-27`; `termemu.h:55`), not libghostty-vt's gestures. `ScreenEmulator` maps
    those rows onto a scrollback that drops its oldest lines under its caps, as tvterm's adapter
    counts its own overflow (`vtermemu.cc:419, 534-540`).
  - A copy formats the selection as text, and hands it to the backend's clipboard on the UI
    thread. tvterm's adapter calls `TClipboard::setText` on a controller thread instead
    (`vtermemu.cc:593`).
  - A paste arrives as patch 5's one event, and goes to `ghostty_terminal_paste`
    (`include/ghostty/vt/paste.h:146`), which brackets it when the program asked.
  - Every call reaches it on a controller thread (`termctrl.cc:168-169, 208-217`), so each takes
    `TerminalScreen`'s lock. The order is the controller's lock, then the screen's, and
    `TerminalScreen` never calls a viewer while it holds its own.
  - The session's bytes never pass through it. They reach `TerminalScreen` on the session's
    thread, whether or not a window shows it (5.4).
- **The backend's side,** in `tvision_backend.cpp`:
  - `App::idle` broadcasts `cmCheckTerminalUpdates`, as tvterm's own program does
    (`source/tvterm/app.cc:142-155`). libcvc's broadcasts nothing today
    (`tvision_backend.cpp:1234-1249`).
  - Which keys stay tvision's, and which pass to a focused terminal, is in 5.4.
  - The command ids given to tvterm's `TVTermConstants` are below 1000, since `App::handleEvent`
    takes every command of 1000 or more (`tvision_backend.cpp:1225-1228`). The tray's start at
    30000 and the context menu's at 40000 (`:436-437`), and tvterm's own program uses ids from
    2000 (`source/tvterm/cmds.h:14-20`).
  - Any command the window enables while it has the focus is in 100-255, since a `TCommandSet`
    holds only 0-255 (tvision's `views.h:246`). tvterm's window enables three that way
    (`cmGrabInput`, `cmReleaseInput` and `cmStartSelection`, `termwnd.cc:148-153`).
- **Licence:** tvterm links tvision, so it sits behind `CVC_ARIADNE_TVISION`. A build without
  tvision has the widget through FTXUI and ImGui, as before. Nothing that every build needs
  depends on either.

##### Why not the others

- libtsm's hash table is LGPL.
- libtmt follows the process's locale, and keeps no scrollback.
- HexeTerminal is a second, unmaintained emulator.
- xterm.js can't draw in GL or FTXUI.
- The Rust crates need Rust in libcvc's build.
- VTE and ImGui-Terminal are outside the policy.

##### What the first plan had, and this one drops

- **libvterm's recipe,** with magiblot's two keyboard fixes, the `const` patch for its ten tables,
  and its Perl step. libghostty-vt has what libvterm had, and patch 3 keeps libvterm out of
  tvterm.
- **Porting tvterm's scrollback and selection into `TerminalScreen`.** libghostty-vt has both.
- **Reflow off.** tvterm left libvterm's reflow off, because it crashed on a shrink under an
  alternate-screen program (`vtermemu.cc:277-279`). libghostty-vt reflows the primary screen on
  a resize when wraparound is on, and not the alternate one
  (`include/ghostty/vt/terminal.h:3184-3186`). Resizes are fuzzed all the same (TS-S6).

### 4.3 ssh

| | A. `ssh` under a pty | B. libssh2, embedded | C. libssh, embedded |
|---|---|---|---|
| Licence | OpenSSH's own (`SSH-OpenSSH`), run as a program, not linked | BSD-3-Clause | LGPL-2.1 |
| New code in libcvc | none beyond the pty mode | a client: connect, host key, auth, a channel with a pty, `window-change`, `signal`, exit status | the same |
| Scope of the library | — | client only | client and server |
| The user's `~/.ssh/config`, ProxyJump, certificates, FIDO keys | all of it, as the user's `ssh` does | no config parsing (a 2016 report on its list; unverified for current releases) | parses `~/.ssh/config` by itself at `ssh_connect` unless that is turned off. Native ProxyJump came in 0.11, with regressions reported against 0.11.1. Proxy commands are off in Windows builds (`WITH_EXEC`) |
| Agent | the user's | `SSH_AUTH_SOCK`, else on Windows the OpenSSH agent's pipe `\\.\pipe\openssh-ssh-agent` (libssh2's `agent.c`) | yes (Windows unverified) |
| Host keys | the user's `known_hosts`; a prompt on the session's screen | the knownhost API, against a file the host names | `ssh_session_is_known_server`, against a file the host names |
| Who decides where it connects | the line's words (`allow-tty ssh build-box`); the user's config may send `build-box` anywhere | the host's `--ssh-allow` line, and a TCP connect the host makes through the network policy, then hands to the library | the same |
| Prompts (a password, a passphrase, a new host key) | on the session's screen, so whatever drives its input can answer | the host's own prompt, which no document reads | the same |
| Fit for a sandboxed document | only with lines that allow no prompt (`-o BatchMode=yes -o StrictHostKeyChecking=yes`) | yes: the host holds the keys and the checks | yes |
| Without an `ssh` program | needs one. Windows 10 1809 and later have OpenSSH's client as an optional feature (whether it is installed by default is unverified). cvcpkg builds both | always works | always works |
| Crypto | the program's | OpenSSL, already linked | OpenSSL |
| New attack surface in the host process | none | an SSH transport facing the network | the same, larger |

**Recommendation: A first, for local documents (TS-5). B when asked (TS-7),** for sandboxed
documents and for operators who want the host to hold the policy.

- A costs almost nothing once the pty mode exists, and behaves exactly as the user's own `ssh`.
- **B over C:**
  - its licence keeps LGPL out of libcvc's core (the media build's FFmpeg is LGPL, but as a
    separate `ffmpeg-lgpl` build);
  - it is a client only;
  - it does not read the user's configuration behind a sandboxed document's back;
  - it uses the OpenSSL libcvc already links.
- C's configuration and ProxyJump matter only if the embedded client must replace the user's
  `ssh`, and A already covers that.

**Where keys and `known_hosts` live.**

- **A:** wherever the user's `ssh` keeps them: `~/.ssh` and the agent. libcvc reads none of it.
  - `HOME` (`USERPROFILE` on Windows) is in the clean environment (`proc_host.h:47-50`), so `ssh`
    finds its files.
  - `SSH_AUTH_SOCK` is not, so on POSIX the host adds it with `--proc-env SSH_AUTH_SOCK`.
  - Windows' agent is a named pipe, which `ssh.exe` finds without a variable.
- **B:**
  - **Keys:** the agent by default. A key file only when the host names one
    (`--ssh-identity FILE`), read by the host. Its passphrase is asked in the host's prompt.
    No document names or reads a key.
  - **`known_hosts`:** a file of the host's own, `--ssh-known-hosts NAME|PATH`, resolved as
    `--credential-store` resolves a name (`credentials.h:147-151`): `cvc/ssh_known_hosts` in the
    config directory. The user's `~/.ssh/known_hosts` is read as well, and never written.
  - **A pin:** a line may pin the server's key: `--ssh-allow 'build=jmr@build-box.lan:22
    SHA256:...'`.
  - **An unknown key:**
    - for the outermost document, the host asks the user in its own prompt, and writes the
      answer into its own file only;
    - for any other document, the connection is refused.
  - **Passwords** are asked in the host's prompt, used once, and never kept.
  - **Not the credential store:** keys are not bearer tokens, and a host-key entry belongs to the
    host, not to a principal. The store's rule still holds: nothing secret reaches a document.

### 4.4 Serial ports

| | A. Boost.Asio `serial_port`, plus the native handle | B. Native code per platform only | C. libserialport (sigrok) |
|---|---|---|---|
| Licence | BSL-1.0; Boost is already a dependency, and the connection engine runs on Asio's `io_context`s (`src/cvc/net/net_engine.cpp:4, 57`) | ours | LGPL-3.0-or-later |
| Open, read, write, async | yes, on the engine's own I/O thread | ours: overlapped I/O on Windows, `poll` on POSIX | yes |
| Baud, character size, stop bits | standard rates; 1, 1.5 and 2 stop bits | any | any |
| Parity | none, odd, even | plus mark and space where the OS has them | plus mark and space |
| Flow control | none, software, hardware | plus DSR/DTR on Windows | the same |
| Break, modem lines (DTR, RTS, CTS, DSR, DCD, RI) | break only | all | all |
| Finding devices (USB VID:PID) | no | ours: SetupAPI, IOKit, sysfs | yes |

**Recommendation: A.** Asio does the I/O on a thread the host already has. Through
`native_handle()` the host does the rest:

- the exclusive open: `TIOCEXCL` and `flock`, or Windows' share mode 0;
- custom rates: Linux `termios2` with `BOTHER`, macOS `IOSSIOSPEED`;
- mark and space parity: Linux `CMSPAR`, Windows' `DCB`;
- the modem lines: `TIOCMSET`/`TIOCMGET`, `EscapeCommFunction`, `GetCommModemStatus`.

C's licence is the heaviest of the three, and the one thing it adds is finding devices, which
TS-Q10 defers.

## 5. The design (recommended)

### 5.1 A session

- **Three openers, one result.**

  | Opener | `handle` | Where it runs |
  |---|---|---|
  | `(proc-spawn PROGRAM ARGS (dict "tty" (dict "cols" C "rows" R ["scrollback" L]) ...))` | `proc:N` | a program on a pty (5.2) |
  | `(ssh-open NAME [OPTS])` | `ssh:N` | the embedded client (5.6, TS-7) |
  | `(serial-open NAME [OPTS])` | `serial:N` | a device (5.7) |

  Each returns `{handle, kind "tty", stdin, stdout, exit}`. `stdin` and `stdout` are channels in
  the caller's scope, IO-9b's `own` by default. The `stdio` option takes IO-9b's values for them
  (`own`, `null`, `{to: ch}`, `{tee: [...]}`), except `inherit`: a terminal's bytes never go to
  the host's fd 1.
- **The exit** arrives once, after the output has ended:
  - for a program: `{code, signal}`, as `proc-spawn`'s;
  - for ssh: `{code, signal, reason}`, from the server's `exit-status` or `exit-signal`, or
    `reason` alone (`closed`, `refused`, `gone`, `auth`);
  - for serial: `{reason}` (`closed`, `gone`).
- **Handles live in tables on the app**, as `net_host`'s and `proc_host`'s registrations do
  (`proc_host.h:63`). `proc:N` shares IO-9b's table and its `--proc-max-live`. `ssh:N` and
  `serial:N` have their own tables, with their own caps. No table is static.
- **A handle belongs to the calling document's scope.** The scope's end, or its grant being taken
  back, closes it (TS-S10), as for `proc:N` (`ARIADNE_STDIO.md:1230-1236`).
- **`(has? NAME)`** answers for `proc-spawn`'s `tty` form through `(has? "tty-resize")`, and for
  `ssh-open` and `serial-open` by their names. Each is false when the host allows nothing of that
  kind, or the build can't (5.9).

### 5.2 A pty mode for `proc-spawn`

`StreamRequest` gains `tty`, a size. When it is set, stdin and stdout are the pty, and stderr is
the same pty, as a terminal's always is. TS-1 builds it in `cvc/core/process.{h,cpp}`, beside
#2207's `launch()`.

**POSIX.**

1. **Make the pty.**
   - Use `openpty` where a configure check finds it (`check_cxx_symbol_exists`, as `closefrom`
     is found). Its header and library differ:
     - `<pty.h>` on Linux (in libc since glibc 2.34);
     - `<util.h>` on macOS, OpenBSD and NetBSD;
     - `<libutil.h>` and `-lutil` on FreeBSD.
   - Else `posix_openpt(O_RDWR | O_NOCTTY)`, then `grantpt`, `unlockpt`, and `ptsname_r` for the
     slave's name.
   - A system with neither refuses `tty` with a reason. That may be Haiku, where `openpty` is only
     in libbsd (`ARIADNE_STDIO.md:1503-1508`) and `ptsname_r` is unverified. Plain `ptsname`
     returns a static buffer, and guarding it would take a process-wide lock, which TR9 rules out.
   - Both ends are set close-on-exec at once. `openpty` doesn't do it itself, so this is
     ARIADNE_STDIO.md 6.5.1's "pipe window" again, and the same configure-checked care applies.
2. **Set the size** on the master with `TIOCSWINSZ`, before the fork.
3. **In the child**, only async-signal-safe calls, as `launch()` makes now:
   - `setsid()`;
   - `ioctl(slave, TIOCSCTTY, 0)`, so the pty becomes the controlling terminal. The BSDs and
     macOS need this; on Linux it also works;
   - `dup2` of the slave onto 0, 1 and 2, the report pipe at 3, and everything from 4 closed;
   - the signal defaults and mask reset, the parent-death signal where there is one, as now;
   - then `execve`.
4. **In the parent**, close the slave. The master is the one descriptor for both ways:
   - the Stream's thread reads it against fd 1's credit, and writes input to it;
   - a read that fails with `EIO` (Linux, once every slave descriptor is closed) or returns 0 (the
     BSDs) is the output's end.
5. **The environment** is the clean one (S13), plus `TERM=xterm-256color`. The host sets `TERM`,
   never the document, as it sets every other value. libghostty-vt's repertoire is close to what
   `xterm-256color` describes, and that is the entry remote hosts are most likely to have (section
   10).
6. **`close_input` on a tty** can't half-close a pty. So `msg-close` on its `stdin` channel sends
   the terminal's `VEOF` character, as Ctrl-D would be typed, and keeps the pty open. It means
   something only to a program reading lines.

**Windows (ConPTY).**

1. **Find the functions at run time:** `CreatePseudoConsole`, `ResizePseudoConsole` and
   `ClosePseudoConsole`, through `GetProcAddress` on kernel32. They exist from Windows 10 1809
   (build 17763). An older Windows refuses `tty` with a reason, rather than failing to load
   `cvc.dll`.
2. **Make the pseudoconsole.** Make two pipes. Then
   `CreatePseudoConsole(size, in_read, out_write, 0, &hpc)`, and close `in_read` and `out_write`
   in the host.
3. **Start the program** with `STARTUPINFOEXW`:
   - `PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE`, and no `STARTF_USESTDHANDLES`;
   - no inheritable handles, so S12 holds without a handle list;
   - `CREATE_SUSPENDED`, the job and `CREATE_UNICODE_ENVIRONMENT`, as `run()` does now.

   Not `CREATE_NO_WINDOW` or `DETACHED_PROCESS`, which would keep it from attaching to the
   pseudoconsole. Microsoft's sample passes neither; section 10 lists it.
4. **Resize:** `ResizePseudoConsole`. The program sees `WINDOW_BUFFER_SIZE_EVENT`.
5. **Close:** `ClosePseudoConsole`. It sends `CTRL_CLOSE_EVENT` to the attached programs.
   - Before Windows 11 24H2 (build 26100) it waits until they leave and the output pipe is
     drained. So it is called from a thread other than the reader, and the reader goes on
     draining until it returns (Microsoft's documentation).
   - From build 26100 it returns at once.
   - Then the job is terminated, as `stop()` does.
6. **The output is conhost's own rendering, as VT sequences.** The program's writes are not passed
   through byte for byte: conhost draws them on its own buffer and sends what changed. So a
   program's escape sequences reach the emulator rewritten.

**Limits.** A `tty` program counts against `--proc-max-live` and `--proc-rate`, as any
`proc-spawn`. Its output credit is `--proc-channel-capacity`'s.

### 5.3 Signals, size and job control

**`(tty-resize H COLS ROWS)`**

| Session | What it does |
|---|---|
| POSIX pty | `TIOCSWINSZ` on the master; the kernel sends SIGWINCH to the foreground process group |
| ConPTY | `ResizePseudoConsole` |
| ssh | the channel's `window-change` request (RFC 4254 §6.7) |
| serial | nothing but the screen's size |

- The widget calls it itself when its box changes size (`fit`), so a document rarely needs to.
- Sizes are capped at 1000 columns and 500 rows (TS-S6).

**`(tty-signal H NAME [OPTS])`** takes a signal name, as `delegate.signals` does (`grants.h:12-13`).

| NAME | POSIX pty, as typed (default) | POSIX pty, `direct` | ConPTY | ssh | serial |
|---|---|---|---|---|---|
| `SIGINT` | the terminal's `VINTR` character (`^C` unless changed) | `kill(-fg, SIGINT)` | `0x03`, which conhost turns into `CTRL_C_EVENT` | `0x03` to the remote pty; with `direct`, the `signal` request `INT` | the byte `0x03` |
| `SIGQUIT` | `VQUIT` (`^\`) | `kill(-fg, SIGQUIT)` | refused: no byte makes `CTRL_BREAK_EVENT` through ConPTY (unverified) | `0x1c`, or `QUIT` | the byte |
| `SIGTSTP` | `VSUSP` (`^Z`) | `kill(-fg, SIGTSTP)` | refused: a Windows console has no job control | `0x1a`, or `TSTP` | the byte |
| `SIGHUP` | — | `kill(-fg, SIGHUP)` | refused: closing is `tty-close` | `HUP` | DTR dropped for 500 ms |
| `BREAK` | — | — | — | the `break` request (RFC 4335) | `tcsendbreak`, or `SetCommBreak` and `ClearCommBreak` |

- **Notes on the table.**
  - `fg` is the foreground process group, from `tcgetpgrp` on the master. Linux answers that for a
    master; the other five are unverified.
  - Whether a server honours RFC 4254's `signal` request varies, so it is sent only with
    `direct`. The default goes through the remote pty, which every server that gave a pty obeys.
  - The serial column sends bytes: what a byte means is the device's business.
  - A `—` in the "as typed" column means that name needs `direct`; without it the call raises
    `ValueError`.
- **"As typed" is the default, because job control expects it.**
  - The character goes through the line discipline. So a program in raw mode (an editor, a remote
    shell) gets the byte, as it would from a keyboard, and the signal goes to the foreground job,
    not to the shell.
  - The characters are read from the pty's `termios` (`c_cc`) at the call, so a changed `stty
    intr` is honoured.
- **`direct`** is for a program that ignores its terminal. It is POSIX only; elsewhere the call
  raises `ValueError` and names why.
- **Job control comes from the pty, not from libcvc.**
  - The program leads a new session whose controlling terminal is the pty. So a shell in it puts
    jobs in process groups, moves the foreground with `tcsetpgrp`, and `^Z` stops the foreground
    job.
  - libcvc tracks no jobs.
  - Windows has none. An ssh session has the remote pty's. A serial device has the device's.
- **`(tty-close H)` ends a session.**
  - **POSIX pty:**
    1. Close the master. The kernel sends SIGHUP to the controlling process and to the foreground
       group.
    2. After `--proc-kill-grace`, `stop()`: SIGKILL to the leader's group.
    3. Jobs that a shell moved into other groups get the shell's own SIGHUP forwarding (bash,
       zsh). A job that ignores SIGHUP and left the group outlives the session, as `nohup` means
       it to. Whether Linux should also sweep `/proc` for the session's id is TS-Q12.
  - **ConPTY:** `ClosePseudoConsole`, then the job is terminated. The job catches everything the
    program started.
  - **ssh:** the channel's EOF and close, then the connection.
  - **serial:** close the port. DTR drops as the port closes, which resets some boards.
  - `proc-kill` on a `proc:N` tty is `tty-close`.

### 5.4 The widget: `terminal:`

```yaml
- terminal: "##shell"
  bind: shell.session       # a state key holding the session dict, or its handle
  fit: true                 # the default: the session's size follows the box (below)
  escape: ctrl+]            # leaves the widget; other keys go to the session, but copy and paste
  on_exit: (shell-ended)    # optional: a program run once, when the session's exit arrives
```

- **Where the screen lives.** The host keeps one `TerminalScreen` per session handle, in the
  session's table on the app.
  - It is created when the session opens, whether or not a widget shows it, so `tty-screen` and
    `tty-expect` work headless.
  - It is not in the state tree, which would replicate every byte.
  - Any number of widgets may show one session. Input comes from the one with the focus.
  - Its settings are the session's, not a widget's. The scrollback in lines is the opener's
    `"scrollback"` option (in `proc-spawn`'s `tty` dict, or in `ssh-open`'s and `serial-open`'s
    options): 5000 by default, at most 100000.
  - Its size follows the widget that last had the focus, when that widget fits (`fit: true`).
    Other widgets showing the session draw the same grid, clipped or padded.
- **`TerminalScreen`**, the interface around one libghostty-vt terminal per session, made when the
  session opens (4.2.3, TS-3):
  - bytes in, through `ghostty_terminal_vt_write`, in chunks of at most 64 KiB on the session's
    thread, under the screen's own lock (a terminal is used from one thread at a time);
  - the damaged rows, for any number of viewers.
    - The screen keeps one render state per session, and updates it under its lock, in two
      phases (`include/ghostty/vt/render.h:640-700`). An update consumes the terminal's dirty
      state (`:647`), so viewers can't each keep a render state of their own.
    - Instead the screen numbers its updates, and marks each row with the update that last
      changed it. A viewer redraws the rows changed since the update it last drew, or every row
      after a full redraw (`GHOSTTY_RENDER_STATE_DIRTY_FULL`, `render.h:44-57`).
    - A widget's viewer is the UI thread, once a frame. A tvterm view's is its controller's
      writer thread, in `updateState` (4.2.3);
  - the cells: characters with their combining marks, width 1 or 2, foreground and background
    (default, a 256-colour index, or RGB), bold, dim, italic, underline, reverse, strikethrough,
    blink;
  - the cursor (row, column, visible, shape), the title, and whether the alternate screen is on;
  - the scrollback, libghostty-vt's own. It is capped in lines by the opener's `"scrollback"`,
    and in bytes by a host flag (`--tty-scrollback-bytes`, 64 MiB for all of an app's sessions),
    from which the host sets each terminal's byte cap. Both go through its `SCROLLBACK_MAX_LINES`
    and `SCROLLBACK_MAX_BYTES` options (`include/ghostty/vt/terminal.h:2313-2373`), whose caps
    are estimates by pages of about 400 KB (`:2316-2319`). The oldest lines go first;
  - one viewport per session, so widgets that show the same session scroll together;
  - the selection, libghostty-vt's, with its gestures for a click, a drag, a word and a line
    (`include/ghostty/vt/selection.h:547-1048`). Its text comes as plain text, through the
    library's formatter (`include/ghostty/vt/formatter.h`);
  - key, mouse, focus and paste encodings, through its encoders. They follow the program's modes:
    cursor keys, the keypad, the mouse's modes and formats, bracketed paste, and kitty's keyboard
    protocol when the program asks for it;
  - the terminal's answers to queries, through its write-back callback
    (`GHOSTTY_TERMINAL_OPT_WRITE_PTY`) and the query callbacks TS-S5 allows. They go back to the
    session's input, ahead of keys (6.1). A query with no callback goes unanswered.
- **`Backend::terminal(label, key, const TerminalFrame &)`, a new virtual.** (`TerminalFrame`,
  not `TerminalView`, which is tvterm's.)
  - Its default draws the text form: the screen's rows as lines, with the cursor marked. So every
    backend has one, as the heatmap and canvas defaults do (`backend.h:1225-1238`).
  - It returns the widget's events: keys, text, paste, mouse, focus, its new size in cells, and
    the selection.
- **Drawing.**

  | Backend | How |
  |---|---|
  | ImGui: arigl, and arigl-web in a browser | the draw list's rectangles and glyphs on a monospace font, one cell each (two for a wide character); cell metrics from that font, whatever the UI's font is; the cursor, the selection, a scrollbar |
  | FTXUI: `ari`, the other windows of `ari --backend tvision` (FTXUI lays out each window's body, `tvision_backend.h:9-13`), and `ari` in a browser inside xterm.js | each cell one FTXUI pixel: its character, colours and attributes. The outer terminal's palette bounds the colours: FTXUI lowers 24-bit colour where the outer terminal lacks it (unverified, TS-4) |
  | tvision: a window of `ari --backend tvision` whose body is one terminal | tvterm's view in libcvc's window, over `ScreenEmulator` (4.2.3, TS-10) |
  | any other | the text form |

  - **What each backend's drawing leans on:**
    - ImGui: no ImGui terminal view found is both maintained and within the policy. HexeTerminal's
      (MIT) is a reference for cells on a draw list, and ImGui-Terminal is non-commercial (4.2.2).
      libghostty-vt's render state gives the rows, cells and styles to draw
      (`include/ghostty/vt/render.h`).
    - FTXUI: no FTXUI terminal widget was found. A render-state cell becomes an FTXUI pixel.
    - tvision: tvterm's view, for a window whose body is one terminal (4.2.3). A terminal among
      other widgets is in an FTXUI body, drawn as in ari.

- **Input.**
  - **Keys.** While the widget has the focus, every key but `escape:` and the copy and paste keys
    goes to the session. The host encodes it and writes it to the session's input itself. No
    document program sees it (TS-S2).
    - `escape:` leaves the widget, and pressing it twice sends it through (TS-Q7).
    - Copy is Ctrl-Shift-C and paste Ctrl-Shift-V, as in most terminals, and Shift-Insert pastes
      too. In arigl on macOS they are Cmd-C and Cmd-V. The right-click menu does both.
    - In the terminal backends, Ctrl-C with the focus here is `0x03` to the session, not SIGINT
      for the document. How FTXUI receives it (a byte, or a signal) is checked in TS-4.
    - tvision's `App::getEvent` turns Ctrl-C into SIGINT and Ctrl-\ into SIGQUIT before any view
      sees them (`tvision_backend.cpp:1217-1221`). TS-4 passes them as `0x03` and `0x1c` while a
      terminal has the focus.
    - In tvision, some keys stay tvision's while a terminal has the focus, as `escape:` stays the
      widget's. Its status line sees every key before any view (tvision's `tprogram.cpp:153-161`),
      and libcvc's binds F10, F6, Alt-X and Ctrl-F5 (`tvision_backend.cpp:491-497`). The menu
      bar takes the Alt shortcuts and its items' hot keys (tvision's `tmenubar.cpp:32`,
      `tmnuview.cpp:527-539`). The widget's help lists them.
  - **Paste.** The clipboard's text is bracketed (`ESC [200~`...`ESC [201~`) when the program
    turned bracketed paste on (DECSET 2004). Otherwise it is sent as typed.
  - **Mouse.** Reports go to the session when the program asked for them (DECSET 1000, 1002, 1006).
    Otherwise the mouse selects. Shift with the mouse always selects, as in xterm.
  - **Text input** (an IME, dead keys) arrives as UTF-8 text.
- **Selection and copy.** Copying is the user's act (the copy key, the right-click menu) through the
  backend's clipboard (`set_clipboard`). A session can never write the clipboard (TS-S5).
- **What it doesn't draw, yet:** Sixel, kitty and iTerm2 pictures.
  - libghostty-vt parses kitty's pictures (`include/ghostty/vt/kitty_graphics.h`), but TS-3
    builds it without them, which keeps wuffs and a process-wide counter out (4.2.3).
  - It has no Sixel: `include/ghostty/vt/device.h:40` only names the feature.
  - Whether to draw pictures, where `Backend::set_image` can, is for later.
- **The bell** flashes the widget. It makes no sound by default.

### 5.5 Driving a session from clew

```clew
defun run-tests (s)
  ; type a command, then wait for the prompt or a failure; only this process parks
  msg-send s["stdin"] "make test\n"
  hit <- tty-expect s (list "$ " "FAILED") 600
  if hit == nil
    tty-signal s "SIGINT"
  hit

defun open-shell ()
  s <- proc-spawn "bash" (list "-l") (dict "tty" (dict "cols" 100 "rows" 30))
  state-set "shell.session" s        ; a terminal: widget bound to shell.session shows it
  s
```

| Verb | What | Parks? |
|---|---|---|
| `msg-send` on `stdin` | bytes or text to the session | only when the channel is full (`wait`, IO-1) |
| `msg-recv` on `stdout` | the next chunk of raw output; nil after its end | until a chunk comes |
| `(tty-expect H TEXTS [SECONDS])` | waits for the first of TEXTS, a list of at most 16 literal texts of at most 256 bytes, in the text the screen prints from the call on. Gives `{index text before}`, or nil at the timeout (30 s, at most `--proc-timeout`) | yes, as an async call |
| `(tty-screen H [OPTS])` | `{cols rows cursor title alt lines}`: the visible rows as text; `(dict "scrollback" N)` adds the last N lines | no |
| `(tty-resize H C R)`, `(tty-signal H NAME [OPTS])`, `(tty-close H)` | 5.3 | no: each queues a request to the session's thread |

- **`tty-expect` matches printed text, not raw bytes.** A colour change or a cursor move between
  two letters doesn't split a match, and no document needs to strip escape sequences.
  - It keeps a window of the last 4 KiB, plus the longest text.
  - The matcher is linear in what it reads. No regular expressions: the engine would have to be
    linear too (the `std::regex` lesson of `ARIADNE_STDIO.md:964-968`). TS-Q6 asks.
- **A copy of the raw output on `stdout` is optional.** With a widget, a document that only types
  and expects needs no channel: `"stdio" (dict "stdout" "null")` leaves the emulator as the only
  reader.
- **Nothing here blocks the loop.** Each wait is a park on a channel or an async reply (2.6 of
  ARIADNE_STDIO.md), so the scheduler runs other processes meanwhile. TR2 holds.

### 5.6 ssh

**Through a pty (TS-5): no new verb.**

```
# tools.policy
allow-tty ssh -o BatchMode=yes -o StrictHostKeyChecking=yes build-box
allow-tty ssh build-box          # prompts may appear: for the outermost document only
env SSH_AUTH_SOCK
```

- **A line is literal words,** so a document can't add `-o ProxyCommand=...`: no placeholder
  matches a leading `-` (`ARIADNE_STDIO.md:912-914`).
- **What `build-box` means** is the user's `~/.ssh/config`: the user's own file, as with the
  user's own shell.
- **Prompts** (a new host key, a password) appear on the session's screen. The user answers them
  in the widget.
  - A document that drives the session's input could answer them too.
  - So for anyone but the outermost document, the lines should carry `BatchMode=yes` and
    `StrictHostKeyChecking=yes`, the operator's words, so that no prompt can appear. The sheet
    shows a line without them as "may ask for passwords" (TS-8).

**Embedded (TS-7): `ssh-open`.**

```sh
ari run --ssh-allow 'build=jmr@build-box.lan:22 SHA256:3q2+7w...' \
        --ssh-known-hosts cvc --ssh-identity ~/.ssh/id_ed25519 doc.ari
```

1. **The line.** `NAME=USER@HOST[:PORT] [KEYPRINT] [command WORDS...]`. The document names `NAME`.
   A line with `command` runs that command on a pty, and no shell.
2. **The connect.** The host resolves and connects. The address check is §10.10's: a line naming
   a host reaches public addresses only, and a private one only by a line naming that address
   (`docs/ARIADNE.md:13172-13184`). It hands the connected socket to libssh2, so libssh2 never
   resolves or connects anything.
3. **The host key** is checked before authentication:
   - against the line's pin, then the host's `known_hosts`, then the user's (read only);
   - an unknown or changed key: 4.3's rules. Only the outermost document's user can accept a new
     key, in the host's prompt.
4. **Authentication,** in this order:
   - the agent: `SSH_AUTH_SOCK`, or `\\.\pipe\openssh-ssh-agent` on Windows;
   - `--ssh-identity` keys, with the passphrase asked in the host's prompt;
   - keyboard-interactive or a password, in the host's prompt.

   A prompt names the document and the host. Its answers go to libssh2 only (TS-S4).
5. **The channel.**
   - The requests: `pty-req` with `TERM` and the size, then `shell` (or `exec` for a `command`
     line), and `window-change` on resize.
   - `exit-status` and `exit-signal` become `exit`.
   - No agent forwarding, X11, port forwarding or subsystem is ever requested (TS-S11).
6. **Threads.** A libssh2 session is not thread-safe. So each session has one thread, which runs
   it non-blocking and polls its socket, as #2207's POSIX Stream polls its pipes.
7. **Limits:** `--ssh-max-live N` (4 per document), a 10 s connect timeout, keepalives every 30 s.

### 5.7 Serial links

**The host's lines.**

```sh
ari run --serial-allow \
  'bench-uart=/dev/serial/by-id/usb-FTDI_FT232R_A50285BI-if00-port0 max-baud 921600' doc.ari
ari run --serial-allow 'COM3' doc.ari            # the name is the device
```

- **In a policy file:** `serial NAME=DEVICE [max-baud N]`.
- **The device's text:**
  - Windows: `COMn`, opened as `\\.\COMn`, which reaches COM10 and above.
  - Linux: a path, best a `/dev/serial/by-id/` name, which stays put across replugs.
  - macOS: the callout device, `/dev/cu.*`, not `/dev/tty.*`, which waits for carrier.
  - FreeBSD and OpenBSD: `/dev/cuaU0`; NetBSD: `/dev/dtyU0`; Haiku: `/dev/ports/...`. These are
    unverified.
- **Checked at each open, since devices come and go.** On POSIX, `open(O_RDWR | O_NOCTTY |
  O_NONBLOCK | O_CLOEXEC)`, then:
  - `fstat` must say a character device;
  - `tcgetattr` must succeed, so it is a tty;
  - `TIOCEXCL` and `flock(LOCK_EX | LOCK_NB)`: a second opener fails (TS-S12).

  On Windows, `CreateFileW` with share mode 0 (exclusive) and `FILE_FLAG_OVERLAPPED`, then
  `GetCommState` must succeed.
- **Later: devices by USB identity** (`usb:0403:6001[:A50285BI]`), found by enumeration at the
  open. That is TS-Q10.

**`(serial-open NAME [OPTS])`**

| Option | Values | Default |
|---|---|---|
| `baud` | a positive integer, at most the line's `max-baud` | 115200 |
| `data` | 5, 6, 7, 8 | 8 |
| `parity` | `none`, `odd`, `even`, `mark`, `space` | `none` |
| `stop` | 1, 1.5, 2 | 1 |
| `flow` | `none`, `rtscts`, `xonxoff`; `dsrdtr` on Windows | `none` |
| `dtr`, `rts` | the lines' levels at open | both on, as most systems open a port |

- **`(serial-set H OPTS)`** changes any of them mid-session. Toggling `dtr` resets many boards.
- **`(serial-status H)`** gives `{cts dsr dcd ri}`, and the driver's error counts where the system
  has them (`ClearCommError` on Windows; Linux's `TIOCGICOUNT`).
- **What each system can do.**

  | | Linux | macOS | the BSDs | Haiku | Windows |
  |---|---|---|---|---|---|
  | A custom rate | `termios2`, `BOTHER` | `IOSSIOSPEED` | `cfsetspeed` with the number (a BSD's speeds are numbers) | standard rates only (unverified) | any `DCB.BaudRate` |
  | Mark and space parity | `CMSPAR` | refused | unverified | unverified | yes |

  An option a system can't do raises `ValueError` and names the system.
- **The I/O** is Asio's `serial_port` on the connection engine's thread (4.4). That thread only
  moves bytes: it hands each chunk to the session's thread, which parses it into the screen. So a
  flood from one device never holds up the engine's other I/O. An unplugged device ends the
  session with `exit {reason "gone"}`.

### 5.8 Who gets sessions

| Principal | pty (`ssh` under a pty included) | `ssh-open` | `serial-open` |
|---|---|---|---|
| The outermost local document | the host's `--proc-allow-tty` lines, or any program with `--proc-allow-any` | the host's `--ssh-allow` lines | the host's `--serial-allow` lines |
| A local mount | its `proc.tty` grant's entries, within the host's lines | its `ssh.open` grant's names | its `serial.open` grant's names |
| A sandboxed document, in or out of process | lines the user grants on its sheet (TS-8, after IO-9c); view-only unless the grant says `drive` | names the user grants; an unknown host key is refused | devices the user grants |
| A relay's server document (arisrv) | refused at start (TS-Q5) | refused | refused |
| Relay clients' programs and guests | never | never | never |
| WASM guests | never | never | never |

- **Host flags.**
  - `--proc-allow-tty LINE` and a policy's `allow-tty LINE` take `--proc-allow`'s pattern
    language, and may also run under a pty (TS-Q3).
  - A plain `allow` line never runs under a pty. Interactive programs act differently there:
    `sudo` reads a password from `/dev/tty`, and pagers and editors take over the screen.
  - `--proc-allow-any` covers `tty` for the outermost document, as it covers everything else.
- **Grant tokens,** shaped as `proc.run` is (`grants.h:27-30, 101-104`):
  - `proc.tty`, with entries as `proc.run`'s;
  - `ssh.open`, with the host's names;
  - `serial.open`, with the host's names.

  The outermost document holds all three, as it holds `proc.run`, and the host's lines decide.
  A grant never widens down the tree.
- **The refusals reuse the points that exist.** `is_proc_verb`'s list gains `tty-resize`,
  `tty-signal`, `tty-screen`, `tty-expect`, `tty-close`, `ssh-open` and `serial-open`, each with
  and without `-async`. Then every place that refuses `proc-*` refuses these too, with no new
  checks:
  - a sandboxed principal (`sandbox.cpp:197`), including a grant by the verb's name alone in a
    shell entry's `verbs:`;
  - a relay client's program (`server_document.cpp:451`);
  - a scripting engine or WASM guest (`script_engine.cpp:66`);
  - `(has? ...)` (`ariadne.cpp:17978-17985`).

  `ariadne_proc_host_test`'s list check (`src/cvc/tests/ariadne_proc_host_test.cpp:347-349`)
  gains the names.
- **A sandboxed document's session runs in the shell,** never in the sandbox process, as its
  programs do (`ARIADNE_STDIO.md:1117-1130`). The sandbox's job allows one process, and the
  confinement forbids opening anything.
- **View-only by default for a sandboxed document** (TS-Q4).
  - The user sees and types into the widget. The document's programs get no `stdin` or `stdout`
    channel, and `tty-screen` and `tty-expect` refuse.
  - A grant marked `drive` gives them.
  - Reason: a document that can read a shell's screen and type into it is the user at the
    keyboard.
  - The sheet says this in words: "Run bash -l in a terminal you use (the document can't read or
    type in it)", and for `drive`: "... and the document may type in it and read it: a shell can
    run any program".
- **The badge** says "runs programs", "connects by ssh" or "uses serial devices".

### 5.9 Browser and WASI builds

| | pty | ssh under a pty | `ssh-open` | `serial-open` | The widget |
|---|---|---|---|---|---|
| Browser (ari-web, arigl-web) | refused: `can_run()` is false | refused | refused: no sockets (`(has? "net-connect")` is false, ARIADNE.md §10.10) | refused | yes, on a session another participant shares through a room (TS-9) |
| WASI (node) | refused | refused | refused | refused | refused: it would need libghostty-vt built for WASI and a room to reach, and neither is planned |

- **"Refused" means the verbs are unbound,** and `(has? ...)` is false for each.
  - A `requires:` entry that needs one refuses the document, naming why: "this build cannot run
    programs", "this build has no sockets", "this build has no serial ports".
  - The host flags are refused at startup, as `--credential-env` is in a browser
    (`docs/ARIADNE.md:12271-12273`).
- **The emulator in a browser** is libghostty-vt built for Emscripten, if TS-9 finds that the
  build works (4.2.3). Otherwise the widget there draws a shared session from cells the host
  sends, and parses nothing. Either fork is TS-9's.
- **Web Serial** (`navigator.serial`, in Chromium only, with the browser's own device chooser)
  could back `serial-open` in a page later. The chooser would be the user's grant. TS-Q11 asks.

## 6. Constraints

### 6.1 Back-pressure

```
program / remote / device
   |  pty master, ConPTY pipe, ssh channel (its window), serial port
   v
session thread: reads only against credit (#2207's grant)
   |---> TerminalScreen: parses every chunk it is given, at most 64 KiB at a time
   |---> stdout channel, if the document asked for one: its own policy (wait by default)
```

- **Credit is granted when the screen has parsed the last chunk, and every `wait` copy has room.**
  This is ARIADNE_STDIO.md 5.5.1's tee rule, with the screen as a consumer that is always ready.
  - **A widget alone.** The session runs as fast as the emulator parses, and nothing queues.
    - A flood (`cat big.log`) costs parse time, bounded per chunk.
    - The UI draws the latest screen once a frame, never byte by byte.
    - The scrollback drops its oldest lines.
  - **A `wait` copy, the default.** A document that stops reading stops the session, as a
    pipeline does (`ARIADNE_STDIO.md:865-871`). The widget freezes with it, since it is the same
    stream.
  - **A `drop` copy.** It never stalls. It loses chunks, counted in `(msg-stats)`.
- **Input.** The widget's keys, the emulator's answers and `msg-send` share #2207's input room:
  one message plus 64 KiB.
  - The emulator's answers go first. They are small, and a program waiting for one would hang
    without it.
  - The widget's keys wait in a 4 KiB queue of the widget's own. Past it, a key is dropped, and
    the widget rings.
  - A document's sends park (`wait`).
- **ssh.** The channel's window (RFC 4254 §5.2) is the credit. The client enlarges it only as the
  session's thread consumes, so a slow reader stops the remote program's writes.
- **Serial has no credit upstream unless flow control is on.**
  - With `rtscts` or `xonxoff`, the driver holds the device back when its buffer fills.
  - With `none`, a device that keeps sending overruns the driver, and bytes are lost there.
  - So a serial session never stalls its reader. It reads continuously into the screen, and a
    copy that would park drops instead, counted.
  - `(serial-status)` reports the driver's overruns where the system counts them.

### 6.2 Migration

- **A session is a host resource, so it can't travel** (`ARIADNE_STDIO.md` 2.7). IO-P7's rule
  extends to it:
  - group moves (`move_refusal`), snapshots (`family_check`), SH17f and the ari-to-ari move
    (#2161) refuse a family holding a live `proc:N` tty, `ssh:N` or `serial:N`;
  - IO-9b's third PR adds the refusal for `proc:N`, and TS-2, TS-6 and TS-7 add the other kinds
    to the same check.
- **A session whose output has ended and whose channels are drained no longer counts,** as for
  `proc:N` (`ARIADNE_STDIO.md:1255-1256`).
- **The screen is host state, keyed by the handle.** Nothing in the state tree would have to move.
- **Not proposed now: detach and reattach** (TS-Q8).
  - Within one machine: the session stays in the shell, where a sandboxed document's sessions run
    anyway, and the moved application reattaches by handle. That needs IO-5's forwarding of
    channels across the SH17 pipe.
  - Between machines: the session stays with the source ari, and the moved application sees it
    through a room, which is TS-9's sharing.

### 6.3 Platforms

| | pty | signals as typed | `direct` signals | job control | serial | ssh under a pty | `ssh-open` | Tested by |
|---|---|---|---|---|---|---|---|---|
| Linux | `openpty` | yes | `tcgetpgrp(master)` | yes | `termios`; `termios2` rates; `CMSPAR` | yes | yes | every PR |
| Windows 10 1809+ | ConPTY | SIGINT only (`0x03`) | refused | none | `DCB`; any rate | OpenSSH's client (optional feature) or cvcpkg's | yes | every PR |
| Windows before 1809 | refused | — | — | — | yes | refused | yes | — |
| macOS | `openpty` | yes | unverified | yes | `IOSSIOSPEED`; no mark or space | yes | yes | master, or the `macos` label |
| FreeBSD, OpenBSD, NetBSD | `openpty` (`-lutil`) | yes | unverified | yes | numeric speeds; `cua` devices | yes | yes | a release build, no tests |
| Haiku | `posix_openpt` if `ptsname_r` is there, else refused | unverified | unverified | unverified | unverified | as pty | unverified | nothing |
| Browser, WASI | refused | — | — | — | refused | refused | refused | every PR (the refusals) |

- **The emulator** is wherever libghostty-vt builds (4.2.3).
  - It comes first on Linux, macOS, FreeBSD and Windows, and is then tried on NetBSD and OpenBSD.
  - On Haiku no Zig runs: ziglang.org ships no Haiku binary, and cvcpkg builds Haiku's packages
    on Haiku (libcvc's `cvcpkg/recipes/libcvc/recipe.yaml:185-187`). So Haiku has no emulator,
    nor do NetBSD and OpenBSD if their try fails.
  - Without one, `(has? "tty-screen")` and `(has? "tty-expect")` are false, the widget is
    refused, and a session is its byte stream alone.
  - In a browser, it needs the Emscripten build (5.9).
- **Tests.**
  - **pty:** `proc_echo` gains a tty mode. It reports `isatty`, its size, how many SIGWINCH it
    got, and a SIGINT. `ariadne_proc_test` runs it on Linux, macOS and Windows.
  - **serial on POSIX:** a pty pair stands in for a device. `termios` calls succeed on a slave,
    and the rate is ignored.
  - **serial on Windows:** CI's runners have no COM port pair. com0com needs a signed driver, so
    Windows serial is tested by hand, on a USB adapter (section 10).
  - **ssh:** cvcpkg's `openssh` recipe includes `sshd`. The Linux job runs one on loopback with a
    throwaway key. Whether its build is in the runner's prefix is checked in TS-5.

## 7. Security

This follows ARIADNE_STDIO.md section 7. Its S1-S16 still hold, and these are added.

- **TS-S1. A session's bytes never reach a real terminal.** They are parsed into cells, and a
  backend draws cells. In `ari` on a terminal, FTXUI draws the cells, and no escape sequence from a
  session is passed through. So S3 and S4 hold with no special case: the emulator is the filter.
- **TS-S2. Keys typed into a terminal widget go to its session, never to a document's programs.**
  A document learns what was typed only from what the session echoes, and a password prompt
  echoes nothing.
- **TS-S3. The escape key always leaves the widget.** A session can never hold the focus, or
  stand in for a prompt of the host's.
- **TS-S4. The host's prompts are the host's.**
  - ssh passwords, passphrases and unknown host keys are drawn by the host, outside every
    document's widgets, and name the document and the host.
  - Their answers reach libssh2 alone: never a document, the state tree or a log.
- **TS-S5. A terminal's side channels are closed:**
  - OSC 52 writes to the clipboard are ignored, and queries of it are never answered;
  - a title (OSC 0 and 2) becomes escaped text in the widget and in `tty-screen`, never a
    window's title in any backend, nor the outer terminal's;
  - an OSC 8 link is shown, and opened only by the user, through `open-url`'s allowlist;
  - DCS and APC passthroughs (tmux's) are ignored, and ENQ's answerback is empty;
  - a query whose answer would carry the host's data (a font, a window's place on the screen) is
    answered with fixed values or not at all.
- **TS-S6. The emulator faces untrusted bytes** from a remote host or a device.
  - It is fuzzed (`fuzz_tty_screen`, on the `ReleaseSafe` libghostty-vt that libcvc links, or on
    a `ReleaseSafe` build of its own if the recipe falls back to `ReleaseFast`, 4.2.3), resizes
    included, since libghostty-vt reflows on a resize.
  - A panic inside it ends the host. In libcvc's `ReleaseSafe` build, an index out of bounds or an
    overflow in its Zig code panics too, where `ReleaseFast` would leave it undefined behaviour.
    If the recipe falls back (4.2.3), such a bug is undefined again. The C++ inside it has no
    such checks (4.2.3).
  - Sizes are capped: 1000 columns, 500 rows, the scrollback in lines and in bytes, and an OSC or
    DCS string at 4 KiB.
  - Nothing on the input path recurses.
  - A crash in it is a crash of the host, which is why the fuzzer comes in TS-3, before the
    widget.
- **TS-S7. No paths or fds reach the DSL (S1).** Devices and ssh hosts are named by the host's
  names.
- **TS-S8. The host decides every target.**
  - Programs: lines marked for a pty.
  - ssh: hosts, by lines with optional key pins.
  - Serial: devices, by lines.
  - A `*` tty line and `--proc-allow-any` reach the outermost document only, with
    ARIADNE_STDIO.md 5.10's warnings.
- **TS-S9. A clean environment (S13),** plus `TERM` from the host. `SSH_AUTH_SOCK` passes only
  through `--proc-env`.
- **TS-S10. A session never outlives what started it (S14).** It is closed:
  - at its scope's end;
  - when its grant is taken back;
  - at the host's exit: the job on Windows; the parent-death signal on Linux and FreeBSD; on
    every POSIX system, the master closing, which sends SIGHUP;
  - by `tty-close`.

  macOS, OpenBSD, NetBSD and Haiku lack a parent-death signal. There the master's close should
  still hang the session up when the host dies, since the kernel closes the host's descriptors
  and a pty's last master close is a hangup. That is stronger than pipes give. It is from
  reading, and unverified on Haiku (section 10).
- **TS-S11. The embedded ssh client requests no forwarding and no subsystem:** no agent
  forwarding, X11, TCP forwarding or sftp.
- **TS-S12. A serial device is opened exclusively,** and checked at each open: a character device
  and a tty. It has one owner at a time.
- **TS-S13. A sandboxed document's session is view-only unless its grant says `drive`.** A shell
  line is shown on the sheet as what it is: any program.

## 8. Questions for Joe

| # | Question | Options | Recommendation |
|---|---|---|---|
| **TS-Q1** | The emulator | (a) libvterm, from a cvcpkg recipe, with tvterm's adapter, behind `TerminalScreen`; (b) libghostty-vt, after a Zig toolchain recipe in cvcpkg; (c) libtsm, with its LGPL hash table replaced | **Answered by Joe: libghostty-vt, with a Zig toolchain** (4.2.3). The first recommendation was (a) now and (b) later. Taking libghostty-vt and tvterm leaves 4.2.1's wasm-mt rule unmet for now: libghostty-vt has no Emscripten build yet, and tvterm's writer thread needs a threaded page (4.2.3) |
| **TS-Q2** | ssh | (a) `ssh` under a pty now, libssh2 embedded when asked; (b) libssh2 now as well; (c) libssh embedded; (d) a pty only, never embedded | **(a)**: the pty mode gives ssh for the cost of a policy line; the embedded client is for sandboxed documents (4.3) |
| **TS-Q3** | How a program is allowed a pty | (a) separate `allow-tty` lines and a `proc.tty` grant; (b) any `proc.run` line may also run under a pty | **(a)**: a program under a pty prompts and takes the screen (5.8) |
| **TS-Q4** | Sandboxed documents | (a) view-only by default, with `drive` granted per line; (b) drive always, as `proc-run`'s lines; (c) no sessions for sandboxed documents | **(a)**: driving a shell is the user's keyboard (5.8) |
| **TS-Q5** | arisrv | (a) refuse the tty, ssh and serial flags at start; (b) the operator may enable them, with ARIADNE_STDIO.md 5.10's warnings | **(a)**: a server document's input can come from clients, and an interactive session turns that into keystrokes. IO-P8 chose (b) for `proc-run`, so (b) is the consistent answer if Joe wants it |
| **TS-Q6** | What `tty-expect` matches | (a) literal texts, in printed text; (b) regular expressions, on a linear engine such as RE2 (BSD-3-Clause, a new dependency); (c) nothing: documents read the stream | **(a)** now, (b) when asked (5.5) |
| **TS-Q7** | The widget's escape key | (a) `ctrl+]` by default, twice to send it, `escape:` to change it; (b) no escape key in GL, where the mouse moves the focus, and `ctrl+]` only in terminals; (c) `escape:` only, with no default | **(a)**: the same everywhere, and telnet's choice |
| **TS-Q8** | Migration | (a) refuse while a session is live; (b) detach and reattach within one machine, after IO-5 | **(a)**, as IO-P7 (6.2) |
| **TS-Q9** | Serial I/O | (a) Asio's `serial_port`, plus the native handle; (b) native code only; (c) libserialport (LGPL-3.0-or-later) | **(a)** (4.4) |
| **TS-Q10** | How devices are named | (a) paths and COM names, as the host writes them; (b) also `usb:VID:PID[:SERIAL]`, found at the open | **(a)** now, (b) as a later phase of 3-4 days |
| **TS-Q11** | Serial in a browser | (a) refused; (b) Web Serial in Chromium pages | **(a)** now |
| **TS-Q12** | A POSIX session's other process groups at close | (a) SIGHUP by closing the master, then the leader's group; (b) also, on Linux, a sweep of `/proc` for the session's id | **(a)**: (b) covers one system of seven, and a job that left on purpose is the user's (5.3) |
| **TS-Q13** | `known_hosts` for the embedded client | (a) a file of the host's own, plus the user's read only; (b) the user's `~/.ssh/known_hosts`, read and written | **(a)**: libcvc never writes the user's ssh files (4.3) |
| **TS-Q14** | ConPTY on Windows before 24H2 | (a) the system's conhost; (b) Microsoft's OpenConsole redistributable (MIT) from a cvcpkg recipe | **(a)**, and (b) only if the system's conhost's bugs show up in TS-1 |
| **TS-Q15** | Where this is tracked | (a) state-exec-lang, where this document was recorded; (b) ariadne-stdio, where IO-9 is; (c) a workstream of its own | **(b)**: TS-1 and TS-2 are IO-9b's next steps |
| **TS-Q16** | How tvterm's adapter arrives | (a) ported into `TerminalScreen`, with its MIT notice in `THIRD_PARTY_NOTICES.md`; (b) asked upstream for a core free of tvision's types, then packaged in cvcpkg; (c) a reference only, with our adapter written fresh | **Answered by Joe: port tvterm's adapter with its notice, and take tvterm itself as a dependency.** With libghostty-vt as the emulator (TS-Q1), the two answers are read together in 4.2.3. tvterm is linked in the tvision backend, and its adapter is ported onto libghostty-vt as `ScreenEmulator`, with tvterm's notice. An emulator of the same form over a terminal of its own is offered upstream. If that reading is wrong, 4.2.3's third part is what changes |
| **TS-Q17** | Zig in cvcpkg | (a) `zig` to 0.17.1, with `ghostty` to 1.4.0 in the same change; (b) `zig` to 0.17.1, keeping a `zig015` for `ghostty` 1.3.1, as `llvm20` stays beside `llvm`; (c) a `zig017` beside `zig` 0.15.2 | **Answered by Joe: (a), as recommended, with (b) while ghostty 1.4.0's build needs work.** It does: Ghostty 1.4.0 needs GTK 4.18 and libadwaita 1.7, which cvcpkg lacks, so (b) applies from the start, and `ghostty` moves once cvcpkg's GTK stack does (4.2.3) |
| **TS-Q18** | libghostty-vt's build | (a) `ReleaseFast` without SIMD (`-Dsimd=false`): simdutf's and Highway's caches go, but aarch64 builds keep a `dc zva` cache, and it is much slower; (b) `ReleaseFast` with SIMD, as upstream asks packagers, with its CPU-feature caches named as an exception to the policy; (c) as (b), but `ReleaseSafe`, so a bug on untrusted bytes traps instead of being undefined | **Answered by Joe: (c), as recommended, and (b) if TS-4's flood measurement shows `ReleaseSafe` costs too much.** Either way the CPU-feature caches are an exception to the policy. `ReleaseSafe`'s checks cover the Zig code, not the C++ inside it, and it also links Zig's debug machinery (4.2.3). (a) would not have reached zero process-wide state, since its aarch64 cache stays on builds other than Apple's and MSVC's, and each cache is written once, from the CPU, the same in every app. The first recommendation was (a), before aarch64's cache was found |

## 9. Phases

Sizes are engineer-days, for ordering and comparing, as in ARIADNE_STDIO.md section 9.

| Phase | Content | Needs | Size |
|---|---|---|---|
| **TS-0** | This document | — | 1 |
| **TS-1** | The pty mode in `cvc::process::Stream`. POSIX: the `openpty` configure check and the `posix_openpt` fallback, `setsid` and `TIOCSCTTY`, `TIOCSWINSZ`, the master as both ways, `EIO` as the end, SIGHUP by closing. Windows: ConPTY found at run time, the attribute, resize, the close on another thread, the job. Resize and signals (as typed, and `direct`). `proc_echo`'s tty mode; `ariadne_proc_test`'s cases on three systems | #2207 merged | 6-9 |
| **TS-2** | The DSL: `proc-spawn`'s `tty`, `tty-resize`, `tty-signal`, `tty-close`. `allow-tty` lines, `--proc-allow-tty`, the `proc.tty` grant. `is_proc_verb`'s list. `TERM`. The migration refusal. Stubs in `cvc://testing/stubs.ari`; an `ari_tty_spawn` document test | IO-9b's parts 2-4; TS-1 | 4-6 |
| **TS-3** | The emulator (4.2.3). In cvcpkg: `zig` to 0.17.1, with `ghostty` 1.3.1 kept on Zig 0.15.2 until its GTK stack moves (TS-Q17's (b)); a `libghostty-vt` recipe from its signed release and dependency tarballs, offline, a shared library on Linux, macOS, FreeBSD and Windows (GNU's ABI), `ReleaseSafe` with SIMD (TS-Q18) and without kitty graphics, its debug info kept, its licences in `share/licenses/`; NetBSD and OpenBSD tried. In libcvc: `TerminalScreen` over it, with a userdata per session: cells, damage by update number for any number of viewers, the scrollback and its caps, the viewport, the selection and its text, the key, mouse, focus and paste encoders, the answers, TS-S5's filters; its notice in `THIRD_PARTY_NOTICES.md`; the two exceptions written beside the policy (TS-Q1's wasm-mt, for libghostty-vt and tvterm; TS-Q18's CPU-feature caches); `fuzz_tty_screen` on that build, resizes included; `xterm-256color`'s entry checked with `infocmp` against what it parses; capture tests: byte files in, screens out | — (beside TS-1) | 8-13 |
| **TS-4** | The `terminal:` widget: the schema, ARIADNE_SPEC.md and lint; `Backend::terminal` and its text form; ImGui and FTXUI drawing; the size that follows the focused widget; focus, the escape key, keys, the copy and paste keys, paste, mouse, the selection's gestures and copy; Ctrl-C and Ctrl-\ through to a focused terminal in tvision (`tvision_backend.cpp:1217-1221`), and how FTXUI receives Ctrl-C; `tty-screen` and `tty-expect`. The flood measurement: 64 KiB chunks against a frame's budget, on `ReleaseSafe` and on a local `ReleaseFast` build (TS-Q18). The recipe falls back if `ReleaseSafe` can't keep a chunk within a frame's budget where `ReleaseFast` does; TS-4 then switches it and adds the fuzz job's `ReleaseSafe` recipe (4.2.3), work its size doesn't count. GL goldens, and tmux runs on FTXUI and tvision | TS-2, TS-3 | 7-11 |
| **TS-5** | ssh under a pty: the docs, the `BatchMode` lines, `SSH_AUTH_SOCK`, a test against cvcpkg's `sshd` on loopback | TS-2 | 2-3 |
| **TS-6** | Serial: `serial-open`, `serial-set`, `serial-status`; the host's lines; the `serial.open` grant; Asio and each platform's extras; the exclusive open. Tests on a pty pair (POSIX); by hand on Windows | TS-2, for the session's shape | 6-9 |
| **TS-7** | ssh, embedded: a libssh2 recipe; `ssh-open`; `--ssh-allow` with pins, `--ssh-known-hosts`, `--ssh-identity`; the agent; the host's prompts; the policy-checked connect; `window-change`, `signal`, the exit status; the limits. Tests against `sshd` | TS-2; TS-Q2 | 10-14 |
| **TS-8** | Sandboxed documents: the sheet's `tty:`, `ssh:` and `serial:` rows; the kept grants; view-only and `drive`; the call gate; the badge | IO-9c, IO-5, TS-4 | 5-7 |
| **TS-9** | Sharing a session through a room (IO-7), the widget in a browser on a shared session, and remote input that the session's owner grants. In the page, one of two forks: libghostty-vt's Emscripten archive (a recipe patch, single-threaded, and with atomics for arigl-web's wasm-mt; unproven, not sized), or the widget drawing cells the host sends (2-3 of these days) | IO-7, TS-4 | 7-11 |
| **TS-10** | tvterm in the tvision backend (4.2.3). In cvcpkg: a `tvterm` recipe at `210eb235` against cvcpkg's `tvision`, static and position-independent, with five upstream-ready patches (a controller over the embedder's connection, no pty layer, no libvterm, tvision through pkg-config, a paste event), offered to magiblot. In libcvc: `ScreenEmulator`, tvterm's adapter ported onto `TerminalScreen` with tvterm's notice; a window whose body is one terminal shows tvterm's view in libcvc's `ContentWindow`; `App::idle`'s broadcast; command ids below 1000; tvterm's notice in `THIRD_PARTY_NOTICES.md`. tmux runs of a tvterm view | TS-4 | 7-10 |

- **Total for TS-1 to TS-10:** 62-93 engineer-days. The Emscripten archive of libghostty-vt is
  not sized (TS-9).
- **The shortest useful path** is TS-1 to TS-5, 27-42: a local shell and ssh in a widget, driven
  from clew, for local documents. TS-3 can run beside TS-1 and TS-2. TS-10 can run beside TS-5 to
  TS-9.
- **Apart from these phases:**
  - `THIRD_PARTY_NOTICES.md`'s entries for tvision, FTXUI and Dear ImGui (4.2.1) landed in
    transfix/libcvc#2231, so tvision's is there before TS-10 adds tvterm's.
  - In cvcpkg, `ghostty` 1.4.0, after gtk4 4.18, libadwaita 1.7, pango 1.56 and wayland-protocols
    1.41, with TS-Q17's fallback then dropped (4.2.3). It is the cvcpkg group's work and off
    TS-3's path, since libghostty-vt needs Zig 0.17, not Ghostty 1.4.0: an estimate of 4-7 days.
- **Work in flight this must not collide with:**
  - IO-9b's PRs: #2207, then the channel ends, the host handles, the verbs and `tee:`. They edit
    `cvc/core/process.*`, the schedulers and `proc_host.*`. TS-1 and TS-2 come after the PRs they
    extend.
  - IO-9c (`sandbox.cpp`, `sandbox_programs.cpp`) and IO-5 (the SH17 pipe) come before TS-8.
  - `ftxui_backend.cpp` and `ImGuiBackend.cpp` are edited often (themes, tooltip fonts). TS-4
    checks the open PRs when it starts, and TS-10 does the same for `tvision_backend.cpp`.
  - In cvcpkg, TS-3 moves `zig` and keeps `ghostty` 1.3.1 on 0.15.2 (TS-Q17's (b)); `ghostty`
    1.4.0 comes after the GTK stack above. pango is also weasyprint's, and wayland-protocols
    glfw's, SDL's and xkbcommon's. All are the cvcpkg group's, who see the change first. On
    2027-01-01 no open pull request touched any of them.
  - ariadne-coverage: each new verb needs its coverage entry, stubs and a document test.

## 10. Unverified

- **libghostty-vt:** read at `vt-1.1.0` in GitHub's archive of the tag, not built. Unproven:
  - an archive for Emscripten, single-threaded or with atomics. Upstream's CI builds
    wasm32-freestanding, and wasm32-wasi is a best-effort Tier 3 (`PACKAGING-LIBGHOSTTY.md:443`).
    Zig 0.15.2 made wasm single-threaded by default; 0.17's default was not read;
  - its GNU-ABI DLL beside libcvc's MSVC CRT. Upstream's CI runs a Visual Studio program against
    it, but not libcvc;
  - what `ReleaseSafe` costs on a flood against `ReleaseFast` (TS-Q18). It also zeroes each new
    page (`src/terminal/PageList.zig:775-781`), which the measurement includes;
  - how much slower it is without SIMD, as TS-Q18's (a) says; nothing measured it;
  - a `ReleaseSafe` shared library on Linux, macOS, FreeBSD and Windows. Upstream's CI builds
    `ReleaseSafe` only for two freestanding targets (`test.yml:975-1020`). Zig's C sanitizer
    default in `ReleaseSafe` for the library's own SIMD C++ off Windows, and whether that needs
    ubsan_rt in a shared library, were not read;
  - the release and dependency tarballs' hashes, and that `release.files.ghostty.org` serves
    them. Neither was fetched;
  - its builds on NetBSD and OpenBSD, which its tiers don't list;
  - whether Zig's compiler_rt, which has files ported from LLVM's, carries LLVM's licence terms
    into the library.

  That it keeps no other process-wide state is a reading of the statics named in 4.2.3, and a
  checker's search of the top-level `var`s in its Zig sources, not a scan. Zig's standard
  library's were not searched, including the panic and debug-I/O code `ReleaseSafe` links.
- **libFuzzer on a prebuilt Zig library** likely gets no coverage inside it. That is an inference
  from how libFuzzer is instrumented; TS-3 sees what the fuzzer reaches. Upstream's AFL++ harness
  does get coverage, through LLVM bitcode (4.2.3).
- **`tty-expect`'s printed text.** Which libghostty-vt interface gives the text a screen prints as
  it prints it is not settled; the formatter gives a screen's text. TS-4 picks one.
- **tvterm:** read at `210eb235`, not built.
  - Its CI builds neither Windows nor macOS, though its README says it supports Windows.
  - Nothing it uses changed incompatibly in the 19 tvision commits past its pin. Headers it uses
    changed compatibly (`ttext.h`, `scrncell.h`, `tstrview.h`), Unix tvision now sends
    horizontal wheel events, and `formatStr` no longer returns null. That is a reading.
  - Whether magiblot takes the five patches, and a libghostty-vt emulator of its own.
  - That patch 1 lets the controller run with no reader thread, its writer thread kept, is a
    reading of `termctrl.cc`.
  - Its statics are a reading of its sources, not a scan.
- **Zig:** 0.17.1's binaries' hashes are from `index.json`, not rehashed, and their minisign
  signatures are to be checked when they are pinned. Zig 0.17's LLVM was not read. Whether
  `ghostty` 1.3.1's `zig ==0.15.2` build pin (`recipes/ghostty/recipe.yaml:63-65`) still installs
  the published 0.15.2 once `zig` moves was not read. If it does, TS-Q17's (b) needs no `zig015`
  recipe until 0.15.2 itself needs a new build.
- **`ghostty` 1.4.0 in cvcpkg:** not built. Unproven: that GTK 4.18.x, its declared floor, is
  enough; that its build escapes Zig 0.17's `--system` crash, since it builds in the cache it
  fetched into (`recipes/ghostty/build.sh:61-63, 106`; `PACKAGING-LIBGHOSTTY.md:181-186`), which a
  new, empty cache for the build step avoids; and that the builders reach codeberg.org for its
  new `aro` package.
- **libtsm's Windows build**, and whether its hash table can be replaced without a fork.
- **`xterm-256color`** as the `TERM` that best matches libghostty-vt's repertoire, which has no
  Sixel (5.4). tvterm sets it,
  with `COLORTERM=truecolor` (`vtermemu.cc:249-250`). TS-3 checks it with `infocmp` against what
  libghostty-vt parses.
- **libssh2:** that current releases still parse no `~/.ssh/config` (from a 2016 report), and
  which release first found the Windows agent's pipe. The pipe's name is in its `agent.c`.
- **libssh:** its agent on Windows.
- **OpenSSH's client on Windows:** whether it is installed by default, or only offered as an
  optional feature.
- **ConPTY:** that `CREATE_NO_WINDOW` or `DETACHED_PROCESS` keep a program from attaching. That no
  byte makes `CTRL_BREAK_EVENT`. That `run()`'s job, assigned while the process is suspended,
  works unchanged with the pseudoconsole attribute. Microsoft's documentation was read for
  `ClosePseudoConsole`'s wait and its end in build 26100; nothing was run.
- **The OpenConsole redistributable**'s package name and licence (TS-Q14).
- **`tcgetpgrp` on a master, and `c_cc` read through a master,** off Linux.
- **Haiku:** `ptsname_r`, `TIOCSCTTY`, a hangup when the master closes, and serial device names
  and rates.
- **The BSDs:** mark and space parity, and the device names given in 5.7.
- **FTXUI's handling of 24-bit colour** on a terminal without it, and how FTXUI receives Ctrl-C.
- **CI:** whether cvcpkg's `sshd` can run in the Linux job. That no Windows runner has a COM pair.
- **Session sizes:** whether 64 KiB parse chunks keep a frame under its budget on a flood. TS-4
  measures it.
- **libcvc's lowest Windows version:** if it is already 1809 or later, ConPTY needs no run-time
  lookup.

## 11. How this was made

- **Tracker first:** `ws which` named state-exec-lang, ariadne-stdio and others. state-exec-lang's
  TODO.md and ariadne-stdio's IO-9 entries were read.
- **Documents read:**
  - ARIADNE_STDIO.md, in full: sections 2, 5.3, 5.5.1, 5.9, 5.10, 6, 7 and 9;
  - ARIADNE_STDIO_CATALOGUE.md;
  - ARIADNE_SPEC.md §11.8-11.9;
  - ARIADNE_SHELL_SH17.md 4.3, 4.9, 4.12, 4.13 and 4.14;
  - ARIADNE.md §10.3, §10.10 and §10.11;
  - for the licence policy (4.2.1): `LICENSE`, `THIRD_PARTY_NOTICES.md`'s opening and its Eigen
    note, `docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md` §1.2, and
    `docs/roadmap/CVCGL-UI-DSL-ROADMAP.md`'s tvision rows.
- **Code read** in a checkout of master 8872362c4, with the editor's read and search tools:
  - `cvc/core/process.{h,cpp}` and `proc_host.h`;
  - `grants.h`, `sandbox.cpp`, `server_document.cpp`, `script_engine.cpp` and `requires.cpp`;
  - `credentials.h`, `fd_terminal.cpp` and `backend.h`;
  - the FTXUI, tvision and ImGui backends' headers and `text_view`, and `ari-web.js`;
  - `src/cvc/CMakeLists.txt`'s OpenSSL and tvision lines.
- **#2207's `process.h`** was read from its head with `gh api`. Its description and its edit to
  ARIADNE_STDIO.md were read with `gh pr view` and `gh pr diff`.
- **cvcpkg:** at first, the `recipes/` folder of a local checkout 478 commits behind master
  (openssh, openssh-win, openssl, perl, ftxui, tvision, imgui, rust). That checkout lacked the
  `zig` and `ghostty` recipes. The second revision read master, cy-pca/cvcpkg@592e7cdc, from the
  same clone's `origin/master`:
  - the recipe list;
  - `zig`, `ghostty`, `tvision`, `rust`, `go`, `llvm` and `llvm20`;
  - the recipe schema and the authoring docs;
  - the toolchain notes in `docs/roadmap/`.
- **The second revision's sources** (4.2.3, read on 2026-12-31 and 2027-01-01, with `gh api` and
  from source archives unpacked, not built, in the session's scratch folder):
  - tvterm at `210eb235`:
    - `CMakeLists.txt`, `deps/CMakeLists.txt` and `.gitmodules`;
    - every header in `include/tvterm/`;
    - `termctrl.cc`, `termview.cc`, `termwnd.cc`, `pty.cc`, `debug.cc` and `vtermemu.cc`;
    - `source/tvterm/app.cc` and `cmds.h`, `COPYRIGHT`, its README and its workflows;
    - its issues #8, #12 and #13;
    - GitHub's compare of tvision `6402631...b4831e2`, and tvision's `README.md`, `tkeys.h`,
      `views.h`, `tprogram.cpp`, `tmenubar.cpp` and `tmnuview.cpp` at `b4831e2`.
  - libghostty-vt at `vt-1.1.0` (`58deb5fb`):
    - `build.zig` and `build.zig.zon`;
    - `src/build/`, `src/lib_vt.zig` and `src/terminal/sys.zig`;
    - `PACKAGING-LIBGHOSTTY.md` and `dist/`;
    - the headers in `include/ghostty/vt/`;
    - `deps/libghostty-vt-third-party.json`, `pkg/highway` and `pkg/simdutf`;
    - `test.yml`, `release-lib-vt.yml` and `test/fuzz-libghostty/`.
  - Ghostty's `build.zig.zon` at `v1.4.0`; cy-pca/cvcpkg#475 and #478; Zig 0.15.2's
    `cmake/Findllvm.cmake` and `src/target.zig`.
  - For Joe's answers to TS-Q17 and TS-Q18 (the third revision):
    - cvcpkg at e885243d: its diff from 592e7cdc for `zig`, `ghostty`, `tvision`, `llvm`,
      `llvm20` and the GTK recipes; the `zig`, `ghostty`, `gtk4`, `gtk4-src`, `libadwaita`,
      `pango`, `wayland-protocols` and `llvm20` recipes; a search of every recipe's dependencies;
      and its open pull requests, with `gh`;
    - Ghostty at `v1.3.1` and `v1.4.0`: `build.zig.zon.json`, `PACKAGING.md`, `build.zig`,
      `src/build/` and `src/apprt/gtk/{gtk,adw}_version.zig`; GTK's `meson.build` at 4.18.0,
      4.18.6 and 4.20.0, pango's at 1.56.0 and libadwaita's `src/meson.build` at 1.7.0, from
      GitHub's GNOME mirrors; Zig 0.17.1's `lib/std/fs.zig`, `lib/std/Io/File.zig`,
      `lib/std/start.zig` and `src/print_env.zig`, from Codeberg;
    - libghostty-vt at `vt-1.1.0`: `src/quirks_memset.zig`, `src/lib_vt.zig`,
      `src/build/GhosttyZig.zig`, `GhosttyLibVt.zig` and `SharedDeps.zig`, `pkg/simdutf` and
      `pkg/highway`'s `build.zig`, `src/simd/vt.cpp`, `src/terminal/PageList.zig`, `PACKAGING.md`,
      `dist/libghostty-vt/README-windows.md` and `test.yml`;
    - in libcvc, `VOLROVER-LIBRARY-PORTS-ROADMAP.md` §1.3 and section 9's item 5, and
      `tools/singleton_scan/allowlist.txt`.
    - Three checkers read that revision (the document's consistency, libghostty-vt's sources, and
      the cvcpkg change's cost), and a fourth re-read their findings at their sources. Their
      corrections are in it; the GTK floor and the `ReleaseSafe` facts were read again before
      writing.
  - [Zig's download index](https://ziglang.org/download/index.json) and its signing key.
  - In libcvc: `tvision_backend.cpp`, the hosted API in `ftxui_backend.h`,
    `tools/singleton_scan/scan.py`, `THIRD_PARTY_NOTICES.md`'s Clipper2, MuJoCo, XmlRpc++ and
    kazlib entries, the `libcvc` recipe's tvision and Haiku rows, `ci.yml`'s tvision checks,
    `src/ari/CMakeLists.txt`'s wasm and `ari_tvision` lines, and the FTXUI, tvision and ImGui
    link lines of `src/cvc/CMakeLists.txt` and `src/cvcGL/CMakeLists.txt`.
  - Four readers gathered these, and a fifth re-read the claims the design turns on, at their
    lines. Four checkers then read the written revision against the same sources (libghostty-vt,
    tvterm and tvision, cvcpkg and libcvc, and the document's own consistency), and their
    corrections are in it.
- **Emulator sources, read with `gh api` on 2026-12-31** (4.2):
  - [libvterm](https://github.com/neovim/libvterm/tree/mirror), upstream's exact mirror (the
    `mirror` branch, head `dfc4c5e5`): `include/vterm.h`, the history since 0.3.3, and a search of
    `src/*.c` for file-level statics and their uses;
  - [tvterm](https://github.com/magiblot/tvterm): its README, `COPYRIGHT`, the headers in
    `include/tvterm/`, and `source/tvterm-core/vtermemu.cc` and `pty.cc`; and its
    [libvterm fork](https://github.com/magiblot/libvterm)'s commits (the second revision read more,
    above);
  - [libghostty-vt](https://github.com/ghostty-org/ghostty/blob/main/include/ghostty/vt.h), on `main`:
    `vt.h`, the names in `include/ghostty/vt/`, the top `CMakeLists.txt`, the CI's job list in
    `.github/workflows/test.yml`, and the `vt-*` tags' dates (and, in the second revision, above);
  - [libtsm, Aetf's fork](https://github.com/Aetf/libtsm): `COPYING` and `LICENSE_htable`;
  - [libtmt](https://github.com/deadpixi/libtmt): its README;
  - [HexeTerminal](https://github.com/FredrikAleksander/HexeTerminal) and
    [ImGui-Terminal](https://github.com/nealmick/ImGui-Terminal): their READMEs and licences;
  - [VTE](https://github.com/GNOME/vte): `COPYING.README`;
  - the licences GitHub gives for xterm.js, alacritty and the vte crate.
- **Web, 2026-12-31**, for licences and platform behaviour:
  - [libvterm 0.3.3's attribution in Qt Creator](https://doc.qt.io/qtcreator/qtcreator-attribution-libvterm.html)
    and [neovim/libvterm](https://github.com/neovim/libvterm), which says Neovim bundles it in
    `src/nvim/vterm`;
  - [libtsm's Debian copyright file](https://sources.debian.org/src/libtsm/4.3.0-2/debian/copyright);
  - [libssh2 vs libssh](https://www.github.com/libssh2/www/blob/master/libssh2-vs-libssh.t),
    [libssh's features](https://www.libssh.org/features/),
    [libssh2's agent.c](https://libssh2.org/git-source/src/agent.c),
    [curl's note on libssh parsing the config at connect](https://curl.haxx.se/bug/?i=4972),
    [libssh's ProxyJump regression](https://gitlab.com/libssh/libssh-mirror/-/issues/274),
    and the [Windows proxy-command question](https://mail-archive.com/libssh@libssh.org/msg04463.html);
  - Microsoft's [ClosePseudoConsole](https://learn.microsoft.com/en-us/windows/console/closepseudoconsole)
    and [Creating a Pseudoconsole session](https://learn.microsoft.com/en-us/windows/console/creating-a-pseudoconsole-session).
- **Nothing was built or run.**

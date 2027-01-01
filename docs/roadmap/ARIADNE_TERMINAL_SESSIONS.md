# Ariadne terminal sessions: a shell over a pty, ssh, and serial links

*Design and plan, 2026-12-31. Code was read at master 8872362c4, and `cvc::process::Stream` at the
head of transfix/libcvc#2207 (branch `tfx/stdio-io9b-stream`); line numbers are those, and #2207's
are marked as its. Implementers re-check each one before editing. Nothing here was built or run.
Where a claim rests on reading alone, or on a library's or Microsoft's documentation, it says so,
and section 10 lists what is unverified. Section 11 says how the facts were gathered. None of
section 8's questions is answered yet. Revised the same day: Joe asked that the terminal widget
lean on existing implementations that the licence policy allows, so 4.2 now surveys them against
that policy, and the widget takes its emulator, scrollback and selection from existing code.*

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
- browser and WASI builds refuse each part, and say so;
- no singletons: every table is the app's;
- a library fix goes in its cvcpkg recipe, never as a process-wide workaround in libcvc.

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
- **The widget, `terminal:` (TS-3, TS-4), built on existing code that the licence policy allows
  (4.2).**
  - The emulator is **libvterm** (MIT, C99), from a new cvcpkg recipe. Vim, Neovim, emacs-libvterm
    and tvterm embed it.
  - Scrollback, selection and copying come from **tvterm**'s libvterm adapter (MIT), ported into
    `TerminalScreen` with its notice. tvterm can't be linked as it is: its types are tvision's, and
    tvision is optional for its licence.
  - **libghostty-vt** (MIT), which has scrollback, selection and search of its own, can replace
    both behind `TerminalScreen` once cvcpkg has a Zig toolchain (TS-Q1).
  - It draws cells in ImGui (arigl, arigl-web) and FTXUI (ari, tvision's windows, ari in a
    browser), and falls back to a text form everywhere else.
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
- **Browser and WASI builds** refuse all three kinds: no programs, no sockets, no devices. The
  widget still works there, on a session another participant shares through a room (TS-9).
- **Back-pressure.** Output is read only against credit (#2207's `grant`).
  - The emulator always takes what it is given, so a widget alone never stalls a session.
  - A document's `wait` copy paces the session, as a pipeline does.
  - ssh's channel window carries the same credit to the remote end.
  - A serial device has no credit unless RTS/CTS or XON/XOFF is on, so there a copy drops and
    counts rather than stalls.
- **Migration** is refused while a session is live, as IO-P7 refuses a live `proc:N`.
- **Size.** TS-1 to TS-9 are 52-77 engineer-days (section 9). A local shell and ssh in a widget,
  driven from clew, is TS-1 to TS-5: 26-39.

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
- **No ssh client in libcvc.** cvcpkg packages OpenSSH's programs (read in the cvcpkg checkout's
  `recipes/` on 2026-12-31), under the licence `SSH-OpenSSH`:
  - `openssh`, portable 10.4p1: ssh, scp, sftp, the agent and sshd;
  - `openssh-win`, PowerShell/openssh-portable built with MSVC against cvcpkg's OpenSSL.

  No recipe exists for libssh, libssh2, libvterm, libtsm or a Zig toolchain.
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
  out, and the user's selection, and copies text out of both. 4.2 ports that part.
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
  SIGCHLD, not SIGWINCH.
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
So this section states the policy, surveys what exists against it, and builds the widget on what
passes.

#### 4.2.1 The licence policy

libcvc is LGPL-2.1 (`LICENSE`). A third-party library it takes in meets the rules at
`docs/roadmap/VOLROVER-LIBRARY-PORTS-ROADMAP.md:269-276`:

- a permissive or file-level copyleft licence (BSD, MIT, Boost, MPL-2.0, Qhull's); never GPL or
  AGPL, and never "non-commercial";
- it builds for wasm-mt;
- it holds no mutable process-wide state, by the same scan as libcvc's own code;
- it has an entry in `THIRD_PARTY_NOTICES.md`, with its notice;
- it arrives as a cvcpkg package, never vendored into libcvc.

Two more decisions bear on a terminal:

- **Apache-2.0 is taken only as a linked library,** never into libcvc's source, because the FSF
  flags Apache-2.0 against LGPL-2.1 (`docs/roadmap/CVCGL-UI-DSL-ROADMAP.md:4214`).
- **tvision is optional.** Its base is Borland's, under an "AS IS" notice rather than a clean
  grant, so it sits behind `CVC_ARIADNE_TVISION` (`src/cvc/CMakeLists.txt:2709-2716`;
  CVCGL-UI-DSL-ROADMAP.md:4269). Nothing that every build needs may depend on it.

#### 4.2.2 What exists

| | Licence | Within the policy | What it has | What stands in the way |
|---|---|---|---|---|
| **libvterm** (Paul Evans) | MIT | yes | A parser and a screen: damage, the alternate screen, reflow, and key, mouse and paste encoding (`vterm_keyboard_key`, `vterm_keyboard_unichar`, `vterm_keyboard_start_paste`, `vterm_mouse_move`, `vterm_mouse_button`). It hands each line that scrolls off to the embedder (`sb_pushline4`, with a continuation flag) and takes lines back on a resize (`sb_popline`). C99, with no dependencies. Vim, Neovim (a copy in its tree), emacs-libvterm, Qt Creator and tvterm embed it | It keeps no scrollback and no selection itself. 0.3.3 (2023-08) is its last release; `sb_pushline4` is on upstream's head (2024-07-16). Its build generates its encoding tables with Perl |
| **tvterm-core** (magiblot) | MIT | as code to port, yes; as a library, no | A libvterm adapter, `source/tvterm-core/vtermemu.cc` (744 lines): up to 10,000 scrollback lines, each with its continuation flag; a selection in absolute rows across the scrollback and the screen, and its text; the wheel over the scrollback; keys to libvterm's; `TERM=xterm-256color` and `COLORTERM=truecolor` (`vtermemu.cc:249-250`). A pty layer for POSIX and for ConPTY | Its types are tvision's (`TDrawSurface`, `TEvent`, `TClipboard`; `include/tvterm/termemu.h`), so linking it would make tvision a dependency of every build. Its pty layer keeps process-wide statics (4.2.3) |
| **libghostty-vt** (Ghostty) | MIT | yes, but for its toolchain | A parser and a screen with compressed scrollback, selection, search, key and mouse encoding, paste, kitty graphics, a snapshot of the whole state, and a render state with dirty rows (`include/ghostty/vt/`). Its C ABI is stable from vt-1.0.0 (2026-11-06); vt-1.1.0 is of 2026-12-10. Its CI builds it for Windows, macOS, Linux, FreeBSD, Android and wasm | Building it needs `zig` on the PATH (its `CMakeLists.txt` runs `zig build`), and cvcpkg has no Zig recipe. Whether it links into Emscripten's wasm-mt, and whether it keeps process-wide state, was not read |
| **libtsm** (Aetf's fork, used by kmscon) | MIT, except its hash table: CCAN's, LGPL-2.1-or-later (`LICENSE_htable`) | not as it stands: LGPL is libcvc's own licence, but it is not on the list | A parser and a screen with scrollback and selection, and keys through xkbcommon's keysyms | Meson, not CMake. Its Windows build is unknown. The hash table would need replacing, or Joe's yes |
| **libtmt** (Rob King) | BSD-3-Clause | its licence, yes | One C file: a screen image, VT100 and part of xterm | Its README lists no scrollback. It decodes with the C library's multibyte functions, so by the process's locale, which is process-wide state. Unchanged since 2023 |
| **HexeTerminal** | MIT (from st) | its licence, yes | st's emulator with its globals made members, and an ImGui view as its reference | Marked work in progress, and unchanged since 2020-11. A second emulator beside libvterm |
| **xterm.js** | MIT | yes, in a browser | VS Code's emulator, and ari's outer terminal in a browser (2.2) | JavaScript: it can't draw inside arigl's GL window or FTXUI's cells |
| **alacritty_terminal**, the **vte** crate | Apache-2.0; Apache-2.0 or MIT | linked only (Apache-2.0); the crate under MIT | Alacritty's emulator; a parser | Rust. cvcpkg has a `rust` recipe, but libcvc's build compiles no Rust, and a C interface would be ours to write |
| **VTE** (GNOME) | LGPL-3, with parts under GPL-3 (`COPYING.README`) | no: GPL-3, and LGPL-3 is not on the list | GNOME Terminal's emulator | A GTK widget besides |
| **ImGui-Terminal** (nealmick) | Business Source License 1.1, non-commercial use only | no: non-commercial | st behind an ImGui view | — |

Our own parser and screen would take 15-25 days: Paul Williams' DEC parser state machine is about
500 lines, and the screen's long tail (scroll regions, wide characters, SGR, the alternate screen,
reflow, the key and mouse encodings, the answers to queries, vttest conformance) is the rest. With
the code above allowed, it is not proposed.

#### 4.2.3 Recommendation: libvterm with tvterm's adapter, and libghostty-vt later

- **libvterm, from a new cvcpkg recipe** for every platform and wasm-mt.
  - The recipe builds upstream's head past 0.3.3, for `sb_pushline4`, which tvterm's adapter uses
    (`vtermemu.cc:276`).
  - It carries magiblot's two keyboard fixes from tvterm's libvterm fork (2024-10-21: Alt with a
    multibyte character, and Shift kept beside other modifiers) as patches, offered upstream.
  - It carries an upstream-ready patch that makes libvterm's ten file-level tables `const`: the
    encodings (`encoding.c:157, 178, 210`), the key codes (`keyboard.c:70, 91, 107`), the colour
    ramps (`pen.c:35, 39`), the screen's state callbacks (`screen.c:855`) and the default
    allocator (`vterm.c:25`). A search of their uses found only reads, so the patch changes
    nothing but what the singleton scan sees. The rest of libvterm's state is in its `VTerm`.
    Line numbers are upstream's head, neovim/libvterm's `mirror` branch at `dfc4c5e5`.
  - Its Perl step runs on cvcpkg's `perl`, which the OpenSSL recipe already builds with.
- **tvterm's adapter, ported into `TerminalScreen`** (TS-Q16), with tvterm's MIT notice in
  `THIRD_PARTY_NOTICES.md`, as the XmlRpc++ and kazlib code there carry theirs.
  - The port keeps its logic and replaces tvision's types with ours: our cells, our key events,
    the backend's clipboard.
  - It brings the scrollback of whole lines with their continuation flags, the selection in
    absolute rows (row 0 is the oldest scrollback line), a selection's text across the scrollback
    and the screen, the wheel (the scrollback on the main screen, arrow keys on the alternate), the
    colour conversion (default, indexed, RGB) and damage by row.
  - **Not taken: tvterm's `TerminalController` and `pty.cc`.** The controller runs its own thread
    on its own pty, which #2207's `Stream` already does (4.1). `pty.cc` keeps process-wide statics
    (`static ConPtyApi conPty` at `pty.cc:231`, `static bool conPtyAvailable` at `:309`), loads a
    `conpty.dll` from the DLL search path before the system's (`:235`), and hangs up with a
    `sleep(1)` (`:132`). It is a reference for TS-1's ConPTY steps, not code to take.
  - **Reflow stays off**, as tvterm leaves it. Its note says libvterm's reflow "will easily crash"
    when the terminal shrinks under an alternate-screen program (`vtermemu.cc:277-279`). TS-3
    fuzzes resizes, and turns reflow on only once they pass.
- **libghostty-vt is the later swap (TS-Q1 (b)).** It has more: search, kitty graphics and
  snapshots. It needs a Zig toolchain recipe in cvcpkg first, and its stable ABI is two months old.
  Behind `TerminalScreen`, the swap is one file and its tests.
- **Why not the others:** tvterm-core as a library brings tvision into every build; libtsm's hash
  table is LGPL; libtmt follows the process's locale and keeps no scrollback; HexeTerminal is a
  second, unmaintained emulator; xterm.js can't draw in GL or FTXUI; the Rust crates need Rust in
  libcvc's build; VTE and ImGui-Terminal are outside the policy.
- **`TerminalScreen` is fuzzed in the tree** (`fuzz_tty_screen`, TS-S6), libvterm included.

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
  | `(proc-spawn PROGRAM ARGS (dict "tty" (dict "cols" C "rows" R) ...))` | `proc:N` | a program on a pty (5.2) |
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
   - Both ends are set close-on-exec at once. `openpty` doesn't do it itself, so this is 6.5.1's
     "pipe window" again, and the same configure-checked care applies.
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
   never the document, as it sets every other value. libvterm's repertoire is close to xterm's
   (section 10).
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
  fit: true                 # the default: cols and rows follow the box; else cols: and rows:
  scrollback: 5000          # lines kept above the screen (at most 100000)
  escape: ctrl+]            # leaves the widget; every other key goes to the session
  on_exit: (shell-ended)    # optional: a program run once, when the session's exit arrives
```

- **Where the screen lives.** The host keeps one `TerminalScreen` per session handle, in the
  session's table on the app.
  - It is created when the session opens, whether or not a widget shows it, so `tty-screen` and
    `tty-expect` work headless.
  - It is not in the state tree, which would replicate every byte.
  - Any number of widgets may show one session. Input comes from the one with the focus.
- **`TerminalScreen`**, the interface around libvterm, with tvterm's adapter ported inside it
  (4.2.3, TS-3):
  - bytes in, parsed in chunks of at most 64 KiB on the session's thread, under the screen's own
    lock;
  - the damaged rows, taken by the UI thread once a frame;
  - the cells: characters with their combining marks, width 1 or 2, foreground and background
    (default, a 256-colour index, or RGB), bold, dim, italic, underline, reverse, strikethrough,
    blink;
  - the cursor (row, column, visible, shape), the title, and whether the alternate screen is on;
  - the scrollback, as tvterm keeps it: whole lines from libvterm's `sb_pushline4`, each with its
    continuation flag. tvterm gives none back when the screen grows; libvterm's `sb_popline` can
    take them, and TS-3 adds it. It is capped in lines by
    `scrollback:` (tvterm's fixed 10,000 becomes this) and in bytes by a host flag
    (`--tty-scrollback-bytes`, 64 MiB for all of an app's sessions, the oldest lines dropped
    first);
  - the selection, as tvterm keeps it: two anchors in absolute rows, row 0 the oldest scrollback
    line, so a selection holds still while output scrolls; and its text, across the scrollback and
    the screen, with erased cells at a line's end left out, and a wrapped line copied as one line
    (no newline before a continuation; `vtermemu.cc:568-640`);
  - key and mouse encodings, through libvterm's keyboard and mouse functions, which honour the
    program's cursor-key, keypad and mouse modes. tvterm's key table (`vtermemu.cc:36-68`) is the
    start of ours;
  - the terminal's answers to queries (device attributes, cursor position). They go back to the
    session's input, ahead of keys (6.1).
- **`Backend::terminal(label, key, const TerminalView &)`, a new virtual.**
  - Its default draws the text form: the screen's rows as lines, with the cursor marked. So every
    backend has one, as the heatmap and canvas defaults do (`backend.h:1225-1238`).
  - It returns the widget's events: keys, text, paste, mouse, focus, its new size in cells, and
    the selection.
- **Drawing.**

  | Backend | How |
  |---|---|
  | ImGui: arigl, and arigl-web in a browser | the draw list's rectangles and glyphs on a monospace font, one cell each (two for a wide character); cell metrics from that font, whatever the UI's font is; the cursor, the selection, a scrollbar |
  | FTXUI: `ari`, and `ari --backend tvision` (FTXUI lays out each window's body, `tvision_backend.h:9-13`), and `ari` in a browser inside xterm.js | each cell one FTXUI pixel: its character, colours and attributes. The outer terminal's palette bounds the colours: FTXUI lowers 24-bit colour where the outer terminal lacks it (unverified, TS-4) |
  | any other | the text form |

  - **What each backend's drawing leans on.** The drawing is ours in every backend, since no
    terminal view found fits one under the policy:
    - ImGui: HexeTerminal's ImGui view (MIT) is a reference for cells on a draw list. The one
      maintained ImGui terminal found, ImGui-Terminal, is non-commercial (4.2.2).
    - FTXUI: no FTXUI terminal widget was found. A libvterm cell becomes an FTXUI pixel as
      tvterm's adapter makes it a tvision cell (`vtermemu.cc:160-185`: default, indexed and RGB
      colours).
    - tvision: tvterm's own view is a tvision view, but the tvision backend's window bodies are
      FTXUI's (`tvision_backend.h:9-13`), so the FTXUI drawing serves it.

- **Input.**
  - **Keys.** While the widget has the focus, every key but `escape:` goes to the session. The
    host encodes it and writes it to the session's input itself. No document program sees it
    (TS-S2).
    - `escape:` leaves the widget, and pressing it twice sends it through (TS-Q7).
    - In the terminal backends, Ctrl-C with the focus here is `0x03` to the session, not SIGINT
      for the document. How FTXUI and tvision receive Ctrl-C (a byte, or a signal) is checked in
      TS-4.
  - **Paste.** The clipboard's text is bracketed (`ESC [200~`...`ESC [201~`) when the program
    turned bracketed paste on (DECSET 2004). Otherwise it is sent as typed.
  - **Mouse.** Reports go to the session when the program asked for them (DECSET 1000, 1002, 1006).
    Otherwise the mouse selects. Shift with the mouse always selects, as in xterm.
  - **Text input** (an IME, dead keys) arrives as UTF-8 text.
- **Selection and copy.** Copying is the user's act (a key, the right-click menu) through the
  backend's clipboard (`set_clipboard`). A session can never write the clipboard (TS-S5).
- **What it doesn't draw, yet:** Sixel, kitty and iTerm2 pictures. libvterm passes them by, as an
  unrecognised DCS or APC. Whether to draw them, where `Backend::set_image` can, is for later.
  libghostty-vt parses kitty's pictures itself (`include/ghostty/vt/kitty_graphics.h`), so the
  swap of TS-Q1 (b) would bring them closer.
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
- **The I/O** is Asio's `serial_port` on the connection engine's thread (4.4). An unplugged device
  ends the session with `exit {reason "gone"}`.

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
| WASI (node) | refused | refused | refused | refused | the text form |

- **"Refused" means the verbs are unbound,** and `(has? ...)` is false for each.
  - A `requires:` entry that needs one refuses the document, naming why: "this build cannot run
    programs", "this build has no sockets", "this build has no serial ports".
  - The host flags are refused at startup, as `--credential-env` is in a browser
    (`docs/ARIADNE.md:12271-12273`).
- **The emulator still builds for wasm:** libvterm is plain C. The widget shows a shared session
  there.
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
  This is 5.5.1's tee rule, with the screen as a consumer that is always ready.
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
| Haiku | `posix_openpt` if `ptsname_r` is there, else refused | unverified | unverified | unverified | unverified | yes | unverified | nothing |
| Browser, WASI | refused | — | — | — | refused | refused | refused | every PR (the refusals) |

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
  - a title (OSC 0 and 2) becomes escaped text in the widget and in `tty-screen`, never the
    window's title;
  - an OSC 8 link is shown, and opened only by the user, through `open-url`'s allowlist;
  - DCS and APC passthroughs (tmux's) are ignored, and ENQ's answerback is empty;
  - a query whose answer would carry the host's data (a font, a window's place on the screen) is
    answered with fixed values or not at all.
- **TS-S6. The emulator faces untrusted bytes** from a remote host or a device.
  - It is fuzzed (`fuzz_tty_screen`, with libvterm built in the fuzz job), resizes included, since
    tvterm found libvterm's reflow crashing on a shrink (4.2.3).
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
  - A `*` tty line and `--proc-allow-any` reach the outermost document only, with 5.10's warnings.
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
| **TS-Q1** | The emulator | (a) libvterm, from a cvcpkg recipe, with tvterm's adapter, behind `TerminalScreen`; (b) libghostty-vt, after a Zig toolchain recipe in cvcpkg; (c) libtsm, with its LGPL hash table replaced | **(a)** now: MIT, C99, no new toolchain, embedded for years by Vim, Neovim and tvterm. (b) later, behind the same interface, for search, kitty pictures and snapshots. Our own parser is not offered: existing code covers it (4.2) |
| **TS-Q2** | ssh | (a) `ssh` under a pty now, libssh2 embedded when asked; (b) libssh2 now as well; (c) libssh embedded; (d) a pty only, never embedded | **(a)**: the pty mode gives ssh for the cost of a policy line; the embedded client is for sandboxed documents (4.3) |
| **TS-Q3** | How a program is allowed a pty | (a) separate `allow-tty` lines and a `proc.tty` grant; (b) any `proc.run` line may also run under a pty | **(a)**: a program under a pty prompts and takes the screen (5.8) |
| **TS-Q4** | Sandboxed documents | (a) view-only by default, with `drive` granted per line; (b) drive always, as `proc-run`'s lines; (c) no sessions for sandboxed documents | **(a)**: driving a shell is the user's keyboard (5.8) |
| **TS-Q5** | arisrv | (a) refuse the tty, ssh and serial flags at start; (b) the operator may enable them, with 5.10's warnings | **(a)**: a server document's input can come from clients, and an interactive session turns that into keystrokes. IO-P8 chose (b) for `proc-run`, so (b) is the consistent answer if Joe wants it |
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
| **TS-Q16** | How tvterm's adapter arrives | (a) ported into `TerminalScreen`, with its MIT notice in `THIRD_PARTY_NOTICES.md`; (b) asked upstream for a core free of tvision's types, then packaged in cvcpkg; (c) a reference only, with our adapter written fresh | **(a)**: the policy's never-vendor rule is about libraries, and derived code with its notice has precedent (XmlRpc++, kazlib). (b) needs magiblot's agreement and time; (c) rewrites what exists (4.2.3) |

## 9. Phases

Sizes are engineer-days, for ordering and comparing, as in ARIADNE_STDIO.md section 9.

| Phase | Content | Needs | Size |
|---|---|---|---|
| **TS-0** | This document | — | 1 |
| **TS-1** | The pty mode in `cvc::process::Stream`. POSIX: the `openpty` configure check and the `posix_openpt` fallback, `setsid` and `TIOCSCTTY`, `TIOCSWINSZ`, the master as both ways, `EIO` as the end, SIGHUP by closing. Windows: ConPTY found at run time, the attribute, resize, the close on another thread, the job. Resize and signals (as typed, and `direct`). `proc_echo`'s tty mode; `ariadne_proc_test`'s cases on three systems | #2207 merged | 6-9 |
| **TS-2** | The DSL: `proc-spawn`'s `tty`, `tty-resize`, `tty-signal`, `tty-close`. `allow-tty` lines, `--proc-allow-tty`, the `proc.tty` grant. `is_proc_verb`'s list. `TERM`. The migration refusal. Stubs in `cvc://testing/stubs.ari`; an `ari_tty_spawn` document test | IO-9b's parts 2-4; TS-1 | 4-6 |
| **TS-3** | The emulator, from existing code (4.2.3). A libvterm recipe in cvcpkg for every platform and wasm-mt: upstream's head, magiblot's two keyboard fixes, the `const` patch, cvcpkg's `perl` for its tables. `TerminalScreen`, with tvterm's adapter ported and its notice in `THIRD_PARTY_NOTICES.md`: cells, damage, the scrollback, the selection and its text, key and mouse encoding, answers, the caps and TS-S5's filters. Reflow off until resizes pass the fuzzer. `fuzz_tty_screen`. Capture tests: byte files in, screens out | — (beside TS-1) | 5-8 |
| **TS-4** | The `terminal:` widget: the schema, ARIADNE_SPEC.md and lint; `Backend::terminal` and its text form; ImGui and FTXUI drawing; focus, the escape key, keys, paste, mouse, the selection's gestures and copy; `tty-screen` and `tty-expect`. GL goldens, and tmux runs on FTXUI and tvision | TS-2, TS-3 | 7-11 |
| **TS-5** | ssh under a pty: the docs, the `BatchMode` lines, `SSH_AUTH_SOCK`, a test against cvcpkg's `sshd` on loopback | TS-2 | 2-3 |
| **TS-6** | Serial: `serial-open`, `serial-set`, `serial-status`; the host's lines; the `serial.open` grant; Asio and each platform's extras; the exclusive open. Tests on a pty pair (POSIX); by hand on Windows | TS-2, for the session's shape | 6-9 |
| **TS-7** | ssh, embedded: a libssh2 recipe; `ssh-open`; `--ssh-allow` with pins, `--ssh-known-hosts`, `--ssh-identity`; the agent; the host's prompts; the policy-checked connect; `window-change`, `signal`, the exit status; the limits. Tests against `sshd` | TS-2; TS-Q2 | 10-14 |
| **TS-8** | Sandboxed documents: the sheet's `tty:`, `ssh:` and `serial:` rows; the kept grants; view-only and `drive`; the call gate; the badge | IO-9c, IO-5, TS-4 | 5-7 |
| **TS-9** | Sharing a session through a room (IO-7), the widget in a browser on a shared session, and remote input that the session's owner grants | IO-7, TS-4 | 5-8 |

- **Total for TS-1 to TS-9:** 50-75 engineer-days. libghostty-vt in place of libvterm (TS-Q1
  (b)) adds a Zig toolchain recipe to cvcpkg, which is not sized here.
- **The shortest useful path** is TS-1 to TS-5, 24-37: a local shell and ssh in a widget, driven
  from clew, for local documents. TS-3 can run beside TS-1 and TS-2.
- **Work in flight this must not collide with:**
  - IO-9b's PRs: #2207, then the channel ends, the host handles, the verbs and `tee:`. They edit
    `cvc/core/process.*`, the schedulers and `proc_host.*`. TS-1 and TS-2 come after the PRs they
    extend.
  - IO-9c (`sandbox.cpp`, `sandbox_programs.cpp`) and IO-5 (the SH17 pipe) come before TS-8.
  - `ftxui_backend.cpp` and `ImGuiBackend.cpp` are edited often (themes, tooltip fonts). TS-4
    checks the open PRs when it starts.
  - ariadne-coverage: each new verb needs its coverage entry, stubs and a document test.

## 10. Unverified

- **libvterm:** its header and sources at upstream's head were read (the names in 4.2 are from
  it), but it has not been built in cvcpkg, with MSVC, or for wasm-mt. That nothing writes its
  tables through a pointer rests on a search of their uses; the singleton scan confirms it in
  TS-3. That magiblot's two keyboard fixes apply to upstream's head unchanged is unread.
- **tvterm's adapter:** read, not built. What ports cleanly from tvision's types is a reading, and
  so is its line count as a measure of the port. Every `vterm_*` name it uses is in upstream's
  header (`vterm_screen_callbacks_has_pushline4` at `vterm.h:557` among them); that it needs
  nothing else from magiblot's fork is not yet shown by a build.
- **libghostty-vt:** whether it links into Emscripten's wasm-mt, whether it keeps process-wide
  state, and its Zig version. Its feature list is from its headers' names and examples.
- **libtsm's Windows build**, and whether its hash table can be replaced without a fork.
- **`xterm-256color`** as the `TERM` that best matches libvterm's repertoire. tvterm sets it, with
  `COLORTERM=truecolor` (`vtermemu.cc:249-250`). TS-3 checks it with `infocmp` against what
  libvterm parses.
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
- **FTXUI's handling of 24-bit colour** on a terminal without it, and how FTXUI and tvision
  receive Ctrl-C.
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
- **cvcpkg:** the `recipes/` folder of its checkout (openssh, openssh-win, openssl, perl, ftxui,
  tvision, imgui, rust), and the absence of libssh, libssh2, libvterm, libtsm and Zig.
- **Emulator sources, read with `gh api` on 2026-12-31** (4.2):
  - [libvterm](https://github.com/neovim/libvterm/tree/mirror), upstream's exact mirror (the
    `mirror` branch, head `dfc4c5e5`): `include/vterm.h`, the history since 0.3.3, and a search of
    `src/*.c` for file-level statics and their uses;
  - [tvterm](https://github.com/magiblot/tvterm): its README, `COPYRIGHT`, the headers in
    `include/tvterm/`, and `source/tvterm-core/vtermemu.cc` and `pty.cc`; and its
    [libvterm fork](https://github.com/magiblot/libvterm)'s commits;
  - [libghostty-vt](https://github.com/ghostty-org/ghostty/blob/main/include/ghostty/vt.h): `vt.h`,
    the names in `include/ghostty/vt/`, the top `CMakeLists.txt`, the CI's job list in
    `.github/workflows/test.yml`, and the `vt-*` tags' dates;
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

# Ariadne shell SH17: sandboxed applications in processes of their own

*Design and plan, 2026-11-30, at master b02b33470. Joe approved its decisions (section 7) on
2026-11-30, as recommended. SH17a, SH17b and SH17c are built (5.1, 5.2, 5.3; SH17c in three PRs),
and so are the links inside the mount that they left (5.4). The rest is not. It is the
"design of its own" that phase SH17 of [ARIADNE_SHELL.md](ARIADNE_SHELL.md) asks for ("the shell
doc" below). Other short names: td = [STATE_EXEC_THREADED.md](../STATE_EXEC_THREADED.md), the
guide = [STATE_EXEC_DEVELOPER_GUIDE.md](../STATE_EXEC_DEVELOPER_GUIDE.md), locks =
[STATE_EXEC_LOCKS.md](../STATE_EXEC_LOCKS.md). Citations are `path:line` at b02b33470; implementers
re-check each one before editing. Section 10 says how the facts were gathered and checked. The
decisions are section 7. SH17-Q1 amended the premise of the shell doc's decision 13: read it
first.*

## 1. Goal

**What SH12 leaves.** SH12 confines a sandboxed document (principal `file:` or `remote:`) at the
level of the DSL and the host. Its host verbs are default-deny. It sees only its own files and
origin and the formats the shipped documents load. It has its own budget and memory cap (shell doc
4.12, *As built in SH12*). All of that still runs in the shell's process. A stranger's bytes or
program can reach a memory bug in many places:

- FFmpeg;
- stb_image, libwebp and ImageMagick, which `decode_image` and `read_image` pick between;
- Assimp, which reads `.glb`;
- libcvc's OFF, RawIV, MRC and contour readers;
- yaml-cpp;
- the state_exec evaluator itself.

Any such bug is a bug in the shell. The shell holds nicotina's credentials, the end-to-end keys,
every other application's state and the user's files. The shell doc says it plainly: "a reader's
memory bug is still the shell's (SH17)".

**What SH17 adds.** Each sandboxed application runs in an OS process of its own, its *sandbox
process*, which the OS confines:

- no files, no network and no other processes;
- its memory and CPU capped;
- killable at any moment without harm to the shell.

Its DSL processes run there, and its untrusted bytes are decoded there. It talks to the shell over
a private pipe that carries the state transport's frames. The shell keeps everything a compromised
sandbox process could abuse: the state tree of record, the credentials and keys, the network, the
files, the audio device and the screen.

**Rules.**

1. **A document runs the same out of process as in.** Under its mount it finds the same keys,
   verbs, errors and refusals that SH12 gives it in process. The exceptions are latency (4.10) and
   the differences 4.3 lists, each of them tested.
2. **The sandbox process is untrusted.** The shell checks everything it sends as if it came from
   the network:
   - state writes only under its mount;
   - host verbs only as granted;
   - buffers validated and capped;
   - every rate and every quantity bounded.

   The shell never takes its word for its principal, its grants, its clock, a pin or a signature.
3. **It fails safe.** A sandbox process that crashes, hangs or overruns is killed or left alone.
   The shell runs on, and the application shows as stopped, with Restart. A failure never brings
   an application back into the shell's process (4.1).
4. **It works without GL.** The sandbox process draws nothing and needs no GL. The terminal hosts
   (`ari` on FTXUI and tvision; Joe's rule of 2026-11-27, shell doc section 1) get SH17 just as
   arigl does.

**Not the goal.**

- `local` principals stay in the shell's process. Running them out of process is an option for
  later (SH17-Q16).
- Moving programs between machines is td Stage M itself. SH17 stays on one machine, and shares
  Stage M's codec work (section 6).
- Drawing in the sandbox process. The shell draws every window and scene, and plays every sound.
- The browser host in the first version (4.7, SH17-Q15).

## 2. What exists

| Piece | Where | What SH17 takes from it |
|---|---|---|
| SH12's sandbox | `inc/cvc/ariadne/sandbox.h`; `Runtime::Impl::sandbox_env` (`src/cvc/ariadne/ariadne.cpp:10796-10916`); `kSafeVerbs` (`src/cvc/ariadne/sandbox.cpp:25-61`); `channel_policy::sandbox` (`inc/cvc/state/state_exec/intrinsics.h:79-85`) | The rules the shell keeps enforcing. The verb list becomes the shell's call gate (4.5) |
| SH11's principals | `ScopePrincipal` (`inc/cvc/ariadne/principal.h:36-61`); `scope_principal` (`src/cvc/ariadne/principal.cpp:66-80`); the network verbs bound per principal (`src/cvc/ariadne/net_intrinsics.cpp:2276-2278`) | The network and credentials the shell proxies (4.9) |
| SH1's budgets | `frame_account` (`inc/cvc/state/state_exec/process.h:62-113`); `measure_mounts` (`ariadne.cpp:8805-8845`); `default_mount_budget` (`ariadne.cpp:7394-7409`) | The numbers the OS limits come from (4.8) |
| The process codec | `encode_process`, `decode_process`, `rebind_natives` (`inc/cvc/state/state_exec/state_value_codec.h:66-84`); `async_scheduler::restore` and `snapshot` (`src/cvc/state/state_exec/async_scheduler.cpp:1971-2003`, `2375-2389`); the same pair on the synchronous scheduler (`inc/cvc/state/state_exec/scheduler.h:420-429`) | Moving a running application out (4.14). Its gaps are listed in section 3 |
| The coordinator's migration | `exec_coordinator::migrate` (`src/cvc/state/state_exec/exec_coordinator.cpp:793-863`), `ingest_migrated_process` (`:972-1018`) | Its pause and send. Stage M's protocol (td 4.20) adds the wait for an acknowledgement before the kill. Today it kills the source right after sending, and the acknowledgement only updates counters (`:847-860, 889-906`). It carries metadata only |
| State transports | `inc/cvc/state/state_transport.h`. gRPC and WS carry the protobuf `Frame` (`proto/state_transport.proto:227-243`). `state_transport_ipc` uses Unix sockets with its own envelope and is POSIX-only (`src/cvc/CMakeLists.txt:840-844`) | The `Frame` wire, chunks and snapshots (4.10) |
| Shards and gates | `state_cluster_shard` (journal, `drain_local`, outbound publish prefixes; `ingest_remote` at `src/cvc/state/state_cluster_shard.cpp:201-384`); `state_inbound_gate` (`inc/cvc/state/state_inbound_gate.h:34-47, 95-97`); `room_write_gate` (`inc/cvc/ariadne/conference/room_write_gate.h:32-52`) | The replication of the mount's subtree and its write rule (4.5) |
| room-call | `inc/cvc/ariadne/conference/room_calls.h:18-45`: a request id, CBOR arguments (`value_cbor.h`), progress, result and error replies with codes, `send_message_to_holder` | The shape of host verbs sent as calls (4.5) |
| arisrv's client programs | `ServerDocument::run_client_program` (`src/cvc/ariadne/server_document.cpp:374-414`) and `start_client` (`:416-496`); `Runtime::start_process` with `allow` (`ariadne.cpp:12452-12530`) | The precedent for running a stranger's program against a chrooted state view: default-deny names, caps, and errors returned as codes. That program runs in the relay's own process |
| Data codecs | `cvc.volume.v1` and `cvc.geometry.v1` (`inc/cvc/state/state_volume_codec.h:29-72`); `state_chunked_blob`, with 1 MiB chunks (`inc/cvc/state/state_chunked_blob.h:41-78`); `ChunkRequest`/`ChunkResponse`, pulled by digest (`proto/state_transport.proto:94-106`) | Carrying buffers across the pipe. The validators still have to be written (4.6) |
| Child processes | `cvc::process::spawn_detached` (`src/cvc/core/process.cpp:127-157`); the ffmpeg encoder's pipe (`src/cvcMedia/record/video_writer.cpp:350-369, 434-444`) | Little: no kept pipe, and no OS confinement anywhere in the repository |
| Fuzzing | `src/cvc/tests/fuzz/` (shell doc 4.12) | Its order stays. SH17 makes a reader's bug the sandbox process's |

## 3. What the code says that the roadmap does not

Four read-only surveys of the code at b02b33470 found the following.

**Migration.**

- Coordinator migration ships only metadata, and the target runs `"nil"` in its place
  (`exec_coordinator.cpp:940-970, 972-1018`).
  - The guide's section 9 says the evaluator state migrates
    (`STATE_EXEC_DEVELOPER_GUIDE.md:3217-3222`). It does not.
  - td 4.12 and 4.20 describe this correctly.
- The coordinator attaches only to the synchronous `scheduler` (`exec_coordinator.h:155, 284`;
  `exec_coordinator.cpp:230`). Ariadne's processes run on `async_scheduler`s. `attach_pool` belongs
  to S2c and is not built (td 4.12).
- A control message for a pid that is gone gets no answer and no forwarding
  (`exec_coordinator.cpp:1244-1261`).
- `async_scheduler::pause` refuses a process that is neither ready nor running
  (`async_scheduler.cpp:2302-2316`). A parked process cannot be paused, so it cannot be migrated
  either. That rules out most of a mount's family, whose residents sit parked on their ticks.

**The codec** (`src/cvc/state/state_exec/state_value_codec.cpp`; tests in
`src/cvc/tests/state_exec_codec_test.cpp`).

- **Shared scopes are not kept.** Each of these is a separate walk with its own `__envs__` table:
  - each frame's `env`, `extra_env` and `expr`;
  - every element of a frame's `results`, `extra_vals` and `extra_lists` (`encode_value_list`,
    `:865-869`);
  - the global env, `root_expr`, `result` and each macro's body (`:976-1043`);
  - the signal handlers and the exit values (`:1261-1272`).

  (`:880-943`.) So a scope shared between them decodes as separate copies.
  Nothing tests identity across frames. `PauseResumeProducesCorrectResult` calls it "a future
  Phase 3 item" (`state_exec_codec_test.cpp:493-495`). td does not record it.
- **What it leaves out:**
  - pending signals;
  - watches (`process::watch_handlers`, `pending_watch_events`);
  - park state (`recv_path`, `recv_deadline`, `wake_time`, `awaiting_frame`), all of which
    `restore` resets (`async_scheduler.cpp:1989-1992`);
  - a signal handler's saved stack (`saved_stack`, `in_signal_handler`).

  Read from the code, not tested: a process parked in `(msg-recv ...)` comes back ready and
  resumes with nil as its message, and a sleep ends at once.
- **The per-process `inbox` is dead.** Nothing in the library pushes to it (`process.h:182`; read
  at `intrinsics.cpp:1081-1083, 1933-1936`). Waiting messages live in the scheduler's
  `pending_messages_`, keyed by channel (`async_scheduler.h:732`). When td 4.20 says "the inbox",
  that is what it means.
- **Values.**
  - A generator has no branch in `encode_leaf` and decodes as nil (`:637-691`).
  - A list or dict reached twice is written twice. Only scopes are shared (`:281`).
  - A user class's constructor is a native binding, which is skipped, so `(Name ...)` is unbound
    after a restore. Its methods and its default `init` and `finalize` are natives too
    (`evaluator.cpp:722-727, 750-753`), written as `"__native__"` and decoded as nil
    (`:666-669, 712-715`). So a restored instance loses its methods as well (read from the code).
- **Natives.**
  - `rebind_natives` reaches only the global env and the frames' envs (`:1164-1194`). A closure
    held in a frame's results, in a signal handler or in an exit value is left with no natives.
    `state_exec_data_steps_test.cpp:852-854` patches them by hand.
  - The natives it copies capture the `intrinsics_context` of the environment passed in
    (`intrinsics.cpp:1649-1651`). So a host must build that environment for each process it
    restores.
- **Locks.** `encode_process` refuses a lock holder (`:1196-1201`), and `restore` refuses a stack
  that holds a lock (`async_scheduler.cpp:1973-1983`).

**A mount's processes** (`ariadne.cpp`).

- **The init lane** runs synchronously on the host thread, on a private scheduler, with no owner,
  no account and no memory cap (`max_bytes` 0, `:838`). Its caps are 10,000,000 steps and 5 s
  (`:737-836`; `run_mount_init`, `:3988-4019`). So a sandboxed `init:` can hold the shell's frame
  for up to 5 s today, and allocate without SH12's cap.
- **Residents, actions, spawned children and forked children** all run on the document's scheduler
  under the Runtime's one owner tag, `"ari#N:"+prefix` (`:2276`). The owner is per Runtime, not per
  mount. A mount's processes are found by owner and scope (`close_mount`, `:7796-7806`).
- **A mount's processes share no environment, except forks.**
  - `functions:` is a text prelude (`inc/cvc/ariadne/widget.h:250-257`), and every context builds
    its own environment (`:10735`).
  - A fork gets its own copy of the global scope and of every frame scope under it
    (`async_scheduler.cpp:2441-2447`; `fork_scopes`, `process.cpp:137-177`).
  - It shares its parent's context (`keep_alive`, `async_scheduler.cpp:2433`; `:11592,
    11636-11637`), every value, and the scopes that closures captured before the fork. So a closure
    made before the fork still sees the parent's globals.
- **Per-Runtime objects that every mount's contexts share:**
  - the channel policy (`:2042`), except that each sandboxed context gets its own copy
    (`sandbox_env`, `:10906-10914`);
  - the stream owner, `doc_scope_` (`:2050`). Rasters and streams publish through its tables
    (`stream_intrinsics.cpp:99-108, 523-532`) to the shell's widgets;
  - the scheduler and the async host (`:10716-10717`);
  - the app's lock manager.
- **Work that needs the host thread:**
  - the `host_only` and `host_proxied` verbs (`:10939-10948`; `app_runtime.cpp:671, 701, 919-991`);
  - the file picker (`:11206-11209`);
  - engine activations, whose `extend` needs the host thread (`:12460-12470`).
- **The shell writes keys under a mount's own sub-prefix**, so the mount's subtree has more than
  one writer. Found by a grep of `resolve_bind(<scope>, ...)` in `ariadne.cpp`, `app_runtime.cpp`
  and cvcGL:
  - `tree.<id>.*` (a window's raise and visibility);
  - `ariadne.scene`, `ariadne.scene_focus`, `ariadne.focus`, `ariadne.permissions.app` and
    `ariadne.main_window.shows`;
  - `host.settings.*`, the settings holes, which are links;
  - `viewers.main.camera.*`, which the camera controller and a program both write;
  - `scene.world`, `physics`, `vehicles`, `entities` and `spawns`, written by the world;
  - `args` and `argv`.

**Readers.**

- **Decoding is already apart from VTK.** Every reader produces a plain cvc type:
  - `cvc::image`, `cvc::geometry` and `cvc::volume`;
  - `contour_stack`, `point_classes` and `height_field`;
  - a JSON subtree.

  VTK objects are built from those afterwards, on the frame thread (`draw_dataset`,
  `src/cvcGL/ariadne/scene_realize.cpp:2597-2601`). No production code uses a VTK reader. So every
  decode can move away from the VTK building.
- **Scene sources are the exception.** `realize_scene` reads a `source: { file }`, a material
  texture or an SDF mesh and builds VTK in the same call, on the frame thread
  (`scene_realize.cpp:951-1021, 1703`). mesh_lab reads its PDB file and computes its surface on the
  frame thread too (`mesh_nodes.cpp:739-781`).
  - A texture is read through `read_image` from a file, with no size cap and no signature check
    (`scene_realize.cpp:984-990`).
- **Several readers need a file, not bytes:**
  - `decode_mesh` writes `.off` and every format Assimp cannot read from memory to a temporary file
    (`data.cpp:260-263`);
  - `decode_volume` always does, so RawIV and MRC go through a temporary file
    (`data.cpp:269-272`);
  - Assimp writes a `.glb`'s embedded compressed texture to the temporary directory and reads it
    back with `read_image` (`assimp_io.cpp:143-174`);
  - scene sources and SDF meshes are read by path.

  A confined process that may open no file (4.7) needs these to read from memory (4.6).
- **Assimp reads `.glb`** (`src/cvc/model/assimp_io.cpp:616-625`), not tinygltf.
- **Pictures reach more decoders than stb_image.** `decode_image` hands WebP to libwebp, and TIFF,
  AVIF and HEIC to ImageMagick, and checks the size caps only after the whole decode
  (`image_decode.cpp:296-340`). `read_image` picks ImageMagick for any extension stb lacks
  (`magick_io.cpp:378-382`), and ImageMagick is on by default (`src/cvc/CMakeLists.txt:1363`).
- **The data store decodes one load at a time.** Each decode holds `DataStoreLife::mu` and writes
  the tree while holding it (`src/cvc/ariadne/data.cpp:1201-1205, 1316-1319`).
- **The FFmpeg player's clock is its audio sink** (`src/cvcMedia/player/ffmpeg_player.cpp:126-142`).
  The frame thread opens the sound device.

**Shell gaps found along the way.** These are not SH17's. SH17-Q14 decided who fixes them (an SH12
follow-up PR by a shell session), and the libcvc workstream records them as an open item of their
own. SH17b depends on the first three
escapes being fixed (4.5).

- **Four escapes from a sandboxed mount to the app root:**
  - a widget bind beginning with `/` (`inc/cvc/ariadne/bind.h:28-37`; `ariadne.cpp:2697-2699`);
  - a `state:` seed beginning with `/` (`loader.cpp:6014-6018`; `seed_state`,
    `ariadne.cpp:846-849`);
  - a `link:` target beginning with `/` in a sandboxed document's nested `load:`
    (`loader.cpp:3897-3906`; `wire_holes`, `ariadne.cpp:3965-3975`);
  - a lock key beginning with `/` outside strict mode
    (`src/cvc/state/state_exec/lock_intrinsics.cpp:50-63` consults `enforce`, not `sandbox`).
- **The format checks look only at the URI** (`sandbox.cpp:269`):
  - an archive's contents are unpacked and decoded according to the inner file's name
    (`data.cpp:253-276, 838-868`), so a `.glb` URI holding a zip of an `.fbx` reaches Assimp's FBX
    reader;
  - a `.glb`'s embedded texture picks its reader from its own format hint
    (`assimp_io.cpp:144-170`);
  - a redirect renames the file (`data.cpp:812-816`);
  - a heightfield's DEM file is not checked (`sandbox.cpp:287-291`);
  - mesh_lab reads its `source.file` key again (`mesh_nodes.cpp:1016, 1035`);
  - arigl-web's video skips the signature check (`media_browser.cpp:537-562`);
  - the signature check takes any `ftyp` box as MP4 (`sandbox.cpp:250`), and `decode_image` hands an
    `avif`, `heic` or `mif1` brand to ImageMagick (`image_decode.cpp:326-336`). So a sandboxed
    picture with no extension reaches ImageMagick's AVIF and HEIC decoders.
- **A file escape through Assimp.** A `.glb`'s external texture path is used as given when it is
  absolute. When it is relative, it is joined to the model's directory, which is empty for a model
  read from memory, so it becomes `"/" + path` (`assimp_io.cpp:216`; the comment at `:576` says
  "empty: none resolve"). So a sandboxed `.glb` dataset makes the shell read any image file on the
  disk, through stb or ImageMagick.
- **Mount lifecycle:**
  - Quit leaves a mount's spawned children running until Close (`ariadne.cpp:7253-7261`);
  - closing a mount does not unbind its datasets, and the data store has no unbind.
- **The network policy** allows by origin. It has no check for private addresses and none for DNS
  rebinding (`src/cvc/net/net_policy.cpp`), so an allowed origin whose name resolves to a LAN
  address reaches that address.

## 4. Design

### 4.1 Start there, not move there (SH17-Q1)

A sandboxed application's processes could reach their sandbox process in two ways:

- **Start there.** The shell starts the sandbox process when the mount opens. Every program of the
  mount is created there:
  - its `init:`;
  - its `on_tick:` resident;
  - its actions;
  - its spawned and forked children.
- **Move there.** The shell opens the mount as SH12 does, runs `init:` and starts the resident on
  its own scheduler, then pauses the family and migrates it.

**Decided: start there** (SH17-Q1).

- Moving there runs a stranger's `init:` in the shell first, and avoiding that is what SH17 is
  for. The init lane is the least confined lane there is: the host thread, no budget, up to 5 s.
- It would also make every SH17 phase wait for the whole codec (section 6) and for the family
  unit, and neither exists.

**This amended decision 13's premise.** The shell doc's decision 13 and its SH17 row said SH17 is
built on state_exec's process migration. Under SH17-Q1, SH17 is built on starting programs in the
sandbox process, and uses migration only in the late case below. Both now say so.

**When migration is needed.** Two cases only, both later.

- **Moving a running application out** (4.14, SH17f). An application opened in process moves to
  its own process without a restart. That happens in two situations:
  - SH17 was off when the application opened, and the user turns it on;
  - the user picks *Move to its own process*.

  Without SH17f, *Restart in its own process* gives the same result, losing only its programs'
  stacks. Its state is kept under `includes.<as>` (shell doc 4.2).
- **Hibernating a background application** to disk. This is not planned (section 9).

**When it is not needed.**

- **A crash.** The sandbox process's memory is gone. Restart reopens the mount from the shell's
  copy of its state (4.8).
- **Moving back into the shell.** Nothing ever does.
- **A start-up failure.** Where the platform can confine a process, a sandbox process that fails
  to start, or crashes while starting, stops the application with the reason. The application is
  never opened in process instead: a document that could make its own start fail would otherwise
  choose to run unconfined. Only a platform with no confinement at all runs sandboxed
  applications in process (SH17-Q9).

So SH17's first five phases need nothing from state_exec beyond what exists. Section 6's codec
work serves SH17f and Stage M.

### 4.2 The sandbox process

- **One per application** (SH17-Q2).
  - That is one per top-level `mounts:` entry whose principal is `file:` or `remote:`.
  - What that document mounts or loads already runs as its principal (shell doc 4.12), so it runs
    in the same process.
  - Every instance of one entry (`repeat:`) shares that process.
  - Two applications from one origin get two processes. They share nothing in process today
    (separate subtrees, SH12's confinement). One process each makes Quit, Restart, the budget and
    the memory cap one OS object each.
  - The principal's credentials and storage stay in the shell (4.9), so nothing per principal
    needs a shared process.
  - The shell runs at most 16 sandbox processes at once (SH17-Q19). Opening another sandboxed
    application past that refuses it, naming the limit.
- **A binary of its own, `ari-sandbox`** (SH17-Q17).
  - **What it contains:**
    - libcvc's core and state_exec;
    - the Ariadne program host (4.3);
    - the data decoders, and cvcMedia's player where the host ships one;
    - the wasm runtimes where the host ships them.
  - **What it leaves out:** GL, VTK rendering, any UI toolkit, OpenSSL (the shell does the
    network) and FFmpeg's `avdevice`.
  - **On Windows, win32k lockdown** (4.7) needs a process that imports neither `user32` nor
    `gdi32`. The libraries as linked today do import them:
    - libcvc's Ariadne code links `shell32` for its save folders (`media_save.cpp:29, 280`), and
      `shell32` imports both;
    - cvcMedia links SDL3 publicly whenever it is found (`src/cvcMedia/CMakeLists.txt:58-61`);
    - ImageMagick is on by default.

    So SH17a delay-loads or splits these out of what `ari-sandbox` links, and a CI step checks its
    imports. If that cannot be done for a library, `ari-sandbox` runs without win32k lockdown, and
    the PR says so.
  - **Variants.** It is built once per package, with that package's readers:
    - beside `ari`: no FFmpeg, no wasm;
    - beside `ari-media` and `arigl`: FFmpeg;
    - beside `arix` and the other hosts built with wasm guests (`ARI_WITH_WASM`, `ARIGL_WITH_WASM`):
      wasm.

    Its `Hello` reports what it has. The shell then answers `has?` and checks `requires:` for an
    out-of-process mount against what both processes have.
  - **Where the shell finds it:** next to the libcvc library it loaded (or in `../bin` beside it),
    else next to the program, never on `PATH`. Next to libcvc also works for a pycvc host, whose
    executable is Python. Next to the program is for macOS, whose dyld names a library by its real
    path: from a prefix whose `lib/` is a link, libcvc names a directory the variant need not be
    in (SH17d-7b).
- **Starting it.**
  1. The shell creates two anonymous pipes on Windows, or one `AF_UNIX` `socketpair` on POSIX
     (4.10).
  2. It starts `ari-sandbox` from a long-lived thread of its own (`PR_SET_PDEATHSIG` fires when the
     thread that started the child exits).
     - The child runs in a session of its own: `setsid` on POSIX; on Windows,
       `CREATE_NEW_PROCESS_GROUP` and `DETACHED_PROCESS` (no console at all; 5.7 says why not
       `CREATE_NO_WINDOW`). So a Ctrl-C at the terminal reaches the shell alone.
     - Only its pipe ends are inherited:
       - on Windows, through `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`;
       - on POSIX, with close-on-exec on everything else and the pipe as fd 3.
     - fds 0 to 2 go to a log pipe. The shell reads it, rate-limited, into its own log, so
       FFmpeg's `av_log` cannot write over an FTXUI or tvision screen.
     - The environment is empty, except `SystemRoot` on Windows. The working directory is empty.
  3. The child warms up before it confines itself:
     - it loads every library and delay-loaded DLL it will need;
     - it initialises the locale, the time zone and anything that reads files on first use (NSS,
       ICU).
  4. It applies the OS confinement (4.7). The shell checks that the confinement holds before it
     sends any untrusted byte: on Linux, `Seccomp: 2` and `NoNewPrivs: 1` in `/proc/<pid>/status`.
  5. It sends `Hello`, with the protocol version, the build id and its capabilities.
     - A different build refuses the mount: "ari-sandbox is from another build".
     - A confinement check that fails refuses it: "ari-sandbox could not be confined".
- **Lifecycle.**
  - The states are `starting` (until its first tick acknowledgement), `running`, and `stopped`
    with the exit reason. The entry's `status` (`shell.apps.<as>.status`) and the mirror's
    `running` carry them.
  - Closing or quitting the application sends `close`, waits 500 ms, then kills the process (4.8).
    Quit ends the OS process. The state stays under `includes.<as>`, as in process.
  - When the shell exits, every sandbox process dies with it:
    - on Windows, through the job object's kill-on-close;
    - on Linux, through `PR_SET_PDEATHSIG`;
    - on macOS, the child exits when its pipe reaches EOF. A compromised child can ignore that, so
      the shell records each child's pid and start time and, on its next start, kills any it
      finds still running. A confined orphan can still burn CPU until then.

### 4.3 The shell decides, the sandbox process runs (SH17-Q3)

The shell keeps the mount's lifecycle exactly as SH1 to SH18 built it:

1. it reads the `mounts:` entry;
2. it fetches and checks the document (SH13) and parses it (`load_mount`);
3. it shows SH14's sheet when one is due, before anything starts;
4. it checks `requires:` and runs the sandbox's mount checks;
5. it records the principal and seeds `state:`;
6. it plans the menus and windows;
7. it reconciles, reloads and closes.

The only change is where a program runs. Where the Runtime now submits a program to its scheduler,
for an out-of-process mount it sends the program to the mount's sandbox process.

**The rule.** Every program the shell would start for the mount goes to the sandbox process as a
`start`. That includes:

- a widget's handler;
- a contributed menu item, a right-click menu item, a tray item and a Settings page's action;
- a delegated key, pointer event or signal (SH7);
- a notification's click (its `on` source);
- the budget window's *Allow more*.

| In process today | Out of process |
|---|---|
| `run_mount_init` on a private scheduler, synchronously | `start {kind: init, scope, source}`. The shell shows the mount's windows as *starting* until init is acknowledged, or for 5 s |
| `ensure_mount_tick` → `ensure_resident` | `start {kind: tick, scope, source, channel}` |
| `submit_action` | `start {kind: action, scope, source, event}` |
| `spawn_child`, `fork` | stay inside the sandbox process |
| `quit_app`, `close_mount`'s kill by scope | `kill {scope}` |
| `(ps)`, `(inspect)` and `(kill pid)` from `processes.ari` | answered from rows the sandbox process pushes; `kill {pid}` |
| SIGTERM to granted applications (SH7) | `signal {scope, name}` |

**The protocol's order on open:**

1. `Hello`, and the shell's answer: the capabilities both processes have, and the budget;
2. the snapshot of the subtree (4.5);
3. `argv`, the settings holes' values and SH16's saved values, as state;
4. `define {scope, version, prelude}`: the `functions:` prelude and the `import:`ed modules, sent
   once per scope. A hot reload sends a new version, and each `start` names the version it uses;
5. `start {kind: init, ...}`, then the resident.

**Caps.**

- `init:` keeps its in-process caps of 10,000,000 steps and 5 s, enforced in the sandbox process.
  The shell stops holding the windows after 5 s whatever the sandbox process says.
- Pointer events: a handler's `start` is sent once. Moves arriving while it runs are coalesced
  into the latest, one per frame.

**The program host.** The sandbox process is an Ariadne *program host*: the part of
`Runtime::Impl` that builds a program's context and environment, factored out so that both the
Runtime and `ari-sandbox` use it:

- `make_action_context`, `finish_context` and `sandbox_env`;
- `spawn_child`;
- the frame accounts;
- a resource scope of its own (`document_scope`), for the mount's streams and rasters.

Every host verb in it is bound to a call to the shell (4.5). It needs no YAML loader, no widgets
and no backend.

**The alternative.** A headless `Runtime` in the sandbox process could parse the document itself
and receive input events by widget id. That would duplicate the lifecycle in two processes that
must agree on one widget tree, and keep the loader in both. Parsing stays in the shell either way,
because the shell must know the widget tree to draw it. 4.13 says what that leaves exposed.

**What changes for a document.** SH17c tests each.

- `init:` no longer completes inside the frame that opens the mount. The windows wait as
  *starting*, so the document's first drawing is the same as before, a frame or two later.
- Which process answers first does not change what is in front. Each entry has its place in the
  order they were asked for (`MountSlot::asked`: when the shell first sees it, or starts its
  process again), and an application that opens after one asked for later opens its windows
  behind that one's, without the focus (`Runtime::Impl::opens_behind`,
  `Backend::next_window_behind`): those of its first walk, and its scene's window when its scene
  is first drawn. What it opens after that is in front, as any new window is, and so are a modal
  window and one raised by name.
- A synchronous host verb, such as `notify` returning an id, becomes a call that parks the
  program. Where parking is forbidden (`park_forbidden`, `stackless_evaluator.cpp:754`), the call
  raises a `RuntimeError` saying the verb needs the shell.
- `(has? NAME)` answers from a table the shell keeps current, so it changes at once when a grant
  changes. In process, a context keeps the grants it was built with.
- A withdrawn verb refuses at its next call. In process, it refuses in programs started after the
  change.
- Ticks the sandbox process has not taken yet are coalesced for its programs (4.8).
- `state-cas`, `state-incr` and `state-swap` are atomic within the sandbox process's replica only.
  A write the shell makes to the same key (a widget edit) can interleave. The shell's copy keeps
  the last write it applies (4.5).
- A nested mount inside a sandboxed application cannot hold fewer verbs than its top-level mount
  in any way the shell can enforce, because one compromised process holds both. The shell's call
  gate applies the top-level mount's grants to every call from that process. In process, SH12
  narrows a nested mount further.
- Quit kills the mount's spawned children as well. In process they live until Close (section 3).

### 4.4 The family as one unit

With start-there, a mount's whole family is born in one sandbox process and never leaves it. So in
SH17a to SH17e the family needs no codec.

- **Shared environments** never cross. Forks share their parent's environment and context inside
  the sandbox process.
- **Pids.**
  - Each sandbox process draws pids from a range of its own, which the shell assigns: the slot's
    number times 2²⁴, above every pid the shell's own scheduler draws.
  - So a bare pid names one process across the shell and all its children. `(kill pid)` from
    `processes.ari` reaches the right process, and SH17f's kept pids cannot collide.
  - Inside the family, `(self-pid)`, `(kill pid)` and what `spawn` and `fork` return mean what they
    mean today.
- **`(ps)`.** The sandbox process pushes its rows with the tick acknowledgement when they change,
  at most twice a second. The shell's `(ps)` merges them synchronously, from the last rows pushed.
  Each row carries the application's id.
- **Channels.** The family's channels resolve under its chroot, `<root>.channels.<name>`
  (`intrinsics.cpp:1874-1882`), so they belong to the sandbox process. A message the shell sends
  to a key under the mount (SH9's shared settings, a host post) crosses as a `Message` frame.
- **`kill_owner`.** The sandbox process runs one owner. The shell's teardown (`kill_and_reap` in
  `~Impl`) also closes each sandbox process (4.8). No pid crosses.

The family unit for moving a family that is already running is in 4.14 and section 6.

### 4.5 What crosses the pipe

One pipe per sandbox process carries four kinds of traffic, all as `Frame`s (4.10). **Before
SH17b, the shell gap fixes of SH17-Q14 must land.** A `/` bind, seed or link target would
otherwise give the pipe a way out of the mount.

#### 1. The mount's state, both ways

**The tree of record** for `includes.<as>` stays the shell's. The sandbox process holds a replica
rooted at the same path, so a program reads and writes the keys it would in process.

**The replication.** One `state_cluster_shard` per sandbox process, on the shell's side, over the
app's tree:

- its outbound publish prefix is the mount's subtree;
- its journal (`drain_local`) carries the shell's own writes there to the pipe;
- its `ingest_remote` takes what comes back.

In the sandbox process, an ordinary shard holds the replica.

**Into the shell.** A `Mutation` reaches the app's tree only if a `mount_write_gate` admits it.
This is a `state_inbound_gate`, as `room_write_gate` is.

- **Path.** At or below `includes.<as>`, canonical (no empty or padded segment), at most 16
  segments and 512 bytes.
- **Links.** The gate resolves links along the path. A write that would land outside the mount is
  admitted only through a settings hole planted read-write for a name `access.settings` grants
  (SH9). The write then goes through the hole, as in process.
- **Size.** Its value is at most 1 MiB.
- **Type.** Its `type_name` is a plain value or one of 4.6's buffer codecs. Every other codec in
  the registry is refused, so no other decoder runs on the child's bytes.
- **Operation.** Not a delegate, revoke, link, read-only or hidden operation. Delegation
  operations skip every shard gate today (`state_cluster_shard.cpp:215-234`).
- **Owner.** Not a key the shell owns under the mount. Each key the shell writes there (section 3)
  gets an owner and a rule in SH17b, from a complete list:
  - **The shell's alone, refused from the child:** `tree.*`, `ariadne.*` (`scene`, `scene_focus`,
    `focus`, `permissions.app`, `main_window.shows`), `args`, `argv`, and the hole nodes
    themselves. The action caps the document asks for itself (`ariadne.limits.action_max_*`) are
    the exception under `ariadne` (SH17d-11, 5.5).
  - **Both write, and the last write the shell applies wins:** `viewers.main.camera.*`. The camera
    controller writes it from input, and a program writes it from code.
  - **The world's, refused from the child while a world runs:** `scene.world`, `physics`,
    `vehicles`, `entities`, `spawns`.
- **Clock.** The shell stamps each admitted mutation with its own HLC time and sequence, and
  ignores the child's (`proto/state_transport.proto:42-55` carries both). A child cannot win
  last-writer-wins races with a far-future time, or push forward the clock the shell shares with
  its other transports.
- **Refused writes** are counted and posted once.
  - For a key under the mount, the shell answers with the key's current value, so the replica does
    not drift.
  - Outside the mount, it answers nothing, so the gate cannot be used to read the shell's state.
- **Rate and memory.** Admitted mutations wait in a queue. The host thread applies them at its
  drain, as other writes to the tree are applied, at most 2000 a frame.
  - Past a backlog of 10,000, the pipe is closed and the application stopped.
  - A write that would take the shell's copy of the mount past its memory cap is refused. The
    cap is weighed with SH12's `sandbox_state_bytes`.

  SH17b measures both numbers and may change them.

**Out of the shell.** The shell's writes under the mount go to the replica:

- a widget edit;
- `args` and `argv`;
- the grants' mirror;
- what the world writes.

The settings holes are links to keys outside the mount. The shell sends their values under the
holes' own paths, never following a link. When a hole's target changes, it forwards the new value
under the hole's path. The read scope (`state_transport::set_read_scope`, `state_transport.h:374`)
keeps everything else out.

**On open**, the shell sends a snapshot of the subtree (`SnapshotResponse`). It follows no link,
except the granted holes' values as above. So a reopened application resumes as it does in
process.

#### 2. Host verbs as calls

In the sandbox process, every host verb a program may name is bound to a stub. The stub sends a
call and parks the program, as an async call does.

**The wire.**

- A request is `{id, verb, args, pid, scope}`. `args` is typed CBOR (`value_cbor.h`, with symbols
  kept as symbols).
- Replies are `progress`, `result` or `error`, with room-call's codes plus `permission`, in the
  shape of `room_calls.h`.

**The shell's call gate** checks, before anything runs:

- the verb, against `sandbox_safe_verbs()` and the top-level mount's current
  `ScopePrincipal::host_verbs`;
- the scope, against the mount;
- the arguments' size: at most 64 KiB;
- the quantities, per application:
  - at most 32 calls in flight;
  - 100 calls a second;
  - 8 open WebSockets;
  - 1024 live handles;
  - 4 MiB of proxied stream data buffered.

A call over a quantity is refused with `resource_exhausted`. A denied verb answers `PermissionError`
with SH12's own text. An allowed verb runs in the shell, on the thread its kind needs (`host_only`,
`host_proxied`), bound to the mount's principal. So SH11's network and credentials apply as they
do in process.

**`(has? NAME)`** is answered inside the sandbox process from a table the shell sends. The shell
updates the table when grants change (SH9's *Permissions...*), so testing for a verb costs no round
trip.

**What stays in the sandbox process, with no call:**

- the DSL and its stdlib;
- the state verbs, on the replica;
- `msg-*` on its own channels, and timers;
- `raster-*` painting (its frames cross to the shell; see part 4 below);
- `data-*`, when granted. The data store for a sandboxed mount lives in the sandbox process;
- wasm guests;
- the decoders.

**What becomes a call:**

- `notify*`;
- `clipboard-set`;
- `open-url`, which the shell accepts for `https:` alone, and for `http:` to localhost in tests;
- `file-pick`, `save-url` and `data-save`;
- the mount verbs (`app-open` as `request.open`, `app-request-view`, ...);
- the network verbs (4.9);
- the granted `stream-*` verbs, whose producers and consumers are the shell's devices and links
  (as built, SH17d-7c).

**Files the user picks.** A file the user picks (`file-pick`) is a capability, not a path. The
child gets a handle, and reads the file's bytes through the shell. When the child names a file for
the user to save (`save-url`, `data-save`), the shell cleans the name: no separators, no reserved
device names, at most 255 bytes. The user's own save dialog decides where the file goes.

**SH14's one-second rule** for `request.open` is the shell's alone. The shell stamps each input it
delivers to the application. It counts the second to the moment the call's frame arrives. The
child's own times are never used.

**Values that do not cross.** A closure or a native function fails the call inside the sandbox
process with a `TypeError`, as room-call does.

**Handles.** A host object crosses as a handle, in a table per sandbox process (`cbor_handles`).
The shell sends `release {handle}` when it drops the object, and drops every handle when the
process stops. As built, the one host object a call's arguments carry is a dataset's output, by
the reference the child holds for it (SH17d-10, 5.5): it lives as long as the child holds the
output, so it needs no release.

#### 3. Notifications and the widgets' read lane

- **`notify`** is a call. The shell posts it to the feed with the mount's `NotifyScope`, its
  `meta.name` and badge. A sandbox process may post at most 10 notifications a minute, which keeps
  it from flooding the feed.
- **The read lane stays in the shell** (SH17-Q4).
  - A widget's reactive expressions come from the shell's parse. The shell's `ReactiveEngine`
    evaluates them every frame against the shell's copy of the subtree (`ariadne.cpp:2703-2716`).
  - They use pure builtins only (`kReadLaneBuiltins`, `:854-883`) and have a step budget per
    frame. Nothing crosses, and a picked point or a camera is current.
  - The cost: the stranger's expressions still run on the shell's evaluator (4.13).

#### 4. Scenes, pictures, video and data

- **A scene's description** is state: nodes under the mount's `graphics.root.children.*`. It
  crosses as state, and the shell's `SceneAdapter` realizes it as SH3 built.
- **Procedural nodes.** Nodes whose parameters make the shell compute (L-systems, swarms, water,
  weather, vehicles, physics bodies) get caps on those parameters for an out-of-process mount, in
  SH17d. Examples: an L-system's iterations, a swarm's count, a body count. Past a cap, the node is
  refused by name, not built. (As built in SH17d-6b, 5.5: the caps' table is `scene_caps.h`, and a
  live key a program writes later is read at its cap.)
- **Heavy parts.** Meshes, textures, volumes, decoded datasets, pictures, rasters and video frames
  are decoded in the sandbox process (4.6), then cross as typed buffers.
- **The world clock and physics** (SH3) stay in the shell, fed by the scene's state and the
  decoded meshes.

### 4.6 Where native readers run

**In the sandbox process: every reader a sandboxed document can reach.**

- **The data store's decoders** (`data.cpp:424-436`):
  - images, kept as bytes;
  - `.glb`, through Assimp;
  - OFF, RawIV and MRC;
  - contours and `.vgr`;
  - JSON and heightfields;
  - cvcpkg payloads.

  The store's nodes for a sandboxed mount are the sandbox process's. The shell keeps a separate
  node per mount for the validated buffers it draws, never one shared by content with another
  principal's.
- **The image cache's `decode_image`** (stb_image, libwebp and ImageMagick), for every
  `ImageRequest` whose scope is the mount's: `image:` widgets, backgrounds, icons, textures. The
  shell routes such a request to the sandbox process by scope, and gets back the fitted picture.
- **Icons decoded before any sandbox process exists**: `meta.icons` for the Launcher, the Apps
  menu, `app-info` and SH14's sheet. A short-lived, decode-only sandbox process
  (`ari-sandbox --decode`) handles them, under the same confinement.
- **The FFmpeg player**, for every `PlayerSource` whose scope is the mount's. *Decode there,
  present here*:
  - the sandbox process demuxes and decodes;
  - it sends video frames and PCM sound, each stamped with its presentation time;
  - the shell's player keeps the clock on the shell's own audio sink, as today, and shows the
    frame due at each moment.

  So the child needs no audio device (SH17-Q18).
- **Rasters**: `raster-*` painting runs in the sandbox process. Each published frame crosses as a
  picture. (As built, a raster's frames cross as the `rgba8.patch` frames they are in process,
  checked in the shell; 5.5, SH17d-5.) The granted `stream-*` verbs are calls instead: what
  produces into a stream or consumes one is a camera, a microphone, a speaker or a call's link,
  which the child may not open (SH17-Q18, SH17e), so its streams are the shell's (5.5, SH17d-7c).
- **Scene sources**: `source: { file }`, material textures, SDF meshes and assets. (As built,
  each file the shell fetched crosses as bytes, and the shell builds its nodes from what comes
  back; 5.5, SH17d-6a.)
- **mesh_lab's PDB surface.** (As built, the molecule's surface is made in the process from the
  file's bytes and crosses as a mesh, as mesh_lab's and fe_lab's other source files do; 5.5,
  SH17d-6c.)
- **SceneWorld's body meshes** on a host without GL (`scene_world.cpp:1263-1273`). (As built,
  they are the scene's nodes' meshes, so they come from the process too; SH17d-6a.)

**In the shell:**

- building VTK objects and GL textures from validated buffers, which already happens on the frame
  thread (section 3);
- the strict `.aria` reader, the pins and the signatures (SH13). The badge must not take the
  sandbox process's word for them (rule 2);
- the document's YAML (4.13).

**What crosses, and what the shell checks** before it builds anything from it. Every cap is the
smaller of the kind's cap and what is left of the mount's memory cap. The default memory cap is
64 MiB, so a 40 MP picture (160 MB of RGBA) never fits a default sandboxed mount whatever its kind's
cap says. SH17d re-runs SH1's check of the shipped examples (`AriadneMounts.TheShippedExamples...`)
with SH17 on, so that none of them hits a cap.

| Kind | Crosses as | The shell checks | Kind's cap (proposed; SH17d settles it) |
|---|---|---|---|
| Picture | `cvc::image` RGBA8: width, height, stride, pixels | width × height × 4 = bytes; width and height ≥ 1 | 8192 px a side and 40 MP (`image_decode.h:31-35`); 2048 px for the widget path's fitted size (`media.h:137-144`) |
| Video frame | RGBA8 frames at the box's size, with a time | as for a picture; the stream's size is fixed when it opens | the box's size; 60 frames a second; 6 queued (`ffmpeg_player.cpp:63`) |
| Sound | interleaved float PCM, with a time | channel count and rate fixed when the stream opens; bytes a whole number of samples | 2 channels, 48 kHz, 1 s queued |
| Mesh | `cvc.geometry.v1` (`state_volume_codec.h`) | vertex and index counts against the bytes; every index below the vertex count (the codec checks only truncation today, `state_volume_codec.cpp:275-356`); normals and colours sized to the vertices | 16 M vertices and 32 M triangles |
| Volume | `cvc.volume.v1` | each dimension ≥ 1; product of dimensions × voxel size = bytes; a known voxel type | 1024³ voxels |
| Contours, point classes, heightfield | new typed codecs on the same pattern | counts against the bytes; indices in range | as the memory cap allows |
| JSON | a state subtree under the dataset's node | the write gate's rules | SH12's state weight |
| Raw bytes (`decode_bytes`) | bytes | size | the data store's 2 GiB |

- **Buffers travel in chunks.**
  1. The sandbox process announces a buffer in a message: its kind, its header, and the digests of
     its 1 MiB chunks (`BlobRef`).
  2. The shell checks the header and the total size first.
  3. It then pulls the chunks with `ChunkRequest`, at its own pace.

  A sandbox process may have at most 64 MiB in chunks waiting for the shell, or less if the memory
  cap leaves less. The shell drops a buffer it has not finished reassembling when the process
  stops.
- **Memory.** Everything the shell holds for the mount counts against the mount's memory cap:
  - its copy of the state (SH12's weight);
  - the decoded buffers it keeps;
  - the textures and meshes built from them.

  That closes SH12's "datasets not counted" item for out-of-process mounts.
- **Scene sources need a cvcGL change.** `realize_scene` reads files and builds VTK in one call
  (section 3). SH17d splits the two: the scene adapter asks a provider for the decoded object
  behind a node's source.
  - In process, the provider reads the file, as now.
  - Out of process, it asks the sandbox process.
- **Readers read from memory.** The sandbox process may open no file (4.7), so SH17d makes every
  reader that now needs a path read from bytes instead: OFF, RawIV, MRC, Assimp's embedded
  textures (through `decode_image` from memory), scene sources and SDF meshes.
  - Only on Linux's namespace path could a private tmpfs stand in. Everywhere else, the reader
    must take bytes.
  - An external texture of a `.glb` never resolves to a file in the sandbox process. In process,
    that is section 3's Assimp escape.
- **Validators check before they allocate.** The geometry codec resizes its arrays from the
  header's counts before it checks them against the bytes (`state_volume_codec.cpp:288-313`), so a
  forged header is an allocation bomb. Every validator checks the header's counts against the
  buffer's size and the caps first.
- **Fuzzing.** The order in shell doc 4.12 stays. SH17 makes a reader's bug the sandbox process's,
  and adds harnesses for what the shell now parses from it (4.13).

### 4.7 The OS sandbox on each platform

Each platform confines the sandbox process after its warm-up (4.2) and before it reads its first
untrusted byte. After that it may only:

- read and write its pipes;
- allocate memory up to its cap;
- make threads;
- read the clock.

Files, the network and sound come through the shell (4.9, 4.6), so it needs none of them once
SH17d's readers read from memory (4.6).

**Windows.**

- **A restricted token** at untrusted integrity, with deny-only and restricting SIDs and every
  privilege removed.
  - The process is created with that lockdown token as its primary token. It runs its warm-up
    impersonating a less restricted token, so it can load its DLLs from wherever the package lives:
    a cvcpkg prefix in the user's directory need not be readable by an AppContainer.
  - It drops the impersonation (`RevertToSelf`) before it answers `Hello`. This is Chromium's
    `LowerToken` arrangement.
  - An AppContainer, or a less-privileged AppContainer, is the stronger step later. It needs the
    package's directory to grant the container read and execute.
- **A job object:**
  - kill on close;
  - one active process, so no grandchildren;
  - the memory cap as the process memory limit;
  - die on an unhandled exception;
  - the UI restrictions: no clipboard, no desktop switching, no global atoms, and no USER handles
    of other processes;
  - optionally, a hard cap on the CPU rate.

  The memory limit makes an allocation fail; it does not kill. The shell takes
  `JOB_OBJECT_MSG_PROCESS_MEMORY_LIMIT` from the job's completion port, kills the process, and
  reports "out of memory".
- **Mitigation policies** set at creation:
  - win32k system calls disabled, which is why `ari-sandbox` imports no `user32` or `gdi32`;
  - no child processes;
  - no image loads from remote or low-label files;
  - strict handle checks;
  - extension points disabled;
  - dynamic code prohibited. That forbids a JIT and loading AOT-compiled code, so wasm guests in
    `ari-sandbox` run on WAMR's interpreter. Their step budget then buys less work than in process.
- **Handles.** Only the pipes' handles are inherited.

**Linux.**

- **Start-up flags.** `PR_SET_PDEATHSIG(SIGKILL)`, set from the long-lived thread that started the
  child (4.2), and `PR_SET_NO_NEW_PRIVS`.
- **Namespaces, where unprivileged user namespaces really work:** new user, mount, PID, network,
  IPC and UTS namespaces. After its warm-up, the binary pivots into an empty tmpfs root.
  - Ubuntu 24.04's AppArmor restriction can let `unshare` succeed but strip the namespace's
    capabilities. So the shell tests that the namespace is usable, not that `unshare` returned 0.
  - These namespaces are the stronger layer, not the only one.
- **seccomp-bpf, always.**
  - The allow list:
    - read and write on its fds, and `recvmsg`/`sendmsg`;
    - memory, with no new executable mappings;
    - futexes;
    - threads, through `clone` with thread flags;
    - the clock;
    - `exit_group`.
  - `clone3` returns `ENOSYS`, so glibc falls back to the `clone` the filter can check.
  - Another architecture's calls (i386's and x32's on x86-64) end the process, so their compat
    calls are no way round it.
  - Nothing that opens a file or a socket, executes a program, forks a process, or traces or
    signals another process.
- **Landlock** (kernel 5.13 and later), where namespaces are not available: a ruleset that grants
  no file access.
- **Limits.**
  - `RLIMIT_DATA` at the memory cap plus the process's own measured base. It counts the heap and
    private mappings. `RLIMIT_AS` would not work, because allocators' address reservations make it
    useless.
  - `RLIMIT_NOFILE` 16.
  - `RLIMIT_CORE` and `RLIMIT_FSIZE` 0.

  An rlimit makes allocations fail rather than kill. A failed C++ allocation reaches
  ari-sandbox's `new_handler`, which writes a fixed line to its log and exits with a code of its
  own; the shell reports "out of memory (past its N MiB): an allocation failed". A C library's
  failed `malloc` (FFmpeg, ImageMagick) ends the process as that library handles it, usually by a
  signal, which the shell reports with no memory hint. The shell sets only the soft limit, which
  *Allow more* raises at run time (4.8), and leaves the hard limit: the seccomp filter refuses
  `setrlimit`, `prlimit64` with a new limit and every other architecture's calls, so the child
  cannot raise its soft limit, and the shell's check sees the filter before it sets the limit.
- **cgroup v2.** Where the shell can have systemd create a transient scope for it with
  `Delegate=yes` (a user session's systemd can), each sandbox process gets a child cgroup with
  `memory.max`, `memory.swap.max` 0, `pids.max` and `cpu.max`. The shell keeps no process of its
  own in that scope, as cgroup v2's "no internal processes" rule requires.
  - `memory.max` kills inside the cgroup, and the shell reads the kill from `memory.events`.
  - The shell can raise these limits at run time.

**macOS.**

- **The profile.** After its warm-up the sandbox process calls `sandbox_init` with a profile that
  denies files, the network, process creation and every Mach service it does not need. At the
  least this is the named `kSBXProfilePureComputation`.
  - The API is deprecated but works, and Chromium confines its renderers through the same
    mechanism.
  - File descriptors already open, the pipe among them, keep working.
- **Memory.** macOS does not enforce `RLIMIT_DATA` or `RLIMIT_AS` reliably. The shell reads the
  process's footprint (`proc_pid_rusage`, `ri_phys_footprint`) four times a second and kills it
  past its cap. Between two readings, a burst can overshoot by what the process can allocate in a
  quarter of a second.
- **Signing.** It is signed with the app, with the hardened runtime and no JIT entitlement.

**The BSDs.** libcvc ships there.

- OpenBSD: `pledge("stdio")`, and `unveil` with nothing.
- FreeBSD: Capsicum's `cap_enter()`.

Both apply after the warm-up. Neither is tested until a BSD CI leg runs SH17e's probes; until
then the badge says *not isolated* there. They are compiled into ari-sandbox, but the launcher
does not ask for them until a BSD CI job runs them (SH17e-5, 5.7). NetBSD and Haiku have no
equivalent.

**Where no OS confinement exists** (SH17-Q9): NetBSD, Haiku, an untested BSD, or a Linux with none
of user namespaces, seccomp or Landlock. The application runs in process under SH12, and its badge
says *not isolated*. A setting refuses such documents instead.

**Until SH17e confines it** (Joe, 2026-12-13): the badge comes before SH17e, not with it. An entry
whose sandbox process the OS does not confine says *not isolated* on its badge.
`SandboxProcess::confined()` answers that, and was false on every platform until SH17e. The shell
reads `confined()` each time one of its processes answers (its first, one opened again after Quit,
the one it moved out to, 4.14). `processes.own` stayed off by default (SH17-Q10) until SH17e-6,
whose default, `confined`, is on exactly where the platform confines the process (5.7). SH17e
makes `confined()` true on a platform once the confinement above is applied and checked before
`Hello`, and the badge goes there: Windows first (5.7).

**arigl-web** (SH17-Q15).

- **What the browser's sandbox covers.** It protects the user's machine, not the shell's other
  principals. libcvc is one wasm instance, so a reader's memory bug corrupts that one linear
  memory, nicotina's tokens included.
- **The browser's answer** is a Web Worker per sandboxed application, with its own wasm instance,
  and `postMessage` carrying the same `Frame` bytes. It is recorded here, not scheduled.
- **The shell doc's wording.** Its sentence that arigl-web "has the browser's sandbox around all of
  it already" should say what that sandbox covers.

### 4.8 Budgets, the memory cap, crashes and restarts

**Steps and time.**

- The sandbox process keeps SH1's frame account for its mount and charges it as the shell does now.
- Each frame, the shell sends `tick {frame, dt}` (`dt` since CV10 BK3b: the seconds a game there
  plays). On each tick the sandbox process starts a new frame on its accounts (`wake_awaiting`), so
  `(await)` and the per-frame budget behave as in process.
- The sandbox process does not wait for ticks to run: it pumps whenever input arrives (4.10).
- The shell never waits for it. Ticks it has not yet taken wake its programs once, as the latest
  would; a game there (CV10 BK3b) plays each one's `dt`, in order, before the programs it wakes.
- Because the sandbox process has its own CPU, a busy one cannot hold up the shell's frame at all.
  The budget now keeps the machine fair, and an OS CPU cap backs it: the job's rate control on
  Windows, `cpu.max` on Linux.

**The budget notice** ("FE Lab is using all the time it is allowed") comes from the account
readings the sandbox process returns with each tick's acknowledgement. The shell checks them
against the OS's own count of the process's CPU time.

**Memory.**

- **One cap, two sides.** SH12's cap (64 MiB by default for sandboxed principals,
  `ariadne.cpp:7394-7409`) applies to each side:
  - the sandbox process's own accounting parks programs when it reaches the cap, as today;
  - the OS limit (4.7) is set at the cap plus the process's measured base, and backs that
    accounting;
  - what the shell holds for the mount counts against the same cap (4.6), and past it the shell
    refuses more.

  So an application uses at most twice its cap, plus the sandbox process's base. SH17a measures
  the base. The documentation and *Permissions...* say so.
- ***Allow more* and *Permissions...*** change the OS limits at run time where the platform allows
  it: the job's limit, `memory.max`, the footprint watch. With rlimits alone, a cap above the hard
  limit restarts the application.

**Crashes.**

- **Seeing them.** The shell sees the process exit:
  - Windows: through the job's completion port;
  - Linux: through a pidfd, or `waitpid` on SIGCHLD;
  - macOS: through kqueue's `EVFILT_PROC`;

  or sees its pipe close.
- **What it does:**
  - marks the application `stopped`, with the reason: exit code, signal, "out of memory" or
    "killed";
  - keeps its windows showing the last state, greyed, refusing their actions;
  - posts *FE Lab stopped* to the feed. Its click opens the application's window, with Restart.
- **What it cleans up:**
  - calls in flight, dropped;
  - WebSockets and proxied requests, closed;
  - handles, released;
  - buffers waiting to be reassembled, dropped;
  - `front:` and the main view, released;
  - an open file picker, cancelled.

**Hangs.**

- If no tick has been acknowledged for 5 s while ticks were being sent, the shell posts *FE Lab
  is not responding*. Its click opens a window with Wait and Restart, as the budget notice opens
  its Budgets window (shell doc 4.11).
- A sandbox process that stops reading its pipe fills the shell's send queue (4 MiB) and is
  killed.

**Shutdown and SIGTERM.**

- A SIGTERM to the shell reaches each granted application's handlers as `signal` (SH7), so each
  can save.
- The shell waits up to 2 s for them, then kills what is left.

**Restart** starts a new sandbox process and reopens the mount from the shell's copy of its state,
as Restart does in process. No restart happens automatically (SH17-Q11).

### 4.9 Network, credentials, files and storage (SH17-Q5, SH17-Q6)

**Decided: the shell proxies** (SH17-Q5). The sandbox process holds no network, no credential
store, no end-to-end keys and no storage of its own.

- **Its network verbs are calls:** `http-get`, `http-request`, `fetch`, `ws-*`, `http-upload`,
  `net-*`, `oidc-*` and `e2ee-*`. The shell runs each one bound to the mount's principal, exactly
  as SH11 binds it in process (`net_host_access(app, scope)`).
- **Why.** If the sandbox process had a network of its own, the OS would have to let it open
  sockets, and the per-principal allowlist would be enforced inside a process an attacker controls.
  Proxied, a compromised sandbox process reaches only what its principal's allowlist allows, and
  the allowlist lives where it cannot be patched.
  - The allowlist is by origin. It does not stop an allowed name from resolving to a LAN address
    (section 3). That is SH11's to close, in process and out.
- **Credentials and keys** never enter the sandbox process. The shell uses its principal's own
  tokens (SH11) on its behalf.
- **Files are brokered reads** (SH17-Q6).
  - The shell reads a `data:` entry, a scene source, a picture or a video from the document's own
    files, through SH12's `sandbox_uri_refusal`, and sends the bytes.
  - A `remote:` document's files come from SH13's cache.
  - A file the user picked is read through its handle (4.5).
  - The sandbox process opens nothing, so the OS sandbox can forbid every open.
- **Persistent storage per principal** (the table in shell doc 4.12) stays in the shell, with its
  quota, and is reached by calls.
- **Cost.** A request makes one more hop, over a local pipe. Streaming responses (a WebSocket, a
  long download) travel as chunks, within the call gate's quantities.

### 4.10 The transport, its framing, and the latency budget (SH17-Q7, SH17-Q8)

**Decided: a new local transport, `state_transport_pipe`** (SH17-Q7), over the inherited pipes. It
carries the same protobuf `Frame` as gRPC and WS.

- **The pipe:** on POSIX, an `AF_UNIX` `socketpair`; on Windows, two anonymous pipes, one each
  way. Anonymous pipes have no name, so no other process can open them. A blocking reader thread
  serves each pipe. Closing a handle ends that thread's read with `ERROR_BROKEN_PIPE`.
- **Framing.** A 4-byte little-endian length, then the `Frame`'s bytes.
  - A frame larger than 4 MiB is refused and closes the pipe. The existing transports allow
    64 MiB (`state_transport_ipc.cpp:42`).
  - A `Frame` kind other than those listed below is refused and closes the pipe.
- **The frames it uses:**
  - `Hello`, with the version, the build id, the capabilities and the application id;
  - `Mutation`;
  - `Message`, for calls, replies, ticks and control, on reserved paths under the mount;
  - `ChunkRequest` and `ChunkResponse`, for buffers;
  - `SnapshotRequest` and `SnapshotResponse`, for the subtree on open;
  - `Ping` and `Pong`.
- **Gate and scope.** The shell's end installs the `mount_write_gate` and the read scope. Today
  only the gRPC and WS transports honour those.
- **Waking.** Neither side polls. Each side's loop wakes on input from its pipe, or on its
  scheduler's next timer. On Windows that timer is a high-resolution waitable timer, not a timed
  wait at the default 15.6 ms resolution. A `start` therefore runs as soon as it arrives, not at
  the next tick.

**Why not the others.**

- **gRPC or WS over loopback** each need three things the pipe does not: a listening socket that
  another local process could reach; a TCP stack, for which the sandbox process would need sockets;
  and tokens to tell the child from anyone else. The inherited pipe has no address.
- **`state_transport_ipc`** is POSIX-only, has its own envelope rather than `Frame`, and has no gate
  and no read scope (`state_transport_ipc.cpp:941-961`).
  - Extending it is the alternative.
  - The `Frame` wire is worth keeping, because a sandbox process on another host later (Stage M)
    can then use gRPC unchanged. WS could be used too once it implements `fetch_chunk`, which it
    lacks today (`state_transport_ws.h:250`; WS_STATE_TRANSPORT.md, Phase 2).
- **Shared memory** for video frames and large volumes, only if SH17d measures the pipe as too slow
  for the caps' worst case: frames at 1920×1080, 60 a second, about 500 MB/s of RGBA. Then each
  stream gets a ring in a section the shell creates and maps into the child (SH17-Q8).

**The latency budget for widget input.**

- **The requirement.** A click on a sandboxed application's button starts its action in the
  sandbox process. The action writes state, and the write comes back to the shell's copy. In
  process, the write is drawn in the next frame. Out of process, it must land before the next
  frame's drain, so it is still drawn in the next frame.
- **The transport's share.** With a trivial action, which writes one key, the transport's own
  round trip should be **at most 2 ms at the 99th percentile on a quiet machine**: 12% of a 60 Hz
  frame. That leaves the rest of the frame for the action's own run, as in process. The action's
  run time is the document's, and it counts as it does in process.
- **What is known:**
  - a loopback TCP write costs 16.5 µs (`ARIADNE_NET_ENGINE.md:359-361`);
  - an in-scheduler message round trip costs 23-95 µs, but 1.94-1.99 ms with 1000 parked
    bystanders (td 2.5);
  - Unix-socket transports are estimated at 5-20 µs (`DISTRIBUTED_STATE_ROADMAP.md:352-356`; not
    measured).

  Nothing measures a state transport's latency today. The bystander figure shows that the sandbox
  process's own scheduler can use the whole 2 ms by itself. That cost is the document's, as it is
  in process, and the bench measures the transport with a family of one.
- **How it is verified.**
  - SH17b adds a bench point, `sh17.roundtrip`: a call's round trip, and a click's trivial write,
    each at p50 and p99. It is run locally and recorded in the PR.
  - A frame-count test that CI does gate: with frames paced at 60 Hz, a click delivered in frame N
    has its write in the shell's copy by frame N+1. On a loaded runner it is allowed N+2, and the
    test records which.
- **Typing** into a field bound to a sandboxed key is drawn by the shell's widget at once. Only the
  program's reaction waits for the round trip.

### 4.11 Locks (SH17-Q12)

- **Inside the sandbox process**, locks are its own: its lock manager, over its replica's keys. A
  relative key resolves under the mount (`lock_intrinsics.cpp:155-175`), as today.
- **No lock crosses the pipe.** A shell program's `with-lock` on a key under an out-of-process
  mount would not exclude the sandbox process's holders. So the shell refuses it with a
  `PermissionError` that says why.
- **App-global (`/`) keys** are refused to a sandboxed program inside the sandbox process. In
  process, the fourth escape in section 3 needs the same fix.
- **Moving a running family out** (4.14). Lock holders and waiters are not moved.
  - A holder's section is short. So the move waits until the family holds no locks, trying again
    each frame for up to a second, then gives up and says why.
  - It never uses `release_locks` (locks 10.1). That would raise `LockError` ("lost") into the
    moved program, a change the application sees, whereas a later retry or a Restart loses
    nothing.

### 4.12 Terminal hosts and the browser

**`ari` (FTXUI, tvision).** SH17 works the same there.

- `ari-sandbox` needs no GL.
- A mount with a scene is refused on a host without `gl.scene` before any sandbox process starts
  (`app_runtime.cpp:1376-1388`).
- Pictures decoded in the sandbox process reach the terminal through `Backend::set_image`, as they
  do in process (`ftxui_backend.h:300`). Datasets decode there too (`ariadne.cpp:12738`).
- FFmpeg exists only in `ari-media` and `arigl` (`src/ari/CMakeLists.txt:54-56`). So the
  `ari-sandbox` beside `ari` has no player (4.2).
- The children's output goes to the shell's log, never to the terminal (4.2). A Ctrl-C reaches the
  shell alone.
- SH17c's and SH17d's tests include tmux runs of `shell.ari` on FTXUI and tvision, with a sandboxed
  application out of process (`src/ari/tests/shell_tmux_test.sh`):
  - the application works;
  - a child writing to its stderr leaves the screen intact;
  - a Ctrl-C closes the shell, and the shell closes the child.

**arigl-web:** see 4.7.

### 4.13 What a compromised sandbox process can still reach in the shell

SH17 narrows the shell's exposure to what it must parse or compute from the sandbox process, and to
what it already parses from the document. Each item is listed with its defence.

1. **The pipe:** the `Frame` protobuf and the framing. Length capped; only the listed kinds.
2. **State:** the write gate's checks, and the apply of the mutations it admits. Rates and memory
   are capped (4.5).
3. **Calls:** CBOR arguments. `decode_cbor` is strict, with a depth limit of 64 (`value_cbor.h`).
4. **Buffers:** headers through the validators of 4.6, then building VTK objects and textures from
   checked arrays.
5. **Host verbs:** the ones it may call, as SH12 already exposes them, within the call gate's
   quantities.
6. **Strings:** what it puts in state, which the shell's widgets draw.
7. **Procedural computation** on parameters it writes: L-systems, swarms, water, weather,
   vehicles, physics. Per-node caps (4.5).
8. **The read lane:** the document's reactive expressions, run on the shell's evaluator with a
   step budget. Its builtins are free of side effects, but include `time-now` and the state readers
   (`ariadne.cpp:862-867`). They keep evaluating over state the sandbox process writes, so a
   crafted value reaches `json-parse` or `collections.sort` in the shell (SH17-Q4).
9. **The document itself**, which the shell parses because it must draw the widget tree:
   - the YAML, by yaml-cpp, fuzzed by `fuzz_ari_yaml`;
   - the static scan behind the `requires:` check, which reads the DSL.

   SH17-Q3 keeps both in the shell. A canonical form read by a smaller parser is possible later.
10. **Fetching:** the `.aria` reader's inflate and checks (SH13). `fuzz_archive` does not yet reach
    `open_aria`'s own zip parser.

SH17b adds harnesses for items 1 to 4, as one target, `fuzz_sh17_pipe`:

- frames of every kind through the transport and the gate;
- CBOR through the call gate;
- buffers through the validators.

It takes the same smoke-pass form as the others.

### 4.14 Moving a running application out (SH17f)

This is the one place SH17 uses migration, and it needs section 6's codec commits. *Move to its own
process* is offered in an application's menu. The shell also uses it when SH17 is turned on while
sandboxed applications are running in process.

1. **The family** is the processes with the Runtime's owner whose scope is under the mount, found
   as `close_mount` finds them (`ariadne.cpp:7796-7806`).
2. **Freeze** them all, at a step boundary, under the document's group token. A ready process is
   paused. A parked process is frozen in its park (MC.3a): it stays parked, and is not woken until
   it is thawed.
3. **Check eligibility.**
   - Not eligible: an async call in flight, data work, a lock held or awaited, or an engine
     activation tied to the host thread.
   - Not eligible either: a family that shares an object with a process outside it, such as a
     value the shell posted to its channel. The isolation walk (MC.6) checks this.
   - Nor an application that plays a game (an `arena:` of its own or of a fragment it loads). The
     game is no program of the family and is not in the state, so the move would lose it. One that
     has not started (its levels still load) does not stop the move, and waits while the family is
     frozen: it starts where the application ends up.
   - Eligible: a process parked on a channel, a sleep or the frame. MC.3 carries its wait.

   If any of these fails, the shell thaws them all and tries again next frame. After a second it
   gives up and says why.
4. **Snapshot the family** with one `snapshot_family` (MC.6):
   - one walk with one `__envs__` table, so the scopes and values that forks share stay shared;
   - the pending messages on the family's channel keys;
   - the pids kept.
5. **Restore it in the sandbox process.**
   1. The shell starts the sandbox process and sends the snapshot as chunks, with the mount's
      state.
   2. The shell's offer carries the SHA-256 checksum of what it sends: the snapshot's parts and
      the manifest, each behind its length (`snapshot_digest`, `state_exec/snapshot_digest.h`).
      The sandbox process computes it again over what came, before it restores anything. On a
      mismatch it refuses the move (*checksum mismatch: sent sha256:…, got sha256:…*), and the
      shell thaws its copies.
   3. The sandbox process restores the family frozen, with the same pids. Those pids fall outside
      its own range (4.4), so they cannot collide, and its pid source carries on past them. Their
      natives come from environments its program host builds for each process (MC.7).
   4. It acknowledges.
6. **Finish, or roll back.**
   - On the acknowledgement, the shell kills its copies and routes the mount out of process. The
     sandbox process thaws the family.
   - On a refusal, or no acknowledgement within 5 s, the shell kills the sandbox process and thaws
     its own copies.

   The family never runs on both sides at once. This is td 4.20's rule, applied to a whole family.

### 4.15 Moving a running application to another ari (SH17h)

4.14 moves an application into a process the shell starts. SH17h moves it into another `ari` that
is already running: on the same machine, on another one, or in a browser page. The family, its
freeze, its eligibility and its snapshot are 4.14's. What differs is where it goes, who may send
it, and that the target opens the document itself.

1. **The link.** The two ari exchange frames, each the CBOR of a map behind its length
   (`ari_move.h`). There are two links:
   - a TCP port: the target listens (`--accept-moves 127.0.0.1:7781`), and the source dials it
     (`--move-to 127.0.0.1:7781`). Native only: a browser page cannot listen.
   - the relay: both join one with `--relay`. The target publishes the name it accepts moves as
     in its participant subtree (`ari.moves`); the source finds the participant by that name and
     opens two relay byte streams (`room_streams.h`; tags `ari.move` and `ari.move.back`, which
     programs cannot use). This is how a browser page moves an application, either way.
2. **The proof.** Accepting a move runs another process's program here, so it is off unless
   `--accept-moves` is given, and that needs a way to prove the sender. The target sends a
   32-byte random challenge. The sender answers with either or both of:
   - an HMAC-SHA256 of the challenge and both names, keyed by a shared token
     (`--move-token FILE`). The token never crosses the link.
   - an Ed25519 signature of the same, by a key the target trusts (`--move-key SPEC` on the
     sender, `--move-trust KEY|FILE` on the target). `ari move-key` prints the public key.

   A proof that checks neither way is refused before anything is sent. The token file a target
   makes is the user's alone from the moment it exists, and either ari refuses a token or key file
   that other users may read. For testing, `--move-insecure` on both lets a move go with no proof
   (the target's `how` is `insecure`, and no seal is asked for); a target without it refuses one.
3. **The offer.** The source freezes and snapshots as 4.14 does. It sends the document's URI, its
   entry (args, argv, grants), the subtree's state, the family, and a manifest saying what each
   member is (the resident, an action, a child) and its scope. It sends the SHA-256 checksum of
   all of it first, then the bytes in parts of at most 1 MiB, 64 MiB in all. The checksum is
   sealed to the proof: an HMAC by the token, or a signature by the key, over the challenge, both
   names and the checksum. Without the seal, one on the way could change the bytes and send the
   checksum of what it changed.
4. **The target's check.** The target computes the checksum again over what came. On a mismatch,
   or a seal that does not check, it refuses the move and restores nothing; the source thaws its
   family, which runs on there.
   Otherwise it opens the document from the same URI in its own shell slot, under an entry of its
   own (the same id when free), with the moved state in place and its `init:` marked as run.
   - Its principal is what the target decides from the URI. A `file:` or `remote:` document stays
     sandboxed, and holds no more than the target's slot grants. The source's catalog flag does
     not cross.
   - The target refuses a document whose `on_tick:` or `functions:` differ from what the source
     ran: the moved resident would run another program.
   - It restores the family with new pids (`family_pids::remap`), and answers with the pid map.
5. **Finish, or roll back.**
   - On the answer, the source kills its copies, sends the messages that came on the family's
     keys since the snapshot, and sends a thaw. A program the source started there (an action)
     ends at the source saying it moved. A `(kill pid)` at the source for an old pid goes on to
     the target, by its new pid. The application's entry and state at the source go.
   - On a refusal, a closed link, or no answer within 15 s, the source thaws its family.

   The family never runs on both sides at once.
6. **The whole document.** `(document-move)`, or the document's own menu item, moves the
   document at the top of the source into the target's shell as an application. Its key, pointer
   and signal residents stay at the source, which quits once the target says it runs it. Its
   `argv` crosses as the entry's argv; what the source mirrored under `ariadne.` does not. A game
   anywhere in the document (4.14, step 3) holds it back.

The source starts a move from the application's menu (*Move to ari at ADDR*, when it was started
with `--move-to`), or with `(app-move AS [TO])` from the shell's programs.

## 5. Phases

Each phase is one PR with its tests. The shell's `ari` path is tested in every phase that touches
programs or drawing, as section 1 of the shell doc requires.

| Phase | Content | Tests |
|---|---|---|
| SH17a | `ari-sandbox` and its launcher: the session, the inherited pipes, the stdio log pipe, the warm-up, `Hello` with capabilities, ping, `close`, kill; exit and hang detection; the job object or process group (no confinement yet); the pid ranges; the limit of 16 processes; the shell's setting *Run sandboxed documents in their own process*, off. On Windows, `shell32`, SDL3 and ImageMagick delay-loaded or split out of what `ari-sandbox` links, with the CI import check | starts and answers; on Windows, the import check finds no `user32` or `gdi32`; a build-id mismatch is refused; the child is killed when the shell exits, on each platform, and after the starting thread ends; a crash posts *stopped* with its reason and the shell runs on; a start-up crash stops the application and never opens it in process; a sandbox process that stops reading is killed; a 17th sandboxed application is refused; the idle process's memory is measured and recorded |
| SH17b | `state_transport_pipe` on the `Frame` wire; the replicating shard; the `mount_write_gate` with links, types, owners, HLC stamping, rates and the memory cap; the read scope and the holes' values; the subtree's snapshot on open; `fuzz_sh17_pipe`; the bench point `sh17.roundtrip`; the frame-count latency test. Needs SH17-Q14's escape fixes merged | writes under the mount cross both ways; each is refused and counted: a write outside the mount, one through a link to outside, one to a shell-owned key, a delegation, an unlisted `type_name`, an oversize frame, an oversize value, a write past the memory cap; a refused write outside the mount gets no value back; a far-future HLC is restamped; a write through a granted read-write hole lands, and one through a read-only hole does not; a hole's target change reaches the child; the backlog limit stops the application; a reopened mount's state arrives, with no key from outside the mount; every unlisted `Frame` kind closes the pipe; the transport passes the suite the gRPC and WS transports pass (`state_transport_*_test`); the fuzz smoke pass; the click's write by frame N+1; the bench is recorded |
| SH17c | Programs in the sandbox process: the program host factored out of `Runtime::Impl`; `define` and `start` (init with windows held as *starting*, the resident, actions, and every other started program by the rule of 4.3); spawned and forked children; host verbs as calls through the call gate, with its quantities; the `has?` table; handles and file capabilities; notifications; ticks and the accounts; pushed `ps` rows and `kill`; signals and shutdown; Quit kills spawned children | every SH12 refusal in `ariadne_sandbox_test` holds out of process, with the same text; each of 4.3's differences, as stated there; a granted verb works, and a withdrawn one refuses at its next call; each quantity of the call gate refuses its excess; `(ps)` is confined and merged; a busy loop leaves the shell's frame time unchanged and posts the notice; Kill from `processes.ari`; hot reload sends a new `define` and keeps an unchanged resident; Restart; SIGTERM reaches a handler, then the child is killed after 2 s; the tmux runs on FTXUI and tvision; `init:`'s windows are held, then shown; a request.open with no input before it is dropped |
| SH17d | Readers in the sandbox process, each reading from memory (OFF, RawIV, MRC, Assimp's embedded textures, scene sources and SDF meshes made to take bytes): data entries, routed pictures and players (decode there, present here, sound as PCM), rasters and streams as pictures, scene sources (the `realize_scene` split), mesh_lab, SceneWorld meshes, the decode-only process for icons; brokered file reads and proxied fetches; the validators and caps of 4.6, each against the memory cap; the write gate's buffer codecs (4.5's Type rule, staged in SH17b: SH17b's gate refuses every `set_data`; SH17d admits each codec with its validator, `MountWriteGate::set_codecs`, 5.2); procedural nodes' parameter caps; the mount's memory counting its buffers; shared memory only if measured | each format is decoded out of process and drawn as in process (the SH3 and SH12 goldens); a video plays in sync with its sound; each is refused, by name: a malformed buffer header, an index out of range, an oversize image, a buffer codec's `set_data` whose header claims more than its bytes hold (refused before any allocation), a buffer past the remaining memory cap, a procedural parameter past its cap; a crash injected in a decoder (a test-only format) stops only that application; the memory cap counts a loaded volume; SH1's shipped-examples check passes with SH17 on; `ari` shows a picture |
| SH17e | The OS sandbox: the Windows token, job and mitigations; Linux seccomp, namespaces or Landlock, rlimits and the delegated cgroup; the macOS profile and footprint watch; OpenBSD and FreeBSD, untested until a BSD leg exists; the confinement check before `Hello`, which makes `SandboxProcess::confined()` true there and takes off the *not isolated* badge that every entry with a process of its own has until then (4.7); the refusal setting; then the setting on by default where confinement exists. Needs SH17d, so that the readers run under confinement before it is on by default | a test-only probe build of `ari-sandbox` (`CVC_SH17_PROBES`) tries each of these from inside: open a file, connect a socket, start a process, allocate past the cap, open another process, read the clipboard, map executable memory. Each is denied or kills the process. CI legs: Windows; macOS; Linux on the namespace path; Linux with seccomp and Landlock alone (Ubuntu 24.04's AppArmor default). SH17c's and SH17d's suites run again under confinement |
| SH17f | Moving a running application out (4.14), on section 6's commits | a family moved mid-run ends as an unmoved one does (results, step counts); scopes that forks share stay shared; parked receivers get their messages; a move is refused while a call is in flight, a lock is held, or an object is shared with the shell, then made once it is free; a failure leaves the in-process family running |
| SH17g | The golden: `shell_remote_golden` (SH15) run with SH17 on | its own checks, and: the remote document's process is confined (the probes are refused); killing it leaves the feed and nicotina's stand-in running |
| SH17h | Moving a running application, or the whole document, to another ari (4.15): the link (a TCP port, or the relay's streams, which a browser page uses), the proof (a token's HMAC, a trusted Ed25519 key), the checksum, the adoption in the target's shell slot | an application moved mid-run ends there as an unmoved one does (result, step count), nothing of it left at the source; its resident ticks on there, its `init:` not run again; a checksum mismatch is refused and it runs on at the source; a wrong token, an untrusted key, a target that does not accept moves, and no answer each leave it running at the source; a `file:` document stays sandboxed there; the whole document moves and the source quits; through a relay between two `ari` processes; moves are off by default |

**Order.**

- SH17a, SH17b, SH17c and SH17d go in that order. SH17b also needs SH17-Q14's escape fixes.
- SH17e needs SH17d.
- SH17f needs SH17c and section 6's MC.0 to MC.8.
- SH17g needs SH15 and SH17e.
- SH17h needs SH17f.

SH17 as a whole stays off the golden's critical path (decision 13).

**Files.** The program host (SH17c) is factored out of `ariadne.cpp`, which the shell sessions edit
in every phase. Threaded Stage 3's Ariadne half (`ariadne.exec.parallel_actions`, td 4.15) edits
the same functions. So SH17c starts from a master on which no open PR still edits `open_mount`,
`make_action_context`, `finish_context`, `sandbox_env`, `spawn_child` or `submit_action`. The
scene-source split (SH17d) edits `scene_realize.cpp` and `AriRuntime.cpp`, which SH3, SH4, SH5 and
SH6 own, with the same rule.

**Size.** These are engineer-day estimates, for ordering and comparing the phases, not a calendar:

| Phase | Engineer-days |
|---|---|
| SH17a | 8-10 (the Windows link work included) |
| SH17b | 8-10 |
| SH17c | 14-18 |
| SH17d | 18-24 (the readers from memory included) |
| SH17e | 12-18 (three platforms, each with CI probes) |
| SH17f | 5-7, after section 6 |
| SH17g | 2-3 |
| SH17h | 5-7 |

### 5.1 As built in SH17a

**Where it is.**

- The launcher is `cvc::ariadne::SandboxLauncher` and `SandboxProcess`
  (`inc/cvc/ariadne/sandbox_process.h`, `src/cvc/ariadne/sandbox_process.cpp`). The Runtime owns
  one launcher per shell, made at the first process, and no state is static.
- The binary is `src/ari-sandbox`, built and installed with libcvc. `ari-sandbox-test` is the same
  program with the tests' hooks: a crash at start or on request, another build id, no Hello, a pipe
  it stops reading.
- The shell's setting is the `mounts:` slot's `processes: { bind, own, max }`. `shell.ari` binds it
  to `shell.settings.processes.own` (*Run sandboxed documents in their own process*, off) and
  `.max` (16). SH16 keeps both with the rest of `shell.settings`. ARIADNE.md section 6.8 documents
  it.
- **The seam.** `reconcile_mounts_once` calls `open_or_start` where it called `open_mount`. For a
  top-level `file:` or `remote:` document with `own` on, `open_or_start` starts the process and
  holds the entry as `starting` until Hello, then calls `open_mount` unchanged. A process that
  stops first stops the entry, and `open_mount` is never called (4.1).
  - `watch_sandboxes`, called each frame from `reconcile_mounts`, applies 4.8: a crash stops the
    application as Quit does, with the entry `stopped` and the reason in `error`, and a notice
    whose click opens it again. A Quit, a Restart or a reopen starts another process, and the
    application stays quit until that process answers. A process that answers no ping for 5 s
    posts *not responding*.
  - `quit_app` closes the process. `~Impl` destroys the launcher before `kill_and_reap`.
  - `publish_mount_status` adds the `starting` and `stopped` statuses.
  - `open_mount`, `make_action_context`, `finish_context`, `sandbox_env`, `spawn_child` and
    `submit_action` are untouched.
- The document's programs still run in the shell's process. So in SH17a the process buys the
  application's lifecycle (start, Hello, ping, close, crash and hang detection, the limit), not
  isolation.

**The wire: a deviation from 4.10, agreed with the coordinating session.** 4.10 says the pipe
carries the state transport's protobuf `Frame`. The generated `Frame` messages are compiled only
with `CVC_ENABLE_GRPC` or `CVC_ENABLE_WS`, and both are off by default. So SH17a keeps 4.10's
framing but puts CBOR bodies in it, which adds no protobuf requirement. The wire has two layers:

- **The framing** (`frame_sandbox_body`, `take_sandbox_bodies`): a 4-byte little-endian length,
  then the body. A length over 4 MiB kills the process, refused from the length alone.
- **The body codec** (`encode_sandbox_body`, `decode_sandbox_body`): one CBOR map
  (`value_cbor.h`), decoded strictly, with `decode_cbor`'s depth limit, one item and no trailing
  bytes. Its `"k"` names the kind. A body that is not CBOR, not a map, or a map with no kind kills
  the process, named.
- **The kinds the shell takes** from the child, matching 4.10's `Hello` field for field:
  - `hello`: `protocol` (4.10's version, 1), `build` (the build id), `caps` (the capabilities) and
    `app` (the application id), plus `pid_base` and `warm_pid`, the pid its warm-up drew;
  - `ping` and `pong`, each with a `seq`. The shell answers the child's own ping;
  - `close`, the child leaving.

  Any other kind, or one of these before Hello, kills the process as 4.10 does for an unlisted
  `Frame` kind. `AriSandbox.AnUnlistedKindOrABodyThatIsNotAMapClosesThePipe` tests it.

**SH17b settles the wire.** Joe decided it on 2026-12-01, in the coordinating session: "Keep Frame,
need protobuf". SH17-Q7 stands: the pipe carries the protobuf `Frame`, and SH17 requires protobuf.
SH17b replaces the CBOR bodies with `Frame` (state, `Hello`, `Ping` and `Pong`) behind the same body
codec, keeping the framing, the launcher and what the tests assert. It also gates the build:
ari-sandbox and `state_transport_pipe` build only where protobuf is found. A build without it runs
sandboxed documents in process, badged *not isolated* (SH17-Q9's fallback). SH17a adds no such
gate.

**The build id** is libcvc's version, the commit it was configured at and the compiler, for
example `4.0.12+ed10031b9a3c.MSVC-19.44.35207.1`. It is generated into `cvc/ariadne/sandbox_build.h`,
which only the launcher and ari-sandbox include. ari-sandbox sends the id built into it, so an
ari-sandbox from another build is refused even when it loads this build's libcvc.

**Starting it** (4.2). The launcher's own thread starts every process and watches them all. Each
process has three threads of its own: its reader, its writer and its log.

- **Windows:**
  - two anonymous pipes and a log pipe, handed over by `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`, with
    stdin from `NUL`;
  - `CREATE_SUSPENDED`, `CREATE_NEW_PROCESS_GROUP` and `DETACHED_PROCESS` (5.7), then assigned to a
    job object of its own, then resumed;
  - the job kills on close and on an unhandled exception;
  - the environment is `SystemRoot` and `PATH`. `PATH` is a deviation from 4.2's "empty except
    `SystemRoot`": libcvc's dependencies are found on it when they are not beside the binary (a
    build tree, a cvcpkg prefix). SH17e's lowered token revisits this.
- **POSIX:**
  - a `socketpair` as fd 3, the log pipe as fds 1 and 2, `/dev/null` as fd 0, every other fd
    closed;
  - `setsid`, and on Linux `PR_SET_PDEATHSIG(SIGKILL)` with the parent checked after it;
  - the environment is empty, but for a `LD_LIBRARY_PATH` or `DYLD_LIBRARY_PATH` the shell has.
- The working directory is an empty directory the launcher makes, and removes when it is
  destroyed.
- **The warm-up:** the C locale, the time zone, and the evaluator run once with its pids drawn from
  its range.

**Its end** (4.8).

- **Seeing an exit.** On Windows, the launcher waits on the process handles, rather than the job's
  completion port. On POSIX it calls `waitpid` on the child's own pid, woken by the pipe's end of
  file. A child that closes its pipe and lives on is killed a second later.
- **The reasons** a process stops with:
  - `it exited (code N)`;
  - `it crashed (0xC0000005, access violation)`, or `it crashed (signal 11, SIGSEGV)`;
  - `it was killed (signal 9, SIGKILL)`;
  - `killed: it did not start (no Hello in 15 s)`;
  - `killed: it stopped reading its pipe (more than 4 MiB waiting)`;
  - `ari-sandbox is from another build`;
  - `closed`, or `closed (killed after 500 ms)`;
  - `ari-sandbox was not found next to the libcvc library`.
- **Dying with the shell.** On Windows, the job's kill on close. On Linux, `PR_SET_PDEATHSIG`. On
  macOS and the BSDs, the child exits at its pipe's end of file. 4.2's record of the children's
  pids, killed at the next start, defends against a compromised child that ignores that end of
  file. SH17e-4 built it for macOS (5.7).

**The Windows link work** (4.2, 4.7).

- **Delay-loaded.** libcvc delay-loads every DLL through which it reaches `user32` or `gdi32`, so
  ari-sandbox loads neither. `src/cvc/CMakeLists.txt` reads each DLL's name from its import
  library (`lib /LIST`). On this box the list is `user32`, `shell32` and `ole32`, OpenSSL's
  `libssl` and `libcrypto`, `libcurl`, and ImageMagick's `Magick++` and `MagickCore`. Each is used
  on demand only: the clipboard, the save folders, `open-url`, the network, and ImageMagick's
  formats.
- **SDL3.** ari-sandbox links no cvcMedia, so it links no SDL3. The FFmpeg variant SH17d adds
  beside `ari-media` and `arigl` must delay-load SDL3 or keep it out.
- **The check.** `AriSandbox.OnWindowsItImportsNoUser32OrGdi32` (in
  `ariadne_sandbox_process_test`, run by every Windows CI job's ctest) looks at two things:
  - ari-sandbox's static import closure, resolved as the loader resolves it. Neither DLL, nor
    `win32u` or their API sets, is in it;
  - the modules loaded in a running ari-sandbox once it has answered. Neither is among them.
- So SH17e can turn win32k lockdown on.

**The idle process's memory** (4.8), read once the process has answered:

| Platform | What is read | Private memory |
|---|---|---|
| Windows 11, MSVC Release | `PrivateUsage` | 3.0 MiB |
| Linux | `Private_Clean` + `Private_Dirty` (`smaps_rollup`); in its namespaces (SH17e-2), `RssAnon` (5.7) | from CI: `AriSandbox.TheIdleProcesssMemoryIsMeasured` |
| macOS | `ri_phys_footprint` | from CI: the same test |

The DLLs' and shared libraries' shared pages are not counted. An application's worst case is
therefore twice its cap plus this base.

### 5.2 As built in SH17b

**Where it is.**

- The transport is `cvc::state_transport_pipe` (`inc/cvc/state/state_transport_pipe.h`,
  `src/cvc/state/state_transport_pipe.cpp`). It does not own the pipe: its owner feeds it what the
  pipe's reader reads and gives it a function that queues framed bytes for the writer. On the
  shell's side that is SandboxProcess's reader and send queue; in ari-sandbox, its read loop.
- The write gate is `cvc::ariadne::MountWriteGate` (`inc/cvc/ariadne/mount_write_gate.h`), a
  `state_inbound_gate` as `room_write_gate` is.
- The shell's side of an application's state is `cvc::ariadne::SandboxReplica`
  (`inc/cvc/ariadne/sandbox_replica.h`): the shard, the gate, the held queue, the snapshot, the
  holes and the answers. The Runtime keeps one per running out-of-process application
  (`MountSlot::replica`; `sync_replica`, `apply_sandboxes`, `pump_sandboxes`;
  `Runtime::sandbox_replica(scope)`).
- In ari-sandbox, `open {root}` makes the replica: a `cvc::app` of its own and an ordinary shard
  rooted at the same path.
- The fuzz target is `fuzz_sh17_pipe`, with its ctest smoke pass. The tests are
  `state_transport_pipe_test` and `ariadne_sandbox_replica_test`, beside SH17a's
  `ariadne_sandbox_process_test`; the fallback's is in `ariadne_sandbox_test`.

**The build gate** (Joe, 2026-12-01: "Keep Frame, need protobuf"). `CVC_SANDBOX_PROCESSES` (on by
default) generates the `Frame` messages whenever protobuf is found, not only with `CVC_ENABLE_GRPC`
or `CVC_ENABLE_WS`, and then builds `state_transport_pipe`, ari-sandbox, their tests and the fuzz
target (`CVC_SANDBOX_PROCESSES_ENABLED`). Why this gate:

- One proto and one codec serve all three transports, and the gRPC and WebSocket options keep
  requiring protobuf as before. A separate option to turn the messages on would only add a way to
  build the shell without isolation by mistake.
- Found is not enough. A protobuf built by a newer compiler than the one building libcvc is found
  and then fails to link libcvc: this box's `.deps\libcvc` holds protobuf 28.3 built by a newer
  MSVC (`__std_rotate`, `memswap<16>` unresolved). So the gate links a small program against it
  first (`CVC_PROTOBUF_LINKS`: RepeatedField's swap and the text format, as the generated messages
  use them), in the build's own configuration (try_compile's default, Debug, never links a
  Release protobuf on MSVC). A protobuf that fails it leaves sandbox processes off and says why.
- A build without them (no protobuf, a protobuf that does not link, or the option off) runs a
  sandboxed document whose slot asks for its own process in the shell's process, under SH12, its
  entry's `badge` *not isolated* (SH17-Q9's fallback). `SandboxOptions::available` is that
  build's answer; a test sets it off to take the same path
  (`AriadneSandbox.WithoutSandboxProcessesItRunsHereBadgedNotIsolated`).
- The release SDKs ship protobuf and abseil from 4.0.13 on (`.github/scripts/sdk-bundle-deps.sh`).
  v4.0.12's left them out as gRPC's alone, so its shared libcvc did not load on Linux or macOS,
  where cvcpkg builds them shared (the Release run's closure check). On Windows they are static
  libraries inside `cvc.dll`. A static libcvc's `cvcConfig.cmake` looks for protobuf's own package
  config first, whose target brings abseil; CMake's FindProtobuf module would leave abseil off the
  consumer's link line.

**The wire.** SH17a's framing (a 4-byte little-endian length, at most 4 MiB) with a protobuf
`Frame` in it.

- `Hello` gains `SandboxHello sandbox = 6`: the protocol, the build id, the capabilities, the
  application, the pid range and the warm-up's pid, SH17a's fields one for one. Absent on gRPC and
  WS, where it is an unknown field to an older peer.
- The shell speaks first: its Hello is queued before the process starts, so it is the first frame
  the child reads. The child's Hello must name `sandbox_<slot>` in cluster `sandbox`; the shell's
  is `shell`.
- `Ping` and `Pong` both ways, as gRPC and WS use them (a round trip, the answerer's wall clock).
- **Control messages** (a deviation in the detail, not the decision). 4.10 puts control on
  "reserved paths under the mount". The link's own control (close, `open {root}`, the replies,
  the tests' hooks) comes before any mount is open and outlives one (Quit, Restart), so it rides
  `Message` frames on the pipe's own paths, `@sandbox.<kind>`, each with one CBOR map whose `"k"`
  names it, decoded strictly. The shell takes `close` and `reply`; any other kind, or a payload
  that is not such a map, closes the pipe. SH17c's calls, replies and ticks can go under the mount
  or there; SH17c decides.
- **The frames taken**: Hello (once, first), Ping, Pong, Mutation, Message, SnapshotRequest,
  SnapshotResponse, ChunkRequest, ChunkResponse. Heartbeat, MediaFrame, DeviceProof,
  PoseSnapshot, a Frame with no kind or one this build does not know (it parses as none), a body
  that is not a Frame, a frame before Hello and a second Hello each close the pipe, named:
  "killed: it sent a frame the pipe does not take (heartbeat)".

**The transport.** Beside what gRPC and WS offer (publish, messages, push and requested snapshots,
chunks by digest, link reports, the read scope, the inbound gate), it has what the shell needs:

- `set_hold_inbound(n)`: what the gate admits waits instead of being applied on the reader's
  thread; `take_inbound(max)` hands it to the shell's thread. One past `n` closes the pipe.
- `set_on_refused`: each refused mutation or message, with why, for the shell to count and answer.
- The gate and the read scope may be set after the peer's Hello (the shell installs them as the
  mount opens): the peer's id is bound, and its scope asked for, at once.
- `encode_state_pipe_frame` / `decode_state_pipe_frame`: frames without protobuf in the caller,
  for the tests and the fuzz target.

**The replica** (4.5 part 1).

- One `state_cluster_shard` per process, rooted at the mount's subtree. Its adapter is attached
  directly, so it never becomes the app's default shard (`cvc::state::sendMessage` keeps its own).
- **On open**: `open {root}`, then the subtree as one pushed snapshot. It follows no link: a
  settings hole crosses as its value under its own path, nothing under a hole crosses, and a link
  that is not a hole crosses as the node's own value.
- **Out of the shell**, at the drain's end (`Runtime::drain_end`, after the frame's pump): the
  shard's journal (the shell's writes under the mount, but none under a hole), then each hole's
  value whenever its target's revision moved.
- **Into the shell**, at the drain's start (`Runtime::drain_begin`): at most 2000 admitted writes,
  each checked again against the tree (links, memory), then stamped with the shell's own HLC time
  and sequence and applied through the shard. A child's own SnapshotRequest is answered with
  nothing (the tree is read on the shell's thread only), and a snapshot it pushes is never applied.
- **Refusals**: counted by reason, the first posted once (*&lt;name&gt;: it was refused &lt;why&gt;
  (&lt;key&gt;)*). One under the mount is answered on the shell's thread: a value with the key's
  value as the shell has it (a hole's: its target's), a reset or delete with the subtree as a
  snapshot, a key the shell lacks with an untimed delete. One outside the mount, or on a path that
  is not canonical, gets nothing.
- **Holes**: the Runtime gives the replica `settings_holes_` each frame, as
  `<sub>.host.settings.<name>` with its target and whether it is planted read-write.

**The gate as built** (4.5's list, with what the code asked for).

- **Path**: at or below the mount's root, canonical, at most 16 segments and 512 bytes below the
  root (counted below it, so a deeply nested mount's keys are bounded alike).
- **Operation**: a value, data, a touch, a reset or a delete. Refused: delegations and revocations,
  read-only and hidden flags, and also comments and properties. No program writes those (the DSL
  has no verb for either), and SH12's weight (`sandbox_state_bytes`) counts neither, so admitting
  them would let a child grow the shell's copy past its memory cap. A reset or delete of the root
  itself is refused.
- **Size**: the value, its type name and an inline payload together at most 1 MiB.
- **Type: 4.5's rule is staged** (agreed with the coordinating session, 2026-12-04). A value's
  `type_name` is one of the plain types `cvc::app` registers ("", `std::string`, `bool`, `int`,
  `double`, `int64`, ...). Data only in a listed buffer codec, and in SH17b the list is empty, so
  every `set_data` is refused by name ("data of type 'cvc.volume.v1'") and counted. The reason is
  on master: `decode_geometry` (`src/cvc/state/state_volume_codec.cpp`) calls `pts.resize(np)`, and
  the same for the normals, colours, triangles and quads, before it checks the counts against the
  bytes. Admitting `cvc.geometry.v1` or `cvc.volume.v1` before a validator would let a forged
  header allocate in the shell. **The buffer codecs arrive in SH17d**, each added to the list
  (`MountWriteGate::set_codecs`) in the same commit as the validator that checks its header
  against the bytes before anything is allocated (4.6). The SH17d row in section 5 says so.
  (They did, in SH17d-1: 5.5.)
- **Owner**: `tree`, `ariadne`, `args`, `argv`; while a world runs (in SH17b: the mount carries a
  scene or a world block) `scene.world`, `physics`, `vehicles`, `entities`, `spawns`; a reset or
  delete that would take one of these with it. `viewers.main.camera.*` is admitted.
- **Holes**: a value on a hole planted read-write goes through it to its target, as in process; on
  a read-only hole it is refused; anything else on a hole, anything below one, and a reset or
  delete over one is refused.
- **Links**, against the tree as the write is applied: a write below a link node is refused; a
  value on one is taken only when the link is writable and transparent and leads inside the mount,
  or it is a hole planted read-write; a reset or delete over a link to outside the mount is
  refused. With SH17-Q14's fixes (#1669) no sandboxed document plants a `/` link, seed or bind, and
  the gate refuses the same out of process.
- **Memory**: the mount's weight (SH12's) once a batch, plus each write's share (`added_bytes`);
  a write that would pass the cap is refused.
- **Origin**: the transport binds the child's Hello id; a mutation or message naming another
  origin is refused.

**Measured** (Windows 11, MSVC Release, on 2026-12-04; `CVC_SH17_BENCH=1
ariadne_sandbox_replica_test --gtest_filter=*Sh17RoundtripBench`, three runs, 2000 each after 50
to warm up). The machine was not quiet: another session was compiling, with the CPU at 100%. Each
cell gives the three runs' range:

| `sh17.roundtrip` | p50 | p99 | max |
|---|---|---|---|
| a call's round trip (a control message and its reply) | 64-72 µs | 142-188 µs | 0.26-1.21 ms |
| a click's trivial write (pump, the child's reaction, the gate, apply) | 84-90 µs | 212-235 µs | 0.91-1.24 ms |

So the transport's share is about a tenth of 4.10's budget of 2 ms at p99, under load. The bench
fails if a click's write passes 2 ms at p99.

The frame-count test (`Shell.AClicksWriteIsInTheShellsCopyByTheNextFrame`, frames paced at 60 Hz,
20 clicks) had every click's write in the shell's copy by frame N+1 locally; CI allows N+2 and the
test prints and records which. 4.5's numbers stay as proposed: 2000 writes a frame and a backlog of
10,000 (`Shell.TheBacklogLimitStopsTheApplication`).

**Left for later, found here.**

- Protobuf logs a line to stderr for a string field with invalid UTF-8 as it parses one; the frame
  then closes the pipe. On a terminal host that line reaches the screen, once per such frame. gRPC
  and WS have the same. Carrying the pipe's strings as `bytes`, or routing absl's log to the
  shell's, would end it.
- A value under the mount larger than a frame (4 MiB) is not sent, and counted
  (`frames_unsent`): the replica lacks it. SH17d's chunks carry large buffers.
- Links inside the mount (a nested `load:`'s holes) cross as their nodes' own values. SH17c, whose
  programs read through them, reproduces them in the child. (Built after SH17c: 5.4.)
- The `Frame` codec is now in three files (gRPC, WS, the pipe), byte for byte. Extracting it is
  the WS plan's step 1.

### 5.3 As built in SH17c

SH17c is three PRs, each reviewable alone and each leaving the shell working:

1. **SH17c-1, the program host.** No behaviour changes. 4.3's program host is factored out of
   `Runtime::Impl`, so that ari-sandbox can build programs the way the Runtime does.
2. **SH17c-2, programs in the sandbox process.** `define` and `start` (init with the windows held
   as *starting*, the resident, actions and every other started program, by 4.3's rule), ticks
   and the accounts, host verbs as calls through the call gate with its quantities, the `has?`
   table, notifications, pushed `ps` rows and `kill`.
3. **SH17c-3, the rest of the row.** Handles and file capabilities (SDK-4's file dialogs and
   `data-open` among them), SH14's one-second rule, signals and shutdown, Quit killing spawned
   children, hot reload and Restart, the tmux runs on FTXUI and tvision, and SH17b's leftover:
   links inside the mount reproduced in the child.

**SH17c-1: the program host.**

- It is `cvc::ariadne::ProgramHost` (`inc/cvc/ariadne/program_host.h`,
  `src/cvc/ariadne/program_host.cpp`). It needs an app, the prefix its owner's programs run at, the
  owner tag, a channel policy and a resource scope (`document_scope`), and two hooks:
  - `fill` binds what the host gives a program after the intrinsics. The Runtime binds its
    providers, the document's own intrinsics and its host verbs; ari-sandbox will bind its calls
    to the shell;
  - `has` answers `has?`.
- What moved into it, unchanged:
  - `make_context`, from `make_action_context`'s body: the context, its chroot, channel policy,
    resource scope, lock default, notify scope, frame account and grant tokens;
  - `finish`, from `finish_context`: the intrinsics, the hook, the sandbox, `has?`;
  - `confine`, from `sandbox_env`: SH12's whole sandbox (verbs, process verbs, the spawn cap, no
    `spawn-isolated`, the channel policy), with `core_names`;
  - `spawn_child`'s body: a child's context made from its parent's;
  - `ProgramContext` (the Runtime's `ActionContext`), `NotifyScope` and `bind_has`.
- `Runtime::Impl` keeps its four functions with the same signatures, as wrappers. They still
  choose the group and record children where they always did (`ensure_placement`, `group_for`,
  `children_in`). So the threaded Stage 3 work on those functions (S3b) is not touched.
- **Tested** by `AriadneSandbox.AProgramHostConfinesAProgramWithoutARuntime`: a `ProgramHost` on
  a bare `cvc::app`, with no Runtime, loader, widgets or backend. A host verb is refused with SH12's
  text and a granted one runs. `has?` says false for the refused verb. `spawn-isolated` and a `/`
  channel are refused, a spawned child gets the same sandbox, and a local scope keeps every verb.
  Every existing suite runs unchanged on the wrappers.

**SH17c-2: programs in the sandbox process.**

- **Where it is.**
  - The process's side is `cvc::ariadne::SandboxPrograms` (`inc/cvc/ariadne/sandbox_programs.h`),
    made at `open {root}` over the replica's app. ari-sandbox now has a reader thread. Its main
    thread feeds what was read to the transport, runs the programs a slice at a time, and sleeps
    until input arrives or its scheduler's next timer (a wake notifier on its scheduler, so
    nothing polls).
  - The shell's side is `Runtime::Impl::ProgramLink`, one per running out-of-process
    application (`MountSlot::link`). It is made as the application opens, so its init: is routed
    there. It opens once the replica is open, so the subtree's snapshot comes first.
  - The call gate is `cvc::ariadne::SandboxCallGate` (`inc/cvc/ariadne/sandbox_calls.h`).
  - `SandboxProcess::take_messages` hands what the programs sent to the shell's thread. More than
    4096 messages waiting closes the pipe.
- **The protocol** (sandbox_programs.h has it field by field). It rides the pipe's own
  `@sandbox.<kind>` control paths, one CBOR map each. That settles 5.2's open point: calls,
  answers and ticks are the link's traffic, not the mount's state, and the write gate never sees
  them.
  - The shell sends `scope`, `define`, `start`, `tick`, `kill`, `budget` and `answer`.
  - The process sends `call`, `ended`, `ack`, `ps` and `warn`. The shell takes these besides
    SH17b's `close` and `reply`.
- **The rule of 4.3.** Every program the shell would start under the application goes there:
  - `run_mount_init`, `ensure_resident` (the mount's on_tick:), `submit_action` (every handler, a
    delegated key, pointer event or signal, a notification's click, `run_program_in_mount`);
  - `Runtime::start_process` at a scope under it. One with natives of its own (`extend`) or an
    `allow:` list is refused there, since neither can cross.
- **init:** runs with its caps (10,000,000 steps and 5 s) and waits for no lock, as the init lane
  does. Programs started under its scope wait for it. The application's windows are held as
  *starting* until it ends, or for 5 s (`emit_mounts`, `publish_mount_status`). A nested mount's
  init: holds nothing.
  - **Deviation in the detail:** it runs on the process's scheduler, not a private synchronous
    one, so a call from init: parks as any call does.
- **Residents** are restarted in the process, by the shell's rule and constants (at once, then
  1, 2, 4 … up to 64 ticks, given up after 8 quick stops). What the shell would warn of comes back
  as `warn`.
- **Host verbs as calls** (4.5 part 2).
  - **What is offered.** The verbs are the names an action's env binds beyond the DSL's own
    (`ProgramHost::dsl_names`: its builtins, the stdlib's modules and the intrinsics), and for
    init: those bound before the host verbs. The process binds each to a call, and the sandbox
    (`confine`) then binds the ones it may not call to SH12's refusal, exactly as in process.
  - **The `-async` forms.** An `-async` form is its plain verb's call, returning a future.
  - **Values.** A value that does not cross (a closure, a native, a generator, a host object)
    fails the call in the process with a `TypeError`.
  - **Running a call.** The shell runs an admitted call as `(verb args…)`, as a process of its
    own at the caller's scope (`make_action_context`). So it is bound to the principal as in
    process, with the action lane's caps. It is not charged to the mount's frame budget: the
    gate's quantities bound it. Its value, or its exception's class and message, is the answer.
  - **The gate checks:**
    - the scope is under the application;
    - the verb is one it was offered;
    - the verb against `sandbox_safe_verbs()` and the top-level mount's grants as they are now,
      refused with SH12's own text;
    - 64 KiB of arguments;
    - 32 calls in flight;
    - 100 calls a second;
    - 8 open WebSockets.

    A quantity's excess is a `RuntimeError` naming `resource_exhausted`. The other two
    quantities, 1024 live handles and 4 MiB of proxied stream data, come with the handles in
    SH17c-3.
- **`has?`** answers from the table the scope's `scope` message carries. The shell works the
  table out as a program there would have it. It sends it again when the principal, the grants,
  the tokens the mount holds or the names bound change (checked each frame), and at least once a
  second for the host's capabilities. Hooks gain `has` over the context and `has_knows_denied`,
  so the table is not narrowed again by what was refused when a context was made.
- **Ticks and the accounts** (4.8).
  - Each frame the shell sends `tick`. The process takes the latest one per run: its accounts
    start a new frame, `(await)` crosses it, and each tick resident is woken (coalesced).
  - The mounts' budgets go first, before their first program, and again when they change.
  - Each tick's `ack` carries each account's readings and its processes' memory. They land in the
    shell's accounts, where `measure_mounts`, the Budgets window and the notice read them as in
    process.
- **`ps` and `kill`** (4.4).
  - The process pushes its rows when they change, at most twice a second.
  - The shell's own programs get `(ps)`, `(inspect)` and `(kill)` that merge them
    (`bind_remote_processes`). A sandboxed program's env is closed over the intrinsics again, so it
    never sees another's. The shell's `(kill PID)` on a pid in a process's range sends `kill {pid}`.
  - In the process, a pid outside its range is refused by `kill`, `pause` and `resume` as not its
    own (Hooks' `foreign_pid`), as a pid the shell's scheduler has is refused in process.
- **Quit** ends the process, so its spawned children end with it (4.3). A nested mount's Quit is
  `kill {scope}`.
- **Tested** by `ariadne_sandbox_programs_test`, against a real ari-sandbox-test through an
  `AppRuntime`:
  - `ItsProgramsRunInItsProcess`: init: and on_tick: run there, the shell's scheduler runs nothing
    of it, a started program's pid is in its range, and a failure is reported as in process;
  - `EverySH12RefusalHoldsWithTheSameText`: 18 refusals run in the same document in process and
    out, compared text for text. They cover the host verbs, `spawn-isolated`, the channels, an
    app-global lock, `has?`, the 64-process cap, and kill, pause and resume of the shell's pid;
  - `AGrantedVerbWorksAndAWithdrawnOneRefusesAtItsNextCall`: also `notify` posted by the shell,
    and `has?` following the withdrawal;
  - `SandboxCallGate.EachQuantityRefusesItsExcess` and `CallsPastThe32InFlightAreRefused`;
  - `PsIsConfinedAndMergedAndTheShellsKillStopsOne`;
  - `ABusyLoopLeavesTheShellsFrameAndPostsTheNotice`;
  - `InitsWindowsAreHeldThenShown`;
  - `ACallWhereItCannotParkSaysItNeedsTheShell` and `QuitKillsItsSpawnedChildren` (4.3's
    differences).

  SH17a's and SH17b's suites run unchanged, their init: and on_tick: now in the process.
- **Never in the shell** (a second commit in the same PR). While the application's process is not
  running (starting again after Restart or a reopen, closing, quit), `link_for` says its programs
  wait:
  - an init: runs once the next process is up, and one that never finished runs again there;
  - a resident starts there;
  - an action or a host's program is dropped with "did not complete: its application's process
    is not running".

  None of them ever runs in the shell's process. `ARestartRunsItAgainInANewProcessAndNeverHere`
  checks every frame of a Restart.

**SH17c-3: the rest of the row.**

- **Files** (4.5). A picked file is a capability.
  - The shell keeps, per process, the handles (`file:N`) its answers gave it. A call naming any
    other is refused (`PermissionError`: "the file 'file:N' is not one this application was
    given").
  - At most `kSandboxHandlesMax` (1024) are held. An answer past it is refused with
    `resource_exhausted`, and its new handles are let go.
  - `file-forget` lets one go, and the process's stop lets every one go.
  - SDK-4's `file-dialog` and `data-open` are calls like any other, under the same checks.
  - A name the application gives a file the user saves is cleaned (`sandbox_clean_file_name`):
    save-url's `name`, and data-save's and data-save-files' FILE. Separators, reserved and control
    characters become `_`; a reserved device name gets a `_` before it; leading and trailing dots
    and spaces go; and it is at most 255 bytes, cut at a whole UTF-8 character.
- **The fifth quantity.** 4 MiB of proxied stream data: the shell buffers nothing for a sandbox
  process beyond the answer it is sending. An answer is one frame, at most 4 MiB, and the send
  queue's own 4 MiB limit (SH17a) kills a process that stops reading. WebSocket messages wait in
  the shell's own WebSocket buffers, as they do in process.
- **SH14's one-second rule** is the shell's. It stamps the user's input as the drain routes it
  (`note_input`), before the action goes to the process. `app-open` runs in the shell as a call,
  so it reads the shell's stamp at the moment the call arrives.
  `ARequestOpenWithNoInputBeforeItIsDropped` compares the answer in process and out.
- **Signals and shutdown** (4.8).
  - A signal passed on to an application (SH7) is a start like any other. The shell marks it as
    a signal's handler.
  - `Runtime::finish_signals(seconds)`, which `ari` now calls before it exits on a signal the
    document did not take, drains until each such handler has ended, at most 2 s. It applies what
    they wrote, then closes the processes, killing at once the ones whose handlers had not ended
    ("killed: its handler of a request to end ran past 2 s").
  - The process sends a program's writes before its end, and the shell applies writes before it
    takes ends. So a handler's save is in the shell's copy when the shell learns it ended, and,
    as in process, a `run_program` caller's done sees the program's writes.
- **Hot reload** (the host's `reload_mounts_if_changed`) keeps the process.
  - A change that leaves on_tick: and functions: alone keeps the resident running.
  - A changed functions: reaches the process as a new `define`. It restarts the resident, as in
    process, where `drop_mount_ticks` keys a resident by its functions and its body.
- **Restart** is tested with SH17c-2's commit above.
- **The tmux runs.** `src/ari/tests/shell_sandbox_tmux_test.sh` (`ari_run_shell_sandboxed_ftxui`
  and `_tvision`) runs `shell.ari` with the setting on and a file document as an entry. It checks
  three things: the application's window draws what its on_tick: wrote in its process; what its
  process prints stays off the screen; and a Ctrl-C closes the shell and the shell closes the
  process. It needs tmux and FTXUI, so it runs on Linux CI only. It skips without an ari-sandbox
  beside ari.
- **Tested** in `ariadne_sandbox_programs_test`:
  - `APickedFileIsACapability`;
  - `SandboxCallGate.ANameForASavedFileIsCleaned`;
  - `ARequestOpenWithNoInputBeforeItIsDropped`;
  - `ASigtermReachesItsHandlerThenItsProcessGoes` and `AHandlerThatRunsPastTwoSecondsIsKilled`;
  - `HotReloadSendsANewDefineAndKeepsAnUnchangedResident`.
- **Left for later: links inside the mount** (SH17b's leftover).
  - A nested `load:`'s holes that lead inside the mount still cross as their nodes' own values,
    so a program in the process reads a snapshot through them, not the target's live value.
  - Reproducing them means making the links in the child's replica without its shard journaling
    them. A link operation is one the write gate refuses (and posts), so the replica needs a way
    to apply a link outside its journal. That is a change to `state_cluster_shard` or the
    replica, and it is a follow-up of its own.
  - Built in a PR of its own after SH17c: 5.4. A link turned out not to be journaled at all.

### 5.4 As built: links inside the mount

One PR after SH17c, for what SH17b and SH17c left. A nested `load:`'s holes that lead inside the
mount crossed to the process as their nodes' own values. So in the process:

- a read through one saw the node's own value (most often empty), not its target's;
- a write through a read-write one landed on a plain node. The shell took it on to the target,
  but the child's copy of the target never had it;
- a write on a read-only one, or below it, which lands on the link node in process, was refused
  and posted.

**What the code says** (it corrects 5.3's note). A link is not journaled. `state_sync_adapter`
connects no slot to `linkChanged`, and `state_mutation_op` has no link operation, so the wire has
none. A link made in the child's replica crosses back as nothing, not as an operation the gate
refuses. What crosses are the writes made through it, each at the path where it lands. So the work
is two things: send the child the links, and judge the writes it makes through them where they
land.

**The link path.**

- **Which links.** Each frame the Runtime gives the replica the hole nodes it planted under the
  mount (`planted_holes`; `feed_replica`, `SandboxReplica::set_links`). The replica makes in the
  child each one that:
  - is a link now;
  - is neither a settings hole nor under one;
  - has its target inside the mount (a settings hole's own node may be the target, nothing below
    one may).

  A link that leads anywhere else crosses as its node's own value, as before. A data store link
  (`<scope>.data.<name>` to `data.<key>` at the app root) is one of those. Its dataset's status,
  error and progress cross too since SH17d-9 (5.5), read-only, and its `rev` and its outputs, by
  reference, since SH17d-10; nothing else of the store does.
- **How they cross.** As a control message on the pipe's own path, `@sandbox.links`:
  `{k: links, set: [[path, target, writable, transparent] ...], clear: [path ...]}`, at most 256
  entries a message. Not as state: a link is the shell's record, not a write of the application's,
  and the write gate never sees it. It is SH17c's choice for calls and ticks (5.3).
- **Order.**
  - At open: the snapshot, then every link.
  - Each frame, in pump, three steps:
    1. the links that went or changed are cleared, each cleared node's own value sent after its
       clear;
    2. the frame's journal;
    3. the links that came or changed are made.

  So a write of a node's own value reaches the child while the node is plain there too: one made
  before it became a link, or after it stopped being one. Through a writable link that value
  would land on the target.
- **A node the child holds as a link that writes through** keeps its own value out of later
  snapshots. A refused reset or delete is answered with the subtree, and the links in it are sent
  again after it. A refused write on such a node is answered with its link, not its value.
- **In the child**, ari-sandbox makes them with `apply_sandbox_links`, under its shard adapter's
  suppression scope, so nothing of a link, or of the node made for one, is journaled. It checks the
  whole message first: each path and target canonical and inside its root, no link at the root
  itself. Anything else closes its pipe ("the shell sent ...").
- **From the child**, the shell takes no `links`. It is a control kind the shell does not take, so
  it stops the process ("a control message the shell does not take (links)").

**The gate judges a write where it lands**, as in process (`state::childThroughLinks`,
`value(v)`):

- **Through a writable transparent link**, it lands on the target.
  - A value on one is taken only when the target is inside the mount, or the link is a settings
    hole planted read-write, as SH17b built.
  - A write below one is refused. A child that holds the link writes where it leads.
- **Through any other link** (read-only or opaque), it lands on the link node itself, on its own
  value or its own children. That is inside the mount wherever the link leads, so it is taken.
  SH17b refused it.
- **A reset or a delete** of a link node is taken when the link leads inside the mount, and refused
  otherwise. A settings hole keeps SH17b's rule. The search for links to outside in what a reset
  or delete takes now looks under link nodes' own children too.

This is 4.5's rule ("a write that would land outside the mount is admitted only through a settings
hole planted read-write"), where SH17b refused more than it. It changes none of SH17-Q1 to Q19.

**What a link the child makes of its own reaches.** Only the child's own tree.

- A read through it sees the child's tree, never the shell's.
- A write through it is journaled where it lands. Outside the mount nothing crosses, since the
  shard is rooted at the mount. Inside the mount it crosses at that key, and the gate judges it as
  any other write there.
- The link node itself never reaches the shell.

**Tested.**

- `ariadne_sandbox_replica_test`, against a real ari-sandbox-test (two new hooks: `test.read` reads
  through links, `test.link` makes a link of the child's own):
  - `Replicated.ALinkInsideTheMountIsMadeInTheProcess`;
  - `Replicated.ALinkClearedChangedOrPlantedAgainFollowsInTheProcess`, including a refused reset
    whose answer lands no node's own value on a target;
  - `Replicated.ALinkTheChildMakesOfItsOwnIsRefused`: to outside the mount, to `args`, below the
    read-write link the shell gave, and a links message of the child's own;
  - `SandboxLinks.TheChildMakesThemOutsideItsJournalAndOnlyInsideItsMount`;
  - `MountWriteGateLinks.AWriteIsJudgedWhereItLands`.
- `ariadne_sandbox_programs_test`: `Programs.ANestedLoadsLinksBehaveTheSameOutOfProcess`. The same
  document, with a nested `load:` that has a read-write link to a key and a read-only one to a
  subtree, runs in process and out. The two runs are compared on: what its module reads; the
  shell's write to a target reaching it; writes through both links; what a program reads; and the
  shell's tree afterwards. Nothing is refused.
- Each piece was turned off in turn: sending the links, the gate's new rules, and the snapshot's
  filter. Each time, one or more of these tests failed.

**Found here, fixed in transfix/libcvc#1802 (an SH12 gap).** `state::value(v)` and
`childThroughLinks` followed a writable transparent link with `resolveLink`, which walks the whole
chain whatever each hop's mode and writability. So in process, a nested `load:`'s read-write link
whose target is the parent's read-only settings hole (`link: {s: {to: host.settings.theme, mode:
rw}}`) wrote the hole's target, the shell's setting. Out of process the gate refused the writes
the application's process made, but the seed of a widget bound below the link, which the shell
draws from its copy, wrote the setting too. #1802 refuses a write through a chain at its first
link that does not write through, a read-only or an opaque one (`state::resolveWriteLink`), and
the gate refuses one whose chain passes a read-only link and ends inside the mount ("a write
through a read-only link"). Tests: `ariadne_sandbox_test`'s
`ALinkThroughAReadOnlyHoleDoesNotWriteItsTarget` and its out-of-process twin,
`Programs.ALinkThroughAReadOnlyHoleDoesNotWriteItsTargetOutOfProcess`. `ARIADNE_SHELL.md`'s SH12
follow-up, *A link through a read-only hole*, has the rest.

### 5.5 As built in SH17d

SH17d lands in eight PRs, SH17d-1 to SH17d-8, each with its tests, and each adds its part here.

**SH17d-1: the buffer codecs, checked, and the write gate admits them.**

- **A check before each decoder.** `check_buffer(type_name, bytes, size, caps)`
  (`state_volume_codec.h`) reads a `cvc::volume`, `cvc::geometry` or `cvc::image` buffer's header
  and walks its body without allocating:
  - every count against the bytes left, in order, through no product that can overflow. A
    100-byte mesh whose header claims 2^40 points is refused as "a header that claims more than
    its bytes hold (1099511627776 points in 28 bytes)";
  - a known voxel type, mesh type and pixel format;
  - every index of every triangle, quad, tetrahedron, hexahedron and line below the vertex count;
  - the face-material trailer's count against the faces.

  The three decoders call it first, without caps, so a forged header throws before any array is
  sized. Before SH17d-1, `decode_geometry` sized each array before it compared the counts with the
  bytes, and took any index. Where 4.6's table says the codec checks only truncation, it describes
  master before SH17d-1.
- **The sandbox's caps** (`sandbox_buffer_caps()`) are 4.6's, settled as proposed:
  - 16 Mi vertices;
  - 32 Mi triangles, a quad counting two;
  - 1024³ voxels;
  - 8192 px a side and 40 MP.

  The sandbox's check is also strict; the decoders' stays lenient, for files already saved. Strict
  means normals and colours none or one per vertex, finite vertices and bounds, no minimum past its
  maximum (`decode_volume`'s `bounding_box` throws on one), no dimension of 0, no empty picture,
  and no byte after the body.
- **Pictures get a codec**: `cvc.image.v1` for `cvc::image` (its format, channel type, width and
  height, then the dense pixels), registered with the other two. `cvc::app` registers `cvc::image`
  as a data type, so a picture node's `dataTypeName()` names it. Any pixel format crosses, not only
  4.6's RGBA8: the bytes are checked against channels × channel width × width × height.
- **The write gate** lists the three (`MountWriteGate::sandbox_codecs()`) and the replica sets
  them. The list holds the registry's type names (`cvc::geometry`), not codec ids
  (`cvc.geometry.v1`), because the shard's adapter decodes by type name. A `set_data` is admitted
  when:
  - its type is listed;
  - its payload is inline, so at most 1 MiB with its value and type name (the gate's size rule);
  - its bytes pass the strict check with the sandbox's caps.

  Each refusal names why, for example "data of type 'cvc::geometry' (an index out of range
  (triangle 0 names vertex 9 of 3))" and "data of type 'cvc::volume' that is not inline". A blob
  reference is refused because the hydrator waits for its chunks on the shell's thread. Larger
  buffers arrive by 4.6's announce and pull, in SH17d-3.
- **The memory cap counts buffers.** SH12's weight counts names and values, not data, so the gate
  keeps a ledger: the decoded bytes of each `set_data` it saw applied, by path. A delete or reset
  that takes the path drops its entry.
  - The replica adds the ledger to the mount's weight once a batch.
  - `added_bytes` counts a buffer's decoded bytes past what its path already held, so a replaced
    buffer is not counted twice.
  - `measure_mounts` (`ariadne.cpp`) adds the ledger to the mount's memory account.
- **Fuzzing.** `fuzz_sh17_buffers`, built on every platform, runs each kind through both checks
  and its decoder. It holds three things:
  - what the strict check admits, the lenient check admits;
  - the decoder throws `std::runtime_error` for what the lenient check refuses, and never for what
    the strict check admits;
  - what the decoder returns, encoded again, passes the strict check.

  `fuzz_sh17_pipe`'s gate now lists the codecs. Its seeds carry a buffer of each kind, a replaced
  one, a forged one and a delete.
- **Tested**:
  - in `state_volume_codec_test`: `ImageCodec`, `ChecksAdmitWhatTheCodecsWrite`,
    `AHeaderThatClaimsMoreThanItsBytesIsRefused`, `TruncatedBuffersAreRefused`,
    `AnIndexOutOfRangeIsRefused`, `StrictChecks` and `CapsRefuseByName`;
  - in `ariadne_sandbox_replica_test`: `ACheckedBufferIsDecodedInTheShell`,
    `AForgedBufferIsRefusedByName` and `BuffersCountAgainstTheMemoryCap`.
- **Left for later: the shell's own deletes.** The ledger forgets a buffer when the child's delete
  or reset takes it. A delete the shell makes under the mount leaves the buffer counted until the
  mount closes: an overcount, never an undercount.

**SH17d-2: readers read from memory.**

- **Each reader a sandboxed document reaches takes bytes.** The volume, geometry, point-class and
  contour handler interfaces gain `can_read_from_memory` and `read_from_memory` (a default that
  refuses), with free `read_*_from_memory` and `can_read_*_from_memory`:
  - RawIV and MRC share a bounds-checked reader of a file or of memory (`volume_bytes.h`). RawIV's
    dimension product that wraps to 0 and MRC's negative or wrapped dimensions are now refused;
  - OFF and cvc-raw meshes;
  - contours (`.contour`, `.ser` and its sections, `.cvcc`), the sections found by name among the
    files in memory;
  - `.vgr` and `.pts` point classes;
  - Assimp's embedded PNG, JPEG, GIF, BMP and WebP textures through `decode_image`, with no
    temporary file. Other embedded formats (TGA) still spill.
- **The data store's decoders use them** (`decode_mesh`, `decode_volume`, `decode_point_classes`,
  `decode_contours`). A format only a path-based reader reads still goes through a temporary
  directory, and `data_decode_spills(app)` counts each time it does.
- **Tested**: each format read from memory equals it read from its path; the sandboxed formats
  never reach a temporary directory (`data_decode_spills` stays 0), while `.rawv` does once.

**SH17d-3: data entries decoded in the sandbox process.** In two PRs: 3a, the buffers and their
channel; 3b, the routing.

- **Buffers cross in chunks, both ways** (3a, `sandbox_buffers.h`). One `SandboxBuffers` at each
  end of the pipe:
  - `offer` keeps a buffer as 1 MiB chunks, each named by its sha256, as views of its bytes (no
    copy), and names it in a `SandboxBufferRef`: an id, the codec's type name (or `bytes`), its
    size and its digests. A control message carries the ref as a map;
  - `pull` refuses a ref past what may be taken, or of a type `check_buffer` does not know, before
    it asks for any chunk. It then asks for each chunk with the pipe's `ChunkRequest`, one at a
    time on the caller's thread, checks each against its digest and size, and checks a typed
    buffer whole, with the caller's caps;
  - at most 64 MiB waits on offer at the sandbox process's end. The shell's end offers the store's
    own bytes, so it has no bound;
  - `stop()` ends a pull at its next chunk and drops what was on offer.

  `state_transport_pipe::set_chunk_source` answers a `ChunkRequest` from the end's offers before
  the shard's blob store, so no new frame kind was needed.
- **Three more codecs**, on SH17d-1's pattern (a walk that checks the counts against the bytes
  before anything is allocated, strict for a sandbox process): `cvc.point_classes.v1`,
  `cvc.contours.v1` and `cvc.height_field.v1`. Strict means: three finite colour components,
  named classes and components, no negative voxel index, variable or timestep, finite vertices and
  spacing, slices and their components in order, and a height field's materials one per cell or
  none. `max_vertices` also bounds point classes' points, contours' vertices and a height field's
  samples, and `max_triangles` its two triangles per cell. Every encoder now takes the object or a
  `shared_ptr` to it, as the data store keeps one. The write gate's list is `check_buffer`'s, so a
  sandbox process's inline `set_data` of these kinds is admitted and checked too.
- **The routing** (3b, `sandbox_readers.h`). The shell fetches, the sandbox process decodes, the
  shell checks and keeps:
  - `start_sandbox` gives the mount a `SandboxDecodeRoute` and registers it with the data store
    for the mount's scope (`DataStore::set_decode_route`). `bind` sets `DataSpec::process` to that
    scope for every request bound under it (a `data:` block, `data-load`, `data-open`). The
    process is part of the request's key, so a mount's decoded data is its own and is shared with
    no request decoded in the shell;
  - the store fetches and unpacks as before, then hands the files to the route on the load's
    worker thread, holding nothing of the store's. The decoders that parse nothing (`files`,
    `bytes`, `text`) still run in the shell;
  - the route offers the files and asks the process: `{k: decode, job, as, uri, sandbox, files}`.
    `ari-sandbox` runs the same decoder (`run_data_decoder`) on a thread of its own, in an app of
    its own (not the replica's), into a scratch node. It offers each output's data as a typed
    buffer and the outputs' names and values as one CBOR list, `[path, value, buffer, held]`
    entries. It replies `{state, buffers}`, or `{error}` in the decoder's own words;
  - the route pulls the list (at most 16 MiB), then each buffer, with `sandbox_buffer_caps()` and
    what is left of the mount's memory cap. It refuses by name: an output named for one of the
    store's own keys, an empty word in a name, past 20000 outputs, a buffer named twice or by
    none, and bytes held other than as the store holds them. Then it writes the outputs as the
    decoder would have, each payload held as the decoder held it (`shared_ptr<const T>` for the
    built-ins), and sends `decode.done` so the process drops its offers. A decode the shell gave up
    on is dropped when it ends, unanswered;
  - `stop_sandboxed` takes the route's process away: a decode in progress fails, and a request
    whose mount has no running process fails with "its sandbox process is not running";
  - the process names a `readers` capability in its Hello, and the route asks only one that does.
- **Memory.** The route keeps a ledger of each store node's last decode (its buffers' bytes).
  `measure_mounts` adds it to the mount's memory account, and gives the route what is left of the
  cap, which a pull refuses past.
- **Tested**:
  - in `ariadne_sandbox_buffers_test` (3a): every size up to 2.5 MiB arrives the same, each of the
    six kinds crosses and passes its check, size and type are refused before any chunk is asked
    for, a tampered, short or withdrawn chunk is refused naming it, and both directions work
    across two pipe transports;
  - in `state_volume_codec_test` (3a): the three codecs round trip, are checked before they
    allocate, and are refused truncated, forged, or past the caps;
  - in `ariadne_sandbox_readers_test` (3b, against a real `ari-sandbox-test`): each format on the
    sandbox's list (OFF, RawIV, MRC, `.vgr`, `.cvcc`, `.contour`, JSON and a heightfield) lands as
    it lands decoded in the shell, the same outputs, values and payloads. A decoder's error comes
    back in its own words. The shell refuses by name an index out of range, a 9000-px picture, a
    malformed buffer header, an output named `status`, a payload no buffer carries, and a buffer
    past the memory cap's rest. A crash in a decoder stops only its process. The store sends what
    is bound under the scope to the process, and decodes what is bound elsewhere, and `text`, in
    the shell;
  - in `ariadne_sandbox_replica_test`: a mount's `data:` volume opens through its process, lands
    as decoded in the shell, and counts against the mount's memory. A crash stops it, and a reload
    then fails saying so.
- **Left for later.** A typed buffer is copied once more as it is decoded in the shell (the
  registry decodes from a `std::vector`). Generators (`data-generate`) and `DataStore::put` still
  run in the shell: they are the host's code, not a reader of a stranger's bytes. (Corrected in
  SH17d-6c: two generators do read one. `mesh` and `sdf` (`register_mesh_data_generator` and
  `register_sdf_data_generator`, `scene_realize.cpp`) parse a mesh file the document's params
  name. For an application in a process of its own they move there in SH17d-6e.)

**SH17d-4a: a mount's pictures decoded in its process.** 4.6's second reader: the image cache's
decode, for every `ImageRequest` whose scope is a mount's that runs in a process of its own.

- **Routing.** `ImageCache::set_decode_route(scope, route)` (`media.h`). `start_sandbox` registers
  the mount's `SandboxDecodeRoute` for its scope (`picture_route_of`), beside the data store's
  route; `image_cache()` is unchanged. A request whose scope is the mount's or under it (the
  innermost route's) is still fetched in the shell, through the sandbox's checks (4.12: its own
  directory, PNG, JPEG), then its bytes go to the route instead of the decoder. The picture keys
  apart: its base and boxes carry "decoded by <scope>" as an owner, so the same URI shown by the
  shell or another mount is fetched and decoded on its own, and never shares a raster with it.
  The browser page never decodes a routed picture.
- **One decoder, both sides.** `media::decode_picture(bytes, ask)` is what the cache ran before
  (`decode_image_animation`, each frame downscaled with a box filter to the cache's long side,
  2048 px), moved out of the cache. The shell runs it for its own pictures, and `ari-sandbox` for
  a mount's, so a routed picture is the same pixels as one decoded here.
- **What crosses.** The route offers the bytes and asks
  `{k: picture, job, buffer, max_px, max_side, max_pixels, max_bytes}` (the cache's long side and
  decoder caps). The process replies `{frames, delays}`, each frame a `cvc.image.v1` buffer and
  the delays only for an animation, or `{error}` in the decoder's own words. The route refuses past
  1 to 512 frames, delays that don't match them, and a frame of another type. It pulls each frame
  with `sandbox_buffer_caps()` narrowed to the long side asked for and the decoder's pixel cap, and
  what is left of the mount's memory cap. Bytes past the decoder's byte cap are refused before they
  are offered, in `decode_image`'s words. The cache checks the answer again before it keeps it
  (`routed_refusal`: frames present, RGBA8, within the long side and the pixel cap, delays
  matching), so it takes no route's word for its pictures. Then it fits the boxes as for any
  picture.
- **Memory.** `ImageCache::routed_bytes(scope)` is what the cache keeps of the scope's pictures,
  decoded and fitted. `measure_mounts` adds it to the mount's weighed state. With its process
  stopped, a picture fails with "its sandbox process is not running", and is asked for again
  after the cache's retry (30 s).
- **Capability.** The process names `pictures` in its Hello; the route asks only one that does.
  `decode.done` ends a picture's job as it ends a decode's.
- **Tested**:
  - in `ariadne_sandbox_readers_test`: a PNG and an animated GIF decoded in the process come back
    as `decode_picture` gives them here, frame for frame and delay for delay. The shell refuses
    by name bytes no decoder takes (the decoder's words), bytes past its cap, a frame past the
    long side asked for, a malformed header, and a frame past the memory cap's rest. The cache
    sends a mount's scope's pictures to its process, fits them to the same raster as here, keeps
    them apart from the same picture elsewhere, and counts them for the scope. With the process
    gone, a picture of it fails saying so;
  - in `ariadne_sandbox_replica_test`: a mount's `image:` widget shows a picture its process
    decoded, and the mount's memory counts it.
- **Left for later.** Icons decoded before any sandbox process exists, and `ari` showing a picture
  (SH17d-4b, below). SH17f's move-out gave a moved application no route; it has one since *SH17d:
  a moved application's decodes* (below).

**SH17d-4b: icons in a decode-only process, and `ari` showing a picture.** 4.6's icons: the
pictures another document names, which the shell shows before that document runs anywhere.

- **Which.** An application's icon in a menu item's `icon: { bind: KEY }` set: one a program wrote
  there. `shell.ari` writes each entry's `meta.icons` there from `(app-info)`, for the Launcher and
  the Apps menu. `menu_look` asks the image cache for it with `ImageRequest::decode_apart` when the
  document showing it is one of the shell's own (a local scope), with a `mounts:` slot of its scope
  whose `processes:` has `own` on, in a shell that starts processes (`icons_apart`). An icon a
  document lists itself (`icon:` as a list) is its own picture, and a mount's pictures go to its
  own process (SH17d-4a).
- **The cache.** `ImageCache::set_apart_route(route)`. A picture asked for apart goes to that
  route, unless its scope has a route of its own (a mount's comes first), and is keyed apart
  ("decoded by (the decode-only process)"): it never shares a raster with the same picture decoded
  here. With no apart route it decodes here, as before: with the setting off, or in a build without
  sandbox processes (SH17-Q9).
- **The process.** `SandboxDecodeOnly` (`sandbox_readers.h`), made at the first icon sent apart,
  is the cache's apart route. At its first picture it starts `ari-sandbox --decode` and waits for
  its Hello. Its launcher is its own (the shell's options with `--decode`, two at once: one closing
  and the next starting), so it takes none of the slots the user's limit counts. Each picture then
  goes as a mount's does (SH17d-4a's `picture`: its frames pulled past no cap, checked again by
  the cache). Once no picture has been asked for 10 s, and none is in progress, the shell closes it
  (`close_idle`, each frame from `watch_sandboxes`). One that stopped on its own is started again
  at the next picture: a crash costs that picture alone.
- **Decode-only.** `--decode` takes the readers' kinds alone: an `open`, `links` or a program's
  kind closes its pipe ("a decode-only process takes no open"), so it never holds an application
  or runs a program. Its Hello names `decode-only`, and the shell refuses one that does not.
- **`ari`.** A picture decoded in a process reaches the terminal through `Backend::set_image`, as
  one decoded here (4.12): FTXUI and tvision draw it in half-block cells.
- **Tested**:
  - in `ariadne_sandbox_readers_test`: the decode-only process starts at the first picture, decodes
    it as `decode_picture` does here and names `decode-only`; an open closes it; idle past its time
    it is closed, and the next picture starts another. The cache sends a picture asked for apart to
    its apart route, keeps it apart from the same picture decoded here, still sends a mount's to its
    process, and decodes one not asked for apart here;
  - in `ariadne_sandbox_replica_test`: an application's icon in the shell's Apps menu is decoded in
    the decode-only process, before any application's process exists, and drawn here; with the
    setting off it is decoded here. On FTXUI and tvision, an application's `image:` decoded in its
    process shows in half-block cells;
  - `src/ari/tests/shell_sandbox_tmux_test.sh` (Linux, tmux): `ari run` on FTXUI and tvision shows
    a sandboxed application's picture, decoded in its process.
- **Left for later.** SH17e confines the decode-only process with the others. (The data entries and
  pictures of an application SH17f moved out have their route since *SH17d: a moved application's
  decodes*, below.)

**SH17d-5: rasters painted in the sandbox process.** 4.6's rasters: an application's `raster-*`
verbs run in its process, and the shell shows what they paint, at the token the raster has in
process (`<root>.streams.<id>`), so cvcGL's live textures and `stream-*` consumers find it as
before.

- **Which verbs.** The six `raster-*` verbs are the process's own (`sandbox_own_verb`,
  `sandbox_rasters.h`): `describe_scope` lists them in the scope's `own`, not its `names`, so the
  process binds them itself (`bind_raster_intrinsics`, no document in `init:`, as in process) and
  never calls the shell for them. Only verbs its principal may use are its own. The granted
  `stream-*` verbs stay host calls: a stream's producers (cvcGL's media verbs, a room's publish)
  run in the shell. SH17d-7 moved the players' decoding, not any device, so they stay there
  (SH17d-7c).
- **Nothing in state.** A raster in the process keeps no descriptor and no frames at its token
  (`raster_params::keep_in_state`, `stream_params::descriptor`): those writes would reach the
  shell through the replica, whose gate admits no stream data. Its stream is in the process's
  registry alone. A raster with a `mirror` is refused there ("keeps no mirror"), and is left for
  later.
- **The frames.** Its frames are the in-process frames (`rgba8.patch`), not pictures: a delta
  carries only what was painted. Each frame of the program loop, after its writes are flushed,
  `SandboxRasterSender` sends one batch: `raster {token, w, h}` for each raster opened, `raster-
  closed` for each closed or replaced, its frames as `raster-frame` in parts of at most 1 MiB, and
  `raster-end`. The next batch waits for the shell's `raster-ack`, so at most one batch (16 MiB, or
  one larger key frame alone) is in the pipe. Each raster is read through a ring of 8 frames; one
  that missed frames, or whose next frame would not fit the batch, sends a key frame of its pixels
  as they are instead. Rasters take turns being first in a batch.
- **The shell's copy.** `SandboxRasterRelays`, made at a program link's first raster message once a
  scope offered it the verbs (under the slot that reads its messages), holds a `raster_relay` per
  raster: a stream at the same token in the shell's registry that
  keeps nothing in state either (the replica would send it back down), with a canvas of the
  raster's pixels. Each frame is checked as one from the network before it is published:
  - the token is the application's own (`<scope>.streams.<id>`, a mount's inside it too);
  - its size is within the picture caps (8192 a side, 40 megapixels), at most 64 rasters at once,
    and its canvas within the mount's remaining memory; the canvases count toward the mount's memory
    (`measure_mounts`);
  - its parts add up to at most a key frame of it (`raster_frame_max`), and it decodes as a frame
    of that raster (`decode_raster_frame`), or it is refused and the next one is taken.
  A subscriber that joins gets a key frame of the canvas at the next frame. A refused message drops
  that raster or frame alone; the first refusal is said, the rest counted. The relays go with the
  link, and their streams with them.
- **Tested**:
  - in `stream_raster_test`: a raster that keeps nothing in state publishes on its stream and writes
    no node, and refuses a mirror; a relay publishes what is pushed as it came, keys a subscriber
    that joins once, and refuses bytes that are no frame of it (not a frame, another size, more than
    a key frame);
  - in `ariadne_sandbox_readers_test`: the sender's batches (open, frames, close, a key frame for a
    raster first seen after it published, one batch until answered, a key frame after more frames
    than its ring holds, a 2.4 MB frame in three parts) reach the shell's relays and draw there,
    with nothing in state on either side; the shell refuses a token outside its application, a
    size past the caps or the memory left, a 65th raster, parts past a frame's size, and bytes
    that are no frame;
  - in `ariadne_sandbox_programs_test`: a program in a sandboxed application paints a raster in its
    process; the shell's registry has it at the in-process token with the pixels painted, the
    shell's copy of the application holds nothing of it, the replica refused nothing, a mirror is
    refused, and a close removes it here;
  - in `ariadne_sandbox_move_test`: an application SH17f moved out paints there too. Its `on_tick:`
    resident, restored in the process, and a program started after the move each paint a raster,
    which the shell shows at its in-process token, holding nothing of it in state. (A raster
    painted in the shell keeps its descriptor and frames as data at its token, under the mount,
    and `move_state_refusal` refuses a move while there is data there.)
- **Left for later.** A raster's `mirror` in the sandbox process. A player's frames (SH17d-7b) and
  the `stream-*` verbs (SH17d-7c).

**SH17d-6a: a mounted scene's sources, parsed in the sandbox process.** 4.6's scene sources: the
files an application's `scene:` nodes name, when the application runs in a process of its own, are
parsed there. The shell still resolves and fetches each one as before (`resolve_node_file`, with
the sandbox's checks); what it sends is the file's bytes, and what it builds its nodes from is what
came back, checked. `realize_scene` is not split: each place that read a file reads it through one
call that asks the node's process when it has one.

- **Which nodes.** `SceneNode::process`, the scope of the process that parses the node's files.
  `AppRuntime::sync_mount_scenes` stamps every node of a mount's scene with it
  (`stamp_scene_process`: the nodes, their children, the assets' sources) when the mount's
  application has a decode route (`Runtime::sandbox_decodes`), its `scenes:` too, before the
  adapter realizes them. A mount's scene enters the plan only once its process answered, after
  `start_sandbox` set its route, so no node of it is realized here first. A node with no process
  reads here, as before. A built-in mesh (`sandbox_builtin_mesh`: `stanford.bunny`, which the mesh
  readers make whatever its name) has no file and nothing to parse, so it is made here either way.
- **Which files** (`scene_geometry.h`): `read_scene_source_mesh`, `read_scene_source_volume` and
  `read_scene_source_picture`, for:
  - a `geometry` node's `source: { file }` (`read_scene_node_geometry`), and with it an asset's
    mesh and SceneWorld's body meshes, on a host with GL or without;
  - a `volume`, `volren` or `volslice` node's `source: { file }` (`load_node_volume`, cvcGL). A
    routed `volslice` takes the whole volume rather than the regions it reads here;
  - an SDF's `mesh:` file: the mesh is parsed there and its SDF made here, from it;
  - a `material: { texture }`.
- **The route.** `set_scene_source_route(app, scope, route)`, a per-app table (an `app.slot`), set
  by `start_sandbox` with the slot's decode route (`SandboxDecodeRoute::scene_route_of`, which holds
  it weakly). `SandboxDecodeRoute::scene_source` sends a mesh or a volume as a `decode` of one file
  (SH17d-3's request, its reply pulled and checked the same way, past no more than the mount's
  memory left), and a picture as SH17d-4a's `picture`, at the full size the caps allow. What it
  holds counts toward the mount's memory, once per node and key (`scene.<node>.<key>`; SH17d-6d
  adds the kind, `.<as>`, since a node's mesh and its clips' model are both held).
- **Never here instead.** A node whose scope has no route, or whose process stopped, is not drawn
  and warns *its sandbox process is not running*. A reply refused (the reader's own error, a buffer
  past the memory left, one that is not the kind asked for) is said in the same way, naming the
  node. Two reads did not cross in 6a, and were refused rather than read here: a model's clips,
  skins and morph targets, and a DEM heightfield's `file:`. SH17d-6d reads both in the process.
- **Tested**:
  - in `ariadne_sandbox_readers_test`: a mesh, a volume and a texture parsed in a real
    `ari-sandbox-test` come back as they read here (points and triangles, voxels, pixels) and count
    for the mount; a node of a scope with no route, or whose route went with its slot, says its
    process is not running; the reader's error comes back in its own words, and a buffer past the
    room left is refused; stamping reaches every node, child and asset;
  - in `ariadne_sandbox_process_test`: a shell whose applications run in their own processes draws
    a mounted scene's mesh from its process (its node stamped, one decode counted); with the
    setting off the same mesh is read here;
  - in `cvcgl_ariadne_realize`: through a route that records what it is asked, a node's mesh, its
    texture, a volume node and an SDF's mesh are drawn from what the route sent, each asked with its
    file's bytes by node and key, nothing of them read here; a built-in bunny is made here and not
    asked for; a node whose process has no route is not drawn and says why.
- **Left for later**: a model's clips and a DEM's file (SH17d-6d, below); the `mesh` and `sdf` data
  generators' mesh files, which they parse in the shell (SH17d-6e). Procedural nodes' parameter
  caps are SH17d-6b's; mesh_lab's and fe_lab's sources and the PDB surface, SH17d-6c's. An
  application SH17f moved out has a route since *SH17d: a moved application's decodes* (below),
  but its scene, realized when it opened, keeps its files read here.

**SH17d-6b: procedural nodes' parameter caps.** 4.4's procedural nodes: the shell computes what
their parameters ask for, so for an application in a process of its own each such parameter has a
cap. Past one, as the document wrote it, the node is refused by name and not built; a live key a
program writes later is read at its cap.

- **The caps** (`scene_caps.h`, `scene_param_caps`). Each is well above what the shipped examples
  ask (80 trees of 4 levels and 3 branches, a 500-tree world, 800 agents on a 120 grid, an SDF of
  96 a side, 34 bodies in one scene) and well below what would hold the shell's frames:

  | Node type | Parameter | Cap |
  |---|---|---|
  | `forest_trees` | `count`, `levels`, `branches` | 500 trees, 5, 4 (its mesh grows as count x (branches + 0.4)^levels) |
  | `cloud_sky` | `variants`, `layers` | 8, 32 |
  | `nav_swarm` | `agents` (or its `vehicles:` list's length), `grid` | 5000, 256 a side; a `private` belief at most 16 M cells (agents x grid x grid) |
  | `generated_world` | `trees`, `rocks`, `buildings`, `tree_gen` (after its preset) | 5000, 2000, 1000, 7 |
  | `entity_layer` | `promote`, `threshold` | 256, 256 |
  | `ribbon` | `capacity`, `source: { depth }` | 1,000,000 points, 64 |
  | any node | an SDF's `dim` | 256 a side |
  | a scene | nodes with a `body:` | 1024 |

  The types whose work no parameter grows past their realizers' own clamps (`water`'s cells and
  spray, `weather`'s rain, `swarm_layer`'s segments, `draped_link`'s stations, `wave_sea`,
  `vehicle_preview`) have none here.
- **As written.** `refuse_scene_past_caps`, in `AppRuntime::sync_mount_scenes` right after the
  scene is stamped with its process (SH17d-6a), removes each node past a cap, with its children,
  and warns *ari: scene node 'forest' (forest_trees): its count 100000 is past its cap of 500
  trees for an application in a process of its own; it is not built*. Past 1024 nodes with a
  body, each one more goes the same way. A value that is not a number (a bound one) is left to
  its realizer, which reads it at its cap.
- **Live keys.** `scene_cap(n, prop, otherwise)`, the lesser of the cap and the realizer's own:
  `forest_trees`' `forest.count`, `.levels` and `.branches`; `nav_swarm`'s agents key, and its
  private belief's cells (`swarm_spec::max_agents`, `max_private_cells`); `generated_world`'s
  `world.trees`, `.rocks`, `.buildings` and `.tree_gen` (`GeneratedWorldKeys`). A node in the
  shell's process has no caps here: its realizers' own clamps apply, as before.
- **Tested**:
  - in `ariadne_sandbox_readers_test`: each cap refuses by name past it and not at it, as written
    (a nav_swarm's grid as written, not as clamped; a generated world's preset within them; a
    ribbon's `source.depth`; an SDF's `dim` only with an SDF), and a private belief by its cells;
    nothing is capped in the shell's process; a scene loses the nodes past a cap with their
    children and keeps the rest, and past 1024 bodies each one more; a generated world's live
    keys are read at their caps;
  - in `ariadne_sandbox_process_test`: a mounted scene's forest of 100000 trees is refused by name
    and never reaches the adapter when its application runs in a process of its own, and is
    built in the shell's process.

**SH17d-6c: mesh_lab's and fe_lab's sources, and a molecule's surface, made in the process.** The
two labs read their sources from `source.*` keys their programs may rewrite after the node is
built, so they read through no SceneNode: a `SourceSpec` now carries the node's id and its
`SceneNode::process`, and every source file they read goes through the node's process when it has
one.

- **Which files.** mesh_lab's `source.file` (`load_source_mesh`), fe_lab's volume file
  (`read_fe_volume`) and its SDF's mesh (`load_source_mesh` again): through
  `read_scene_source_mesh` and `read_scene_source_volume` for a `SceneSourceOrigin` (`node`,
  `process`, `sandbox`), the SceneNode overloads' new form. They are placed (turned, flipped,
  fitted) here, from what came back.
- **A molecule's surface** (`.pdb`, `.ent`, `.pdb1`, `.cif`, `.mmcif`, `.pqr`, `.xyzr`):
  `read_scene_source_molecule` asks for `molecule_surface`, a decode kind of the process's own (its
  `SandboxReaders` app registers it; documents get no new `as:`), with the surface's
  `blobbiness`, `resolution`, `isovalue` and `hydrogens` as JSON (`MoleculeSurfaceParams`). A
  decode now carries `params`, a string of at most 4096 bytes (`kSandboxDecodeParams`); a shell
  from before sends none. There the molecule is read from the bytes
  (`molecule_surface_from_bytes`: no other molecule format, and no temporary file) and blurred
  and contoured (`molecule_blur_surface`, which mesh_lab's `molecule_mesh` here now calls too).
  Only the mesh crosses, checked as a mesh is; the blur's volume never does.
- **Unchanged.** `sandbox_programs.cpp` and the sandbox's format list: a sandboxed document's
  mesh_lab reads the formats it read before.
- **Tested**:
  - in `ariadne_sandbox_readers_test`: a molecule's surface made in a real `ari-sandbox-test` from
    the bytes fetched here has the points and triangles of the one made here, with its hydrogens
    and without; an empty surface's words come back as they are said here; the params cross as
    JSON and anything else is refused; a decode's params are a string of at most 4096 bytes or
    none, else a malformed decode; a `.mol2` is refused by name;
  - in `cvcgl_ariadne_realize`: through a route that records what it is asked, a mesh_lab's mesh, a
    mesh_lab's molecule (asked as `molecule_surface` with its params) and an fe_lab's volume are
    drawn from what the route sent, each asked with its file's bytes, nothing of them read here.
- **Left for later** (SH17d-6e, below): the `mesh` and `sdf` data generators (`data: { generate:
  mesh }` and `{ generate: sdf }`) parse the mesh file their params name in the shell, for an
  application in a process of its own too: SH17d-3b counted generators as the host's code, and
  these two read a stranger's bytes.

**SH17d-6d: a model's clips and a DEM's samples, read in the process.** The two reads SH17d-6a
refused for a node of an application in a process of its own now cross: an `animations:` clip
track's model, and a `dem` heightfield's `.npy`.

- **A model.** `read_scene_node_model` reads through `read_scene_source_model`, which asks the
  node's process for `model`, a decode kind of the process's own (`scene_model_from_bytes`: a
  format that reads from memory, `.glb`, read so, untrusted for a sandboxed document's; `.off` as
  one mesh; any other refused by name). It crosses as `cvc.model.v1`, a new codec in
  `state_volume_codec`: its materials (their names, numbers and texture paths, never a picture),
  its meshes (each a `cvc.geometry.v1` buffer), their skins and morph targets, its nodes and its
  clips. `bind_clip` poses the node with it as before. The node draws its mesh as 6a asks for it
  (`mesh`); the model's own pictures do not cross.
- **What the shell checks of a model** (`check_buffer`, before the decoder sizes anything):
  every count against the bytes left; each mesh's buffer as a mesh is checked, against what the
  caps leave of the vertices and triangles; every index in range (a mesh's material, a node's mesh,
  a bone's node or none, an influence's bone, a channel's node); a skin's firsts rising from 0 to
  its influences, one per vertex and one more; morph deltas one per vertex; the nodes one tree,
  each child numbered after its parent and under one parent alone. That last is what
  `model::instances()` needs: it guards a cycle, but a node under two parents is drawn once for
  each path to it, so a chain of them is 2^n meshes. What the model draws (each node's meshes,
  or each mesh once with no nodes) is counted against the vertex and triangle caps. Strict, every
  number is finite, the unit is above 0, a clip's length is 0 or more, and a key's step flag is 0
  or 1.
- **A mesh's texture coordinates.** `cvc.geometry.v1` carried none, so a mesh from a process
  wore a texture as one texel. It gains a trailer after its face materials: `UV01`, a count (one
  per vertex) and the coordinates, checked as the rest are. A mesh with none writes what it wrote
  before. Tangents do not cross: only `LodPyramidCache` reads them, here.
- **A DEM.** A `dem` heightfield's `file:` (`read_scene_source_dem`, as `dem`) is read there as
  its samples (`dem_from_bytes`, `cvc::world::read_npy_bytes`: the shape checked against the bytes
  before anything is sized, at least 2 x 2, each sample finite) and crosses as a one-slice float
  volume, columns x rows, row 0 first. `make_height_field` builds the dem generator's ground from
  it (`cvc::world::dem_terrain`, the built-in generator's own relief, shore and water line). A
  `cvc::height_field` would cross with its mesh, about 70 bytes a sample, so the samples cross
  instead. Another generator's file is refused (*its 'fbm' generator's file is not read in its
  sandbox process*): a registered generator takes a path and would read it here. With no
  generator the file is read by nothing, as before.
- **Reading .npy.** The process reads a DEM's bytes with master's `read_npy_bytes` (#1891: each
  side at most an `int`, their product compared with the bytes in 64 bits). `dem_heightfield`
  takes samples already read, so it checks that they are rows x columns and names the DEM when
  they are not; `raster_heightfield`'s constructor refused such a grid before too, unnamed.
- **Unchanged.** `sandbox_programs.cpp`, `ariadne.cpp` and the sandbox's format list: a sandboxed
  document's `.npy` is still refused at mount unless a `cvcpkg://` URI names it, and its models
  are the `.glb` and `.off` the list had.
- **Tested**:
  - in `state_volume_codec_test`: a model crosses with what its clips pose (the same points at
    every time, through each clip), its pictures left behind; its indices and node tree are
    checked lenient and strict, and the decoder throws the same words; a node under two parents is
    refused; strict checks and caps refuse by name, what it draws counted once per node; a forged
    count is refused before anything is sized; every truncation is refused; model_test's clip and
    skin files pose the same through the codec; a mesh's texture coordinates cross after its face
    materials and are checked;
  - in `ariadne_sandbox_readers_test`: a node's model read in a real `ari-sandbox-test` poses as
    the one read here (its clips, skin and morph targets, at every time); a textured mesh's
    coordinates cross with it; a DEM's samples come back row by row and make the ground the file
    makes here; a DEM it cannot read is refused in its reader's words, and one with a NaN as here;
    a file that is no model, and another generator's file, are refused by name;
  - in `world_terrain_test`: a DEM's samples must be rows x columns (the shape checks are
    #1891's);
  - in `cvcgl_ariadne_clip`: a node of a process asks it for its mesh and its model, each crossing
    as its codec writes it, and its clip track poses it as the node read here;
  - in `cvcgl_ariadne_realize`: through a route that records what it is asked, a `dem`
    heightfield is drawn from the samples the route sent, asked as `dem` with its file's bytes.
- **Left for later** (SH17d-6f, below): a `generated_world` node's `terrain_file` and its
  building library (`scene_generated_world.cpp`: `resolve_to_file`, then the world builder's
  `read_npy`) were still read in the shell for a node in a process. They are a stranger's files
  parsed in the shell for an application in a process of its own, as 6e's generators' were.

**SH17d-6e: the mesh and sdf data generators' files, parsed in the process.** `data: { generate:
mesh }` and `{ generate: sdf }` (cvcGL's `register_mesh_data_generator` and
`register_sdf_data_generator`) read the mesh file their params name. They run in the shell, as
every generator does (SH17d-3b), so for an application in a process of its own that file was a
stranger's bytes parsed in the shell. A sandboxed document may use no generator at all (the
sandbox refuses one at mount); this is a local document's, run in its own process.

- **Which requests.** One with `DataSpec::process` set, which `DataStore::bind` gives every
  request made under a routed mount, generated ones too. With none, the generators read here, as
  before.
- **How.** The params' `mesh` is resolved here as a scene node's file is (`resolve_node_file`,
  against the document's directory, then the working directory) and asked of the process through
  the scene-source route of the request's scope: `read_scene_source_mesh`, or for a molecule file
  `read_scene_source_molecule` with its `blobbiness`, `resolution`, `isovalue` and `hydrogens`
  (6c's `molecule_surface`). The origin is the dataset's store node (`data.<key>`). What the
  generator does with the mesh after, decimating to `triangles`, fitting, the SDF, is done here,
  as 6a does an SDF node's. A built-in mesh (`stanford.bunny`) is made here, as 6a makes one.
- **Never here instead.** With no route for its scope the load fails, *generate: mesh: its sandbox
  process is not running*; a reply refused fails it in the route's words, prefixed the same way.
- **A sandboxed caller's request.** A granted `data-generate` records its caller's principal
  (`DataSpec::sandbox`, #1883), which makes it a dataset of its own; `bind` still gives it its
  scope's route. Both hold: its file is resolved in its document's directory only, and the ask
  carries the principal, so the process reads the file as a stranger's (`untrusted`), as it reads
  a sandboxed document's scene sources.
- **The app is held while it waits.** A generator runs holding the store's app, as a decoder does
  (`with_app`), so the round trip to the process holds it too, as the generator's own work did
  before. The reply comes on the process's pipe thread, never the frame thread, so the wait cannot
  close on itself; the frame's `data-put` waits for it, as it waited for a generated world.
- **Unchanged.** `sandbox_programs.cpp`, `ariadne.cpp` and the sandbox's format list.
- **Tested** in `cvcgl_ariadne_realize` (`test_generators_from_a_process`): through a route that
  records what it is asked, `generate: mesh` draws the mesh the route sent, fitted here to the
  height asked; `generate: sdf` makes the SDF of it here; a molecule is asked for as
  `molecule_surface` with its params; each file went with its bytes under its dataset's store
  node; `stanford.bunny` is made here with nothing asked; a sandboxed caller's same request is a
  dataset of its own, asked for with its principal; a request whose scope has no route fails
  saying so.

**SH17d-6f: a generated world's DEM and building library, parsed in the process.** A
`generated_world` node reads two files its document names: its `terrain_file`, the `dem`
generator's `.npy`, read by the world builder (`read_npy`), and its `building_library`, a glTF
model made into building archetypes (`load_building_library`, `cvc::read_model`). For a node of
an application in a process of its own (`SceneNode::process`) both were parsed in the shell.

- **Where a world is made.** Four places, all now the same: the node's first world
  (`first_generated_world`), a rebuild in the core runtime (`GeneratedWorldRuntime`) and in
  cvcGL's node (`WorldTask`, stepped on the pool), and a world dataset (`data: { generate:
  generated_world }`, `generated_world_dataset`, for a request with `DataSpec::process`).
- **The DEM.** The world's spec and id still take the file's bytes, hashed here; nothing is parsed
  to hash it. The relief is made from samples the process read: `generated_world_terrain` gives
  the builder a terrain generator (`world_builder`'s and `generate_world`'s new `terrain`, which
  takes the place of the app's `p.terrain` one) that asks the scope's route for the file as
  `dem` (`read_scene_source_dem`, key `terrain_file`, under the name the document gives it) and
  lays its samples out as the built-in `dem` generator does (`cvc::world::dem_generator`, which
  `dem_terrain` now uses too). It reads as the builder makes the relief, so cvcGL's node asks on
  the pool, not the frame thread. Another generator's `terrain_file` is refused, as 6d refuses a
  heightfield's (*its 'fbm' generator's file is not read in its sandbox process*): a generator
  the host registers takes the path, and would parse the file here.
- **The building library.** The node's own is resolved here and asked of the process as a
  `model` (`read_scene_source_model`, key `building_library`); its archetypes are made here from
  the checked model that comes back (`building_library_from_model`, which reads its meshes' names
  and geometry, both of which cvc.model.v1 carries). Each is read once per process and bytes,
  kept in an app slot for as long as the app, as `building_library_at` keeps those read here. One
  the process cannot read, or that holds no buildings, is warned of and the search goes on where
  every host looks (`building_library_search`: $CVC_NAV_BUNDLE, the wasm mount), which are this
  host's own files and read here, as before. A spec that names a library anywhere else (a
  followed world's) has it parsed in the process too.
- **Never here instead.** With no route for its scope the relief fails, *terrain_file 'dem.npy':
  its sandbox process is not running*, and the node starts from the default ground saying so, as
  for any generator that fails; a world dataset's request fails.
- **Unchanged.** `sandbox_programs.cpp`, `ariadne.cpp`, the sandbox's format list and the
  process's readers: the `dem` and `model` asks are 6d's. A node's `world: { spec, registry }`
  files are JSON the shell reads, as it reads the document.
- **Tested**:
  - in `world_generated_test`: a DEM given through `dem_generator` makes the world its file
    makes, its city and ground, stepped or not, and the app's own `dem` is not asked;
  - in `ariadne_scene_world_test`, through a route that records what it is asked and answers as
    the process does: a world in a process asks for its DEM as `terrain_file` and makes the world
    the file makes here (the same id and ground); with no process running it says so and starts
    from the default ground; an `fbm` world's `terrain_file` is refused and nothing asked; its
    library is asked as `building_library`, and one the process cannot read is warned of and left
    out of the spec; a world dataset's DEM is asked under its store node, the dataset's files
    equal those made here, and with no process running it fails saying so;
  - in `ariadne_sandbox_readers_test`, in a real `ari-sandbox-test`: a world's DEM and building
    library (a glTF of two buildings, three meshes) read there make the world they make here, the
    same spec id, archetypes, buildings and ground.

**SH17d-7a: the player in two parts, a presenter and a feed.** 4.6's players decode in the
sandbox process and present in the shell. This first step splits cvcMedia's FFmpeg player along
that line, in one process; nothing yet crosses a pipe, and nothing a user sees changes.

- **The feed** (`cvc/ariadne/media_feed.h`, in libcvc so the shell's side of a pipe can be one):
  `MediaFeed` opens a whole media file from bytes and, step by step, gives timed RGBA pictures fit
  to a box and timed 48 kHz stereo float sound; it seeks, takes a new box, and can be cancelled
  from another thread while a call waits.
- **The decoder** (`cvc/media/decoder.h`, `media_decoder.cpp`): the FFmpeg demuxing, decoding,
  scaling and resampling that were the player's, unchanged, with no sound device and no thread of
  its own. `make_decoder_feed` is it as a feed. The new `cvcMediaDecode` static library is this
  file with cvc and FFmpeg alone, no SDL3, for 7b's `ari-sandbox-media`.
- **The presenter** (`ffmpeg_player.cpp`, `make_feed_player`): the clock on the sound device, the
  pictures queued six ahead and the one due shown, a quarter second of sound ahead, the states,
  play, pause, seek, loop and the end, as before; it fetches the source as the widget's principal
  and hands the feed the bytes. `make_ffmpeg_player` is the presenter on the decoder feed, so
  ari-media and arigl play as they did.
- **Tested**:
  - `cvcmedia_player` (the FFmpeg player on the 2 s clip and the tone), unchanged, passes;
  - `cvcmedia_decoder`, linked to `cvcMediaDecode` alone: the clip's pictures fit the box in time
    order with about 2 s of sound, a new box takes effect, a seek drops what comes before it, an
    `audio:` widget's ask takes no pictures, the tone is sound only, and bytes that are no media
    fail saying why; without FFmpeg it says the decoder is absent;
  - `cvcmedia_feed_player`, on a feed the test scripts (no FFmpeg, no device): the presenter
    hands the feed the fetched bytes and the box, opens to its first picture, plays, passes on a
    new box, seeks, pauses, ends, loops and starts over; a feed that cannot open fails the player
    in its words, no feed fails it, and a player whose feed is waiting goes at once, the feed
    cancelled.
- **Left for later** (SH17d-7b): `ari-sandbox-media`, the feed across a sandbox process's pipe,
  and players routed to it by scope; then (SH17d-7c) the `stream-*` verbs.

**SH17d-7b: a sandboxed application's players decode in its process.** A `video:` or `audio:`
widget of an application in a process of its own plays what that process decodes; the shell
fetches the file, keeps the clock on its own sound device and shows the picture due, as 7a's
presenter does in process.

- **`ari-sandbox-media`** (SH17-Q17's variant with players): `src/ari-sandbox/main.cpp` built with
  `CVC_SANDBOX_MEDIA` and linked to 7a's `cvcMediaDecode` (FFmpeg, no SDL3). Its Hello names
  `players`. cvcMedia builds it where it is built beside ari-sandbox with FFmpeg. On Windows FFmpeg
  is delay-loaded, so a process that plays nothing loads none of it; cvcpkg's FFmpeg has GNU
  import libraries, which cannot be delay-loaded, so MSVC ones are made from its `.def` files. A
  shell with a player starts it in place of `ari-sandbox` where it is installed beside it
  (`start_sandbox`); `ari-sandbox` has no players.
- **Across the pipe** (`cvc/ariadne/sandbox_players.h`). The shell's feed offers the fetched file
  as a buffer, which the process pulls in chunks as its readers do, and sends `player.open` with
  the box. The process opens the file on a thread of the player's own, answers `player.opened`
  (or the decoder's own words), and decodes ahead within its credit:
  - at most 6 pictures and 1 s of sound not yet taken by the shell, 4.6's caps; each step the
    shell takes what came and returns that much credit;
  - pictures of at most the box, 60 a second, each in parts of at most 1 MiB; sound as 48 kHz
    stereo float32 in pieces of at most 0.1 s; and an end.

  A seek starts a new epoch: what was on its way is dropped, and the credit starts again. A new
  box reaches the process, and the old box's pictures still on their way are taken. At most 16
  players run in one process.
- **What the shell refuses**: a picture larger than the largest box asked since the last seek,
  past the credit or past 60 a second; sound that is not whole frames or past the credit;
  parts that disagree; anything of an epoch the shell did not start or after the end. That
  player fails, saying what came (*its sandbox process sent a 128x72 picture for a box of
  64x36*), and is closed there. The process and its other players go on.
- **Routed by scope**: `start_sandbox` sets a route for the mount's scope beside its data's, and
  `make_player` gives a widget's `PlayerSource::feed` the route of the innermost scope it is or is
  under. `make_ffmpeg_player` presents that feed.
- **Never here instead.** With no process running, its players fail, *its sandbox process
  stopped*, and one opened then fails, *its sandbox process is not running*; a process that names
  no players fails it, saying so. The file is never decoded in the shell. `stop_sandboxed` fails
  the mount's players.
- **Found next to the program too** (2026-12-29). `sandbox_binary` looked next to libcvc and in
  `../bin` beside it. macOS's dyld names a library by its real path, past any link. So in
  `publish-cvcpkg.yml`'s ari-media check, whose prefix links the libcvc stage's `lib/`, libcvc
  named the stage's own directory. That directory has `ari-sandbox` and no `ari-sandbox-media`, so
  the shell started `ari-sandbox` and the video failed, *its sandbox process plays no media (its
  Hello names no players)*. No macOS ari-media published from 4.0.21 to 4.0.24. It now looks next
  to the program last, where the program's package installs the variant.
- **Left for later**:
  - this FFmpeg (cvcpkg's `ffmpeg-lgpl`) imports `user32` and `gdi32` once loaded: `avutil` for
    DXVA2 and `avcodec` through `ole32` for Media Foundation. A player's process therefore loads
    them, which SH17e's win32k lockdown forbids. cvcMedia's recorder uses neither, so a recipe
    built without `dxva2`, `d3d11va` and `mediafoundation` (or a decode-only variant for
    `ari-sandbox-media`) would remove them; a cvcpkg change. Done: `ffmpeg-lgpl` 7.1.2+cvc.4
    (cy-pca/cvcpkg#684) is built without them, and `ari-sandbox-media` has the win32k lockdown
    (5.7, SH17e-1);
  - cvcpkg's `ari-media` recipe builds cvcMedia on its own, without `ari-sandbox`, so its
    sandboxed applications' videos say their process plays no media until it builds and ships
    `ari-sandbox-media`;
  - (SH17d-7c) the `stream-*` verbs, below.
- **Tested**:
  - `ariadne_sandbox_players_test`, in a real `ari-sandbox-test`, whose players play a feed the
    test scripts (no FFmpeg):
    - a feed plays all of what the process decodes, in order, fit to the box, with its sound;
    - no more than its credit comes until the shell takes some;
    - a seek drops what came before it, and seeking again starts over;
    - a new box reaches the process;
    - an open that fails says the decoder's words;
    - a picture larger than its box fails that player only, at play though the shell may refuse
      it before the open returns (a player's open goes by its `player.opened` alone);
    - its players fail when its process crashes and when the shell lets it go;
    - a player that goes while its decoder waits returns at once, and the process answers on;
    - at most 16 at once, and an `audio:` widget's feed has no pictures;
    - eight players stepped at once all play whole: the process writes a frame at a time (its
      pipe's write holds a lock, since a write may go out in parts);
    - a message for a player it does not have is dropped, and one naming none refused;
    - with no process, or `ari-sandbox` (no players), the open says so;
    - `make_player` gives a widget the route of its innermost scope;
  - `ariadne_sandbox_process_test`, AVariantInstalledBesideTheProgramIsFoundThroughALinkedLib
    (POSIX): a copy of the test, run from a prefix with the program and a variant in `bin/` and
    libcvc's directory linked in as `lib/`, finds the variant beside itself. On macOS it failed
    before the fix; ordinary CI's macOS lanes run it, which build no FFmpeg and so no
    `ari-sandbox-media`;
  - `ariadne_sandbox_replica_test`, through a shell running an application in its own process: its
    `video:` widget's player gets the mount's route, and a feed from it opens in that process; the
    shell's own scope has none;
  - `cvcmedia_sandbox_player`, in `ari-sandbox-media`:
    - the clip decoded there equals the clip decoded here: the same pictures pixel for pixel, at
      the same times, and the same sound sample for sample; the tone is sound only; bytes that
      are no media fail there;
    - a player made with its route opens, plays, seeks and ends; when the process goes it fails,
      saying so;
    - on Windows the process has no FFmpeg loaded at start.

**SH17d-7c: the `stream-*` verbs of an application in its own process are the shell's.** 4.6
listed the granted `stream-*` verbs among what runs in the process. They do not, as built.
`stream-open`, `stream-info` and `stream-close` only open, describe and close a stream. What
produces into a stream or consumes one, besides a raster, is a cvcGL media verb that needs a
device or a call's link in the shell (`stream-capture-camera`, `stream-capture-audio`,
`stream-play-audio`, `stream-set-muted`, `link:`) or a room's (`room-publish`, `room-subscribe`).
The child may open neither (SH17-Q18, SH17e), and SH17d-7b moved decoding, not devices. So the
verbs stay granted host calls (`run_call`): each runs in the shell at the caller's scope, its stream
in the shell's document's table, where the media verbs find it. SH17d-7c makes that path whole.

- **Nothing of them in its state.** The shell marks an application's scope while its state is its
  process's replica (`stream_registry::set_process_scope`: `start_sandbox`, a finished move;
  cleared when its mount closes). A stream opened at or under it keeps no descriptor
  (`stream::open`), so neither its value nor its stats cross into the process's tree; the shell's
  consumers find it by its token in the registry, as they find a raster's.
- **Bounded.** `stream-open` there refuses, saying why:
  - a picture past the sandbox's caps (8192 a side, 40 megapixels), as its rasters are;
  - more than 32 streams of its open at once (`kSandboxStreamsMax`);
  - frame pools past 512 MiB in all (`kSandboxStreamBytes`; a pool is its frame's bytes by the
    slabs its subscribers' rings and its producer need, `stream::pool_bytes`).
- **Owned by the application.** The document's stream table records the scope each stream is for:
  the one that opened it, or that took it (`room-subscribe`'s proxy, whose token is its
  publisher's). `quit_app` closes them (`close_scope_streams`): when it quits, its process stops,
  it restarts or its mount closes. Each companion's hold goes first (`add_stream_closer`: cvcGL's
  audio players, their pumps joined and their sound devices closed), then each stream, its producer
  joined. Before, they lasted until the shell's Runtime went. The same holds in process, where an
  application's streams keep their descriptors.
- **A move.** A stream an application holds in process keeps its descriptor in its state and its
  producer in the shell, so a move is refused while it has one, naming it (*it has 1 stream open
  (...), which a move does not carry yet*). Once moved, its streams are opened as above.
- **Left for later**:
  - a stream's `seq` and `evt` events go to the shell's scheduler, so an application in its own
    process reads its stream with `stream-info`, not by waiting on those channels;
  - a closed stream's descriptor keeps its stats as data, which holds a move (5.6) until the
    application deletes it;
  - the frame pools are bounded by the 512 MiB above, not counted in the mount's memory.
- **Tested**:
  - `stream_test`: a stream opened under a marked scope keeps no descriptor and installs its token,
    the innermost marked scope is named, another app's registry has none, and unmarked one keeps
    its descriptor again;
  - `ariadne_sandbox_programs_test`, through a real `ari-sandbox-test`:
    - a stream it opens is fed here by a producer (as a camera's would be, through a granted test
      verb), drawn by a consumer here, and live with frames by `stream-info` from its process; it
      is in neither tree and the replica refused nothing; `stream-close` there closes it here;
    - its streams close when its process stops and when it quits;
    - a picture past the caps, pools past 512 MiB and a 33rd stream are refused, saying why;
    - in process its stream keeps its descriptor, opens unbounded by those caps, and goes when it
      quits, its descriptor saying *closed*;
  - `ariadne_sandbox_move_test`: a stream it holds refuses a move, naming it; closed, it moves, and
    a stream it opens there keeps nothing in state.

**SH17d: a moved application's decodes.** The route 5.6 left for later: an application SH17f
moves out had no decode route, so what it bound after the move was still decoded in the shell.
Now its slot gets the routes an application that opened in a process of its own gets, at the hook
5.6 named, and its process is started as an open's is.

- **Two helpers in `ariadne.cpp`**, each the one copy of what it does:
  - `Runtime::Impl::sandbox_launcher()` makes the shell's `SandboxLauncher` at its first process
    and returns it. `start_sandbox` and `begin_move` both start their processes from it, so a move
    that starts the shell's first process picks the binary an open would: `ari-sandbox-media` in a
    shell that plays media (SH17d-7b). Before, `begin_move` made it with the plain options, and a
    shell whose first process was a move's started `ari-sandbox` for every application after it,
    whose players fail.
  - `Runtime::Impl::route_decodes(MountSlot &)` makes the slot's `SandboxDecodeRoute` and
    `SandboxPlayerRoute` the first time and registers them for its scope (with the data store, the
    image cache, its scene's sources and its players), then gives both the slot's process.
    `start_sandbox` calls it as before. `finish_move` calls it after the slot takes the process,
    replica and link and is marked as its own process, and before `thaw`.
- **What crosses and what stays.** A request takes its process when it is bound
  (`DataStore::bind`), a picture when the cache is asked for it, a player when it is made, and a
  scene's nodes when the scene is first realized. So what the application bound before the move
  stays decoded in the shell, a reload too, and what it binds after goes to its process. Its scene,
  realized when it opened, keeps its files read here. While it moves (the sent phase) it has no
  buffers on offer: they are its route's (`SandboxDecodeRoute::set_process` attaches a
  `SandboxBuffers` and the pipe's chunk source to the process), and the move's own parts are
  control messages, not chunk requests.
- **Tested** in `ariadne_sandbox_move_test`:
  - once moved, its slot has both routes, given its new process, and its widgets a player route;
    a data entry it loads after the move is decoded there, and one it loaded before is reloaded
    here;
  - a move that starts the shell's first process starts `ari-sandbox-media` where it is built, as
    an open does: its Hello names players.

**SH17d: `ari-sandbox-media` from another build falls back on `ari-sandbox`.** Its Hello names
the build it was made with, and the shell refuses another build's (*ari-sandbox is from another
build*). A stale `ari-sandbox-media` (an old dev build, a libcvc published again at a new
`+cvc.N` without rebuilding ari-media) made every sandboxed application in the shell fail to
start, not only its players.

- **The launcher holds the fallback.** `SandboxOptions::fallback` (and `fallback_args`) is the
  binary to start in `binary`'s place; `sandbox_launcher()` sets it to `ari-sandbox` when it picks
  `ari-sandbox-media`. `SandboxLauncher::fall_back(p)`, for a process refused as from another
  build and started from the binary, switches the launcher to the fallback for good and says
  whether `p`'s start is worth trying again. A process started from the fallback never is, so a
  start is tried once more at most.
- **The shell tries it once more.** `Runtime::Impl::falls_back` asks the launcher and says why in
  the log and the feed, once (*ari-sandbox-media is from another build (...; this shell's libcvc
  is ...): its sandbox processes start from ari-sandbox instead*). Where a start is refused before
  its Hello, the shell starts it again: an open (`open_or_start`), an application opened again
  (`watch_sandboxes`), a move's process (`step_moves`, starting phase). Its players then fail as
  they do with no `ari-sandbox-media`, saying it plays no media.
- **Tested**:
  - `ariadne_sandbox_process_test`: with no fallback a refused process is not worth trying again;
    with one, each process refused from the binary is, later starts are the fallback's and run,
    and one that runs, or stopped for another reason, is not;
  - `ariadne_sandbox_move_test`: with `ari-sandbox-test` stamped as another build
    (`--test-build-id`) and itself as the fallback, an application opened in its own process and
    one moved there each start from the fallback and run, the feed says why, and the move is not
    rolled back.

**SH17d-8: SH1's shipped examples and the SH3 goldens, each application in its own process.**
4.6's last check, "none of them hits a cap", and the goldens drawn the same with SH17 on. In two
PRs: SH17d-8a, the check, the goldens and the two fixes the check found; SH17d-8b, a world's
inputs.

- **The check** (`ariadne_sandbox_examples_test`). Each shipped example (53, in
  `examples/ariadne/documents`, its `apps/`, and `examples/ariadne/terminal`) is mounted as a
  document from a file, in batches of 16 (SH17-Q19), once in a shell that keeps it in the shell's
  process and once in one that gives it a process of its own (a real `ari-sandbox-test`). Each
  runs 60 frames and does the same both ways: it opens both ways or neither, a refused one is
  refused for the same reason (SH12), and it is held to a document from a file's budget both ways
  or neither. In its own process its replica refuses none of its writes, none of its decodes
  fails, and it keeps within its memory.
- **What it found**, at master `c36ed7308`. 34 examples ran in their own processes. 19 are
  refused both ways for the same reason: each asks for what a document from a file may not have
  (the network, a stream view, a file outside its directory, `params.defaults`, OIDC, the
  clipboard, a volume filter, `quit`). No decode failed. There were three differences, each
  settled by the coordinator (coordinator 2026-12-19, Joe can say no):
  1. **init: was held in its process.** It ran on the mount's frame account, so fem_gallery's
     init was held at a document from a file's 20000 steps a frame there and ran whole in the
     shell's process. The ruling: "init in the child: yes. The child's init draws from no frame
     account. Keep it bounded by exactly the caps run_init has in process (10M steps, 5 s)".
  2. **Its own windows.** A document that opens or closes its own window, or picks its own tab,
     writes `tree.<id>.open` or `tree.<id>.tab`, and the gate refused all of `tree` as the
     shell's (fem_gallery, nav_city_drive, nav_city_swarm, nav_fog_ghost, volume_grid_contours).
     The ruling: "tree.<id>.open and tree.<id>.tab from the child: yes, with one limit. Admit only
     ids of windows the app's own document declares. A child must never open, close or switch
     tabs on another app's window or a shell window. The last applied write wins, as for
     viewers.main.camera.*. Everything else under tree stays refused."
  3. **A world's inputs.** nav_fleet_swarm's rally points, restart and fleet settings were refused
     as "a key its world owns" (24 writes in 60 frames). The ruling, option (a): "Each world
     subsystem declares its input keys in one list beside its reader. While the world runs, the
     gate admits those and refuses the rest." The lists are constant data (no registry filled at
     static init, nothing writable at namespace scope); `scene.world.source` is in the scene
     subsystem's list; a check keeps each list in step with what its reader reads. SH17d-8b, in a
     PR of its own.
- **init: runs to run_init's caps** (SH17d-8a). The process's `start` gives an `init` no account
  (`sandbox_programs.cpp`), and runs it to `kSandboxInitMaxSteps` (10M) and
  `kSandboxInitMaxSeconds` (5 s), run_init's `kInitMaxSteps` and `kInitMaxSeconds`. One past them
  is stopped, and the shell says so in run_init's words, both ways.
- **Its own windows' `open` and tab sets' `tab`** (SH17d-8a).
  `MountWriteGate::set_own_windows(windows, tabs)` holds the ids; `feed_replica` gives them, from
  the mount's tree as the loader built it (`own_windows` in `ariadne.cpp`): each window's id (its
  label when it has none), not the loader's scene window; each tab set with no `bind:`, by its id
  or `tabs:<label>`, as the shell keys it; none of a document it loads (a child with a scope of
  its own). A component's `{placeholder}` in an id (`cam_{i}`, `{tf_window}`) stands for one or
  more characters. A value (`set_value`) on `tree.<id>.open` of one of its windows, or on
  `tree.<id>.tab` of one of its tab sets, is admitted; anything else under `tree` is still "a
  key the shell owns (tree)": another id, another leaf (`raise`, a geometry), a delete or reset.
- **A world's inputs** (SH17d-8b). `world_inputs.h` holds what they share. Each subsystem's
  input keys are one constexpr list beside its reader:
  - `kVehicleInputs` (`world_vehicles.h`): `selected`, `spawn.*` as the selector writes them,
    `spawn.request`, `remove.id`, `remove.request`, `clear.request`, `sense`, `avoid`, `watch`,
    `pick.at`, `pick.fleet`, and a fleet's `restart.request`, `reseed.request`, settings, `size`
    and `rally.{t}.x` and `.y`;
  - `kEntityInputs` (`world_vehicles.h`): an entity's `intent.*`, `force.*` and `pose.*`, and
    `poses`;
  - `kSpawnInputs` (`world_spawns.h`): the tool, the tag, the policy and scope, the requests and
    `pick.seq`, `hit`, `phase`, `x` and `y`;
  - `kPhysicsInputs` (`scene_world.h`): `enabled`, `telemetry_hz` and `hash`;
  - `kSceneWorldInputs` (`scene_world.h`): `source`.

  A `{name}` segment stands for any one segment. While the world runs, the gate admits a value
  on a listed key and refuses the rest of the subsystem's keys as before: its outputs, keys no
  reader reads, and anything but a value. Each reader names the inputs it reads as a
  `world_input_name`, made at compile time from its list (`vehicle_input("fleets.{f}.size")`,
  `spawn_input`, `entity_input`, `physics_input`, `scene_world_input`). One its list lacks does
  not compile, so a new input cannot be read without being listed. The entities' leaf arrays
  are made from their list. A test checks the other way: each listed input is still named by
  its reader. A widget's own writes (an input field's, a viewport's `pick:`) are the shell's, so
  the gate never sees them. Left for later: an extra scene's physics key (`scenes.<id>.physics`,
  cvcGL's `AriRuntime`) is outside the keys the gate gives the world, as it was before SH17d-8.
- **The goldens** (SH17d-8a). `scene_windows_own.ari` and `main_view_own.ari` are SH3's
  `scene_windows` and SH6's `main_view` with the slot's `processes: { own: true }`, so each
  application, a document from a file, runs in `ari-sandbox`, which reads its scene's sources and
  decodes its data. `cvcgl_ari_golden` draws them against the same pictures
  (`GoldenCase::picture`; it never writes them from these), stepping until each mounted
  application has opened (its process answered), then a load's frames again so that its scene is
  realized, then its work and volren waits. Each checks that its applications run in processes of
  their own. Here (Intel Arc) both match the in-process pictures with no pixel differing. SH12 has
  no golden of its own.
- **Tested**:
  - `ariadne_sandbox_examples_test`, above. With SH17d-8a every example does the same both ways,
    but for a world's refused inputs, which it counts until SH17d-8b; with SH17d-8b its process's
    replica refuses none of any example's writes;
  - `MountWriteGateWorld.WhileItRunsItsInputsPassAndTheRestIsItsWorlds`: with no world, as
    before; while it runs, an input of each subsystem passes (a fleet's rally point, an entity's
    intent, `scene.world.source`), and an output (a fleet's count, `physics.stats.hash`), a key no
    reader reads, a delete on an input and a delete of `scene` are refused;
  - `Replicated.AShellOwnedKeyIsRefusedAndAnsweredWithItsValue`, through the pipe while the
    world runs: a fleet's rally point lands, and its count is refused;
  - `WorldInputs.EachListedInputIsNamedByItsReader`: each list against its reader's source, and
    none listed twice;
  - `Programs.ItsInitRunsToRunInitsCapsAsInTheShellsProcess`: an init that needs three frames'
    steps runs to its end in its process and is never held, as in the shell's (without the fix it
    was held 48 times); one that never ends is stopped at the caps, in the same words both ways;
  - `MountWriteGateWindows.ItsOwnWindowsOpenAndTabPassAndNothingElseUnderTree`: its own ids,
    a row's id that fits a placeholder, and nothing else (another window, the shell's, a
    placeholder with nothing in it, a window's id as a tab set's, another leaf, a delete);
  - `Programs.ItsOwnWindowsOpenAndTabAreItsAsInTheShellsProcess`: its program closes its window
    and picks its tab both ways, over the shell's values; in its process, another window's
    `open` and its window's `raise` are refused;
  - `cvcgl_ari_golden`'s `scene_windows_own` and `main_view_own`.

**SH17d-9: a dataset's status, read in its own process.** Found with SH17g's golden and a check
of the shipped examples. A data store entry (`<scope>.data.<name>`) is a read-only transparent
link to its store node (`data.<key>` at the app root), outside the mount, so by 5.4's rule it
crossed as its node's own value. In its own process, `(state-get "data.<name>.status")` read
nothing. hls_surface, material_classes, protein_features_lab, tight_cocone_lab and volume_filters
each start their work in `on_tick` once their data reads `ready`, so in a process of their own
they never started. `(data-status NAME)` is a call to the shell, so open_volume's gate worked.
Joe's ruling: fix it, read-only, for those leaves alone.

- **What crosses.** Each frame `feed_replica` gives the replica the datasets bound under the mount
  (`DataStore::entries_under`, the entries the store linked and has not forgotten, each with its
  store node; `SandboxReplica::set_datasets`). For each one whose entry links to its store node
  now, and lies under no settings hole and no link the child holds, the child's replica has the
  store's `status`, `error` and `progress` (`kDatasetStatusLeaves`) under the entry, as plain
  values:
  - in the snapshot at open;
  - each time the store changes one (pump, by the store node's revision, read before its value,
    so a change between the two goes again the next frame).

  A leaf the store does not have is not sent. One it no longer has, or a dataset no longer bound
  (closed, or its entry linked to another store node), goes from the child. Nothing else of the
  store crosses: its outputs, its other keys (`rev`, `uri`, `bytes` and the rest) and the entry's
  own value stay the shell's.
- **Read-only.** The write gate holds the datasets' entries (`MountWriteGate::set_datasets`).
  - A write at or below one of the three leaves is refused ("a key the shell owns (its dataset's
    status)"): on the pipe, and again at the apply, so a dataset bound since the write was
    admitted counts.
  - So is a reset or a delete that takes one ("a delete that takes its dataset's status with it").
  - A refused one is answered with the store's value, and a key below a leaf with its removal.
  - The shell's own journal never sends a node the entry holds of its own under a leaf.

  The entry's other keys are judged as before: a read-only link's own value and children.
- **Not crossed, for a ruling.** volume_filters also waits on `(state-data-get "data.ct.original")`
  before it starts. That is an output the document puts itself, with `data-put`
  (`DataStore::set_output`), from `(state-data-get "data.ct.volume")`, the decoder's volume. Both
  are outputs of the store node, which do not cross, so its start still never comes in its own
  process. Ruled 2026-12-25: they cross by reference (SH17d-10, below).
- **Tested** (`ariadne_sandbox_replica_test`):
  - `MountWriteGateDatasets.ItsStatusErrorAndProgressAreItsStores`: each leaf, below one, a
    delete and a reset that take one, at the apply too, and the entry's other keys as before;
  - `Replicated.ADatasetsStatusIsReadInTheChildAndWrittenByTheShellAlone`, against a real
    ari-sandbox-test: at open, loading then ready, the child's writes refused and answered, a
    delete that takes one, the entry linked to another store node, and no longer bound;
  - `Shell.ADocumentThatWaitsForItsDataStartsInItsOwnProcess`: tight_cocone_lab's gate, reduced,
    starts in its own process; a dataset whose file is missing is read with its error; a write to
    a status from its process is refused and answered.

**SH17d-10: a dataset's outputs, by reference.** volume_filters' `on_tick` puts the decoder's
volume again under another name and starts once that one is there:
`(data-put "ct" "original" (state-data-get "data.ct.volume"))`, then
`(not (is-null (state-data-get "data.ct.original")))`. In its own process neither output was
there, so it never started. The ruling (2026-12-25, via the coordinator): the shell lets the
document copy an output by name, with no change a document can see, and the dataset's `rev`
read-only beside its status. Choice (A): the child holds each output by reference, and the shell
puts the store's own payload in its place. Not (B), an output that crosses itself: a call's
arguments are at most 64 KiB of CBOR (4.5), and a volume is megabytes, so it would need a bulk
path, and a copy of each output in the child, for a document that only passes it on.

- **Presence.** For each dataset SH17d-9 mirrors, each output of its store node is in the child's
  replica under the entry (`<entry>.<item>`): each child of the store node that is no key of the
  store's own (`data_store_key`: status, error, progress, bytes, sha256, uri, canonical, as,
  size, rev, files) and whose payload a program reads as a data object (`state-data-get`; not a
  value, read as a copy, nor bytes). Its node has the store's value, and on its `data()` a
  `SandboxDataOutput {id}`, the reference the shell gave it, under its own codec
  (`register_sandbox_codecs`, which ari-sandbox registers on its replica's shard at open). The
  reference is the replica's, a new one for each store node an entry's output is given for; a new
  payload on the same node keeps it.
  - It goes as the status leaves go (in the snapshot at open, and each time the store node's
    revision moves); one the store no longer has, or a dataset no longer bound, goes from the
    child.
  - A payload is looked at again only when its node's revision moves.
  - `rev` joins the status leaves (`kDatasetStatusLeaves`): a document polls it to see an output
    change.
- **Read.** `(state-data-get "data.ct.volume")` in the child returns a data object, as in process,
  so `is-null` is false once the output is there.
- **Crossing.** The child encodes a host call's arguments with a handle table
  (`SandboxOutputHandles`): a reference crosses as its id, under `kCborHandleTag`. Any other data
  object still does not cross, with 4.5's `TypeError`.
- **Resolving.** `run_call` decodes them with `SandboxOutputLookup` over the mount's replica: an id
  names one of the outputs its datasets have now, and reads as a data object of the store's own
  payload, as `state-data-get` gives it in process. An id that names none refuses the call with a
  `TypeError`. The verb then runs as before: `data-put` copies the output inside the store.
  Nothing bulk crosses either way, and no data object crosses back.
- **Read-only.** The gate holds the outputs it sent (`MountWriteGate::set_dataset_outputs`, each
  frame and at open): a write at or below one, or a reset or delete that takes one, is refused
  ("a key the shell owns (its dataset's output original)"), and answered with the store's value
  and the reference.
- **Left for later.** An output a program reads as a value or as bytes does not cross. A program
  that stores a reference elsewhere in its own state keeps it in its process alone: the gate
  refuses its codec from the child. A job's debug print shows the reference's C++ type, not the
  payload's.
- **Tested** (`ariadne_sandbox_replica_test`):
  - `MountWriteGateDatasets.ItsStatusErrorAndProgressAreItsStores`: `rev` and an output, below
    one, a delete that takes one, at the apply too;
  - `Replicated.ADatasetsOutputsAreInTheChildByReference`, against a real ari-sandbox-test: at
    open, read back through `SandboxOutputLookup` as the store's payload, a new payload, a new
    output, a value and bytes left out, writes to an output and to `rev` refused and answered, an
    output removed, the entry linked to another store node;
  - `Shell.ADocumentPutsItsDataAgainUnderAnotherNameInItsOwnProcess`: volume_filters' gate,
    reduced, starts in its own process, and the store's `original` is the decoder's volume, the
    same object. It fails without SH17d-10.

**SH17d-11: the action caps an application asks for itself.** Found in SH17d-10's trial on #2101's
master. A mounted document may set its own action caps, up to the most its outer document allows
(`limits.own_max.<cap>`), in its `state:` or from its programs (ARIADNE_SPEC.md 7.5, guide 2.2).
Its `state:` counted in its own process too, as the shell writes the seeds. What its programs wrote
did not: the gate held every key under `ariadne`.

- **Taken.** A value on `ariadne.limits.action_max_steps`, `action_max_time` or
  `action_max_memory` of the mount itself (`kOwnActionCaps`). Every other key under `ariadne` is
  still refused, one above or below those three included, and so is anything but a value on them. A
  document withdraws a request with an empty value.
- **A request, no more.** `Runtime::Impl::action_caps` reads it in the shell at each submission,
  as it reads one written in the shell's process: it counts only when the entry's
  `limits.own_max.<cap>` is there, held to that and to the outer document's own cap. Those leaves
  are the shell's, outside the mount, where the gate takes nothing.
- **Tested.**
  - `MountWriteGateCaps.ItsOwnActionCapsPassAndNothingElseUnderAriadne`
    (`ariadne_sandbox_replica_test`): the three, their neighbours under `ariadne`, another mount's,
    the root's and the shell's leaves;
  - `Programs.ItsOwnActionCapsAreARequestAsInTheShellsProcess` (`ariadne_sandbox_programs_test`),
    in the shell's process and in its own: a request not allowed, allowed, over the most, over the
    shell's own cap, and withdrawn; and writes to another application's caps and to the shell's.

### 5.6 As built in SH17f

SH17f is one PR. It adds no scheduler API: it uses Stage M's family calls as section 6 left them
(#1767 changed none of them), and adds one field to `restore_env`.

**Where it is.**

- The shell's side is in `ariadne.cpp`: `MoveOut`, a move under way, which a `MountSlot` holds
  until it ends; `can_move_out`, `begin_move`, `move_if_wanted`, `step_moves`, `try_move`,
  `finish_move`, `restart_move`, `roll_back_move` and `move_holds`. Each frame's step runs first in
  `watch_sandboxes`.
- The child's side is in `SandboxPrograms` (`sandbox_programs.cpp`): `adopt`, `thaw` and `post`
  from the shell, `adopted` back.
- `inc/cvc/ariadne/sandbox_move.h` holds the protocol, its constants (`kMoveTrySeconds` 1,
  `kMoveAckSeconds` 5, parts of 1 MiB, at most 64 MiB), the subtree codec, and the per-app
  forwarder for moved pids.

**The move.**

1. **Started** from the application's menu (*Move to its own process*, `builtin_event`'s
   `move-out`), or by `reconcile_mounts_once` when the slot's `processes.own` is on while the
   application runs in process (`move_if_wanted`). It is offered for a top-level application from
   a file or the network, running in the shell's process, in a shell whose `SandboxOptions` can
   start processes, under a local parent. The new process starts at once (`starting`); the
   application runs on in process until it answers.
2. **Tried** each frame (`trying`, `try_move`), on the host thread between pumps, under the
   document scheduler's `pump_owner_scope`:
   - the family is every live process with the Runtime's owner whose scope is under the mount, as
     `quit_app` finds them;
   - a member in an action or spawn group (S3b, S3d) refuses the try: one scheduler must hold the
     whole family;
   - each member is frozen (MC.3a), then one `snapshot_family` writes them all with the mount's
     subtree and its residents' tick channels as the key roots. Any refusal (MC.6's checks: a
     call in flight, data work, a lock held or waited for, an outsider sharing an object) thaws
     them all, and the reason is kept. (A program's `msg-send` carries text or bytes in a new
     envelope, so a family shares an object with an outsider only through the host: a value the
     shell posted both on the family's key and on another, where it waits.)
   - before the snapshot, the mount's subtree is walked (`move_state_refusal`, links not
     followed): a node holding data refuses the try, naming the node. The mount's state crosses
     as values through the replica, which carries no node's data, so what the application stored
     with `state-data-set` (bytes, a value, an object instance as DI-3 stores it) or a host put
     there would be lost in the process. The family runs on here with it. A data entry is not
     under the mount (the data store's root), so it does not hold a move;
   - after `kMoveTrySeconds` from the first try, the move is given up with the last reason.
3. **Sent.** The snapshot is a state subtree, which the move carries as CBOR
   (`encode_move_snapshot`: a flat pre-order list, so depth costs no stack). A node holding a host
   object (`data()`) refuses it. The shell opens the new process's replica, so the mount's state
   goes first, then a link with the budgets and each member's scope. Then `adopt` goes in parts,
   the last one carrying the manifest: each member's pid and what the shell kept it as (a mount's
   resident with its channel, body and functions; a started program with the id its end is
   reported under, whose `done` the link's pending table now holds; or a child). The family stays
   frozen in the shell (`sent`). An action started under the application meanwhile is held, and its
   resident is neither restarted nor woken (`move_holds`). Until the move finishes, the new
   process's replica is the move's (`MoveOut::replica`), not the slot's. Each frame
   `feed_move_replica` lends it to the slot for one `feed_replica`, so whatever that function gives
   a replica (the holes, 5.4's links, the world's keys) reaches it as it reaches a slot's. The
   move's replica is made as a slot's is, so it checks SH17d-1's buffer codecs (5.5) from the
   start. `measure_mounts` weighs a replica's buffers through `slot.replica` only, so it does not
   weigh the move's until the move finishes; there is nothing to weigh before then, since the
   child restores the family frozen until `thaw`.
4. **Restored** in the child: `restore_family(..., family_pids::keep)`, each member in a context
   its program host builds for the member's scope, as a started program's (MC.7), charged to that
   scope's frame account (`restore_env::account`, which `restore_with` and `restore_family` now
   apply). The kept pids join `foreign_pid`'s own set, so the child's `ps`, `kill`, `pause` and
   `resume` take them. Then it answers `adopted`.
5. **Finished** on an empty refusal (`finish_move`):
   - `set_moved_place` points the router's forwarder for `sandbox:<sub>` at the process, so the
     shell's `(kill PID)` for a moved pid reaches it there (MC.8; only a kill is forwarded);
   - `moved_away`, then the copies are killed and reaped, and the bookkeeping that named them goes
     (`live_actions_`, the residents, now the process's, `spawned_children_`);
   - `take_pending_messages` gives what was sent on the family's keys since the snapshot, which go
     on as `post`;
   - the process, replica and link become the slot's, the slot is marked as its own process, and
     `thaw` lets the family run there. The held actions are submitted again, now to the process.
6. **Rolled back** on a refusal, when the process stops, after `kMoveAckSeconds` with no answer,
   when the application closes, or on Quit: the family is thawed in the shell, the process is
   killed, held actions are started in process, and the feed says *&lt;name&gt; was not moved to
   its own process: &lt;why&gt;*. A move the setting began and gave up on is not tried again until
   the setting goes off and on (`move_given_up`).

**A delivery while the snapshot crosses.** A frozen receiver still takes a delivery (MC.3a), and its
copy in the child, restored from the snapshot, still waits for it. So the shell records what each
member parked on a channel waited for at the snapshot. If, at the answer, one no longer waits for
it, the try is void (`restart_move`): the family is thawed and runs on here with the message, the
process is killed, and a new one takes the next try within the same second. The shell's own posts
on the family's keys are only its tick wakes, which `move_holds` stops while it is frozen; this
covers a post from the host and a send from one of the shell's programs.

**Tested** in `ariadne_sandbox_move_test`, against a real `ari-sandbox-test`, through the shell:

- `AFamilyMovedMidRunEndsAsAnUnmovedOneDoes`: 400 frames of work moved part way; the same result
  and the same step count as an unmoved run, and nothing of it left in the shell's process;
- `ScopesThatForksShareStayShared`: a fork's child and its parent, moved while both wait, still
  share a list and a closure's scope;
- `ParkedReceiversGetTheirMessages`: a receiver moved while parked gets, in order, the messages
  that waited on its key and those sent after; `AMessageTakenWhileItCrossesIsNotLost`, with
  `--test-slow-adopt`, a message the shell posts while the snapshot crosses;
- `RefusedWhileACallIsInFlightThenMadeOnceItEnds`, `RefusedWhileALockIsHeldThenMadeOnceItIsLetGo`
  and `RefusedWhileAnObjectIsSharedWithTheShellThenMadeOnceItIsNot` (a list the shell posted to
  the application and to a channel of its own: moved once a program of the shell's took the
  other message);
- `GivenUpAfterASecondWithTheReason`;
- `AFailureLeavesTheInProcessFamilyRunning` (`--test-refuse-adopt`) and `NoAnswerIn5sRollsItBack`
  (`--test-ignore-adopt`);
- `TurningTheSettingOnMovesARunningApplication`: the resident moves with its pid, `init:` does not
  run again, and the shell's `(kill PID)` for the moved pid reaches it, after which the process
  restarts the resident with a pid of its own range;
- `AnObjectInstanceKeepsItsClassAndIsRebuiltWithTheReadersThere` (DI-1 to DI-7, #1764): an
  instance in the family's heap keeps its class and methods in the process, and one stored there
  after the move is rebuilt with the class its name means in a frame the move restored, as in an
  unmoved run;
- `DataItStoredHoldsTheMoveUntilItIsDeleted`: an instance stored with `state-data-set` before the
  move gives it up, naming the node; once deleted, the application moves;
- `MoveSnapshot.ASubtreeCrossesAndAHostObjectDoesNot` and
  `MoveSnapshot.DataUnderTheMountRefusesAMoveAndALinkIsNotFollowed`.

**Left for later.**

- Data stored under the mount holds the move rather than crossing with it. Carrying it means
  sending each node's data with the state (a stored value through the value codec, bytes as
  they are) and admitting it on the process's side.
- A family with a member in an action or spawn group is refused rather than gathered from its
  groups first.
- Of the controls the router forwards for a moved pid, only a kill reaches the process: the
  protocol has no pause, resume, signal or priority for one pid, so the forwarder refuses those.
- SH17d's decode route (3b, #1797) is given since *SH17d: a moved application's decodes* (5.5):
  `finish_move` calls `route_decodes` before `thaw`. In the sent phase, per-replica work keyed by
  `slot.replica` in `pump_sandboxes` does not reach the move's replica; work added to
  `feed_replica` does.

### 5.7 As built in SH17e

**The split.** One PR per platform, Windows first:

1. **SH17e-1, Windows** (this section, below): the token, the job, the mitigations, the shell's
   check at `Hello`, the memory limit, the probes. `confined()` is true on Windows.
2. **SH17e-2, Linux** (below): `PR_SET_NO_NEW_PRIVS`; seccomp-bpf always (`clone3` returns
   `ENOSYS`); the user, mount, PID, network, IPC and UTS namespaces where they work, tested by
   use, with a pivot into an empty tmpfs; Landlock with no file access where they do not; the
   rlimits; the shell's check (`Seccomp: 2`, `NoNewPrivs: 1`, the namespaces or the Landlock
   domain); the probes, with namespaces and with seccomp and Landlock alone.
3. **SH17e-3, Linux's delegated cgroup** (below): a systemd transient scope with `Delegate=yes`,
   and per process `memory.max`, `memory.swap.max` 0, `pids.max` and `cpu.max`, the kill read
   from `memory.events`.
4. **SH17e-4, macOS** (below): `sandbox_init` with a deny-default profile; the footprint watch
   four times a second; the shell's check; 5.1's record of the children's pids, killed at the next
   start; the probes on the macOS leg.
5. **SH17e-5, OpenBSD and FreeBSD:** `pledge("stdio")` with an empty `unveil`, and
   `cap_enter()`. Code only: `confined()` stays false there until a BSD leg runs the probes.
6. **SH17e-6, the settings:** the setting that refuses a sandboxed document where its process
   cannot be confined, then `processes.own` on by default where confinement exists, after
   SH17d-8.

**SH17e-1, Windows.** `src/cvc/ariadne/sandbox_confine.{h,cpp}` is the shell's side and
`src/ari-sandbox/confine.{h,cpp}` the process's.

- **The tokens** (Chromium's `LowerToken`).
  - The process is created suspended (`CreateProcessAsUserW`) with the lockdown token as its
    primary token: every SID of the shell's token deny-only, the NULL SID as its one restricting
    SID, and no privileges. Such a token opens no file, key, socket or process.
  - Its first thread impersonates, from before it runs, a restricted token whose restricting SIDs
    are the shell's own enabled ones, with no privileges, so the loader and the warm-up read the
    package's DLLs wherever it lives (a cvcpkg prefix in the user's directory).
  - Both are created at low integrity. Once the warm-up is over, the process stops impersonating
    (`RevertToSelf`) and closes the registry keys cached while it did, then sends `Hello`. At
    that `Hello` the shell lowers its token to untrusted integrity (`TOKEN_ADJUST_DEFAULT` on the
    child's token), as Chromium's delayed integrity level does, and then checks it.
- **The process kind.** It is started with `DETACHED_PROCESS`, not `CREATE_NO_WINDOW`: a console
  host started for it under the lockdown token in a one-process job fails its initialisation, and
  the process with it (`0xC0000142`). Its output goes to the log pipe as before.
- **The job.** Besides kill on close and die on an unhandled exception (SH17a): one active process;
  the UI restrictions (desktop, display settings, exit Windows, global atoms, USER handles, the
  clipboard, system parameters); the process memory limit; and the launcher's completion port. The
  CPU rate cap is not set (optional in 4.7).
- **The mitigations, at creation:** win32k system calls off, no child processes (the child process
  policy), no images from remote or low-label files, strict handle checks, extension points off,
  dynamic code prohibited. `ari-sandbox-media` gets the same. It first ran with win32k calls on,
  since cvcpkg's ffmpeg-lgpl imported `user32`, `gdi32` and `ole32`, and so was not
  `confined()` (coordinator's ruling: confined means every part of 4.7, win32k included). Its
  follow-up pins `ffmpeg-lgpl` 7.1.2+cvc.4 (cy-pca/cvcpkg#684), built without DXVA2, D3D11VA and
  Media Foundation, whose libraries import none of the three, and drops the exception: a media
  application now has no badge on Windows. It loads FFmpeg in its warm-up
  (`cvc::media::warm_up_media_decoder`), since a confined process can load no library, so one
  that plays nothing now loads it too (5.5 had it load at the first decode); `ari-sandbox` has no
  FFmpeg.
- **The shell's check**, at `Hello`, before the application's first byte: its integrity is
  untrusted; its token's only restricting SID is the NULL SID; its user and groups are deny-only;
  it holds no privilege; none of its threads impersonates; each mitigation above is set; its job
  holds it, with its limits. Any that fails stops it: *ari-sandbox could not be confined
  (&lt;what&gt;)*, and the application stops with that reason.
- **`confined()`** is that check's result, for `ari-sandbox-media` as for `ari-sandbox`.
  `sandbox_processes_confined()` says whether this build
  confines the processes it starts: Windows 10 or later, whose child process policy it needs. The
  build declares Windows 7's API (`_WIN32_WINNT` 0x0601), so `sandbox_confine.cpp` declares
  Windows 10's for itself and finds `GetProcessMitigationPolicy` at run time; on an older Windows
  the process runs unconfined, badged. `SandboxOptions::confine` off starts SH17a's unconfined
  process: the *not isolated* badge's tests use it.
- **Memory** (4.8). `SandboxProcess::set_memory_limit(cap)` sets the job's limit at the cap plus
  the process's private memory at its `Hello`. `sync_replica` passes the mount's
  `budget.memory` each frame while the application runs; the job is set again only when it
  changes. Past it an allocation fails; the job's port says so, and the launcher stops it:
  *killed: out of memory (past its N MiB)*. The decode-only process has no limit yet.
- **Coverage** (ACV-5). A confined process cannot write its shard. Its replica's coverage tables
  have a sink (`coverage_tables::shard_sink`) that sends the shard to the shell as a `coverage`
  message; the shell checks it (`from_json`), names its host `ari-sandbox...`, sets its pid, and
  writes it into the directory `CVC_ARI_COVERAGE` named as the process started; frames are 4 MiB
  at most and a process sends 64 shards at most. The shard crosses in ACV-8's format, its
  `tests` list (each test's part of its counts) with it, and the shell writes what it read, so
  the report reads a process's tests as it reads the shell's. The process puts no test in force
  itself: ACV-8 credits what it runs outside every test. A shell started unmeasured drops the
  shard and the process runs on (`AriSandbox.AShellNotMeasuredDropsTheShardsItsProcessSends`,
  with ari-sandbox-test's `test.coverage`, whose shard has a test the written one keeps).
- **ImageMagick.** Its formats (TIFF, AVIF, HEIC, WebP without libwebp) cannot be decoded in a
  confined process: libcvc delay-loads ImageMagick, which imports `user32` and `gdi32`, and the
  process can load no library. `magick_decode_memory` refuses them by name there rather than let
  the loader's exception end the process.
- **The probes.** ari-sandbox-test is built with `CVC_SH17_PROBES`: a `test.probe` message tries
  one thing from inside and replies `denied: ...` or `allowed: ...`. `--test-keep-token` skips the
  revert, so the shell's check fails.

**Tests** (`ariadne_sandbox_confine_test`, on every Windows CI job):

- `AProcessIsConfinedWhereThePlatformConfinesIt`: `confined()` matches the platform, and is false
  with `confine` off;
- `AConfinedProcessIsRefusedWhatTheSandboxForbids`: reading the user's file, making a file, a
  socket to the test's listener on 127.0.0.1, starting a process, opening the shell's process,
  the clipboard and executable memory are each denied; it still answers, and memory under its cap
  is allowed;
- `AnUnconfinedProcessIsAllowedTheSame`: the control, with `confine` off;
- `MemoryPastItsCapStopsItOutOfMemory`: its limit is its cap plus its base, and past it it stops,
  "out of memory";
- `AProcessThatKeepsItsWarmUpsTokenIsStopped`: the check refuses it, "could not be confined".

Each probe prints what it came to. On Windows 11 (MSVC Release) the confined process got: the
user's file, a new file, a process and the shell's process, access denied (5); a socket,
`WSAEACCES` (10013); the clipboard, `user32` could not load (5); executable memory,
`ERROR_DYNAMIC_CODE_BLOCKED` (1655). The unconfined control opened, made, connected, started and
mapped each.

`OwnProcessShell.ItsBadgeGoesWhereTheOSConfinesItsProcess` checks the badge is gone from the
entry and the title, also after a Quit and open; the *not isolated* test now starts its process
with `confine` off. `cvcmedia_sandbox_player` checks that `ari-sandbox-media` is confined, win32k
lockdown included, and loaded FFmpeg in its warm-up (it checked that it had not), and
`Move.AMoveStartsTheSandboxAnOpenStarts` that its application has no badge where the platform
confines. The other sandbox suites run confined on Windows as they are.

**Found.** The state accounting counts a key at 256 bytes plus its name and value
(`kSandboxStateNodeBytes`), but a key costs the process several times that. In
`Shell.TheBacklogLimitStopsTheApplication` a flood of 12,000 keys took the process past its OS
limit (the 64 MiB default cap plus its base, 68 MiB) before the shell's 10,000-change backlog
limit stopped it; that test now runs with no memory cap. So a mount with many keys reaches the OS
limit before its own accounting parks it.

**Left for later.**

- The accounting's cost of a key against the process's own, or headroom in the OS limit over the
  cap: a decision for 4.8.
- The CPU rate cap, and a memory limit for the decode-only process.
- An AppContainer, the stronger step 4.7 names.

**SH17e-2, Linux.** The same files, on x86-64 and aarch64; elsewhere on Linux `confined()` stays
false.

- **Starting it.** The shell passes `--confine`. Where namespaces are asked for
  (`SandboxOptions::namespaces`, on by default) it starts the process with a raw `clone` into new
  user, mount, PID, network, IPC and UTS namespaces, and `--ns`. Before its `execve` the child
  denies `setgroups` and maps root in the namespace to the shell's user (`0 <euid> 1`), with
  async-signal-safe calls only. Where the kernel or its policy refuses the namespaces, it forks
  as SH17a did.
- **Its namespace's init.** In its namespaces ari-sandbox is PID 1, which the kernel does not let
  die of its own signals. So the first thing its `main` does there is fork the process that runs
  (PID 2). The init closes every descriptor, waits for it, and exits with its code, or 128 plus
  the signal that ended it; the shell reads codes 129 to 192 from such a process as signals, so
  a crash still says *it crashed (signal 11, SIGSEGV)*. At `Hello` the shell finds the running
  process as the init's child (`/proc/<init>/task/<init>/children`, or a scan of `/proc`), and
  `os_pid()` names it from then on. Killing the init kills the namespace.
- **Its memory reading.** The init forks it once the loader and the static initializers have run,
  so every page it has not written since is the init's too (copy-on-write) and counts in neither's
  `Private_Clean` or `Private_Dirty`: read that way, an idle process in CI's Release builds came to
  0.5 to 0.7 MiB. In its namespaces the shell reads its `RssAnon` (`/proc/<pid>/status`) instead:
  its anonymous pages, those it shares with its init included. Outside them it reads
  `smaps_rollup` as 5.1 says.
- **Confining itself**, at its warm-up's end, in order:
  1. It refuses to go on if its stack is executable: a library without `.note.GNU-stack` makes
     every thread's stack so, which the filter would refuse.
  2. `PR_SET_NO_NEW_PRIVS`.
  3. Its files. In its namespaces: its mounts become private, a 4 KiB read-only tmpfs is mounted
     (on `/tmp`, else `/mnt` or `/proc`), and it pivots into it and detaches the old root. Where
     it cannot mount there (Ubuntu 24.04's AppArmor restriction, or no namespaces): a Landlock
     ruleset that handles every file right its ABI knows (and, from ABI 4, TCP bind and connect;
     from ABI 6, abstract UNIX sockets) and grants none. Its `Hello` then names the capability
     `landlock`: the shell cannot see a Landlock domain from outside, and the `Hello` comes before
     any byte of the application's.
  4. `RLIMIT_NOFILE` 16, `RLIMIT_CORE` and `RLIMIT_FSIZE` 0.
  5. A `SIGSYS` handler and the seccomp filter, on every thread (`SECCOMP_FILTER_FLAG_TSYNC`).
- **The filter.** Another architecture's calls (i386's, and x32's on x86-64) end it with `SIGSYS`,
  so no compat `setrlimit` gets round it. It allows reading
  and writing its descriptors, polling and waiting, memory without `PROT_EXEC`, `clone` with
  `CLONE_THREAD` alone (`clone3` returns `ENOSYS`), futexes, the clock, `tgkill` to its own
  process, `fstat`, `prctl` for thread names, and `prlimit64` that reads its own limits. It
  refuses, without a word, opening or naming files and reading a path's metadata (`stat`,
  `lstat`, `access`, `faccessat`, `faccessat2`, `readlink`, `readlinkat`: `EACCES`), sockets
  (`EACCES`), programs, processes, `kill`, `ptrace`,
  mounts, namespaces, setting its limits, `memfd_create` and `bpf` (`EPERM`), and `ioctl`
  (`ENOTTY`). Its threads' nice values and scheduling policies are refused (`EPERM`) too: the
  filter cannot tell its own thread's id from another process's, so `thread_class`'s hints are not
  followed there; `sched_setaffinity` is allowed for the calling thread. Any other call is
  refused with `EPERM` and named on its log (*ari-sandbox: system call N refused*).
- **A descriptor's metadata, not a path's** (coordinator's decision, closing a gap rather than
  recording it). glibc's `fstat` is `newfstatat` with an empty path and `AT_EMPTY_PATH`, but the
  kernel resolves a path given with that flag, the filter cannot read the path, and Landlock does
  not cover metadata: without namespaces a filter that let the flag through would let the
  process read any path's metadata. So `newfstatat` and `statx` never reach the kernel. The filter
  hands them to the process's `SIGSYS` handler, which answers an empty (or no) path with
  `AT_EMPTY_PATH` by `fstat` of the descriptor (for `statx`, its basic fields from `fstat`'s), and
  refuses any path (`EACCES`), with namespaces or without. A thread that blocks `SIGSYS` and then
  calls `fstat` would be killed; nothing in ari-sandbox's process blocks it. No call a library
  made after warm-up is newly refused: the seven above, and `newfstatat` and `statx` of a path
  without the flag, were refused before; the only change is a path given with `AT_EMPTY_PATH`,
  which libc does not make.
- **The shell's check**, at `Hello`: `NoNewPrivs: 1` and `Seccomp: 2` in the running process's
  status; its open-file, core and file-size limits; with namespaces, each of its six differs from
  the shell's and its root is an empty directory (unless it said `landlock`); without them, it
  said `landlock`. Any that fails stops it, as on Windows.
- **`sandbox_processes_confined()`** is true where seccomp has the actions the filter uses, and
  Landlock answers its ABI or a process in new namespaces can mount there (one is started to
  try).
- **Memory** (coordinator's decisions, which Joe can overrule; 4.7 now says what ships).
  `set_memory_limit(cap)` sets `RLIMIT_DATA`'s soft limit at the cap plus the process's `VmData`
  at its `Hello`, and *Allow more* raises it in place, as the Windows job's limit is. Its hard limit
  is left as it was. The filter refuses `setrlimit`, `prlimit64` with a new limit and every other
  architecture's calls, each probed, so the process cannot raise the soft limit; the shell's check
  sees the filter (`Seccomp: 2`) before the limit is set or anything of the application's is sent.
  And the shell lacks `CAP_SYS_RESOURCE`, so it could not raise a hard limit it had lowered on a
  process outside namespaces. Past the limit an allocation fails. ari-sandbox's `new_handler` then
  writes a fixed line to its log by `write(2)` and leaves by `_exit` with `kSandboxExitOutOfMemory`
  (113: no other exit of ari-sandbox's means it on any platform, where 3 would be Windows's
  `abort()`, and it is below the 129 a process in namespaces reports a signal from). The shell
  reports *out of memory (past its N MiB): an allocation failed*, the words Windows's *killed:*
  reason uses, from one function. 4.7 had the process abort, with the shell adding *likely out of
  memory* from its last reading; the shell keeps no readings. The text is the process's own
  report, which only misdescribes its own exit; on Windows the job's notice is the shell's own.
  The probes' `alloc` allocates with `operator new` on POSIX for the same reason. `VmData` counts
  each thread's stack reservation (8 MiB by default) whether used or not, so a cap is reached
  sooner than on Windows, which counts commit.
- **The probes**, as on Windows; the clipboard's is a UNIX socket, which a display server's
  clipboard needs. Each way to a new limit is one too: `setrlimit`, `prlimit` (with a new limit),
  and on x86-64 `setrlimit_i386` (`int 0x80`) and `setrlimit_x32`. Each sets the core-file limit
  to what it is, so the unconfined control changes nothing. So is each call that reads a path's
  metadata, made as itself on a link to the user's file (`stat`, `lstat`, `access` and
  `readlink` on x86-64; `faccessat`, `faccessat2`, `readlinkat`, `newfstatat`, `statx`, and the
  last two with `AT_EMPTY_PATH` and a path), and `fd_stat`: its stderr's by glibc's `fstat` and by
  `statx` of the descriptor, which must agree.

**Tests** (`ariadne_sandbox_confine_test`, on the Linux CI jobs that run the sandbox suites):
those of SH17e-1, and

- `WithoutNamespacesLandlockAndSeccompRefuseTheSame`: the probes again with `namespaces` off
  (where the kernel has Landlock), and its `Hello` names `landlock`;
- `ACrashInItsNamespacesIsSeenWithItsSignal`: a crash reaches the shell through the init as
  *it crashed (signal 11, SIGSEGV)*;
- the metadata probes are refused in the confined process, with namespaces and with Landlock
  alone, and allowed in the control (`faccessat2` may be absent there, before Linux 5.8);
  `fd_stat` is allowed in both;
- `ACallFromAnotherArchitectureEndsAConfinedProcess` (x86-64): i386's and x32's `setrlimit` each
  end a confined process, *it crashed (signal 31, SIGSYS)*; `setrlimit` and `prlimit` are refused
  in the confined process's probes, and all four are allowed in the control;
- `MemoryPastItsCapStopsItOutOfMemory` holds on Linux unchanged: *out of memory (past its* on
  both platforms.

**Left for later.**

- The delegated cgroup: SH17e-3, below.
- A filter that tests the common calls first or as a tree; it is a list of about 200 checks.
- A process that exits with a code from 129 to 192 of its own is reported as a signal.
- Only C++ allocations say *out of memory*: a C library's failed `malloc` (FFmpeg, ImageMagick)
  ends the process by its own signal, which the shell reports with no memory hint. SH17e-3's
  cgroup, whose kill `memory.events` records, covers both where the user's systemd makes it.
- Thread priorities in the sandbox, should a program's thread class need them there.

**SH17e-3, Linux's delegated cgroup.** `CgroupScope` in `src/cvc/ariadne/sandbox_confine.{h,cpp}`,
used by `sandbox_process.cpp`; nothing changes in ari-sandbox.

- **The scope.** At its first confined start a launcher asks the user's systemd for a transient
  scope: `systemd-run --user --scope --collect -p Delegate=yes
  --unit=ari-sandbox-<pid>-<random>.scope -- sleep infinity`. It does so from its own thread, so
  the process that holds the scope (systemd-run, then `sleep`) dies with that thread
  (`PR_SET_PDEATHSIG`). The launcher also kills it as it goes; the scope empties, and systemd
  removes it with whatever is left under it.
  - The holder moves to the scope's child cgroup `hold`. The shell then enables `memory`, and
    `pids` and `cpu` where the scope has them, in the scope's `cgroup.subtree_control`. cgroup v2
    lets no process sit beside child cgroups that have controllers, and the shell itself never
    enters the scope.
  - A shell started outside a login session (cron, a CI runner) has no `XDG_RUNTIME_DIR`. Where
    the user's systemd runs anyway (the user lingers), the shell names `/run/user/<uid>` to
    systemd-run.
- **Its cgroup.** Each confined process gets a child cgroup of the scope, `p<slot>-<n>`, with:
  - `memory.swap.max` 0;
  - `memory.oom.group` 1, so the kernel kills its namespace's init with its child;
  - `pids.max` from `SandboxOptions::tasks`, 1024 by default;
  - `cpu.max` from `SandboxOptions::cpus`, by default all of the machine's CPUs but one; on a
    one-CPU machine, the whole CPU.
- **The chosen values** (coordinator, 2026-12-19; Joe can say no). 4.7 names the limits but no
  values.
  - 1024 tasks. Its filter lets the process start no process, so every task in its cgroup is its
    namespace's init, the process, or one of its threads. The limit is meant to sit far above what
    a program's threads reach in use. A program that makes threads without end stops there, long
    before the user's limit or the kernel's (`threads-max`), which would stop the shell and the
    user's other processes too.
  - All CPUs but one. A busy application cannot take all of the machine's time: one CPU's worth is
    always left for the shell's frame and the rest of the desktop, the OS cap 4.8 puts behind the
    budget. Each process has its own cap, so two busy applications together can still fill the
    machine; the cap holds back one runaway, not all of them. A one-CPU machine has no CPU to
    leave, so the cap is the whole CPU, in effect none, and the scheduler's fairness between the
    shell and the process is all that is left.
- **Entering it.** The child waits on a pipe before its `execve` until the shell has written its
  pid to the cgroup's `cgroup.procs`, so its init's child is forked there too.
  - It closes every descriptor it inherited before it waits. Two launchers that fork at the same
    moment can each leave their child the write end of the other's pipe, and two children that
    waited with those open both stayed there until the 15 s limit for `Hello`.
  - Moving a process needs write access to the cgroup both sit under. Where the shell's cgroup and
    the scope share none the user may write (an ssh session's, a system service's), the user's
    systemd moves it (`AttachProcessesToUnit`, through `busctl --user`), and asks PID 1 to where
    it must.
  - The shell's check at `Hello` adds that the process is in its cgroup.
  - The cgroup is removed when the process is reaped.
- **Memory.** In its cgroup, `set_memory_limit(cap)` sets `memory.max` to the cap plus what the
  cgroup was charged at its `Hello` (`memory.current`), and *Allow more* raises it in place.
  `RLIMIT_DATA` is left alone.
  - `memory.max` counts what the process touches, not what it reserves: a thread's stack
    reservation no longer counts, as it did in `VmData`. It covers a C library's allocations as
    well as C++'s.
  - Past it the kernel reclaims what it can, then kills the cgroup. `memory.events` counts the
    kill, and the shell reports *killed: out of memory (past its N MiB)*, Windows's words.
- **Without a scope** the process runs as in SH17e-2, with `RLIMIT_DATA` holding it, and
  `SandboxProcess::cgroup(&why)` says why. That happens with no cgroup v2 at `/sys/fs/cgroup`, no
  `systemd-run`, no user manager or bus, a scope without the memory controller, or a process that
  could not be moved. `SandboxOptions::cgroup` off does the same on purpose.

**Tests** (`ariadne_sandbox_confine_test`):

- `ItRunsInACgroupOfItsOwn`: the running process is in its cgroup and the shell is outside the
  scope. It has no swap, `pids.max` 1024 and a `cpu.max`. Its `memory.max` is `max` until a cap,
  then the cap plus its base, and *Allow more* raises it. The cgroup is gone once the process is.
  On a host that makes no scope the test skips and says why.
- `AProcessWithoutACgroupSaysWhy`: an unconfined process, one with `cgroup` off, and every
  process on Windows.
- `MemoryPastItsCapStopsItOutOfMemory` in a cgroup: *killed: out of memory (past its*.
- CI: package-linux lets the runner's user linger, so the user's systemd runs and the scope can
  be made; the step says whether it can.

**Left for later.**

- `cpu.max` and `pids.max` changed at run time (*Permissions...*), and the CPU cap on Windows
  (the job's rate control).
- A host with cgroup v1 or the hybrid hierarchy keeps the rlimits.

**SH17e-4, macOS.** The same files: `sandbox_confine.{h,cpp}` (`check`, `ChildRecord`,
`kill_orphans`), `sandbox_process.cpp` and ari-sandbox's `confine.cpp`.

- **The profile.** At its warm-up's end the process calls `sandbox_init` with a profile of its
  own, `(deny default)` allowing only signals to itself, its own process's information and
  sysctl reads (the CPU count, the page size). Files, the network, processes, Mach services and
  IOKit are refused. Other processes' information too: `(deny default)` leaves `process-info*`
  allowed, so the profile denies it and allows it back for the process itself, as WebKit's and
  Chromium's profiles do. The descriptors it has, the pipe among them, keep working: the sandbox
  checks a file when it is opened. Where that profile were refused, the process applies the named
  `kSBXProfilePureComputation` (4.7's least) and says so on its log. Then it sends `Hello`.
- **The shell's check**, at `Hello`: `sandbox_check` (libsandbox's, which Chromium and WebKit
  call; the SDK declares it only in a private header) says the process is in a sandbox, and that
  its sandbox refuses it reading the user's home directory, making a file in the temporary
  directory, `network-outbound`, `process-fork` and the pasteboard's Mach service
  (`com.apple.pasteboard.1`). An answer other than refused stops it, as on Windows and Linux.
  `sandbox_processes_confined()` is true on macOS unless the shell is itself in a sandbox (the
  App Sandbox): its children inherit that one and cannot apply their own.
- **Memory** (4.7, 4.8). macOS holds no data limit. `set_memory_limit(cap)` sets the limit at the
  cap plus the process's footprint at its `Hello` (`ri_phys_footprint`, 5.1), and while a limit
  is set the launcher's thread reads the footprint four times a second. Past the limit the
  launcher kills it, *killed: out of memory (past its N MiB)*, Windows's words. Between two
  readings a burst can overshoot by what the process allocates in a quarter of a second. *Allow
  more* raises the limit at once.
- **Dying with the shell** (4.2, 5.1). The child exits at its pipe's end of file, which a
  compromised one can ignore. So each launcher keeps a record from its first start: a file
  `<shell pid>-<its start time>-<tag>.pids` in `SandboxOptions::records`, by default the user's
  temporary directory's `cvc-sandbox-pids`. The directory is made private to the user, and one
  that someone else may write is refused. The file has a line per child, its pid and start time
  (`proc_pidinfo`'s `PROC_PIDTBSDINFO`), is written again as each starts and is reaped, and is
  removed with the launcher. The next launcher to start, in this shell or the next, reads the
  records of shells that are gone (no process has that pid and start time). It kills each child
  named there that still runs as itself (its pid and start time) and is named `ari-sandbox...`,
  then removes the record. A confined orphan can still burn CPU until then (4.2).
- **The probes**, as on Linux, with three macOS ones. The clipboard's looks up the pasteboard's
  Mach service. `open_process` also reads the shell's task information (`proc_pidinfo`).
  `exec_memory` tries `MAP_JIT`, read-write-execute, and written pages made executable
  (`mprotect`), each read back as the kernel holds the pages (`mach_vm_region`), since a mapping
  asked for with execute can be given without it. `alloc` holds what it allocated for a second
  before it frees it, so that a reading sees it.

**Tests** (`ariadne_sandbox_confine_test`, on the macOS CI legs: package-macos, which runs on
pushes to master and `ci/full/**`). SH17e-1's run there now: the process is confined; the probes
are refused confined, all but `exec_memory` (below), and allowed in the control;
`MemoryPastItsCapStopsItOutOfMemory` gives *killed: out of memory (past its*; a process that keeps
its warm-up (`--test-keep-token`, no profile) fails the check. And:

- `WhatAShellThatIsGoneLeftRunningIsKilledAtTheNextStart`: a launcher's record names its child.
  A record named for this test's pid with another start time (a shell that is gone, its pid given
  again) names a running process; the next launcher's first start kills it, *it was killed
  (signal 9, SIGKILL)*, and removes that record. The running launchers' records stay, and each
  goes with its launcher.

The other sandbox suites run confined on macOS as they are.

**What CI's macOS legs showed** (there is no Mac here: this part is checked by clang against stub
SDK headers, and by those legs). Their first run, 2026-12-20, refused the confined process its
files, writes, sockets, processes and the pasteboard, but not two things:

- `open_process` read the shell's task information: `(deny default)` does not cover
  `process-info*` (WebKit's profiles say so too). The profile now denies it (above); that is not
  yet seen on CI.
- `exec_memory` mapped `MAP_JIT` memory to write and run. macOS's sandbox does not govern memory to
  run for a process without the hardened runtime; Alex Gaynor found in 2018 that even an explicit
  `(deny dynamic-code-generation)` leaves written pages made executable running, and Apple said
  that was expected. 4.7's hardened runtime without the JIT entitlement refuses it, with the
  signing left for later. Until then the test says what the probe got on macOS and does not check
  it.

**Left for later.**

- Signing with the app, with the hardened runtime and no JIT entitlement (4.7), in the packaging.
- kqueue's `EVFILT_PROC` for the exit (4.8): the launcher still reaps with `waitpid`.
- A CPU cap: macOS has no per-process cap the shell can set.

**SH17e-5, OpenBSD and FreeBSD.** Code only, as section 5's row says: no CI job runs on a BSD
(the BSDs are built only by `publish-cvcpkg.yml`, on cvcpkg's builders, and not tested there).
ari-sandbox's `confine.cpp`, with the comments in `sandbox_confine.h` and `sandbox_process.cpp`.

- **What the process applies**, at its warm-up's end, when told `--confine`:
  - OpenBSD: `unveil("/", "")` and `unveil(NULL, NULL)`, so no file is visible and the unveil is
    locked, then `pledge("stdio", NULL)`. The unveil comes first, since a process pledged to
    `stdio` may not call it. `stdio` leaves the descriptors it has, memory that is not
    executable, threads, the clock and signals to itself. Any other call kills it (`SIGABRT`).
  - FreeBSD: `cap_enter()`. Capability mode has no global namespace: no path, no address to
    connect to, no other process by its pid. The descriptors it has keep working.
  - A call that fails stops the process before its `Hello`, *ari-sandbox: it could not be
    confined: ...* on its log, as on Linux.
- **Compiled, not asked for** (the coordinator's ruling, 2026-12-19; Joe can overturn it). The
  launcher does not pass `--confine` on OpenBSD or FreeBSD until a BSD CI job runs them. No build
  has run either, and each kills or cripples the process at its first call outside what it
  allows, which can come mid-run, not only before `Hello`. The badge says *not isolated* either
  way, so asking for them would promise the user nothing and could break own-process documents
  there at the next release. `platform_confines()` stays false: the process runs unconfined, and
  `confined()` and `sandbox_processes_confined()` stay false. Nothing changes on any platform.
- **The test**, for the BSD job when there is one:
  `OnOpenBsdAndFreeBsdItConfinesItselfUnchecked` asks for the confinement itself (`--confine`
  in `SandboxOptions::extra_args`) and checks the process runs and is not `confined()`. Reading
  the user's file is refused on FreeBSD (`ECAPMODE`), and the process still answers; on OpenBSD
  the pledge kills it, *it crashed (signal 6, SIGABRT)*. A process the launcher starts as it
  would, `confine` on, is not asked there and reads the file.

**Not yet seen.** No BSD here and none in CI: this part is checked syntax-only, by clang against
stub headers (`cap_enter`; `pledge` and `unveil`). Its first compile on a BSD is the next
release's `publish-cvcpkg.yml`.

**Left for later**, each with a BSD CI job:

- The job itself, which runs SH17e's probes; then the launcher asks for the confinement there,
  and the shell's check at `Hello` makes `confined()` true. From outside: FreeBSD's `kinfo_proc`
  says capability mode (`KI_CRF_CAPABILITY_MODE`); OpenBSD's says the process has pledged
  (`PS_PLEDGE`, `ps`'s `p`).
- What capability mode does not refuse: a fork (its exec, which needs a path, is refused) and
  executable memory. The probes will show both.
- A memory limit: none is set on the BSDs, where the launcher sets no `RLIMIT_DATA` (Linux's
  `prlimit`).
- 4.2's record of the children (`ChildRecord`, macOS's) on the BSDs: there too a child dies with
  the shell only by its pipe's end of file. A child's start time is in `kinfo_proc`.

**SH17e-6, the settings** (SH17-Q9, SH17-Q10). Built after SH17d-8, against
`sandbox_processes_confined()`, not a list of platforms, so SH17e-2 (Linux) and SH17e-4 (macOS)
turn both on where they land without a change here.

- **`processes.own` by default** (SH17-Q10). It takes `1`, `0` or `confined`, and `confined` is
  the default, for the slot's literal and for a leaf that holds none: on where the platform
  confines the processes the shell starts (`Runtime::Impl::processes_of`, through
  `unconfined_why`: the shell starts processes, and `SandboxOptions::platform_confines`, which is
  `sandbox_processes_confined()`), off elsewhere. `ProcessesSpec::own` is an enum (`off`, `on`,
  `confined`); the loader and the schema take the third value.
  - **Why a value of its own.** A checkbox writes its default into its key the first time it is
    drawn, and SH16 keeps `shell.settings`: a platform's answer written there as `0` would stay
    after its confinement arrived. So Settings shows `own` as a radio, *Run each in a process of
    its own*: *Where this computer can isolate it* (`confined`, the default), *Always* (`1`),
    *Never* (`0`).
  - **The kept 0, migrated once** (coordinator 2026-12-19, Joe can say no). The earlier checkbox
    wrote `0` the first time Settings drew it, so a kept `0` was nobody's choice, the owner's
    included. At the first load with kept settings, `AppRuntime`'s restore
    (`confine_kept_processes`) reads a kept `0` (or `false`) of a slot's bound `own` as
    `confined`, once, and writes the mark `own_migrated` beside it, which is kept with the rest;
    a store that has kept nothing yet is marked at once. With the mark, a `0` chosen later stays.
    It only moves toward isolation, so it is safe for someone who did choose off: *Never* again
    keeps it. An `own` the host set over before the load (`--set`) is the host's: neither changed
    nor marked.
  - Where the platform confines the process, every top-level `file:` or `remote:` document in
    the shell now runs in a process of its own unless Settings says *Never*: on Windows, and on
    Linux and macOS since SH17e-2 and SH17e-4 (merged before this part).
- **The refusal** (SH17-Q9's setting). `processes.refuse_unconfined`, off by default, and in
  Settings *Refuse documents that would run not isolated*, refuses exactly the documents the shell
  would otherwise badge *not isolated*, before any of them runs, with the reason in the entry's
  `error` and the *Not opened* notice, then *and the shell refuses documents that would run not
  isolated (its Refuse documents that would run not isolated setting)*, as the unsigned refusal
  names its setting:
  - before a process starts (`open_or_start`, by `unconfined_why`): *this shell starts no process
    of its own for it* (a build without protobuf), or *this platform does not confine the
    processes the shell starts*;
  - at its process's `Hello`, where the process that answered is not confined
    (`SandboxOptions::confine` off; `ari-sandbox-media` on Windows until it had the win32k
    lockdown): *its process is not confined (&lt;binary&gt;)*. The process is closed and its
    routes let go, as at a refusal after its open.

  It is read when a document opens, as the slot's other settings are; one already running keeps
  running, badged. With `own` `0` a document runs in the shell's process unbadged, as chosen, and
  is not refused. A move out (SH17f) does not read it.
- **The test hook** (coordinator 2026-12-19, Joe can say no: test-only).
  `SandboxOptions::platform_confines` stands for the platform a CI leg is not on: with it true and
  `confine` off, a Linux or macOS leg starts the process a confining platform would, and sees it
  refused at its `Hello`; with it false, Windows sees an unconfined platform's default and
  refusal. Only a build with the tests reads it: CMake defines `CVC_SANDBOX_TEST_HOOKS` on
  `ariadne.cpp` when `CVC_BUILD_TESTS` is on, and any other build takes
  `sandbox_processes_confined()`, so no caller can say a platform confines when it does not.
- **At `Hello`, before anything of it** (coordinator 2026-12-19, Joe can say no). The refusal
  comes before `open_mount` and the replica's snapshot, so the shell applies none of the process's
  state and shows none of its windows.

**Tests** (`ariadne_sandbox_process_test`, every leg):

- `ItsOwnIsOnByDefaultWhereThePlatformConfinesItsProcesses`: no leaf, then `confined`, start a
  process; `0` keeps it in the shell's process, unbadged;
- `ItsOwnIsOffByDefaultWhereThePlatformConfinesNone`: no leaf and `confined` run it in the shell's
  process, unbadged; `1` starts one, badged *not isolated*;
- `ADocumentThatWouldRunNotIsolatedIsRefusedWhereTheSettingSaysSo`: refused before a process
  starts, naming the platform and the setting, with nothing run; `own` `0` opens; the setting off
  opens it badged;
- `ADocumentIsRefusedWhenTheShellStartsNoProcessForIt`: with `available` off, unbadged by default,
  badged with `own` `1`, and refused with the setting;
- `AProcessThatAnswersUnconfinedIsClosedAndItsDocumentRefused`: started, then refused at its
  `Hello`, naming its binary, its process closed, nothing run, nothing under its scope in the tree
  and none of its windows shown;
- `WhereThePlatformConfinesItsProcessesTheDefaultOpensItConfined`: on a confining platform
  (Windows), the default opens it in a confined process, unbadged, with the setting on;
- `AriSandboxLoader.ASlotsProcessesIsReadAndABadOneWarns` and
  `TheSchemaTakesASlotsProcessesAndFindsItsMistakes`: `confined` and `refuse_unconfined`, and their
  bad values;
- `SavedSettingsRuntime.AKeptOwnOfZeroReadsConfinedOnceAndAZeroChosenAfterItStays`
  (`ariadne_saved_settings_test`): a kept `0` reads `confined` once and is marked; a `0` chosen
  after the mark stays; a `--set` `0` is the host's and not marked; a store that kept nothing is
  marked at its first load.

### 5.8 As built in SH17g

**The golden with SH17 on.** This covers SH15's `shell_remote_golden` and its picture,
`cvcgl_shell_remote_golden`. Both now load the shell with its settings as they ship:
`processes.own` is `confined`.

- **Where the platform confines its processes** (`sandbox_processes_confined()`: Windows, Linux
  since SH17e-2 and macOS since SH17e-4), each application a post's link opens runs in a process
  of its own. SH15's checks hold there.
- **Elsewhere,** the applications run in the shell's process, as SH15 has them.

SH17e-6's pins to `own` `0` are gone. The GL-free golden starts `ari-sandbox-test`, which has the
probes; the picture starts `ari-sandbox`.

**SH15's checks, as they were, with its waits longer and one reading changed:**

- **Its waits.** A minute, up from 15 s, as the sandbox suites wait for a process. Each opening now
  starts a process, and on a loaded machine (this one at 100% CPU with other builds) one sat in
  `starting` past 15 s.
- **The busy loop's notice.** In a process of its own, the application's readings come as its
  process sends them, not with the frame.
  - The runtime host draws its fifty frames in well under a second, before three held frames'
    readings have come.
  - So the check steps on, a frame and a 5 ms wait at a time (at most 400 frames), until the
    notice is posted, as `ariadne_sandbox_programs_test`'s does.

**Two checks more** (`shell_remote_golden`, both hosts). Both skip where the platform confines
none.

- `ItsProcessIsConfinedAndRefusedWhatTheSandboxForbids`:
  - The opened application's process is its own, confined, and `ari-sandbox-test`. The feed, a
    local application, is in the shell's process. The application's badge has no *not isolated*.
  - From inside the process, SH17e's probes are refused (4.7):
    - the user's file (the feed the test wrote);
    - a file of its own making;
    - a socket to its own site;
    - starting a process, and opening the shell's;
    - the clipboard;
    - executable memory (printed, not checked, on macOS: SH17e-4's `MAP_JIT`).
  - It runs on afterwards, and its `http-get` to its site, which goes through the shell, still
    answers 200.
- `KillingItsProcessLeavesTheShellAndTheFeedRunning`:
  - The application's process is killed from outside (`TerminateProcess`, `SIGKILL`).
  - Its entry stops with its reason, and the shell posts it.
  - The shell draws on. The feed, nicotina's stand-in, still answers, and its credential still
    works.
  - Another post's link opens that application in a confined process of its own.

**The picture.** `cvcgl_shell_remote_golden` checks that the application runs in a confined
process of its own where the platform confines one. It compares its scene window with the same
golden. On Windows (Intel Arc) the picture with the process matched the one with the application in
the shell's process: largest channel difference 4, and 14866 pixels differing at all, the same both
ways.

**Found.** In a process of its own, a document's programs read `data.<name>` as the link node's own
value. So `(state-get "data.sun.status")` returned nothing there, though the document's windows
showed the status, since the shell draws them. SH17d-9 (transfix/libcvc#2027, 5.5) sends a dataset's
status, error and progress to its process, read-only. So the golden reads the status as SH15 does,
from a program in the application's scope, which runs in its process.

### 5.9 As built in SH17h

SH17h is one PR, after SH17f's checksum (`snapshot_digest`, 5.6). It adds no scheduler API: the
family's freeze, snapshot and restore are SH17f's, with `family_pids::remap` on the target.

**Where it is.**

- `inc/cvc/ariadne/ari_move.h` and `src/cvc/ariadne/ari_move.cpp`: the address
  (`MoveAddress`: `HOST:PORT` or `relay:NAME`), the credentials (`read_move_token`,
  `read_move_seed`, `read_move_trust`, `move_public_key`), the frames (`encode_move_frame`,
  `MoveFrameReader`, at most `kAriMoveFrameMax`, 1 MiB and 64 KiB), the links (`MoveLink`: TCP,
  native only; the relay's two byte streams), the handshake and the seal (`MoveChannel`), and
  `MoveHost`, which ari makes from its flags and installs on the app (`move_host`).
- The shell's side is in `ariadne.cpp`: `AriMoveOut` and `AriMoveIn`, a move each way under way;
  `AriAway`, a family that moved, for the `(kill pid)`s that follow it; `can_ari_move`,
  `begin_ari_move`, `step_ari_moves`, `try_ari_move`, `finish_ari_move`, `roll_back_ari_move`,
  `step_ari_move_in`, `prepare_adoption`, `adopt_family` and `drop_adoption`. Each frame's step
  runs before `reconcile_mounts`; a mount a move closed replans the Windows menu first, since the
  frame's plan still points at it.
- `sandbox_move.h`: `encode_move_snapshot` and `move_state_refusal` skip the top-level children
  a whole-document move does not carry (`argv`, `args`, `ariadne`).
- `room_streams.h`: `reserve_tag`, which keeps a tag from programs, and `take_offer(tag)`.
- `app_runtime.cpp`: a browser build without threads fetches a link in place
  (`start_link_fetch`), its `send()` yielding to the page until each reply is in, instead of on a
  thread it cannot start. Before, a page opened no application from a link (*thread constructor
  failed: Not supported*), so it could neither move one nor take one in.
- `src/ari/main.cpp`: the flags (`--accept-moves`, `--move-to`, `--move-token`, `--move-key`,
  `--move-trust`, `--move-name`), `ari move-key`, and the lines ari prints (*accepting moves at
  ADDR*, *move key HEX*). `ari test` takes them too, after `--relay`.
- `src/ari/web/ari-web.js`: `"device_identity": true` keeps a device key in the page's storage, as
  arigl's page does, for `--move-key device`.

**The token file.** `--move-token FILE` on an accepting ari makes FILE when it is missing:
`private_file::create_new` (`src/cvc/net/private_file.h`) opens it `O_CREAT | O_EXCL | O_NOFOLLOW`
at 0600 on POSIX, and `CREATE_NEW` with an access list of its own (the user and SYSTEM, nothing
inherited) on Windows, so nobody else can open it between its making and its writing. A file
another ari made first is read instead. The 32 bytes come from OpenSSL's `RAND_bytes`, else the
system's (`BCryptGenRandom`, `/dev/urandom`); with neither, no token is made, and the handshake's
challenge comes from the same source. Before a token or `--move-key` file is read,
`check_readable_by_owner_only` refuses one that other users may read: on POSIX not the user's or
not 0600, on Windows an access list that lets another account read it or change who may.

**Insecure mode.** `--move-insecure` is for testing on one machine or a trusted LAN. With it a
target needs no `--move-token` or `--move-trust` and takes a move with no proof
(`MoveCredentials::insecure`, `how() == "insecure"`, `seal_ok` asks for no seal), and a sender
needs no token or key: its proof says `insecure`. A target without the flag refuses that, *it
was not started with --move-insecure*. A proof that checks is still taken as a proof. Both ari
warn when they start, and each move says it went with no proof. The checksum is checked as
always.

**The relay.** arisrv lets two participants stream to each other only when both are present in
the room (its roster). A `MoveHost` on a relay writes its own `presence.joined`, as a document's
`(room-join)` does, so an ari whose document never joins still can. The target's name is
`ari.moves` in its participant subtree; the source looks it up there each try, among the
participants present now. One that left without a word (killed, crashed, a closed tab) keeps its
subtree, the name with it, for arisrv's `--leave-grace-s` (5 minutes), marked
`presence.joined` "0"; the source passes over it, so a new ari can take the name at once. Two
present under one name are refused, not picked between. arisrv allows 60 stream opens a minute.

**SH17e-6's refusal** (5.7). A target whose shell refuses documents that would run not isolated
(`processes.refuse_unconfined`) refuses an application moving in that would run so there, as
it refuses one opening there: `open_or_start` checks it before the adoption opens the
application, so the target answers *it did not open here: ...*, nothing of it runs there, and
it runs on at the source. Once one runs there, the setting's move into a process of its own is
SH17f's, which does not read it.

**Running it.** Two native ari on one machine, over TCP:

```sh
ari run --accept-moves 127.0.0.1:7781 --move-token ~/.ari/move.token shell.ari
ari run --move-to 127.0.0.1:7781 --move-token ~/.ari/move.token shell.ari
```

Through a relay, the target gives `--relay URL --accept-moves relay:NAME` and the source `--relay
URL --move-to relay:NAME`. A browser page gives the same flags in its config, with
`"device_identity": true` and `--move-key device`; the other side trusts the key the page prints
(*move key HEX*). Its relay streams are then end-to-end encrypted, which only an ari built with
libsodium takes; against one built without, the page leaves `"device_identity"` out and proves
itself with `--move-key env:VAR` or a token. Both open the application from the same URI, so a
page's applications come from links (`--net` on the page; `--net` or `--net-allow` on a native
ari). What each prints, and these rules, are in ARIADNE.md §6.8.

**Tests.**

- `ariadne_ari_move_test`: two ari in one process, each its own `cvc::app`, `Runtime` and move
  host, over loopback TCP. An application moved mid-run ends as an unmoved one does; its resident
  ticks on there; a corrupted transfer is refused and it runs on at the source; a wrong token, a
  target that did not opt in, one that never answers (15 s), and a shell that refuses documents
  that would run not isolated each leave it running at the source; a document from a file stays
  sandboxed there; the whole document moves into a shell;
  moving is off by default. The frames, the HMAC (RFC 4231's case 2), the handshake by token and
  by key, the seal, and `--move-insecure` (both ways) run over an in-memory link. The token file
  is checked for its mode (POSIX) or access list (Windows), and one that others may read is
  refused. Two ari with `--move-insecure` move an application with no token, and a corrupted
  transfer between them is still refused.
- `ari_move_test` (`src/ari`): arisrv and two `ari test` processes; one moves an application to
  the other through the relay, and the target checks its state and that it ticks on. Then again
  after a first target took the name and was killed: the move goes to the target present now.
  (Relay pids are random, so before the source looked at presence this failed only when the
  killed one's pid came first.)
- `ariadne_sandbox_move_test`: the checksum's parts and lengths, and SH17f's move refusing a
  mismatch.
- By hand, 2026-12-28, Windows: the browser build (`ari.html`, single-threaded, WebSocket relay
  client) in Chromium against a native `ari test` through arisrv on loopback, the application
  opened from an `http://127.0.0.1` link. Page to native, from the application's menu (*Move to
  ari at relay:desk*), and native to page with `(app-move)`: insecure both ways; by key both ways
  (the page's `--move-key env:VAR`; the native ari's device key, which the page trusts); a key
  the target does not trust (refused, it runs on in the page); and a corrupted transfer into the
  page (refused, nothing restored, it runs on at the native ari). Each time the moved application
  kept its count and ticked on, its `init:` not run again.

**Left for later.**

- ari encrypts nothing itself. The proof and the seal say who sent the bytes and that they came
  whole; anyone on a TCP link can read them. Relay streams are end-to-end encrypted only when both
  ari have a device key and libsodium (RELAY_STREAMS.md section 2.2). Between machines, tunnel the
  port over SSH or use a `wss://` or `grpcs://` relay. With `--move-insecure` not even who sent
  them is known.
- The target writes the moved state, then opens the document; when the open fails (a link it
  cannot fetch, say) it drops the state again and refuses. A program there can see the state for
  that moment.
- A token file a user wrote themselves is checked when read, not fixed: the error says how
  (`chmod 600`). On Windows the check reads the access list as it is: an inherited list that
  grants another account read access fails it.
- A browser page moves only through the relay: it cannot listen. Native to native through the
  relay is tested; a page at either end was checked by hand (above) but is not run against a
  native ari by an automated test.
- An application in a process of its own (SH17f) does not move to another ari; it moves back
  first, when SH17f can do that.
- The target needs a `mounts:` slot to open it in (a shell).
- What 4.14 refuses still refuses: a stream it holds, data it stored under the mount, a call or a
  lock in flight. A whole-document move leaves its key, pointer and signal residents at the
  source, which quits once the target runs it.
- A move is one application at a time, to one target at a time.

## 6. state_exec prerequisites: Stage M's codec part

The commits below are Stage M's codec part (td 4.20, 7), extended to families. They are labelled
MC.n.

- SH17f needs MC.0 to MC.8.
- MC.9 and MC.10 complete the codec part of Stage M itself.
- Where they go in state-exec-perf's plan is SH17-Q13.

| Commit | Files | Change |
|---|---|---|
| MC.0 docs | the guide, section 9; td 4.20; `state_value_codec.h` | Say that migration ships metadata today, and what the codec keeps and leaves out |
| MC.1 test: shared scopes (failing first) | `state_exec_codec_test.cpp` | A process paused inside a function that `set!`s a global is snapshotted and restored, and the outer frame must then read the new value. This fails on master, where the frames' environments decode as separate copies. A second case: a signal handler that closes over the global environment |
| MC.2 codec: one walk per process | `state_value_codec.cpp` | One `value_writer` and one `value_reader` for the whole process, so one `__envs__` table and one `__spill__` table. The walk covers each frame's env, extra_env, expr, results, extra_vals and extra_lists, the global env, the macros, the signal handlers and the exit values. A list or dict reached twice is written once and decodes as one object. Older snapshots still decode |
| MC.3 codec: park and handler state | `state_value_codec.cpp`; `restore` in `async_scheduler.cpp` and `scheduler.cpp` | The wait a process is parked in is kept: the channel key, `recv_seq`, the time left of `recv_deadline` and of `wake_time`, `awaiting_frame`. `restore` parks it again. A signal or watch handler's saved stack and result are kept too. Tests come first: a parked `msg-recv`, restored, gets its message, not nil; a sleep keeps its remaining time; a snapshot inside a handler resumes the interrupted program |
| MC.3a freezing a parked process | `async_scheduler.*`, `process_table.h` | `freeze(pid)` and `thaw(pid)`: a parked process stays parked, keeps its park, and is not woken while frozen. A delivery or timer that falls due meanwhile is applied at the thaw. `pause` keeps its meaning. The codec takes a frozen process as it takes a paused one |
| MC.4 codec: watches and pending signals | the same | `watch_handlers` (handler, path, last value; the restoring scheduler makes the root pin again), `next_watch_id`, `pending_watch_events`, `pending_signals` |
| MC.5 codec: values | `state_value_codec.cpp`, `evaluator.cpp` | User classes and their instances are carried. The constructor, the methods and the default `init` and `finalize`, which are all natives today, are bound again at restore. A generator refuses the snapshot, naming it. Today it silently becomes nil |
| MC.6 the family unit | `state_value_codec.*`, `async_scheduler.*`, `heap.cpp` | `snapshot_family(pids)` and `restore_family(node, env_for, pid_policy)`. The snapshot is one walk over several processes. It includes their pending messages on channel keys under given roots, and their parent links. **The isolation walk** checks that no object the family holds is held by a process outside it, and refuses with the object named if one is. td 4.15's Stage 3 needs the same walk: whichever lands first builds it, and the other reuses it. **Pids** are either kept (refused if one is taken), with the scheduler's pid source moved past them, or remapped (the map is returned; integers inside values are not rewritten, and this is documented). `restore_family` restores the family frozen. A member that cannot move is named: a call in flight, data work, a lock |
| MC.7 rebind, and restore environments | `state_value_codec.cpp`, `async_scheduler.*` | `rebind_natives` covers every closure the walk decoded, which one table makes reachable. `restore` takes a function that builds each process's environment, because a host must build the context its natives capture |
| MC.8 forwarding for moved pids | `async_scheduler.*`, `exec_router.h` | A directory entry "moved to <place>, pid <n>" for a family's old pids, kept until the family ends, so that `(kill pid)` and the router answer as td 4.20 says |
| MC.9 the coordinator's migrate | `exec_coordinator.*` | It ships the full encode (MC.2 to MC.5) as chunks, with the process's pending messages on its channel keys. The target restores the process paused and acknowledges. The source kills its copy only after the acknowledgement, and resumes it on a failure, so one copy is left (MG-6). Until the source forgets the process, it forwards messages that arrive later on those keys to the target, and answers a control message for the moved pid with its new place. Built and tested on the synchronous scheduler the coordinator uses today: td says Stage M needs no groups. The coordinator on `async_scheduler` follows with S2c's `attach_pool` |
| MC.10 lock holders (the first half of locks L7) | `exec_coordinator.cpp`, `state_value_codec.cpp` | A holder refused in the paused entry; `release_locks`; `locks_lost` and its `LockError` (locks 10.1). No leases yet |
| MC.11 tests | `state_exec_codec_test.cpp`, `state_exec_coordinator_test.cpp` | FM-1 to FM-9 (below). MG-1, MG-4, MG-5 and MG-6, through two coordinators over a transport in one process. MG-2, with MC.10. MG-3 stays with locks L7's leases |

**The family tests (FM):**

| ID | Situation | Result |
|---|---|---|
| FM-1 | a process paused inside a function that `set!`s a global, snapshotted and restored (MC.1) | the outer frame reads the new value |
| FM-2 | a fork family snapshotted together | parent and child still share the values and the closure-captured scopes they shared, and each keeps its own global scope |
| FM-3 | a parked receiver and a sleeper | the receiver gets its message; the sleeper wakes at its time |
| FM-4 | watches and pending signals | kept, and delivered after the restore |
| FM-5 | a snapshot inside a signal handler | the interrupted program resumes after the handler |
| FM-6 | a user-class instance; a generator | the instance's methods work and `(Name ...)` constructs; the generator is refused by name |
| FM-7 | pids kept in a fresh scheduler | kept, and new pids come after them; refused when one is taken; the remap map is returned |
| FM-8 | a member with a call in flight, with data work, or holding a lock | the family is refused, and every member is unchanged |
| FM-9 | a family frozen while parked, with a message delivered and a timer due during the freeze | both take effect at the thaw, in order; nothing runs while frozen |

**Size** (engineer-days):

| Commits | Engineer-days |
|---|---|
| MC.0-MC.2 | 3-4 |
| MC.3-MC.5 | 8-10 |
| MC.6-MC.8 | 7-9 |
| MC.9 | 5-6 |
| MC.10 | 3 |
| Tests and docs | 3 |
| Total | about 29-35 |

td gives Stage M as a whole 3-4 weeks. That estimate covers one process. It does not plan MC.3,
MC.3a, MC.5, MC.6, MC.7 or the families. td's own leases and fencing (locks L7's second half) are
not in this list.

**Placement**, as SH17-Q13 decided:

- **MC.0 to MC.2 now, beside Stage 3.**
  - They fix a bug in the existing `snapshot`/`restore`, which pycvc and the scheduler API already
    expose. The brief for this design called it a Stage 0 follow-up; td does not record it, and the
    codec test calls it "a future Phase 3 item".
  - They touch only `state_value_codec.*`, `state_exec_codec_test.cpp` and the docs. Stage 3's
    files (td 7): `intrinsics.cpp`, `exec_pool.cpp`, a new `group_scheduler_ref`, `async_host.cpp`,
    `async_scheduler.cpp` (`adopt`, detach), `heap.cpp` (the isolation walk) and `ariadne.cpp`
    (`parallel_actions`).
- **MC.3 to MC.8 after Stage 3's `async_scheduler.cpp` and `heap.cpp` commits merge.** They edit
  `restore`, the park state and `pending_messages_` in `async_scheduler.cpp`, and MC.6 reuses
  Stage 3's walk in `heap.cpp`. Stage 3's walk proves that one process shares nothing. MC.6 asks
  the same question of a set: does any object the family holds belong to a process outside it.
- **MC.9 and MC.10 after MC.5**, on the synchronous scheduler. MC.10 is with locks L7.

SH17a to SH17e need none of these commits, so they do not wait for Stage 3's state_exec work.
SH17c does wait for Stage 3's Ariadne half to leave `ariadne.cpp` quiet (section 5).

## 7. Decisions

Joe approved SH17-Q1 to SH17-Q19 on 2026-11-30, each as recommended. Each decision gives what was
decided first, then the alternatives that were weighed, kept as history.

- **SH17-Q1. Start there or move there** (4.1).
  - **Decided: start there.** The sandbox process is started when the mount opens, and every
    program of the mount is created in it.
  - Migration is used only to move a running application out (SH17f).
  - **This amended decision 13's premise** and the SH17 row's wording ("built on state_exec's
    process migration"). Both now say that SH17 starts programs in the sandbox process and uses
    migration only for SH17f.
  - Alternative: load the application in the shell, then migrate it. That runs a stranger's
    `init:` in the shell, and waits for the whole codec.
- **SH17-Q2. One process per application, or per principal** (4.2).
  - **Decided: per application**, that is per top-level mount. Nested mounts and `repeat:`
    instances run in their entry's process.
  - Alternative: per principal. That means fewer processes, but one application's crash takes its
    siblings down, and the budgets and caps must be split inside one OS limit.
- **SH17-Q3. Who parses and who runs** (4.3).
  - **Decided:** the shell parses the document and keeps its lifecycle. The sandbox process is
    a program host that runs what it is sent.
  - Alternatives:
    - a headless `Runtime` in the sandbox process, which parses the document itself and receives
      events by widget id;
    - parsing in the sandbox process, which sends the shell a canonical form.
- **SH17-Q4. The read lane** (4.5).
  - **Decided:** it stays in the shell, over the shell's copy of the state. A picked point or
    the camera is current, and nothing crosses each frame.
  - Its cost: the stranger's expressions run on the shell's evaluator, bounded to pure builtins
    and a step budget (4.13).
  - Alternative: the sandbox process computes the reactive values and writes them into state.
    That would keep the evaluator out of the shell. But the values would be a frame or more stale,
    and the sandbox process would need the shell's picks, focus and camera sent to it.
- **SH17-Q5. Network, credentials and storage** (4.9).
  - **Decided:** the shell proxies them.
  - Alternative: the sandbox process holds its own. It would then need sockets, and the allowlist
    would be enforced inside the attacker's process.
- **SH17-Q6. Files** (4.9).
  - **Decided:** brokered reads, and picked files as capabilities.
  - Alternative: read-only file-system access to the document's `files_root`, through ACLs or bind
    mounts on each platform.
- **SH17-Q7. Transport** (4.10).
  - **Decided:** a new `state_transport_pipe` on the `Frame` wire, over inherited pipes.
  - Alternatives:
    - extend `state_transport_ipc` with Windows support, a `Frame` mode and the gate;
    - WS or gRPC over loopback.
- **SH17-Q8. Shared memory for frames** (4.10).
  - **Decided:** only if SH17d measures the pipe as too slow for the caps' worst case.
- **SH17-Q9. Platforms with no OS confinement** (4.1, 4.7).
  - **Decided:** run the application in process under SH12, its badge saying *not isolated*,
    with a setting that refuses such documents.
  - Where confinement exists, a sandbox process that fails to start stops the application. It is
    never run in process instead.
  - Alternative: always refuse on such platforms.
- **SH17-Q10. The default.**
  - **Decided:** off until SH17e, since without confinement a sandbox process buys only crash
    isolation. Then on, wherever confinement exists. SH17e-6 built that as `own`'s default,
    `confined` (5.7).
- **SH17-Q11. Crashes** (4.8).
  - **Decided:** no automatic restart. The feed posts a notice, whose window has Restart.
  - Alternative: one automatic restart, then stop.
- **SH17-Q12. Locks** (4.11).
  - **Decided:**
    - no lock crosses the pipe;
    - the shell refuses its own programs' locks on keys under an out-of-process mount;
    - SH17f does not move lock holders: it retries for a second, then refuses. It never uses
      `release_locks`.
- **SH17-Q13. Does Stage M's codec part go ahead of threaded Stage 3?**
  - **Decided: no, except the bug fix.**
    - MC.0 to MC.2 now, beside Stage 3. They fix a bug, and share no files with Stage 3.
    - MC.3 to MC.8 after Stage 3's `async_scheduler.cpp` and `heap.cpp` commits. MC.6 reuses
      Stage 3's isolation walk.
    - MC.9 and MC.10 after MC.5, on the synchronous scheduler; MC.10 with locks L7.

    SH17a to SH17e go ahead now, independently of all of it. That keeps Joe's local-first order of
    2026-11-12 for everything but a bug fix.
  - Alternatives:
    - **All of MC ahead of Stage 3.** td allows it, since Stage M needs only Stage 0 and locks L1 to
      L3. MC.6 would then build the isolation walk, and Stage 3 would reuse it. It makes SH17f
      possible about a month sooner, but Stage 3 waits about 6 weeks, and Stage 3 rebases its
      `adopt` and move paths onto MC.3's changes in the same files.
    - **Joe's 2026-11-12 order whole:** all of MC after S2c and locks L5 and L6, the bug fix
      included. SH17f waits until then. SH17a to SH17e still go ahead.
- **SH17-Q14. The shell gaps of section 3**: the four escapes, the Assimp texture escape, the
  format checks that look only at the URI (the `ftyp` path to ImageMagick among them), the mount
  lifecycle, and the network policy's private addresses.
  - Who fixes them, and when?
  - **Decided:** one SH12 follow-up PR by a shell session, before SH15's golden and before
    SH17b. It starts from the failing cases recorded in the libcvc workstream. The private-address
    check is SH11's, in its own PR.
  - These are not SH17's work. But SH17b needs the first three escapes fixed, since a `/` bind,
    seed or link target would give the pipe a way out of the mount.
- **SH17-Q15. The browser** (4.7).
  - **Decided:** record the Web Worker design. Do not schedule it until the native SH17e
    lands.
- **SH17-Q16. `local` applications out of process**, as an option for crash isolation of heavy
  applications.
  - **Decided:** later, and off by default.
- **SH17-Q17. The binary.**
  - **Decided:** `ari-sandbox`, built in a variant per package with that package's readers, and
    found next to the libcvc library.
- **SH17-Q18. A sandboxed video's sound** (4.6).
  - **Decided:** decode there, present here. The sandbox process sends PCM with presentation
    times, and the shell's player keeps the clock on its own sound device.
  - Alternative: sandboxed video plays muted, on a wall clock.
- **SH17-Q19. How many sandbox processes at once** (4.2).
  - **Decided:** at most 16. Past that, a new sandboxed application is refused, naming the
    limit. A setting changes the number.
  - Alternative: no limit beyond the shell's 256 mounts.

## 8. Risks

- **Two copies of the subtree can drift apart**, through refused writes or ordering. The shell's
  copy is the one of record. A refused write under the mount is answered with the current value.
  SH17b tests both.
- **Platform confinement is fragile:**
  - Ubuntu's restriction of user namespaces;
  - macOS's deprecated API;
  - Windows DLL loading under a lowered token.

  Each platform has layers that work without the strongest one. SH17e's probes run on every CI
  leg, and the confinement check refuses a mount whose child is not confined.
- **Memory.** Each sandboxed application costs a process and its base. SH17a measures the base,
  and the limit of 16 processes bounds the total (SH17-Q19).
- **Latency.** Under load, an action's change may be drawn one frame later than in process (4.10).
- **Refactoring conflicts.** The program-host refactor touches the code the shell sessions and
  Stage 3's Ariadne half edit most, so SH17c waits for a quiet `ariadne.cpp` (section 5).
- **`init:` semantics** change slightly (4.3). Windows held as *starting* keep what the user sees
  the same.
- **The shell still parses the document** (YAML and the static scan), and still runs its read
  lane (4.13). Both are bounded, and SH17-Q3 and SH17-Q4 are where to revisit them.
- **wasm guests run interpreted** in the sandbox process (4.7). A guest-heavy document gets less
  done within its step budget than in process.

## 9. Not in scope

- `local` principals out of process (SH17-Q16).
- Hibernating background applications to disk. The family codec would allow it later.
- Moving programs between machines: td Stage M, which reuses section 6.
- Decoding on the GPU, or drawing, in the sandbox process.
- The browser's workers (SH17-Q15).

## 10. How this was made

The facts come from four read-only surveys of master b02b33470, each citing `path:line`:

1. the Ariadne mount family, the sandbox, principals, budgets, notifications, scenes and data, and
   the terminal hosts;
2. state transports, shards and gates, the coordinator's bus, arisrv's client programs, and any
   subprocess, IPC or OS-sandbox code;
3. every reader on the sandbox's format list: what it produces, on which thread, and the caps it
   has;
4. state_exec's process fields, messaging, watches, signals, fork and spawn, pids, the codec's
   value types and its tests, and the coordinator.

The codec and coordinator facts the task named were checked again by hand:

- `ingest_migrated_process` runs `"nil"` (`exec_coordinator.cpp:972-1018`);
- `encode_process` leaves out the inbox, watches and pending signals (`state_value_codec.h:66-73`);
- `decode_frame` decodes each frame's env separately (`state_value_codec.cpp:916-919`).

Two adversarial reviews then checked the draft: one of the code claims, one of completeness.
Every finding is fixed in this text (10.1).

### 10.1 Review findings

**The code-claims review** made 18 findings: 3 major and 15 minor. It also listed about a hundred
claims it found correct. The major three:

- The readers need files. This led to the memory readers of 4.6 and SH17d.
- `ari-sandbox` as linked would import `user32` and `gdi32`. This led to the link work in 4.2 and
  SH17a.
- The Assimp texture escape was missing from section 3 and SH17-Q14.

The minor ones were wording and citations:

- how fine the codec's walks are;
- user-class methods;
- what a fork shares;
- the sandboxed channel policy;
- today's migrate, which kills without waiting;
- chunks, and WS's missing `fetch_chunk`;
- Stage 3's files;
- MC.9's link to S2c;
- the geometry codec allocating before it checks;
- three citation slips;
- the init lane's missing memory cap;
- the read lane's builtins;
- td's figure for 1000 bystanders;
- ImageMagick, libwebp, and the `ftyp` path to them.

**The completeness review** made 25 findings: 17 major and 8 minor. The major ones and their fixes:

| Finding | Fix |
|---|---|
| A refused write's answer leaked values from outside the mount | answered only under the mount (4.5) |
| Links passed the gate, and SH9's read-write settings broke | the gate resolves links, holes are sent by their own paths, and SH17b waits for the escape fixes (4.5, SH17-Q14) |
| Mutation metadata was trusted, and the replication was unnamed | the shell stamps its own HLC, `type_name` is on a list, and the shard, thread and conflict rule are named (4.5) |
| The list of keys the shell owns under a mount was wrong | the keys the shell writes there, found by grep (section 3), each with an owner and a rule (4.5) |
| Quantities were unbounded | caps on calls, sockets, handles, chunks, backlog and memory, with tests (4.5, 4.6, SH17b, SH17c) |
| The evaluator, the static scan and procedural nodes were missing from what stays exposed | added to 4.13, with parameter caps on procedural nodes |
| Falling back to in process was a downgrade a document could cause | no fallback where confinement exists (4.1, SH17-Q9) |
| Widget pictures, players, icons and sound had no route | routing by scope, a decode-only process, and decode there, present here (4.6, SH17-Q18) |
| Rasters, streams and `data-*` contradicted each other | they live in the sandbox process and cross as pictures; picked files are capabilities (4.5) |
| SH17f could not pause a parked family | MC.3a's freeze, the family defined by owner and scope, the walk used as a check only (4.14, section 6) |
| The prerequisites and their placement did not hold together | MC.9 on the synchronous scheduler with messages and forwarding; Q13's alternatives rewritten; sizes reconciled with td (section 6) |
| The latency budget had unstated assumptions | waking on input, the budget defined against the next frame, and a frame-count test CI gates (4.10) |
| The OS limits did not behave as stated | allocation failure against kill stated, one cap on two sides, caps against the remaining memory (4.6, 4.7, 4.8) |
| wasm and the host's capabilities | interpreted guests, package variants, capabilities in `Hello` (4.2, 4.7) |
| Signals, shutdown and the terminal | a session of its own, a log pipe for stdio, SIGTERM with a bounded wait, and tmux tests (4.2, 4.8, 4.12) |
| The phase order | SH17e after SH17d, two Linux CI legs, BSD untested (section 5) |
| Decision 13's premise | flagged as an amendment in 4.1 and SH17-Q1 |

The minor ones:

- pid ranges per sandbox process, and pushed `ps` rows (4.4);
- the complete list of behaviour differences (4.3);
- the program host's protocol: `define`, the order on open, the caps, the rule for every started
  program (4.3);
- SH14's one-second rule (4.5);
- the hang window, the crash cleanup and Quit (4.8);
- platform details: the starting thread, `clone3`, the warm-up, cgroup delegation, testing user
  namespaces, the confinement check, `SystemRoot`, USER handles, the import check, one Windows pipe
  kind (4.2, 4.7, 4.10);
- the process limit, finding the binary, and the network claim (4.2, 4.9, SH17-Q19);
- MC.5 against FM-6, and Q4's alternative (section 6, SH17-Q4).

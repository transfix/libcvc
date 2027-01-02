#ifndef CVC_ARIADNE_H
#define CVC_ARIADNE_H

// Ariadne — the context-agnostic UI & scene DSL core (cvc::ariadne, pure libcvc).
//
// Runtime is the backend-neutral host for a retained widget tree (widget.h). It
// owns the tree, the reconcile commit boundary, and ALL cvc::state binding; it
// renders by WALKING the tree once and driving a pluggable Backend (backend.h) —
// it reads each bound cvc::state path, hands the value to a Backend primitive to
// draw, and writes back only when the primitive reports the edit committed.
// Nothing here knows about ImGui, VTK, or a terminal: cvc::gl::ImGuiBackend is
// one Backend; a terminal backend is another (roadmap §16).
//
// A backend decides WHEN render() runs: a host-pumped backend (ImGui-over-VTK)
// calls render() from the host's render pass (see ImGuiBackend::install); a
// framework-owned backend calls it from its own loop. Either way, actions raised
// by buttons / menu items are QUEUED as named events and run OFF the render walk
// by Runtime::drain() (the P0 form of the deferred intent buffer, roadmap
// §7.2/§4.7) — nothing side-effectful runs inside the mid-render walk.
//
// This is the P0 slice; the full contract (dynamic-DOM reconcile, expressions,
// scene binding, validation) is docs/roadmap/CVCGL-UI-DSL-ROADMAP.md.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cvc/ariadne/appearance.h> // UiLook, UiThemeFolders (ARIADNE_THEMES.md section 4)
#include <cvc/ariadne/document_stdio.h> // DocumentStdio (set_stdio)
#include <cvc/ariadne/input.h> // InputEvent — Runtime::post_input feeds on_key/on_pointer (§4.6)
#include <cvc/ariadne/input_script.h> // InputScript — a mount's scripted tests (§13)
#include <cvc/ariadne/keys.h>  // KeyBinding — set_key_bindings
#include <cvc/ariadne/requires.h>  // HostFacts — what this host provides (requires:, has?)
#include <cvc/ariadne/test_spec.h> // TestSpec — a mount's tests: (MountState)
#include <cvc/ariadne/widget.h>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace ariadne {
class Backend;
struct SandboxOptions; // sandbox_process.h (Runtime::set_sandbox_options)
class SandboxProcess;  // sandbox_process.h (Runtime::sandbox_process)
class SandboxReplica;  // sandbox_replica.h (Runtime::sandbox_replica)
class SandboxDecodeRoute; // sandbox_readers.h (Runtime::sandbox_decodes)
class SandboxDecodeOnly;  // sandbox_readers.h (Runtime::sandbox_decode_only)
class SandboxPlayerRoute; // sandbox_players.h (Runtime::sandbox_players)
namespace media {
class ImageCache; // media.h (Runtime::media_cache)
} // namespace media
} // namespace ariadne
namespace state_exec {
// Runtime::document_scope() return type; full definition in <cvc/state/state_exec/intrinsics.h>.
// `class` (not struct) to match the real declaration — a tag mismatch is an LNK2019 on MSVC.
class document_scope;
class call_args;           // types.h: a native call's arguments and context
class exec_group;          // Runtime::isolated_group(); <cvc/state/state_exec/exec_group.h>
struct environment;        // types.h
struct intrinsics_context; // intrinsics.h
enum class provider_affinity; // intrinsics.h: any, host_proxied, host_only
struct value_tag;          // types.h: value_t
} // namespace state_exec
} // namespace cvc

namespace cvc {
namespace ariadne {

// A host's program-lane intrinsics, bound into each program env as it is built: the app's
// (register_action_intrinsics, below), or one document's (Runtime::add_program_intrinsics).
using ActionIntrinsicProvider = std::function<void(
    std::shared_ptr<cvc::state_exec::environment> env, cvc::state_exec::intrinsics_context &ictx)>;

// The caps a program of the document runs under, read from the tree as each one starts.
enum class ProgramLane {
  // An on: action's (§7.4): ariadne.limits.action_max_steps (5000), action_max_time (0.1 s) and
  // action_max_memory (4 MiB), and the with-lock default ariadne.exec.lock_timeout.
  action,
  // A resident's (on_tick:, on_key: ...; §13.8): no total, ariadne.limits.resident_max_step_time
  // for each step, and no with-lock default.
  resident,
  // The init: lane's: 10 million steps and 5 s, for work a load does (a guest's ari_init), and
  // the action's with-lock default.
  init
};

// The builtins a reactive slot's predicate may call: pure, bounded functions and the state
// readers, nothing that writes, messages, waits, spawns or watches. A LaneProcess's `allow` starts
// from them.
std::span<const char *const> read_lane_builtins();

// A program a host extension runs as one of the document's own (Runtime::start_process): a
// scripting engine's activation is one (script_engine.h).
struct LaneProcess {
  std::string program; // the DSL program the process runs
  std::string name;    // as (ps) shows it
  ProgramLane lane = ProgramLane::action;
  std::string scope; // its chroot: "" = the document's prefix
  // Caps of its own, which only ever lower the lane's: 0 leaves the lane's.
  uint64_t max_steps = 0;
  double max_time = 0.0;
  uint64_t max_memory = 0;
  int priority = 0; // the scheduler's nice value, as a program's set-priority sets it
  // When not empty, the only names of the lane's environment the process sees (default-deny, as
  // a reactive slot's predicate is: read_lane_builtins()), for a program from outside the
  // document: a relay's client's (server_document.h). `extend` binds over them. Empty: the lane's
  // whole environment.
  std::vector<std::string> allow;
  // A guest's (ScriptLane::start): it runs no program (ARIADNE_STDIO.md 5.10), so neither it nor a
  // child it starts has a proc-* verb, and has? says false for them, whatever the document holds.
  bool no_programs = false;
  // Natives of its own, bound in a scope of their own over the lane's environment (or over
  // `allow`'s names of it). `ictx` is the process's intrinsics context, which lives as long as the
  // process.
  std::function<void(const std::shared_ptr<cvc::state_exec::environment> &env,
                     cvc::state_exec::intrinsics_context &ictx)>
      extend;
  // Once its process has ended, from the drain() whose pump saw it end: "" for a normal finish,
  // else why not, as run_program's done says it. Never called if the Runtime goes first. Without
  // one, a process that fails or is killed is warned about as an action is, by its name.
  std::function<void(const std::string &)> done;
};

struct MountRequest; // loader.h: a mounts: entry's document, as the host's loader is asked for it
struct MountResult;

class Runtime {
public:
  // `prefix` is the cvc::state prefix that relative bind paths splice onto
  // (e.g. a SceneGraph's getStatePrefix(), or a "ui.docs.<doc>" subtree). A bind
  // path with a leading '/' is resolved app-root-absolute instead. Empty prefix
  // = binds are used as-is (app-root-relative).
  explicit Runtime(cvc::app &app, std::string prefix = std::string());
  // Tears the document down: closes what it opened, kills and reaps its processes, and destroys
  // its group (waiting for that group's kernels). Host thread, outside a pump: while a pump_all of
  // the app's pool holds its group it is refused, from any thread (logged, then aborted).
  ~Runtime();

  Runtime(const Runtime &) = delete;
  Runtime &operator=(const Runtime &) = delete;

  // The app this runtime's document runs on: its state, registries and players.
  cvc::app &app() const;

  // Choose the surface. Must be set before render(); the Runtime does not own
  // the Backend (it must outlive the Runtime).
  void set_backend(Backend *backend);

  // §5.11: the directory a picture's relative file:// URI resolves against (the document's own;
  // AppRuntime::load sets it). Empty: the working directory.
  void set_media_base(std::string dir);
  // §5.29: the folder a Save (a context menu's Save image..., (save-url)) puts a new file in where
  // the host has no Save dialog and no browser page (ari's terminals). Empty (the default): the
  // user's Downloads folder (downloads_dir, media_save.h).
  void set_save_dir(std::string dir);
  // §5.11: whether a picture by URI the document draws is still loading.
  bool media_busy() const;
  // §5.11: whether the last frame drew a picture that was still loading (a placeholder), so a
  // later frame shows more once media_busy() is false: a snapshot waits, then draws again.
  bool media_stale() const;
  // §5.11 the cache of pictures by URI, null until the document draws one: its stats() (what it
  // was asked for, fetched and decoded) for a test, or a host that shows them.
  const media::ImageCache *media_cache() const;

  // Set/replace the widget tree. The swap is applied at the next frame boundary
  // (the top of render(), before any node is emitted), never mid-walk — the P0
  // form of the §11.5.1 reconcile commit boundary. Host thread, between frames and outside a
  // pump. A new tree is a new document: where its programs run is decided again (isolated_group).
  void set_root(Widget root);

  // Register a host handler for an action event name (a Button / MenuItemAction
  // `on:`). The handler runs on the host thread inside drain(), never in the walk.
  void on(std::string event, std::function<void()> handler);
  // ARIADNE_SHELL.md 4.9 (SH19) a program's (quit) at `scope` (its context's chroot): in a mount,
  // queued to quit the application around it at the next drain (true); the document's own, false,
  // and the caller quits as before. Any thread.
  bool quit_mounted(const std::string &scope);
  // ARIADNE_SHELL_SH17.md 4.15 (SH17h) the URI the document was opened from (AppRuntime::load sets
  // it, made absolute): what another ari opens when the whole document moves there
  // (document-move). "" (the default): the document does not move.
  void set_document_uri(std::string uri);

  // §5.30 a scene view's pick at the pointer, for a right-click menu's `event`: the fields an
  // `input: pick` viewport writes (x, y, z, hit, node, i, j, k, value, axis, view, mods) and the
  // node's `tags` (space-separated). The main view's comes from the host here (the cvcGL host
  // picks its scene; a terminal has none); a viewport's from its widget (CustomEdit::context_pick).
  // Called in the walk, only on the frame the document's top-level menu opens. {} clears it.
  using ContextPick = std::function<std::vector<std::pair<std::string, std::string>>()>;
  void set_main_view_pick(ContextPick pick);

  // §7.1 resident on:tick handler — register a state_exec PROGRAM that runs ONCE PER FRAME.
  // Unlike a fire-once action `on:`, this submits ONE long-lived, owner-tagged process on the
  // app-wide scheduler that PARKS between frames (it never re-submits per frame); each drain()
  // posts it a tick to run the program once. Pass a LoadResult::on_tick_script here after loading.
  // "" clears it (kills and reaps the resident). The resident is reaped with the Runtime
  // (kill_owner on teardown). Host thread, outside a pump; like the other lanes' programs and the
  // channel policy, it is read by the isolation rules, so the placement is decided again.
  void set_tick_program(std::string script);

  // §4.6 document-level input handlers — register a state_exec PROGRAM run per input event. Like
  // on:tick, each is ONE long-lived resident (owner-tagged, reaped with the Runtime); it parks and
  // is woken by post_input with the event bound as `event`, which the body reads via
  // (get-attr event "key"/"kind"/"x"/"y"/"button"/"mods"/"dx"/"dy"/"clicks"/"repeat").
  // set_key_program handles keyboard events (key_down/key_up); set_pointer_program handles mouse
  // events (mouse_move/mouse_button_*/mouse_wheel). Pass LoadResult::on_key_script /
  // on_pointer_script.
  // "" clears it. (Widget-level on_click/on_hover are a separate path.) Host thread, outside a
  // pump, as set_tick_program.
  void set_key_program(std::string script);
  void set_pointer_program(std::string script);

  // Rebindable key actions (keys.h). A key down post_input gets that matches one of a binding's
  // keys -- read from its state key each time, so a rebinding takes effect at once -- runs the
  // binding's `on` in the next drain(), as a button's on: runs. While keys.capture names a binding
  // (the Keys window's Change button), the next key down is that binding's new key instead
  // (Escape keeps the old one), and on_key does not see it. Replaces the last set; {} clears them.
  void set_key_bindings(std::vector<KeyBinding> bindings);
  // The Keys window is waiting for a key: a host that would use keys itself first (a terminal's
  // focus keys) hands them to post_input instead.
  bool key_capture_pending() const;
  // A gamepad input newly pressed, by its name (controls.h: "A", "RT", "LeftY-", ...): the new
  // one for the binding whose gamepad Change waits (KeyBinding::pad_path), taken at the next
  // drain(), as a key is. Otherwise only the user's input, as a key-down is, for whether an
  // application may take the focus (ARIADNE_SPEC.md §6.1); a host reads its gamepad for itself.
  void post_pad_press(const std::string &input);
  // The gamepad in `slot` (from 0, kPadSlots of them) as it reads now, by its inputs' names
  // (controls.h): a button 1, a trigger 0 to 1, a stick's axis as a whole ("LeftX") -1 to 1. A
  // host calls it once a frame, before drain(), with {} for no gamepad, and for one the document
  // must not see now: its window has not the system's focus, or a gamepad Change waits for a
  // press. They stand until the next call. The next drain() writes those that are not zero, to a
  // thousandth, as a JSON object ({"A":1,"LeftX":-0.5}) at ariadne.input.pads.<slot>, and slot
  // 0's at ariadne.input.pad too, in the one scope that takes them now
  // (docs/roadmap/ARIADNE_CANVAS_CV10.md 5.4): a ticking mount that takes keys now
  // (ARIADNE_SHELL_SH20.md F7), or the document itself while no application has the focus. Each is
  // written when it changes, and {} once as its scope stops taking them. A slot out of range is
  // ignored. Any thread.
  static constexpr int kPadSlots = 4;
  void post_pad(int slot, const std::map<std::string, double> &inputs);

  // The next tree is a different document (AppRuntime::load): each window's first frame from the
  // next render() on ignores the geometry persisted at tree.<id>.geometry -- the last document's,
  // where it used the same id -- and the backend lays it out afresh (Backend::reset_layout).
  void forget_layout();

  // Document-level signal handler — a state_exec PROGRAM run per signal the host routes here (the
  // .ari on_signal: block; pass LoadResult::on_signal_script). Like on_key it is ONE resident,
  // woken with `event` bound to {kind: "signal", signal: <name>, source: <who raised it>}; names
  // follow POSIX ("SIGINT" for a terminal's Ctrl-C, "SIGQUIT" for Ctrl-\, "SIGTERM", "SIGHUP").
  // Declaring it takes the signal over, like a POSIX handler: the host skips the default action
  // (exit) and the program decides — e.g. calls the host's quit verb, or asks first. "" clears it.
  void set_signal_program(std::string script);
  bool has_signal_program() const;
  // Deliver `signal` to the on_signal program, and to the tap that takes signals
  // (set_event_tap). Returns true when one of them will handle it, false when neither is set (the
  // host then applies the default). Without an on_signal program, the document passes it on to
  // its mounted applications that hold delegate.signals for it (docs/roadmap/ARIADNE_SHELL.md
  // 4.6): an interrupt (SIGINT, SIGQUIT) to the focused one, which takes it over (true), a request
  // to end to every one, whose handlers run in the next drain (the host's default still applies).
  // `source` says where it came from (e.g. "terminal" for a Ctrl-C keypress, "os" for a delivered
  // signal). Host thread, outside a pump (it may start the program's resident; debug builds check
  // it), like post_input; the program runs in the next drain(). A host that catches an OS signal on
  // another thread hands it over.
  bool post_signal(const std::string &signal, const std::string &source = "host");
  // docs/roadmap/ARIADNE_SHELL_SH17.md 4.8 (SH17c) before the host ends on a signal the document
  // did not take (a SIGTERM): an application in a process of its own runs the handler the signal
  // reached in that process, so this drains until each such handler has ended, at most `seconds`,
  // then closes those processes, killing at once the ones whose handlers had not ended. True when
  // every handler ended in time. Host thread, outside a pump.
  bool finish_signals(double seconds = 2.0);

  // §12 channel enforcement (runtime backstop): install the document's channel policy so a program
  // `on:`/resident that sends or receives on an UNDECLARED channel is refused at run time — the
  // completeness layer for DYNAMIC channel names the load-time lint (loader) can't see. `declared`
  // is the document's declared channel names, `global` its declared app-root-globals (the
  // '/'-escape allowlist); `strict` enforces (throw, caught fail-safe) — pass false for warn/off
  // (the load lint already surfaced those), which clears enforcement. The host feeds these from a
  // LoadResult (channels: + lint:); pass plain vectors so this header stays independent of the
  // loader. Calling with `strict=false` and empty lists (the default) disables runtime enforcement.
  // Set once after load, before render/drain; it applies to every action + resident.
  void set_channel_policy(std::vector<std::string> declared, std::vector<std::string> global,
                          bool strict, bool quiet);
  // IO-1 (docs/roadmap/ARIADNE_STDIO.md 5.3): the capacity and full policy of each `channels:`
  // entry that declares one, by the name the entry gives (`global`: the channel is the app-root
  // one, which a program names "/<name>"). Each is declared at once to the scheduler that keeps
  // its channel, the document's group's (a global one's, group 0's), and again at a new group if
  // the document's placement moves it, so a channel its programs only receive on, or only the
  // host posts to, holds its policy too; the first policy declared for a key holds. The
  // document's own channels' state is released first, and again when the Runtime goes. Each call
  // replaces the list (empty: none); set it once after load, beside set_channel_policy.
  // `capacity` 0 is the undeclared rule's (1024 messages), `full` "" its drop (ChannelDecl's).
  // IO-1b: `tee` names the channels that get a copy of each message the channel takes, as the
  // document's programs name them; each is checked as such a program's send would be, against the
  // policy set_channel_policy installed (so call that first), whatever its lint mode. The
  // warnings it gives are for the copies it left out.
  struct ChannelFlow {
    std::string name;
    bool global = false;
    std::size_t capacity = 0;
    bool capacity_bytes = false;
    std::string full;
    std::vector<std::string> tee;
  };
  std::vector<std::string> set_channel_flow(std::vector<ChannelFlow> flows);

  // Feed one input event to the runtime — the host calls this each frame for every event from its
  // input source (e.g. cvc::gl::SdlInput), BEFORE drain(), so the event is delivered to the
  // on_key/on_pointer residents this same frame (drain() drains the ingress + pumps). Host thread,
  // outside a pump: it may start the residents, then posts to the document's scheduler's ingress
  // (debug builds check it). A no-op if no matching handler is registered. The next drain also
  // routes it to a mounted application that holds delegate.keys or delegate.pointer: a key to the
  // one with the focus, the pointer to the one whose window it is over (ARIADNE_SHELL.md 4.6). An
  // event the host's UI took (InputEvent::ui) goes only there, never to the document's own.
  void post_input(const InputEvent &ev);
  // The host's window lost the keyboard focus (ARIADNE_SHELL_SH20.md F6): no focus moves inside
  // the document, and every key post_input saw go down and not up is let go: the document's on_key:
  // and the application its press went to receive its release (as post_input posts it), a hold of
  // Escape ends, and ariadne.input.keys is emptied at the next drain (ARIADNE_CANVAS.md 13.6), as
  // the gamepads' leaves are (post_pad: until the host posts readings again). Host thread, outside
  // a pump.
  void post_focus_lost();
  // It has the focus again: a gamepad's button counts as the user's input (post_pad_press). A key
  // down that is not the UI's says so too, for a host that reports only the loss; a gamepad does
  // not, whatever window has the focus. A window has it until post_focus_lost(). Host thread,
  // outside a pump.
  void post_focus_gained();

  // A listener of the document's input events and signals besides its on_key:/on_pointer:/
  // on_signal: programs: the scripting engines' hooks, for AppRuntime (script_engine.h). Each
  // event post_input or post_signal takes is handed to `tap` as the dict those programs read as
  // `event` ("key", "pointer" or "signal" its kind), in the order they came: in the next drain(),
  // before its pump, on the drain's thread. `kinds` says which it takes (tap_key | tap_pointer |
  // tap_signal). A signal it takes is handled, as one an on_signal: program takes is: post_signal
  // returns true. 0 stops it. Set it on the drain's thread, the host thread, where post_input and
  // post_signal run too.
  enum : unsigned { tap_key = 1u, tap_pointer = 2u, tap_signal = 4u };
  using EventTap =
      std::function<void(const std::string &kind, const cvc::state_exec::value_tag &event)>;
  void set_event_tap(unsigned kinds, EventTap tap);

  // Run `script` as an action program (the on: lane: the full env, writes chrooted to the
  // document's prefix), submitted in the next drain(). When its own process has ended, a later
  // drain() calls `done` with "" for a normal finish, else why it did not finish ("failed: " an
  // uncaught exception and where it was raised, "did not complete: " a limit or a kill). Its
  // ending is reported only to `done`, never as a warning. `ari test` runs a tests: case this way.
  // `max_steps`, when given, is its step cap in place of ariadne.limits.action_max_steps (0: none;
  // a tests: case's own max_steps:). Host thread, outside a pump.
  void run_program(std::string script, std::function<void(const std::string &)> done,
                   std::optional<std::uint64_t> max_steps = std::nullopt);
  // The same in the open mounts: entry `as` (docs/roadmap/ARIADNE_SHELL.md 4.2): chrooted to its
  // sub-prefix, with its functions, its budget and what it holds. False, and nothing run, when no
  // entry by that id is open. `ari test --mounted` runs a mounted document's tests: this way.
  bool run_program_in_mount(const std::string &as, std::string script,
                            std::function<void(const std::string &)> done,
                            std::optional<std::uint64_t> max_steps = std::nullopt);

  // Start `p` now as a process of the document's program lane on the document's scheduler (its
  // isolated group's, else app.exec_scheduler()), as an action or a resident is: in an environment
  // made like theirs (the intrinsics, the host's natives and functions, writes chrooted to its
  // scope, the document's channel policy and resource scope, the app's lock manager), after the
  // document's functions: when it runs in the document's own scope, owner-tagged with the document
  // so it is reaped with it, and under p.lane's caps. The next pump runs it: the same drain's, when
  // started from inside a drain() before its pump. A process with natives of its own (p.extend)
  // runs host code inline, so it declares require_host_thread first, and it is refused while the
  // document still runs in an isolated `any` group (see require_host_thread). Returns the pid;
  // throws (a syntax error in p.program, that refusal) when it can't start. Host thread, outside a
  // pump or from a step of the document's own group 0 or host-affinity group (an exported call,
  // an on: hook), never a worker.
  int start_process(LaneProcess p);

  // Pump app.exec_scheduler() one bounded slice, and the document's isolated group if it has one
  // (through the app's pool), then sweep this document's processes, as drain() does after its
  // handlers and residents, and nothing more: for a host extension that has to wait for a
  // process of its own outside the frame loop (ScriptLane::run). Each call starts the next app
  // frame, as a drain's pump does. Host thread, never from inside a pump or a step of either.
  void pump();

  // Render one frame: apply any pending tree swap, then walk the tree driving the
  // Backend and binding cvc::state. Called by the active backend (from the host
  // render pass, or the backend's own loop). A pure reader of state that only
  // ENQUEUES action intents — it never runs a handler or reloads a document.
  void render();

  // The frame clock that animations read rather than state (a spinner, Kind::Spinner): seconds
  // since this Runtime was made, read from the steady clock at the top of each render(), so it
  // moves with the host's frames whatever the document's programs are doing. A host that renders
  // frames with no real time between them (a snapshot) pins it instead: set_frame_clock(t) holds t
  // from the next render() on; nullopt goes back to the steady clock.
  void set_frame_clock(std::optional<double> seconds);
  // §5.22 the tray's clock, at the menubar's right end. set_clock(on) is the host's default for
  // whether it shows: off until a host turns it on, so a snapshot's frames do not change with the
  // time of day. A document's `clock:` overrides it, and the user's choice (the state key
  // ariadne.tray.clock, which arigl's Settings > Show clock binds) overrides both: the key is
  // seeded from them once and read every frame. set_wall_clock gives the time the clock reads (the
  // system clock by default); a test pins it.
  void set_clock(bool on);
  void set_wall_clock(std::function<std::chrono::system_clock::time_point()> now);
  // §5.24 the tray's bell, the app's notification feed (cvc/core/notify.h). set_notifications(on)
  // is the host's default for whether it shows (on unless a host turns it off); it shows only while
  // the feed has entries. A document's `notifications:` overrides it, and the user's choice (the
  // state key ariadne.tray.bell, which arigl's Settings > Show notifications binds) overrides both.
  void set_notifications(bool on);
  // The clock's reading for the frame render() last drew.
  double frame_clock() const;

  // The time a frame's read-lane expressions (visible_when, enabled_when, computed binds) may take
  // together, from the next render() on (default 0.030 s). Past it the rest skip that frame: each
  // keeps the value it had last frame (a predicate, a computed text, combo options, a repeat
  // count), or its fail-safe one where it never had one (hidden, disabled, empty, 0), so a slow
  // frame doesn't flicker the widgets at the end of a long list. A skip is not the document's
  // fault, so it is never a reactive warning.
  void set_reactive_frame_budget(double seconds);
  // How many read-lane evaluations the frame budget has skipped since this Runtime was made: a
  // diagnostic (a host may log it), never a warning.
  std::uint64_t reactive_skip_count() const;
  // How many read-lane expressions have run since this Runtime was made. A result reused from the
  // cache (§2.1: nothing it read was written since) is not counted, so a frame that wrote nothing
  // adds none.
  std::uint64_t reactive_eval_count() const;
  // A count from the read lane, as a widget's `repeat:` is counted (§3): `expr`'s value as an
  // integer (a number string parsed, a double truncated) against the document's prefix, clamped
  // to 0..4096. A broken expression is 0 and warns once (take_reactive_warnings); an expression
  // the frame's budget skipped, or one that fails after it has counted, keeps its last count. A
  // scene node's `repeat:` expression is counted with it (AppRuntime hands it to its SceneAdapter).
  // Call it on the thread that renders, between frames.
  int eval_count(const std::string &expr);
  // A read-lane predicate, as a widget's visible_when: is (§4): whether `expr` is truthy against
  // the document's prefix, or with `mount` in that open mounts: entry's scope (false when none is
  // open). A broken expression is false and warns once (take_reactive_warnings). A scripted
  // input's wait (docs/ARIADNE.md §13) reads it once a frame. Call it on the thread that renders,
  // between frames.
  bool eval_predicate(const std::string &expr, const std::string &mount = std::string());
  // Scripted input (§13): tell the backend which widget each item it draws belongs to
  // (Backend::begin_widget_id), so a script can click a widget by its `id:`. Off by default; on,
  // each widget with an id: costs a bracket per frame.
  void set_widget_ids(bool on);

  // Run every queued action event's handler, then clear the queue. Call once per
  // frame in the host loop, BEFORE your sim tick and OUTSIDE render().
  //
  // drain() is also where the app's state_exec scheduler (app.exec_scheduler()) advances: it pumps
  // it a bounded slice every drain once this Runtime has submitted to it (an `on:` program, a
  // resident), and otherwise whenever any process is live on it, whoever submitted it (e.g. a
  // scene's transfer-function overlay tasks, cvc/tf/overlay_tasks.h). An app's Runtimes share one
  // frame boundary: with each drained once a frame, in any order, an (await …) resumes once a
  // frame, not once per Runtime. While nothing has used the scheduler it is neither pumped nor
  // built. A host with no Runtime pumps it itself (cvc::pump_exec_frame, cvc/core/async_lane.h).
  // An isolated document's group (isolated_group) is pumped there too, through the app's pool
  // (app.exec_pool().pump_all), once a drain.
  void drain();
  // drain() in two halves, for a host that pumps once a frame for all its Runtimes (threaded
  // Stage 1, STATE_EXEC_THREADED.md 4.12): drain_begin() on each Runtime (events, key bindings,
  // actions submitted, ticks, input residents), then app.exec_pump_frame(), then drain_end() on
  // each (the sweep). drain_end() pumps the scheduler itself unless exec_pump_frame() ran since
  // this Runtime's drain_begin(). drain() is drain_begin() then drain_end(). Host thread only.
  void drain_begin();
  void drain_end();

  // ---- isolated documents (threaded Stage 1, S1-Q6) ----
  // The group this document's programs run in when ariadne.exec.isolate_documents isolated it
  // (pumped on a worker, or on the host thread when its affinity is host); null when they run in
  // group 0, the app scheduler. Decided at load (AppRuntime::load asks at its end), and again,
  // before the next program starts or the next frame is drawn, after a set_root, a lane's program,
  // the channel policy, the key bindings or a thread-affine prefix change. A host verb or provider
  // registered later (refresh_program_names, register_action_intrinsics) has it decided again the
  // first time nothing of the document runs (before its first frame, or a frame with no resident,
  // child or action left), at the latest at its next restart (a load, set_root, a lane's program);
  // until then a host_only name registered late is a NameError in an isolated `any` group (logged
  // once). When the answer changes the document
  // moves: its actions, spawned children and residents are killed and reaped where they ran, a
  // run_program caller is told "did not complete: the document moved to another group", the
  // residents start again in the new place, and the streams the document owns post there from then
  // on; an old group is unregistered at once and destroyed once its calls have ended, so a move
  // does not wait for them. A move out of a group a pump_all holds is refused (logged, then
  // aborted). Host thread, outside a pump.
  cvc::state_exec::exec_group *isolated_group() const;
  // Why the document stays in group 0: "" when it is isolated, else the first rule it failed
  // (logged when it changes, with the setting on).
  std::string isolation_reason() const;
  // A subscriber the host connected at or under `prefix` must run on the host thread
  // (AppRuntime::declare_thread_affine_prefix forwards here). An isolated document gets a
  // host-affinity group when a declared prefix is at, above or under its own: a write under the
  // document emits childChanged on every ancestor, so a subscriber above it runs on the writing
  // thread too. Before the document is loaded.
  void declare_thread_affine_prefix(const std::string &prefix);
  // The document's programs run host code inline that must stay on the host thread: a scripting
  // engine's activations (AppRuntime::use_script_engine declares it; start_process too, for a
  // process with natives of its own). An activation's natives run a slice of its language in the
  // calling step, charged to its process, under a frame budget the language's activations share.
  // An isolated document then gets a host-affinity group, as a host_only provider gives it. `why`
  // is kept for the first declaration. Like a late registration: decided again the first time
  // nothing of the document runs, at the latest at its next restart; before load() it takes effect
  // at the load.
  void require_host_thread(const std::string &why);
  // The document's programs this Runtime does not hold, which run elsewhere: AppRuntime::load
  // passes its init: (run_init) and its tests: (run_program). The isolation rules read them with
  // the document's own (S1-Q6). Each call replaces the last; before set_root.
  void set_document_programs(std::vector<std::string> programs);
  // The group the document's programs run in now, as isolated_group() last decided, without
  // deciding again or moving anything (AppRuntime::idle and wait_idle). Null in group 0.
  cvc::state_exec::exec_group *current_group() const;
  // The action groups beside current_group() (threaded Stage 3, S3d): ariadne.exec.parallel_actions
  // of them for an isolated `any` document, made and retired with its group, where its fire-once
  // actions run (docs/ARIADNE.md); none otherwise. As current_group(), it decides nothing.
  std::vector<cvc::state_exec::exec_group *> action_groups() const;
  // The groups of the document's spawn set (threaded Stage 3, S3b): ariadne.exec.spawn_groups of
  // them for an isolated `any` document, made and retired with its group, where its
  // spawn-isolated children run (docs/ARIADNE.md); none otherwise, and those children run in the
  // caller's group. As current_group(), it decides nothing.
  std::vector<cvc::state_exec::exec_group *> spawn_groups() const;
  // The kernels still running in the groups a move retired (each goes at a drain once its count
  // is 0), and a wait until they have all ended: AppRuntime::idle and wait_idle count them too,
  // so a host does not let go of what an async function uses while one still runs. Host thread;
  // neither decides nor destroys anything.
  std::size_t retired_calls_in_flight() const;
  void wait_retired_calls();

  // Drain the §4 read-lane diagnostics accumulated during render() — one message per
  // distinct failing predicate (a parse error, a runtime error, or a step / time cap overrun;
  // not a per-frame budget skip, see set_reactive_frame_budget).
  // De-duplicated for the Runtime's lifetime, so a broken predicate warns ONCE however
  // many frames it renders. Empty when everything evaluated cleanly. The host may log
  // these (e.g. after the first frame); ignoring them is safe — the walk already
  // degraded fail-safe. Not part of render()'s hot path beyond a moved-out vector.
  std::vector<std::string> take_reactive_warnings();

  // ---- a program's stdin, stdout and stderr (docs/roadmap/ARIADNE_STDIO.md 5.4, IO-3) ----
  // Give the document's programs stdio (document_stdio.h). From now on each process it starts, in
  // its own scope or a mounted module's, and each init: it runs has the three names bound to
  // channels of its scope: what they send is written to io.sink's sink for that scope at each
  // drain, and the document's stdin is read from io.in. Set it before the load, so init:'s first
  // line takes the same path. With none, the default, print writes to stdout and a program has no
  // stdin. Again, it replaces the host's ends: what still waits goes to the old ones first. Host
  // thread, outside a pump, as all of these are.
  void set_stdio(DocumentStdio io);
  // Take it away: what waits goes to the old sink, a program started from now on prints to stdout,
  // and one that runs already does so too, at each drain. io.in may go once this returns.
  void clear_stdio();
  // The sink a scope's stdout and stderr go to now, for a run_init there; none without stdio.
  std::optional<cvc::state_exec::stdio_sink> stdio_sink_for(const std::string &scope) const;
  // Move what stdin, stdout and stderr can move now, as each drain does: true when anything did.
  bool pump_stdio();
  // Whether stdout or stderr, the document's or a mounted module's, holds something its sink has
  // not taken (it is full, say), its consumer still there.
  bool stdio_waits() const;
  // Whether the consumer of the document's own stdout has left (its sink's `gone`).
  bool stdout_gone() const;
  // Write what waits, for at most `seconds`: an exit's last output. True when it all went.
  bool finish_stdio(double seconds);

  // Whether a program of the document, or of a module it mounts, can still go on: an action or a
  // child that hasn't ended, an on_tick:, an application in a process of its own, a queued event.
  // An on_key:, on_pointer: or on_signal: program waiting for its next event is not, as only its
  // host's input wakes it. Nor is one parked with no time limit on a message, or on room in a
  // channel, that only another program would bring: that one counts for itself. stdin, stdout and
  // stderr are the host's to move, so a wait on them counts. With `others_send`, code that is no
  // program here may send at any time, and every program that hasn't ended counts. What a headless
  // host ends its run on. Host thread.
  bool programs_live(bool others_send = false) const;
  // pump() between two frames: what is runnable goes on and what stdio holds moves, but no frame
  // starts, so a program waiting in (await nil) for the next one keeps waiting. For a host whose
  // programs work faster than its frames (ari run --headless).
  void pump_between_frames();
  // Wait, at most until `until`, for work that pump_between_frames() would do: a post, a reply, a
  // sleeper's deadline. True when there is some. The edge's own work (input read, room in an
  // output) wakes it through wake(). Host thread, outside a pump.
  bool wait_for_work(std::chrono::steady_clock::time_point until);
  // End a wait_for_work(), or the next one at once. Any thread.
  void wake();
  // Whether a host's stdio is set (set_stdio, until clear_stdio).
  bool has_stdio() const;
  // For what else writes to the host process's stdout and stderr while the document runs (arix's
  // Python): a function that hands text to the host's sink instead, as a mounted module's is, under
  // the name `label`. On any thread, any part of a line. False when it took nothing, and the caller
  // writes to the process's stream itself: no stdio is set, or its sink is those streams
  // (DocumentStdio::own_streams). It outlives this Runtime, and then takes nothing. Past 1 MiB that
  // the host has not taken yet, stderr's text is dropped, and stdout's waits: on the thread that
  // set the stdio until there is room, its reader leaves or DocumentStdio::interrupted; on another
  // at most 2 s, for the host may be waiting for that thread. A warning says what was dropped.
  using StdioWriter = std::function<bool(cvc::state_exec::stdio_name, std::string_view)>;
  StdioWriter stdio_writer(const std::string &label);
  // The host's loop has ended, and finish_stdio() comes next: what a stdio_writer is given from now
  // on the thread that set the stdio waits for no room, which only the reader could make. As much
  // again as above is kept for finish_stdio(). Until the next set_stdio().
  void end_stdio_waits();
  // The document asked to quit: no on_tick: of it runs again, not the tick that waits already
  // either (one posted while the program was still in the last). The programs that run go on.
  // Host thread, inside a pump or not.
  void stop_ticks();

  // ---- what this host provides (requires:, has?; cvc/ariadne/requires.h) ----
  // Whether a program could call `name` here: it resolves in the env this Runtime's programs run
  // in (the builtins, the stdlib, the state intrinsics and every register_action_intrinsics
  // provider, host verbs included), or it is a special form.
  bool has_function(const std::string &name) const;
  // Every name a program can reference here (functions and constants), sorted. Special forms are
  // not included.
  std::vector<std::string> program_names() const;
  // Whether a scene adapter realizes this document's scene: (the gl.scene capability). AppRuntime
  // sets it from its SceneAdapter. It sets set_mount_scenes() to the same.
  void set_scene_capable(bool on);
  // Whether that adapter also draws a mounted document's scene (SceneAdapter::draws_mounts):
  // without it a mounts: entry with a scene is refused and the main view shows no application's
  // scene (ARIADNE_SHELL.md 4.3, 4.4). AppRuntime sets it after set_scene_capable(), false for an
  // adapter that draws only its own document's scene (arigl --terminal).
  void set_mount_scenes(bool on);
  bool mount_scenes() const;
  // docs/roadmap/ARIADNE_SHELL.md 4.14: whether the main window shows the host's main view (the
  // document's scene) now: true without a main_window: block, or while it says `show: scene`, and
  // false while an application's scene is in front (front_scene). Read from the state tree when
  // called, so a host asks before it draws the frame (AppRuntime tells its SceneAdapter, which
  // stops drawing a main view nothing would see).
  bool main_window_shows_scene();

  // ---- the look (docs/roadmap/ARIADNE_THEMES.md section 4) ----
  // The system's mode as the host can tell it (4.4): "dark", "light", or "" when it cannot.
  // Mirrored to ariadne.appearance.system; under mode: system the look follows it.
  void set_system_appearance(const std::string &mode);
  // The host's --appearance: `default`, an installed theme's id, or a theme document's absolute
  // path or URI, drawn this run in place of the user's theme and without their overrides; their
  // settings are left as they are. "" (the default) draws theirs.
  void set_appearance_override(const std::string &theme);
  // Where the theme catalogue is read from; default_ui_theme_folders() until this is called.
  // Read again at the next frame that needs it.
  void set_ui_theme_folders(UiThemeFolders folders);
  // Read the catalogue again at the next frame: a theme was installed or removed (7.3).
  void refresh_ui_themes();
  // The look last resolved and handed to the backend (Backend::apply_ui_look); `default`'s dark
  // variant before the first frame.
  UiLook ui_look() const;
  // docs/roadmap/ARIADNE_SHELL.md 4.4 (SH6): the front application, the one the document's front:
  // key names, as its sub-prefix, while it is open and has a scene this host can show (gl.scene);
  // "" otherwise. AppRuntime has its scene adapter draw that scene in the main view
  // (SceneAdapter::show_front) and marks it there (<sub>.ariadne.scene is "main").
  std::string front_scope() const;
  // ... while the host draws it in the main view (its <sub>.ariadne.scene is "main"): the main
  // window then draws nothing (ariadne.main_window.shows is "front"), the pointer over the main
  // view goes to it, keys too while the main view has the focus for it (ARIADNE_SHELL_SH20.md, spec
  // §6.1), and Escape held for a second sends it back to its window.
  std::string front_scene() const;
  // ARIADNE_SHELL_SH20.md, spec §6.1 the keyboard focus: the focused application's sub-prefix (""
  // for the document: its own windows, the reader's prompts, the main view with nothing in front
  // or with no application); whether the focus is on the main view; whether `scope` is in the
  // focused application (for the document: not in any mounted one). Host thread.
  std::string focus() const;
  bool focus_on_main() const;
  bool has_focus(const std::string &scope) const;
  // F7: whether the main view's camera takes keys now: the main view has the focus, for the
  // application it shows (or the document, with none), and no modal prompt shows. Computed once a
  // frame; safe to read from any thread (a VTK observer's).
  bool main_view_has_keys() const;
  // Whether that adapter's renderer runs the GLSL a document gives its scene (the gl.scene.shaders
  // capability; SceneAdapter::runs_shaders). AppRuntime sets it with set_scene_capable().
  void set_scene_shaders(bool on);
  // Whether this runtime runs a relay's server document (the relay capability). ServerDocument
  // sets it.
  void set_relay_document(bool on);
  // Whether a mounted application's own saved: keys are kept across runs here (the saved.mounted
  // capability, transfix/libcvc#2030). AppRuntime sets it as it loads a document: true while it
  // keeps that document's settings (a store, and a saved: block it could read).
  void set_saved_mounted(bool on);
  // The facts the capability tokens read: the backend's Capabilities (all false without a
  // backend), set_scene_capable(), set_scene_shaders(), set_relay_document() and
  // set_saved_mounted().
  HostFacts host_facts() const;
  // What (has? "name") answers: a capability token that holds here, a function a program can
  // call (has_function), or a registered widget type. Programs and reactive expressions both have
  // it, e.g. `visible: (has? "gl.scene")`.
  bool has(const std::string &name) const;
  // What (has? "name") answers in init: (run_init): as has(), but a function only when init: can
  // call it, so not the runtime's own verbs (app-open, the window and notify verbs, file-pick,
  // ...), which the init lane does not bind (ARIADNE_SPEC.md 11.1).
  bool has_in_init(const std::string &name) const;
  // Forget the cached program names, so has_function() / has() see verbs registered since they
  // were last asked. AppRuntime::register_verb calls it; a new register_action_intrinsics provider
  // or add_program_intrinsics provider is noticed without it. Like a new provider, it has the
  // placement decided again while nothing of the document runs, else at its next restart
  // (isolated_group).
  void refresh_program_names();

  // Host intrinsics of this Runtime's programs alone. `provider` runs in every program env the
  // Runtime builds (its init: and a mounted module's, an action, a resident, a child of one,
  // start_process's) after the app's providers (register_action_intrinsics), so it adds or
  // overrides; and in no other Runtime's. A host binds what belongs to one document here
  // (AppRuntime's verbs and host functions, and so a scripting engine's exports), so two documents
  // on one app each reach their own. Providers run in the order added, and go with the Runtime.
  // Each has a kind, as register_action_intrinsics's do (STATE_EXEC_THREADED.md 4.9): an
  // isolated document's `any` group installs it by its kind, and a host_only one that binds
  // anything pumps the document's group on the host thread. The form without a kind adds it
  // host_only. Like a host verb, a provider added after the placement has it decided again while
  // nothing of the document runs, else at its next restart (isolated_group).
  void add_program_intrinsics(ActionIntrinsicProvider provider);
  void add_program_intrinsics(ActionIntrinsicProvider provider,
                              cvc::state_exec::provider_affinity affinity);
  // Those providers as one, for a program env a host builds itself (AppRuntime's init:, through
  // run_init). It reaches this Runtime: call it while the Runtime lives.
  ActionIntrinsicProvider program_intrinsics() const;

  // A function the read lane's expressions may call (visible_when, a computed bind:, §2.1) beside
  // its allowlist: a scripting engine's pure export (ScriptLane::export_pure). `fn` gets the
  // call's arguments with the eval's context (call_args: a function taking a span of arguments
  // gets those alone) and the read lane's environment, whose state readers note what the
  // expression reads, and runs inline in the expression's eval, under its step and time caps. It
  // must be pure: an expression's result is kept, and not run again, until a path it read through
  // those readers is written. A later registration of the name replaces the earlier one and drops
  // the kept results.
  using ReadFunction = std::function<cvc::state_exec::value_tag(cvc::state_exec::call_args args,
                                                                cvc::state_exec::environment &env)>;
  void register_read_function(const std::string &name, ReadFunction fn);

  // This document's per-resource scope (the se::document_scope installed on every action/resident
  // intrinsics_context as ictx.document). A host that contributes SCENE-BOUND intrinsics — whose
  // verb must reach live host objects a neutral register_action_intrinsics provider never sees (the
  // SceneGraph, a per-frame sink) — writes a NON-OWNING handle to those objects here, so the verb
  // reaches THIS document's host via ictx.document rather than capturing it in the app's provider,
  // which every document of the app shares. That routes correctly per document (two documents each
  // resolve their own handle) and cannot dangle across documents. Used by cvcGL's (gl-bind-stream)
  // verb (stream_verbs.h). Lives on the Impl, torn down with the Runtime; call between construction
  // and the first drain().
  cvc::state_exec::document_scope &document_scope();

  // ---- on-demand mounts (docs/roadmap/ARIADNE_SHELL.md 4.2, docs/ARIADNE.md §6.8) ----
  // A `mounts: <key>` widget holds one isolated mount per child of <key>. When a child with a
  // `uri` appears, the Runtime asks `loader` for its document (load_mount: the loader resolves and
  // parses it as a static load: with as: <child> would be) and mounts it at includes.<child> under
  // the slot's scope: its init: runs, its on_tick: starts. When the child goes, the mount is quit
  // and freed, and its state stays, so the same child resumes it. The host's loader checks the
  // document's requires: against the host too; AppRuntime gives one. With none, none mounts.
  using MountLoader = std::function<MountResult(const MountRequest &)>;
  void set_mount_loader(MountLoader loader);
  // ARIADNE_SHELL.md 4.12 (SH14) what a link names, for a mounted document's (app-open URI) under
  // request.open and its (app-info URI): asked on the frame thread, again each frame while it is
  // `pending` (the host fetches it off the frame, as a link mounts: entry is fetched). `kind` is
  // ari, aria or other (not an Ariadne document: nothing is opened); `error` says why it could not
  // be known or would not open. For app-info, the rest: where its fetched set's entry document is
  // (read for its meta:, nothing run), its origin, whether its pin held, its signature and
  // publisher, and its set's size. AppRuntime gives one; with none, a link's kind is its extension.
  struct LinkProbe {
    bool pending = false;
    std::string kind;
    std::string error;
    std::string entry;  // the fetched set's document, absolute ("" when not fetched)
    std::string origin; // https://host[:port]
    bool pinned = false;
    std::string signature; // aria_signed_name: unsigned, verified, retired, unbound...
    std::string publisher;
    std::uint64_t bytes = 0;
  };
  using LinkProber = std::function<LinkProbe(const std::string &uri)>;
  void set_link_prober(LinkProber prober);
  // A mount's frame budget (4.11): the steps and the seconds its processes may use in a frame and
  // the bytes they may hold, counted over every process whose scope is under the mount (0: none).
  struct MountBudget {
    std::uint64_t steps = 0;
    double time = 0.0;
    std::uint64_t memory = 0;
  };
  // The default for a principal: `local` (the catalog's, cvc:// and state:// documents), and a
  // tighter one for `file:<dir>` and `remote:<origin>` documents.
  static MountBudget default_mount_budget(const std::string &principal);
  // One mount as it stands: its child's name, its sub-prefix, the URI its entry gives and where it
  // came from, its principal, why it was refused ("" when mounted), its budget and its use in the
  // last whole frame, whether it was held to its budget then, and how often it has been.
  // ARIADNE_SHELL.md 4.5 and 4.12 too: the grant tokens it holds, the network origins it reaches
  // beyond its principal's (SH11's net_origins), its tests: (ari test --mounted runs them), and
  // what its load warned (each also posted to the feed).
  struct MountState {
    std::string as, scope, uri, canonical, principal, refused;
    bool mounted = false;
    bool fetching = false; // ARIADNE_SHELL.md 4.12 (SH13) a link's document is on its way
    MountBudget budget;
    std::uint64_t steps = 0;
    double time = 0.0;
    std::uint64_t memory = 0;
    bool held = false;
    std::uint64_t holds = 0;
    std::vector<std::string> grants;
    std::vector<std::string> net_origins;
    std::vector<TestSpec> tests;
    std::map<std::string, InputScript> test_inputs; // its tests: written as input steps (§13)
    // What its load warned, each also posted to the feed (§5.24), but for the notes that an
    // optional requires: entry is not on this host (is_optional_requirement_warning): those only
    // here.
    std::vector<std::string> warnings;
  };
  std::vector<MountState> mounts() const;
  // The local files the open mounts were parsed from (hot reload watches them with the
  // document's: AppRuntime::reload_if_changed).
  std::vector<std::string> mount_sources() const;
  // Whether a mount's file changed since it was parsed; each one that did is parsed again at the
  // next frame, and keeps its on_tick: resident when its program did not change. Host thread.
  bool reload_mounts_if_changed();
  // docs/roadmap/ARIADNE_SHELL.md 4.3 (SH3): the mounts that carry a scene or datasets
  // (Widget::mount_scene), as they stand: every load: in the tree (not one under repeat:) and
  // every open mounts: entry, less the applications the user quit. `hold` is whether its world
  // holds while its scene is drawn nowhere: its load:'s in_background:, or its entry's
  // `background` (run | hold), else its slot's in_background:. AppRuntime realizes each one's
  // scene from this list and takes it down when it leaves the list. False (and `out` left alone)
  // while a new tree waits for the next frame: the list would be the old tree's. Host thread.
  struct SceneMount {
    std::string scope; // its sub-prefix
    std::string name;  // its application name
    std::shared_ptr<const MountScene> scene;
    bool hold = false;
  };
  bool scene_mounts(std::vector<SceneMount> &out) const;
  // docs/roadmap/ARIADNE_SHELL.md 4.13 (SH16): what an application keeps across runs, found again
  // by who it runs as and what it runs. Every key is absolute.
  struct KeptApp {
    std::string principal; // who it runs as (local, file:<dir>, remote:<origin>), as it opens
    std::string uri;       // its entry's document, made absolute against its slot's base
    std::string scope;     // its sub-prefix (<slot's scope>.includes.<as>)
    std::string entry;     // its mounts: entry (<slot key>.<as>), where its budget.* is
    std::string answers;   // <prefix>.ariadne.grants.<key>: its answers, remember beside them (4.5)
    // The keys its settings pages bind or edit (4.14: a widget's bind:, a page's root:), under
    // its scope. Empty before its document is loaded.
    std::vector<std::string> pages;
    // Its document's own saved: keys (transfix/libcvc#2030), under its scope. Empty before its
    // document is loaded, and for one that keeps none.
    std::vector<std::string> saved;
    // Set in the call made after its state: seeds are written, just before its init: runs (the
    // first time it opens in a run): what it kept goes over the seeds.
    bool seeded = false;
  };
  // The open applications (every mounts: entry that is mounted), in the order they opened. Host
  // thread, between frames.
  std::vector<KeptApp> kept_apps() const;
  // Called on the host thread as each mounts: entry opens (a reopen too), before its answers are
  // read and its document is loaded; and, the first time it opens in a run, again after its state:
  // seeds and before its init: (`seeded`; also for one with neither, when it has saved: keys).
  // AppRuntime writes what it kept for the application back here. None by default.
  void set_app_opening(std::function<void(const KeptApp &)> fn);
  // docs/roadmap/ARIADNE_SHELL.md 4.14: `value` at `key` (a full state path) is the user's own, as
  // a text field's committed edit is; AppRuntime says so of what the saved settings (SH16) bring
  // back. A main window source that still holds the user's value is the user's link
  // (media::ImageRequest::user_link), fetched past the allowlist; a program's keeps to it.
  void note_user_value(const std::string &key, const std::string &value);
  // transfix/libcvc#1683: told on the host thread as each mounts: entry opens (a reopen and a
  // reparse too), once its principal is recorded and before its state: seeds and init:, and as it
  // closes. `relay` is its document's relay: block (null for none), which the host's relay pool
  // joins for it (relay_session.h). None by default; AppRuntime passes it to its mount hooks.
  struct MountEvent {
    bool opened = true; // false: it is closing
    std::string scope;  // its sub-prefix (<slot's scope>.includes.<as>)
    std::string name;   // its application's name
    std::string path;   // its document (a file's path), which its relay: block's paths are beside
    std::shared_ptr<const Value> relay;
  };
  void set_mount_hook(std::function<void(const MountEvent &)> fn);
  // docs/roadmap/ARIADNE_SHELL_SH17.md 4.2 (SH17a): how this shell starts sandbox processes (its
  // launcher is made at the first, with these: another binary, its timings), and the one an
  // application runs in (null when it runs in this process, or none is running). Host thread.
  void set_sandbox_options(const SandboxOptions &options);
  std::shared_ptr<SandboxProcess> sandbox_process(const std::string &scope) const;
  // SH17b: the application's state across its process's pipe (null while none crosses: it runs in
  // this process, its process is not running, or it is quit). Host thread; valid until the next
  // frame.
  SandboxReplica *sandbox_replica(const std::string &scope) const;
  // SH17d: where its data decodes, in its process (null once it has run in none). Host thread.
  std::shared_ptr<SandboxDecodeRoute> sandbox_decodes(const std::string &scope) const;
  // SH17d-7b: where its players' media decodes, in its process (null once it has run in none).
  // Host thread.
  std::shared_ptr<SandboxPlayerRoute> sandbox_players(const std::string &scope) const;
  // SH17d-4b: the decode-only process applications' icons are decoded in (null until the first
  // icon sent there). Host thread.
  std::shared_ptr<SandboxDecodeOnly> sandbox_decode_only() const;

private:
  struct Impl;
  std::unique_ptr<Impl> m_;
};

// The app frame its Runtimes' pumps are in: how many frame boundaries they have started (0 before
// the first pump). An app's Runtimes share it, so it moves once a frame however many of them drain.
std::uint64_t exec_frame(cvc::app &app);

// --- extensibility: custom widget types --------------------------------------
//
// Context handed to a custom-widget emit fn. It lets the fn COMPOSE built-in widgets
// (the core still owns ALL cvc::state binding), read live state (so the widget's
// structure can depend on state), and raise action events. It exposes no Backend and
// no toolkit — a custom widget is therefore backend-NEUTRAL: it works on ImGui, a
// terminal, wasm, and every future backend because it drives the same primitives the
// built-ins do.
struct WidgetEmitContext {
  // Emit a built-in child widget through the normal walk (binding handled by the
  // core) — e.g. a labelled vec3 editor = a Text + three slider_float children.
  std::function<void(const Widget &)> emit;
  // The current raw-string value at a bind path (resolved against the document prefix,
  // exactly as a bound widget resolves it); "<unset>" if the path has no value.
  std::function<std::string(const std::string &bind)> read;
  // Raise a named action event (drained on the host thread, like a Button's `on:`).
  std::function<void(const std::string &event)> fire;
};

// A custom widget type's emit fn: render the widget `w` (config in `w.props`, a
// cvc::ariadne::Value; bind `w.bind`; nested `w.children`) by composing built-in
// widgets through `ctx`. Runs each frame during the walk (immediate mode).
using WidgetEmitFn = std::function<void(const Widget &w, const WidgetEmitContext &ctx)>;

// Register (or replace) the emit fn for a custom widget `type` — a type the built-ins
// don't handle, which the loader carries as a Kind::Custom widget (custom_type +
// props). An unregistered custom type draws a labelled placeholder. The type is `app`'s alone:
// documents on another app don't see it. Thread-safe; register before load_* and render().
// Mirrors the register_scene_node_type / register_ari_block registries.
void register_widget_type(cvc::app &app, const std::string &type, WidgetEmitFn emit);

// Mark `type` as a KNOWN widget type that a BACKEND renders natively (e.g. ImGuiBackend's
// register_widget — a raw-ImGui widget like `stream_view`), so the loader does not warn that it is
// unregistered and has_widget_type() reports it present. No compositional emit fn is involved.
void register_known_widget_type(cvc::app &app, const std::string &type);

// Whether `app` has a custom widget `type` — either a compositional emit fn
// (register_widget_type) or a backend-native widget (register_known_widget_type).
bool has_widget_type(cvc::app &app, const std::string &type);

// --- extensibility: the `init:` block (a state_exec script run on load) -------
//
// Run the .ari `init:` script (LoadResult::init_script) ONCE, scoped to `prefix` — so
// `(state-set "demo.n" "5")` writes `<prefix>.demo.n`, the SAME key a widget
// `bind: demo.n` resolves to (a state_exec chroot on the shared "." separator). Run it
// at load, BEFORE the first render(), so init values win and widget/scene read_or_seed
// defaults only fill keys init left unset. Returns true on success (or an empty
// script); false with a message appended to `errors` on a parse/runtime error. Never
// throws. (The loader stays app-free and only captures the script; this is the
// host/Runtime-side seam that has the app.)
// `has`, when set, binds (has? "name") for the script (AppRuntime passes Runtime::has). `own`,
// when set, binds the document's own intrinsics after the app's providers, in the script's env
// and its children's (AppRuntime passes Runtime::program_intrinsics). `max_bytes`, when not 0, caps
// what the script and its children allocate (a sandboxed mount's memory budget, ARIADNE_SHELL.md
// 4.11/4.12): past it the script is stopped, as its programs would be. `cov_text`, when not empty,
// is the script's own text, which document coverage counts the run against when `script` has its
// scope's functions ahead of it (FunctionScope::prelude).
// `out`, when set, is where the script's stdout and stderr go (DocumentStdio::sink's for its
// scope): print, eprint and (msg-send "stdout" ...) of it and its children, as they come; its stdin
// is at its end. The time a full sink makes it wait isn't the script's. Without one, print writes
// to stdout.
bool run_init(cvc::app &app, const std::string &prefix, const std::string &script,
              std::vector<std::string> *errors = nullptr,
              const std::function<bool(const std::string &)> &has = {},
              const ActionIntrinsicProvider &own = {}, std::uint64_t max_bytes = 0,
              const std::string &cov_text = std::string(),
              const cvc::state_exec::stdio_sink *out = nullptr);

// Write a `state:` block's seeds (LoadResult::state_seeds, a mount's Widget::state_seeds; §5.3),
// each at resolve_bind(prefix, path), in order: the same keys an init: `(state-set path value)`
// would write. Call it just before run_init, so init: reads the seeds and may override them, and
// like init's they win over a widget's def:. `nested`: the seeds are a load: fragment's or a
// mounts: entry's, whose /ariadne.limits.action_max_* is written in its own scope, not at the root
// (§7.5).
void seed_state(cvc::app &app, const std::string &prefix, const StateSeeds &seeds,
                bool nested = false);

// ---------------------------------------------------------------------------
// Host-contributed state_exec intrinsics for the PROGRAM lanes (init: and a program `on:` action).
// A host binds native functions — e.g. nav verbs `(nav-step)` / `(nav-arrived)` — that a .ari
// program may call, so a program can invoke a host capability AND compute over live host state
// inline
// (`(if (> (nav-arrived) 5) …)`). The provider is invoked when each program-lane environment is
// built, AFTER the standard register_intrinsics, so it registers its fns via
// cvc::state_exec::builtins::register_fn(env, name, fn) on the given env. `ictx` is that lane's
// context (its chrooted state root / scheduler). Each app has its own providers; register at
// setup, before load_*.
//
// NOTE the boundaries: this is ONLY the full-env program lanes (init:/action on:), never the
// per-frame reactive READ lane (visible_when/computed binds — kept default-deny +
// side-effect-free). A program on: runs synchronously on the host thread inside Runtime::drain(),
// so an intrinsic that mutates async host state (a worker-thread sim) should ENQUEUE the mutation,
// not do it inline.
// ---------------------------------------------------------------------------

// Register a provider of host intrinsics for `app`'s program lanes. Providers run in order. The
// list is the app's own (VOLROVER-LIBRARY-PORTS-ROADMAP.md 1.3): another app's documents never
// get them, and they go with the app. Every document of the app gets them, so what belongs to one
// document goes to its Runtime instead (Runtime::add_program_intrinsics). Without a key it
// appends. With a non-empty key it replaces the provider registered under that key, and its kind,
// in its place, so a host that registers the same stateless provider each time it starts (a cvcGL
// runtime) keeps one. The forms without a kind register the provider host_only.
void register_action_intrinsics(cvc::app &app, ActionIntrinsicProvider provider);
void register_action_intrinsics(cvc::app &app, const std::string &key,
                                ActionIntrinsicProvider provider);
// The same, with the kind of every native the provider registers (STATE_EXEC_THREADED.md 4.9): an
// isolated document's group installs them by it. A provider installed in an `any` group must also
// have a registration body safe to run on a worker, since a spawned child runs it there. A
// host_proxied provider binds synchronous natives only (an async one would run its kernel inline on
// the caller, uncharged). What a provider binds that is not a native is made fresh for each env, or
// is immutable: two groups' programs must never share a mutable value.
void register_action_intrinsics(cvc::app &app, ActionIntrinsicProvider provider,
                                cvc::state_exec::provider_affinity affinity);
void register_action_intrinsics(cvc::app &app, const std::string &key,
                                ActionIntrinsicProvider provider,
                                cvc::state_exec::provider_affinity affinity);
// Remove all of `app`'s providers (a host tears down before its captured context dies; also for
// tests).
void clear_action_intrinsics(cvc::app &app);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_H

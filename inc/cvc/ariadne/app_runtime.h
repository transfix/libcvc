// AppRuntime — run a full Ariadne (.ari) application from one object, backend-neutral.
//
// This is the bundling ariadne_hello.cpp does by hand — a cvc::ariadne::Runtime over a
// state prefix, the .ari loader, the init:/on_* program lanes, host verb registration,
// and the per-frame drain/scene-service loop — with ZERO renderer knowledge. The widget
// surface is a Backend (set_backend); the optional 3D scene is a SceneAdapter passed to
// the ctor. Give it a null SceneAdapter and it runs every non-scene lane unchanged, so a
// terminal / no-scene backend reuses all of this; a scene-bearing document then loads
// with a warning and no realized scene.
//
// The GL host cvc::gl::ariadne::AriRuntime is a thin composer over this: an ImGuiBackend
// + a cvcGL SceneAdapter + an AppRuntime. A terminal host would compose an FtxuiBackend
// + no adapter over the same AppRuntime.
//
// libpython-free (std::function, never PyObject*). Loading a YAML .ari needs the yaml
// build; have_yaml() reports whether it is live.
#pragma once

#include <cstdint>
#include <cvc/ariadne/ariadne.h>       // cvc::ariadne::Runtime, Widget, run_init, ...
#include <cvc/ariadne/data.h>          // DataStore
#include <cvc/ariadne/doc_link.h>      // DocCache, PublisherKeys (documents from links)
#include <cvc/ariadne/net_host.h>      // NetHostConfig
#include <cvc/ariadne/saved_settings.h> // SettingsStore (settings kept across runs)
#include <cvc/ariadne/scene_adapter.h> // cvc::ariadne::SceneAdapter (optional)
#include <cvc/ariadne/scene_world.h>   // SceneWorld: a scene's world with no adapter
#include <cvc/ariadne/world_worker.h>  // world_worker: the local holon the world steps in
#include <cvc/state/state_exec/async_call.h> // async_marshal (register_async_function)
#include <cvc/state/state_exec/types.h>      // native_fn (register_function)
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

class arena_host; // a document's game (arena_host.h)
struct arena_spec;
class Backend;
struct LoadResult;  // the loaded document (loader.h)
class ScriptEngine; // a scripting host's language engine (script_engine.h)
class ScriptLane;
struct world_rules; // what a world's avatars move under (world_rules.h)

// docs/ARIADNE.md §13: whether a load warning says only that this host lacks an entry the
// document (or one of its modules) listed as optional in requires: ("optional requirement NAME
// is not available on this host"; a leading "ari: " is allowed). `ari test` and `arigl test`
// report such a warning as a note and do not fail the document on it: the document said it copes,
// and (has? NAME) tells its programs.
bool is_optional_requirement_warning(std::string_view warning);

class AppRuntime {
public:
  // Build a Runtime over `app`'s state at `prefix`. `scene` is the optional 3D-scene
  // adapter (nullptr = no scene: a scene-bearing document warns and drops its scene).
  // `scene`, once given, must outlive this AppRuntime.
  AppRuntime(cvc::app &app, std::string prefix, SceneAdapter *scene = nullptr);
  // Host thread, outside a pump (Runtime::~Runtime).
  ~AppRuntime();
  AppRuntime(const AppRuntime &) = delete;
  AppRuntime &operator=(const AppRuntime &) = delete;

  // --- setup (call BEFORE load()) ---

  // Parameterize over the widget backend (forwards to the Runtime). The backend must
  // outlive this AppRuntime. Call before load()/drain().
  void set_backend(Backend &backend);

  // The underlying Runtime — an escape hatch for backend attachment (a backend's own
  // install/wire step) and advanced hosts. Do not call rt.render() directly.
  Runtime &runtime();
  // The app it runs in.
  cvc::app &app() const { return app_; }
  // The state prefix the document binds under.
  const std::string &prefix() const { return prefix_; }
  // The document load() last loaded, as it was given ("" before one).
  const std::string &document_path() const { return docPath_; }

  // A search dir for cvc:// component imports; forwarded to register_cvc_uri_handler on load().
  void add_component_path(const std::string &dir);

  // Bind a host action `event` to a C++ handler, run inside drain(), never mid-walk.
  void on(const std::string &event, std::function<void()> handler);

  // Menus the host puts in every document it mounts: a gallery's Demos menu, say, whose
  // menu_action events the host handles with on(). Where the list holds document_menus(), the
  // document's own menus go there; otherwise the host's go first, ahead of the document's. A
  // document without a menubar gets one. Applied by the next load() or set_root(); empty (the
  // default) leaves documents as written.
  void set_host_menus(std::vector<Widget> menus);

  // The place among set_host_menus() for the document's own menus. Given a label, it is one menu
  // of that name holding them as submenus, so the menu bar stays the same from one document to the
  // next (the menu is greyed out for a document without menus). Without one, the document's menus
  // stand in the bar as written, and a host menu named like one of them adds its items to it.
  static Widget document_menus(std::string label = std::string());

  // The host's UI size (keys.h), offered at the top of the Controls window as "UI size": arigl's
  // ImGuiOverlay scale, which a phone may want larger or smaller. A host that calls this gets the
  // window. Applied by the next load() or set_root().
  void set_host_ui_size(UiSizeControl ui);

  // Key bindings of the host's own (keys.h), beside each document's `keys:`: arigl's camera keys.
  // Once a host has called this (even with none), or for a document with keys, the document gets
  // a Controls window (id ariadne_keys, closed until tree.ariadne_keys.open is set -- a host's
  // menu_toggle on that key opens it) listing them all, each with a Change button: click it, then
  // press the new key (Escape keeps the old one). Applied by the next load() or set_root().
  void set_host_keys(std::vector<KeyBinding> keys);
  // The pointer settings of the host's camera (keys.h), shown above the keys in the Controls
  // window: the look (drag or mouse look), its sensitivity and the inverted axes. A host that
  // calls this gets the window too. Applied by the next load() or set_root().
  void set_host_mouse(MouseControls mouse);
  // What the Controls window shows instead when the loaded document is a world to walk in (its
  // world: block has avatars:, avatar_rules): the host's keys and these KEYS after them (the
  // avatar's), and MOUSE for the pointer settings (with what walking adds: first person, a drag
  // that steers). A host that walks its user there (arigl, OW7f) sets it; applied by the next
  // load().
  void set_host_walk_controls(std::vector<KeyBinding> keys, MouseControls mouse);

  // Windows the host puts in every document it mounts, after the document's own: arigl's
  // Network cache window (components/http_cache.ari). Each is closed until its tree.<id>.open is
  // set (a host's menu_toggle on that key opens it, and the Windows menu then leaves it out), and
  // one whose id a window of the document already has is left out. Applied by the next load() or
  // set_root(); empty (the default) adds none.
  void set_host_windows(std::vector<Widget> windows);

  // Register a host verb the .ari program can call. Verbs and host functions (below) are this
  // runtime's own: its documents' programs call them, and those of another runtime on the same
  // app don't, whatever names that one registers. register_verb is SYNCHRONOUS (fn runs
  // inline on the drain thread, no args/return).
  //
  // Every registration below is made on the host thread, outside a frame (not from a verb or a
  // function while one runs). Register before load(), or before the first frame: one registered
  // once the document's programs run binds in an isolated document the first time nothing of it
  // runs, at the latest at its next load (until then a host_only one is a NameError there; see
  // Runtime::isolated_group), as in group 0 it binds at once.
  //
  // register_async_verb makes `name` an async function on the calling program's async host (the
  // app's, or an isolated document's group's) (docs/STATE_EXEC_EXCEPTIONS.md 3):
  // - (name) parks the calling program while `work` runs on the app's background task pool,
  //   then returns `work`'s string;
  // - an exception `work` throws raises at the call;
  // - (name-async) returns a future for (await f);
  // - the work is charged to the calling action's budget (ariadne.limits.action_max_steps and
  //   action_max_time).
  // With a `done_channel`, the result is also posted there, to the calling program's group (group
  // 0 from init:). That keeps documents that wait with (msg-recv "done_channel") working: the old
  // nav_compute pattern.
  void register_verb(const std::string &name, std::function<void()> fn);
  void register_async_verb(const std::string &name, std::function<std::string()> work);
  void register_async_verb(const std::string &name, const std::string &done_channel,
                           std::function<std::string()> work);

  // Host functions with arguments and a value, the way a language binding registers its
  // callables (pycvc: pycvc.host_function). register_function's `fn` runs inline on the drain
  // thread: (name a b) passes the call's arguments and returns fn's value; an exception it throws
  // raises at the call. register_async_function's `marshal` runs at the call, on the scheduler's
  // thread, and returns the kernel the app's background task pool runs while the program parks,
  // as register_async_verb's work does; (name-async ...) returns a future. With a `done_channel`,
  // the result is also posted there. Re-registering a name replaces it.
  void register_function(const std::string &name, cvc::state_exec::native_fn fn);
  void register_async_function(const std::string &name, cvc::state_exec::async_marshal marshal,
                               const std::string &done_channel = std::string());
  // An async function whose work runs by itself (docs/STATE_EXEC_EXCEPTIONS.md 3.12): `marshal`
  // runs at the call, on the scheduler's thread, and returns the work's start, which begins it and
  // returns; the work settles the call when it ends, and the program parks until then. A
  // scripting engine's activation is such work (ScriptLane::export_activation). (name-async ...)
  // returns a future. With `blocking`, a call from a program whose host can't park it (init:'s,
  // which runs on a scheduler of its own and makes its calls inline) is `blocking`'s instead,
  // made in the call: plain native code, not a kernel, so it may run processes. With `sliced`, a
  // call from a program whose host parks (group 0's, or an isolated document's group's) is
  // `sliced`'s instead: the work done as the program's own (a data job, data_job.h), with
  // (name-async ...) still the parked work's future. Re-registering a name replaces it.
  void register_async_work_function(const std::string &name,
                                    cvc::state_exec::async_work_marshal marshal,
                                    cvc::state_exec::native_fn blocking = nullptr,
                                    cvc::state_exec::native_fn sliced = nullptr);

  // A host extension's part in loading a document. `hook` runs in every load() (a reload too),
  // after the document is parsed and before its requires: is checked and its init: runs, with the
  // parsed document (a custom block a host registered is in lr.extras) and its path. A scripting
  // host runs the document's python: block here and registers the functions it exports, so
  // requires: and the load's scan of what the programs call both see them. Throw to fail the load;
  // push onto lr.warnings to warn. Hooks run in the order added.
  using LoadHook = std::function<void(LoadResult &lr, const std::string &path)>;
  void add_load_hook(LoadHook hook);
  // Run the document blocks of `engine`'s language (script_engine.h): every load() hands the
  // document's block to the engine's load_block, with this runtime's lane for it, after the parse
  // and before the load hooks, requires: and init:. From the second load on, each engine that ran a
  // block is unloaded first, and its lane's hooks dropped. A scripting host does this for each
  // runtime it lends its engine to (python::Engine::attach). An engine of a language already used
  // replaces that one. The engine is also registered on this runtime's app
  // (register_script_engine), so the app's documents see its tokens and its block. Returns the
  // engine's lane.
  ScriptLane &use_script_engine(std::shared_ptr<ScriptEngine> engine);
  // The lane of the engine this runtime uses for `language`, or null.
  ScriptLane *script_lane(const std::string &language) const;
  // For ScriptLane: a lane's key, pointer or signal hooks changed. The runtime hands the lanes the
  // kinds of event their hooks take now (Runtime::set_event_tap), and no others.
  void script_hooks_changed();
  // Work a host extension does every frame: `hook` runs at the end of every drain(), on its
  // thread, after the document's programs and the scene service. A scripting host runs a Python
  // program's per-frame work here (pycvc.ari.Host's events, on_frame hooks and watches), so
  // it runs whichever loop drives the frames. Hooks run in the order added.
  void add_frame_hook(std::function<void()> hook);
  // A host extension's part in each mounts: entry's life (Runtime::MountEvent): `hook` runs as an
  // application opens, before its state: and init:, and as it closes, on the host thread. The
  // relay's (relay_session.h) joins a mounted application's relay: block. Throw from an open to
  // refuse the mount. Hooks run in the order added.
  using MountHook = std::function<void(const Runtime::MountEvent &)>;
  void add_mount_hook(MountHook hook);

  // Run `script` as one of the document's action programs (Runtime::run_program): submitted in the
  // next drain(), and `done` (may be null) is called from a later drain() with "" when it finished,
  // else why not.
  void run_program(std::string script, std::function<void(const std::string &)> done = nullptr);

  // The standard way out: `on: quit` (a menu item's event) and the verb (quit [code]) both
  // request_close(code). code is an integer 0..255 (default 0); anything else raises in the
  // calling program (TypeError, ValueError) and nothing closes. The first request's code is the
  // one exit_code() keeps. The host returns exit_code() as its exit status.
  void register_quit();

  // Let the document use the network, as a host's --net flags say (net_host.h: the allowlist, the
  // credential store, the http verbs and http(s) URIs). Returns "" or what is wrong, and then
  // nothing is turned on. Off unless called; this AppRuntime turns it off again when it dies.
  std::string enable_net(const NetHostConfig &config);

  // docs/roadmap/ARIADNE_SHELL.md 4.12 (SH13): a mounts: entry whose document is a link
  // (https://, or http:// to localhost) is fetched into a cache per principal and content hash
  // (doc_link.h) on a thread of its own, the entry shown as fetching meanwhile, and run from
  // there. Needs the network on (enable_net); only the link's own origin is fetched, whatever the
  // launcher's allowlist says. The cache: `dir` "" for DocCache::default_root(), capped at
  // `max_bytes`; call before the first such mount, or the default is made then.
  void set_doc_cache(const std::string &dir, std::uint64_t max_bytes = 1024ull * 1024 * 1024);
  std::shared_ptr<DocCache> doc_cache();
  // How a signed .aria's publisher's signing keys are looked up (their account lists them). It is
  // called on the fetch's own thread. None set: a valid signature is reported `unbound`, its
  // publisher not verified.
  void set_publisher_keys(PublisherKeys keys);

  // The app's data store (data.h), which load() binds the document's data: block in (each entry a
  // link at <prefix>.data.<name>) and the (data-*) verbs reach. A host reads the same datasets
  // through it: wait("<prefix>.data.city"), then the objects on the nodes.
  std::shared_ptr<DataStore> data_store() const { return data_; }

  // The document's own command line: everything after its path (doc_args.h). load() publishes
  // it as the read-only <prefix>.argv before init: runs and, when the document declares an args:
  // block, parses it into <prefix>.args.<name>. `invocation` starts the usage text (e.g. "ari run
  // doc.ari"; empty = the document path). With `validate` false (a `check`), argv is not checked
  // against the block and declared arguments take their defaults.
  void set_document_args(std::vector<std::string> argv, std::string invocation = std::string(),
                         bool validate = true);

  // docs/roadmap/ARIADNE_SHELL.md 4.13 (SH16): keep what the document's saved: block names across
  // runs in `store` (saved_settings.h), under its meta.name: the leaves under those keys, and its
  // applications' remembered answers, budgets, settings pages and own saved: keys
  // (transfix/libcvc#2030), each under its principal and its document. Off (null, the default)
  // unless called, and nothing is kept for a document without a saved: block; ari run and arigl
  // call it unless --no-saved-settings. Call before load().
  //
  // load() writes the kept leaves back after the document's state: and before its init:, and each
  // application's record goes back as it opens (its answers before they are read, its budget,
  // values and saved: keys' leaves before its init:). While a document's settings are kept, the
  // saved.mounted capability holds. What changes is written back, the whole text in one step, at
  // most four times a second from drain(), and when this runtime goes. What the store refuses (a
  // file another user owns, or others can write) is posted to the feed, and nothing is read from it
  // or written over it.
  void set_settings_store(std::shared_ptr<SettingsStore> store);

  // ---- the look (docs/roadmap/ARIADNE_THEMES.md section 4) ----
  // The system's mode as the host tells it (4.4): "dark", "light", or "" when it cannot
  // (Runtime::set_system_appearance).
  void set_system_appearance(const std::string &mode);
  // --appearance: `default`, an installed theme's id, or a theme document's path (relative to the
  // working directory) or URI, drawn this run in place of the user's theme and without their
  // overrides; their settings are left as they are (Runtime::set_appearance_override). "" draws
  // theirs. A theme document given to load() as the document is drawn this way too, in the
  // appearance gallery (cvc://components/appearance_gallery.ari, Q15).
  void set_appearance(const std::string &theme);
  // Write what changed since the last write now. "" or what went wrong (also posted).
  std::string save_settings();
  // Where the document's settings are kept: a path or localStorage['...']; "" when nothing is.
  std::string settings_location() const;

  // --- document ---

  // Load + mount a .ari document, running its init:/on_* scripts and (via the SceneAdapter,
  // if any) realizing its scene under the state prefix. Returns non-fatal warnings; THROWS
  // std::runtime_error on a fatal load (min_libcvc gate, parse error, no yaml support), and
  // document_args_error when its arguments do not match its args: block or ask for --help. It
  // decides where the document's programs run (Runtime::isolated_group). Host thread, outside a
  // pump. `path` may be a document's cvc:// URI (cvc://components/shell.ari): the file the
  // component search list finds is loaded, as if named by its path.
  std::vector<std::string> load(const std::string &path);

  // Whether the last load()ed document declares an args: block.
  bool has_args_block() const;

  // Whether the last load()'s init: failed: it raised, or a cap or a syntax error ended it. load()
  // returns that as one of its warnings (a failed init: is not fatal), so a host that must refuse
  // such a document (arisrvx check) asks here. False before a load, and when load() threw.
  bool init_failed() const;

  // The last load()ed document's tests: block, in document order (`ari test` runs each with
  // runtime().run_program, under its own step cap when it has one).
  const std::vector<TestSpec> &tests() const;
  // Its tests: cases written as a list of input steps (docs/ARIADNE.md §13), by name. Each has an
  // empty program in tests(): `ari test` plays the script in its place.
  const std::map<std::string, InputScript> &test_inputs() const;

  // Mount a programmatically-built widget tree instead of a file. Applied next frame. Host thread,
  // outside a pump (Runtime::set_root).
  void set_root(Widget root);

  // --- per-frame (NEUTRAL core; no draw, no dt) ---

  // Run queued Ariadne actions on this thread + a scheduler slice, then (if a SceneAdapter
  // is set) mirror bound scene visibility and service the scene. The host does input pump /
  // camera / draw around this. Call once per frame.
  void drain();
  // drain() in two halves around app.exec_pump_frame() (Runtime::drain_begin/drain_end): the
  // scene work, warnings and frame hooks come after drain_end(). drain() is both.
  void drain_begin();
  void drain_end();
  // Declare that a subscriber this host connected at or under `prefix` must run on the host thread
  // (STATE_EXEC_THREADED.md 4.8). A document whose prefix is at, above or under a declared one is
  // never pumped on a worker (a write emits childChanged on every ancestor). Call before load().
  void declare_thread_affine_prefix(const std::string &prefix);
  // Wait, without cancelling anything, until no async kernel of this document is queued or
  // running: on the app's host, and on its own group's when the document is isolated. Host thread,
  // outside a frame.
  void wait_idle();

  bool should_close() const;
  void request_close();
  // Close with an exit status: the first request's code stands (request_close() is code 0).
  void request_close(int code);
  // The status a (quit code) asked for; 0 until something asks to close.
  int exit_code() const;

  // Whether the document is idle: no async call (a request) in flight, no program step waiting
  // to run (a resident still parsing a reply between two requests is not idle) and no picture it
  // draws still loading (§5.11).
  bool idle() const;
  // For a snapshot of a document that uses the network: run `step` (a drain, or a host's whole
  // frame) until the document has been idle for three steps running, or `max_seconds` pass, so
  // the frame shows what its requests brought back. ari and arigl call it when the network is on.
  void settle(const std::function<void()> &step, double max_seconds = 10.0);
  // settle(), then draw a frame with `render`; while that frame drew a picture still loading (one
  // whose URL a reply has just put in state, so no frame had asked for it yet), settle and draw
  // again. All within `max_seconds`. A snapshot's last frame, with its requests and pictures in.
  void settle_and_render(const std::function<void()> &step, const std::function<void()> &render,
                         double max_seconds = 10.0);

  // --- input seam (document-level on_key/on_pointer residents) ---
  void post_key(bool down, const std::string &key, int mods = 0, bool repeat = false);
  void post_pointer(int kind, double x, double y, double dx, double dy, int button, int clicks);
  // Route a signal to the document's on_signal: program. True = the document handles it; false =
  // it declared none, so the host applies the default (for SIGINT: close). See
  // Runtime::post_signal.
  bool post_signal(const std::string &signal, const std::string &source = "host");

  // --- diagnostics / capabilities ---
  std::vector<std::string> take_warnings(); // reactive read-lane diagnostics since the last call
  // Hear each runtime warning as it is produced, while the document runs: a program that failed,
  // a resident (on_tick:, on_key: ...) stopped or given up, a broken expression. drain() calls
  // `listener` once per new warning, on the drain's thread; take_warnings() still returns every
  // one, so a host can both report them live and summarize them at exit. Null stops it.
  void set_warning_listener(std::function<void(const std::string &)> listener);
  // Hear each line a program prints, while the host's full-screen UI owns stdout (the
  // ariadne-stdio design, IO-Q10). With a listener, every program's print goes to the Runtime's
  // queue in place of stdout (Runtime::set_print_capture), and drain() calls `listener` once per
  // line, oldest first, on the drain's thread; lines the queue dropped are counted in a warning.
  // Null: print writes to stdout again, once the lines still queued have gone to the old one.
  void set_print_listener(std::function<void(const std::string &)> listener);
  // A host extension's warning (a scripting engine's), reported as the runtime's own are: to the
  // listener now, and in the next take_warnings().
  void add_warning(std::string warning);
  bool reload_if_changed();                 // §12.5 hot reload if a watched source changed
  static bool have_yaml();                  // can load a YAML .ari?

  // The document's scene world when this runtime runs it itself: a host with no SceneAdapter (ari,
  // ari test, pycvc's headless AriApp, arix) still runs a scene's physics and bodies, stepped on
  // app.world_clock() by drain() and publishing `physics.stats.*` (scene_world.h). Null when an
  // adapter realizes the scene (it runs the same world beside its drawing) or the scene has none.
  SceneWorld *scene_world() const { return world_.get(); }
  // The scene's world wherever it runs: this runtime's (scene_world()), else its adapter's
  // (SceneAdapter::scene_world). Null when the document has none. For a host that reaches into
  // it (its vehicles) on the thread that drains this runtime.
  SceneWorld *running_world() const {
    return world_ ? world_.get() : scene_ ? scene_->scene_world() : nullptr;
  }
  // ONE WORLD (ARIADNE_WORLDS.md section 18.2): another clock steps scene_world(), a holon that
  // runs it (holon::attach_world). This runtime then neither drives the scene's clock nor steps
  // its world in drain(); it still passes on the world's warnings. False again, it does both.
  // True again, a local holon of this runtime's own (set_world_holon) lets the world go first.
  void set_world_external(bool external);
  // OW7h (ARIADNE_WORLDS.md §18.11): scene_world() in a local server-role holon of this runtime's
  // own (world_worker), as a drawn host's always is (OW7e): `frame` steps it in drain() where
  // follow() would, the same steps bit for bit; `thread` on a thread of its own, which steps it
  // between drains (drain() holds the world from drain_begin() to the end of drain_end()), so a
  // host works while its world runs. `none` (the default) follows the world in drain() as before:
  // the hosts with holons of their own (the gym, arisrv's server document) and the terminal hosts.
  // pycvc's AriApp asks for `frame`. Made at the end of a drain that followed the world (its first
  // after load, or after the mode changed); a world no holon takes (no Jolt, a quantum no holon
  // runs at) is followed as before, and `thread` in a build without threads is `frame`. One
  // difference from following: a restart anchors the world in its holon at once, so the restart's
  // first frame runs its quanta, where a followed world spends that frame anchoring.
  // OW7g: the worlds of the mounted scenes it runs (no adapter draws them) each go in a holon of
  // their own in the same mode, on their own clocks, held by drain() as its own is.
  enum class world_holon { none, frame, thread };
  void set_world_holon(world_holon h);
  world_holon world_holon_mode() const { return worldHolon_; }
  // The holon the scene's world steps in, wherever it runs: this runtime's (set_world_holon), else
  // its adapter's (SceneAdapter::scene_worker). Null when none steps it.
  world_worker *running_worker() const {
    return worker_ ? worker_.get() : scene_ ? scene_->scene_worker() : nullptr;
  }
  // The world held, for a host that reaches into it (its vehicles, its holon) between frames, until
  // the lock goes; an empty lock when no holon steps it (nothing else does then). A thread that
  // holds it (a host function inside the frame) takes it again at once. A world stepped outside
  // this runtime (set_world_external) is held by the hold its stepper gave (set_world_hold).
  world_worker::frame_lock lock_world() {
    if (world_worker *w = running_worker())
      return w->lock();
    return world_worker::frame_lock(worldHold_);
  }
  // The lock of a world whose host steps it itself on one thread while others reach into it
  // (world_worker::make_hold: arisrv, whose holon steps its server document's world, held around
  // each step): lock_world() takes it when no worker of this runtime steps the world, and so does
  // each drain. Set it before other threads reach in; null: none.
  void set_world_hold(std::shared_ptr<world_worker::hold_state> hold) {
    worldHold_ = std::move(hold);
  }
  // Whether lock_world() holds anything: a worker steps the world, or a host gave its hold.
  bool world_held() const { return running_worker() != nullptr || worldHold_ != nullptr; }
  // OW7g: the world of the mounted scene at sub-prefix `sub` that this runtime runs (no adapter
  // draws it), and the holon it steps in (set_world_holon). Null when it runs none there.
  SceneWorld *mount_world(const std::string &sub) const;
  world_worker *mount_worker(const std::string &sub) const;
  // The rules the last load()'s avatars move under, when its world: block has avatars: (a world
  // made for walking in, as arisrv's are): world_rules_from over its scene and that block, as a
  // relay serving it would publish them. Null for a document with none, or whose rules do not
  // hold (a warning said why). A host walks its user in the document's world with them (OW7f).
  const world_rules *avatar_rules() const { return avatarRules_.get(); }
  bool world_external() const { return worldExternal_; }

  // The built-in sim.step and sim.restart (sim_transport.ari's Step and Restart buttons, and any
  // document's bare `on: sim.step` / `on: sim.restart`), which the constructor registers. A host's
  // own on("sim.step", ...) or on("sim.restart", ...) replaces them. The constructor registers
  // http_cache.clear too (http_cache.ari's Clear button): it empties the app's HTTP cache
  // (clear_http_cache, uri_http_cache.h).
  //
  // step_world(n): n more quanta on the scene's clock, through its step key (<prefix>.sim.step by
  // default; world_clock_binding), so it works the same whether this runtime drives the clock or an
  // adapter does, paused or not. Nothing happens for a document with no scene.
  void step_world(std::uint64_t n = 1);
  // restart_world(): the world clock back to tick 0 (world_clock::reset), and the scene's world
  // rebuilt as the document built it (SceneWorld::restart, here or through the adapter), so a
  // restarted world steps as a fresh one. Then it adds one to the restart counter beside the step
  // key (<prefix>.sim.restarts), which a program or a host watches to reset its own state.
  // Problems warn (take_warnings). False when there was no world to rebuild (the clock and the
  // counter still restart).
  bool restart_world();
  // The same at another rate (HZ, a world's rate; ARIADNE_WORLDS.md section 18.9): the world clock
  // put on HZ's quantum (sim_clock_config, keeping its speed; at tick 0), then the world rebuilt
  // on it (SceneWorld::restart at that quantum: its physics steps and the vehicles' navigator tick
  // whole quanta of it). False for a rate that is not a world's (the world is left as it was), or
  // no world to rebuild.
  bool restart_world_at(double hz);
  // Pause or run the scene's clock through its pause key (<prefix>.sim.paused by default), as a
  // document's pause button does. Paused, it runs only the steps step_world asks for, so N
  // requests run the same N steps however fast the host drains (a gym, a test). Nothing happens
  // for a document with no scene.
  void pause_world(bool paused);

  // A document's arena: block (docs/roadmap/ARIADNE_CANVAS_CV10.md 5.4, 6.10): this runtime plays
  // the outermost document's, and each mounted document's that runs in this process, one frame a
  // drain; one that runs in a process of its own is played there. Each starts once its document's
  // state: and init: have run and its hand-made levels are there, and starts again when its
  // document does. A reload keeps the games of the mounts: entries; the outermost document's starts
  // again at each load() and set_root(), and so does a load:'s, read again with the document that
  // loads it (though its state: and init: do not run again). None runs in a relay's server
  // document, nor beside a world to walk (avatar_rules): a warning says so. One that cannot start,
  // or that throws in a frame, is over with a warning, until its document starts again or its
  // application moves to another process.
  //
  // The game at `scope`, a mount's sub-prefix or the outermost document's own (prefix()). Null:
  // none runs here for it.
  const arena_host *arena(const std::string &scope) const;
  // For a host whose user may walk in the document's world, now or later (cvcGL's local_user):
  // they are "you" in the room `local`, as the outermost document's player is. Kept, the room is
  // theirs also while they are not in it, and that game takes the one named after its scope.
  // Before load().
  void keep_local_room(bool keep) { localRoomKept_ = keep; }
  // The seconds a drain counts for them (Runtime::set_frame_step): below 0, the default, the real
  // time since the last one.
  void set_frame_step(double seconds) { rt_.set_frame_step(seconds); }

private:
  void ensure_intrinsics(); // lazily install the verbs' providers (rt_.add_program_intrinsics)
  // ARIADNE_THEMES.md 3.1 (Q15): when the file at `path` is a theme document, the appearance
  // gallery's path, with the theme set as this run's look; else "".
  std::string theme_gallery_for(const std::string &path);

  cvc::app &app_;
  std::string prefix_;
  SceneAdapter *scene_; // optional; null = no scene (terminal / no-scene backend)
  // With no adapter: the scene's world, and the clock it runs on (scene_world()).
  std::unique_ptr<SceneWorld> world_;
  std::unique_ptr<SceneClockDriver> worldClock_;
  bool worldExternal_ = false;                     // set_world_external
  // set_world_holon: the mode, the holon (after world_, so it goes first), whether this world has
  // been tried in one, the scene clock's max_lag, and drain()'s hold on the world.
  world_holon worldHolon_ = world_holon::none;
  std::unique_ptr<world_worker> worker_;
  bool workerTried_ = false;
  double worldMaxLag_ = 0.0;
  world_worker::frame_lock drainLock_;
  std::shared_ptr<world_worker::hold_state> worldHold_; // set_world_hold
  void start_world_holon(); // drain_end: the holon, once the world has been followed once
  void stop_world_holon();  // before the world goes
  std::shared_ptr<const world_rules> avatarRules_; // avatar_rules
  // set_host_walk_controls: the keys added, and the pointer settings, for a world to walk in.
  bool hostWalk_ = false;
  std::vector<KeyBinding> hostWalkKeys_;
  MouseControls hostWalkMouse_;
  // ARIADNE_SHELL.md 4.14 whether the scene adapter was last told to draw the main view.
  bool mainViewShown_ = true;
  // The scene clock's step key and the restart counter beside it (step_world, restart_world);
  // empty for a document with no scene.
  std::string stepKey_, restartsKey_, pausedKey_;
  // use_script_engine: each engine, its lane, and whether it has run a block since its last unload.
  // Before rt_, so the lanes outlive the document's processes: an activation is cancelled while
  // its engine and lane are still there.
  struct EngineUse {
    std::shared_ptr<ScriptEngine> engine;
    std::unique_ptr<ScriptLane> lane;
    bool loaded = false;
  };
  std::vector<EngineUse> engines_;
  Runtime rt_;
  // docs/roadmap/ARIADNE_SHELL.md 4.2: the Runtime's mount loader (set_mount_loader): load_mount,
  // with this runtime's component paths, its document's requires: checked against this host.
  MountResult load_mount_checked(const MountRequest &rq);
  // 4.12 (SH13) an entry whose document is a link: fetched into the cache on a thread (pending
  // until it lands), then loaded from the cache as load_mount would load a file.
  MountResult load_link_mount(const MountRequest &rq);
  struct LinkFetch; // one link being fetched, by its URI
  std::map<std::string, std::shared_ptr<LinkFetch>> linkFetches_;
  // ... its fetch started on a thread of its own, put in linkFetches_ under `uri`.
  void start_link_fetch(const std::string &uri, const std::string &origin);
  // 4.12 (SH14) the Runtime's link prober (set_link_prober): what a link names, for request.open's
  // (app-open) and (app-info), on the frame thread. Its fetch is the one an entry for the link
  // would make, so an entry written for it right after takes the fetched set rather than fetching
  // it again.
  Runtime::LinkProbe probe_link(const std::string &uri);
  std::shared_ptr<DocCache> docCache_;
  PublisherKeys publisherKeys_;
  // docs/roadmap/ARIADNE_SHELL.md 4.3 (SH3): the mounts' scenes the adapter has realized, by
  // sub-prefix, each with the MountScene it was realized from and whether its world holds in the
  // background. sync_mount_scenes, each drain, realizes the ones Runtime::scene_mounts lists anew
  // and takes down the ones it no longer lists (or lists from another parse).
  struct RealizedMount {
    std::shared_ptr<const MountScene> scene;
    // Its scene as realized: with its world: block's vehicles (mount_world_scene).
    std::shared_ptr<const Scene> realized;
    // SH17d-6 its scenes:, stamped with its process (stamp_scene_process), when its application
    // runs in one; empty otherwise (scene->scenes are realized as they are).
    std::vector<Scene> scenes;
    bool hold = false;
    bool drawn = false; // the adapter realized it (else no adapter draws it)
    // Not drawn, its world runs here (ARIADNE_WORLDS.md section 14, "Headless first"), as the
    // document's own does without an adapter: on a clock of its own at its sub-prefix
    // (cvc::scene_clock), driven each drain unless it holds. `clocked`: that clock is ours.
    std::unique_ptr<SceneClockDriver> clock;
    std::unique_ptr<SceneWorld> world;
    // OW7g: its world's own holon (set_world_holon), after the world: it goes first.
    std::unique_ptr<world_worker> worker;
    bool workerTried = false;
    bool clocked = false;
  };
  std::map<std::string, RealizedMount> mountScenes_;
  void sync_mount_scenes();
  void start_mount_world(const std::string &sub, RealizedMount &rm,
                         std::vector<std::string> *warns);
  // Its scene with its world: block applied, as load() applies a document's own.
  Scene mount_world_scene(const MountScene &ms, std::vector<std::string> *warns) const;
  void stop_mount_world(const std::string &sub, RealizedMount &rm); // its world, then its clock
  void drive_mount_worlds();  // each drain, after the document's own
  // OW7g: its world's holon, once its world has been followed once (drive_mount_worlds), and
  // every mounted world's holon going (set_world_holon); drain()'s holds on them.
  void start_mount_holon(const std::string &sub, RealizedMount &rm);
  void stop_mount_holons();
  std::vector<world_worker::frame_lock> mountLocks_;
  void forget_mount_scenes(); // every one's <sub>.ariadne.scene back to 0 (a new document)
  // The arenas, by scope: the outermost document's at the prefix, given by load() and set_root()
  // (take_arena), and the mounts', from the list sync_mount_scenes takes (sync_arenas). One is
  // dropped, and made again after it, when its block, its document's run or its process is another
  // (Runtime::SceneMount).
  struct PlayedArena {
    std::shared_ptr<const arena_spec> spec;
    std::uint64_t serial = 0, place = 0;
    bool settled = false;             // started or refused; else its levels are waited for
    bool sent = false;                // its own process plays it
    std::unique_ptr<arena_host> host; // else it is played here
  };
  std::map<std::string, PlayedArena> arenas_;
  bool hadArena_ = false; // this document had one: its <prefix>.arena is not the next one's
  bool localRoomKept_ = false; // keep_local_room
  void take_arena(Widget &root, const std::function<void(std::string)> &warn);
  void sync_arenas(const std::vector<Runtime::SceneMount> *mounts); // null: as they were
  void play_arenas();                                               // each drain, after the worlds
  void arena_warning(const std::string &scope, const std::string &text);
  // docs/roadmap/ARIADNE_SHELL.md 4.4 (SH6): the front application (Runtime::front_scope) whose
  // scene the adapter draws in the main view (SceneAdapter::show_front), "" none. Its
  // <sub>.ariadne.scene is "main" while it is there, which hides its scene window.
  std::string frontShown_;
  void sync_front();
  std::vector<std::string> componentPaths_;
  std::vector<std::string> sources_;
  std::map<std::string, std::int64_t> stamps_;
  bool quit_ = false;
  int exitCode_ = 0; // the first close request's code
  bool intrinsicsRegistered_ = false;
  bool netEnabled_ = false; // enable_net turned the network on: the destructor turns it off
  // The host verbs, shared with the program-lane providers so a verb registered after the first
  // is still bound when the next program env is built. The providers are rt_'s own, so only this
  // runtime's programs get them. Emptied by the destructor: rt_ goes after it, and nothing it
  // binds meanwhile may reach this AppRuntime's handlers.
  struct Verbs {
    std::vector<std::pair<std::string, std::function<void()>>> sync;
    std::vector<std::tuple<std::string, std::string, std::function<std::string()>>> async;
    std::function<void(int)> quit; // register_quit: (quit [code])
    // The (data-*) verbs: the store, and the document's prefix and directory (a relative URI's
    // base), as the last load() set them.
    std::weak_ptr<DataStore> data;
    std::string prefix;
    std::string doc_dir;
    // register_function / register_async_function, by name (a later registration replaces).
    std::map<std::string, cvc::state_exec::native_fn> functions;
    std::map<std::string, std::pair<std::string, cvc::state_exec::async_marshal>> async_functions;
    struct AsyncWork {
      cvc::state_exec::async_work_marshal marshal;
      cvc::state_exec::native_fn blocking; // init:'s form
      cvc::state_exec::native_fn sliced;   // a parking host's (name ...), when there is one
    };
    std::map<std::string, AsyncWork> async_work_functions;
    // Held by every read and write of the fields above: the providers' bodies read them, which a
    // spawned child in an `any` group runs on the pumping worker, and the registrations, a load
    // and the destructor write them (c-m5). A body copies what it binds under it, then binds
    // unlocked. Nothing a host gave (a callable) is destroyed under it, since its destructor may
    // take a lock of its own (pycvc's takes the GIL): what goes is moved out first.
    std::mutex mutex;
  };
  std::shared_ptr<Verbs> verbs_;
  std::shared_ptr<DataStore> data_; // DataStore::of(app_): kept alive while this runtime is
  std::vector<std::string> pendingWarnings_; // read-lane diagnostics drain() collected
  std::vector<std::string> threadAffinePrefixes_;            // declare_thread_affine_prefix
  std::function<void(const std::string &)> warningListener_; // set_warning_listener
  void post_warning(const std::string &warning);             // §5.24 to the app's feed
  void collect_warnings(); // the Runtime's new warnings -> pendingWarnings_, each to the listener
  std::function<void(const std::string &)> printListener_; // set_print_listener
  void collect_prints(); // the Runtime's queued print lines, each to printListener_
  std::vector<Widget> hostMenus_;            // set_host_menus: put in every mounted tree
  UiSizeControl hostUiSize_;                 // set_host_ui_size: the Controls window's first row
  // The Controls window's Display rows (hostUiSize_), ahead of everything else in it.
  void add_ui_size(Widget &root) const;
  std::vector<KeyBinding> hostKeys_;         // set_host_keys: bound, and listed, in every one
  bool keysWindow_ = false;                  // set_host_keys was called: always a Keys window
  MouseControls hostMouse_;                  // set_host_mouse: the window's Mouse rows
  std::vector<Widget> hostWindows_;          // set_host_windows: put in every mounted tree
  void add_host_windows(Widget &root) const; // ... closed until asked for
  // The keys' defaults at keys.<id>, before init: (which may set its own). A new document's own
  // replace whatever an earlier document left at the same keys.<id> (they share the prefix), ""
  // for one with no key; a reload keeps the user's keys, and the host's are only seeded.
  void seed_keys(const std::vector<KeyBinding> &own, bool new_document);
  // Bind them, and the host's, and those of the document's arena, and add the Controls window.
  // `title` names the document, for its arena's heading there ("" none).
  void add_keys(Widget &root, std::vector<KeyBinding> keys, const std::string &title);
  std::string docPath_; // the document load() last loaded, to tell a reload from a new one
  std::vector<std::string> docArgv_;         // the document's command line (set_document_args)
  std::string invocation_;
  bool validateArgs_ = true;
  bool hasArgsBlock_ = false;
  bool initFailed_ = false;                        // init_failed
  std::vector<TestSpec> tests_;                    // the document's tests: block
  std::map<std::string, InputScript> test_inputs_; // ... its scripted cases (§13)
  std::vector<LoadHook> loadHooks_;                // add_load_hook, in order
  std::vector<std::function<void()>> frameHooks_;  // add_frame_hook, in order
  std::vector<MountHook> mountHooks_;              // add_mount_hook, in order
  // load()'s part for them: unload what the last document loaded, then hand each its block.
  void run_script_blocks(LoadResult &lr, const std::string &path);
  // docs/roadmap/ARIADNE_SHELL.md 4.13 (SH16) what this runtime keeps across runs
  // (set_settings_store): the store, what the document's saved: names, and what was last read or
  // written. Its own, not a static: two runtimes keep apart.
  struct Kept;
  std::unique_ptr<Kept> kept_;
  void restore_settings(LoadResult &lr, const std::string &path, bool new_document);
  void restore_app(const Runtime::KeptApp &k); // Runtime::set_app_opening
  std::string keep_settings(bool now);         // drain_end (throttled), save_settings, ~
};

} // namespace ariadne
} // namespace cvc

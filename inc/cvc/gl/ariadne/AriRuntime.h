// AriRuntime — run a full Ariadne (.ari) application over cvcGL from a host program with
// ONE object. It is the thin GL composer over the backend-neutral
// cvc::ariadne::AppRuntime: an ImGui-over-VTK backend (cvc::gl::ariadne::ImGuiBackend), a
// cvcGL SceneAdapter (realize_scene / tick_scene over the SceneRenderer's SceneGraph), and
// an AppRuntime that owns all the neutral bundling (loader, init:/on_* lanes, host verbs,
// the per-frame drain + scene-service loop). The GL-driving bits — VTK input pump, camera
// integration, and the draw — stay here; everything else lives in AppRuntime.
//
// The public API is unchanged from the pre-split class, so pycvc_gl, demos, and the CI
// render test consume it exactly as before. libpython-free (std::function, never
// PyObject*). Input is VTK's (widget on_click/on_hover + camera nav arrive through the VTK
// interactor -> ImGui); document-level on_key/on_pointer residents need a producer fed via
// post_key/post_pointer (a follow-up seam), never SDL. Loading a YAML .ari needs the yaml
// build.
#pragma once

#include <cvc/ariadne/app_runtime.h>     // cvc::ariadne::AppRuntime, SceneAdapter
#include <cvc/gl/ariadne/ImGuiBackend.h> // cvc::gl::ImGuiBackend
#include <cvc/gl/ariadne/scene_tagged.h> // set_scene_extras
#include <cvc/image/image.h>             // publish_image
#include <cvc/state/state_key.h>         // the keys a frame reads, kept resolved
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace physics {
struct body_state; // body.h
} // namespace physics
namespace ariadne {
class AdaptiveQuality; // scene_quality.h
struct world_rules;    // world_rules.h
}
namespace gl {
class SceneRenderer;
class CameraController;
class ImGuiOverlay;
class SdlGamepad;
namespace ariadne {
class local_user; // local_user.h

struct RealizedScene; // scene_realize.h
class SceneViews;     // scene_views.h

class AriRuntime {
public:
  // App + state prefix are taken from the view's scene, so every layer (Runtime, run_init,
  // realize_scene) binds against the SAME prefix — a widget `bind:` and a scene `visible:` on one
  // path can never desync. The overlay must be VISIBLE for widgets to render (ImGuiOverlay hides
  // its draw when !visible); this ctor leaves the caller's setVisible() choice alone but the class
  // documents the requirement. `view`, `cam`, `ui` must outlive the AriRuntime.
  AriRuntime(SceneRenderer &view, CameraController &cam, ImGuiOverlay &ui);
  ~AriRuntime();
  AriRuntime(const AriRuntime &) = delete;
  AriRuntime &operator=(const AriRuntime &) = delete;

  // --- setup (call BEFORE load()) ---
  void add_component_path(const std::string &dir);
  // Let the document use the network, as a host's --net flags say (AppRuntime::enable_net).
  // "" or what is wrong.
  std::string enable_net(const cvc::ariadne::NetHostConfig &config);
  void on(const std::string &event, std::function<void()> handler);
  void register_verb(const std::string &name, std::function<void()> fn);
  // An async function: (name) parks the program while `work` runs on the app's background task
  // pool and returns its string (AppRuntime::register_async_verb). With a done_channel the
  // result is also posted there, for documents that wait with msg-recv.
  void register_async_verb(const std::string &name, std::function<std::string()> work);
  void register_async_verb(const std::string &name, const std::string &done_channel,
                           std::function<std::string()> work);
  // Functions with arguments and a value (AppRuntime::register_function /
  // register_async_function): what pycvc_gl registers a Python callable as.
  void register_function(const std::string &name, cvc::state_exec::native_fn fn);
  void register_async_function(const std::string &name, cvc::state_exec::async_marshal marshal,
                               const std::string &done_channel = std::string());
  // `on: quit` and (quit [code]) close the app (AppRuntime::register_quit); exit_code() is the
  // code asked for.
  void register_quit();
  int exit_code() const;
  // The stream verbs, gl-bind-stream, the media verbs and the `type: stream` scene node
  // (bundles.h register_streaming), and the window widgets `stream_view` and `status_dot`
  // (register_window_widgets): what a document that shows a host's stream needs. Idempotent.
  void enable_streaming();

  // --- document ---
  std::vector<std::string> load(const std::string &path);
  void set_root(cvc::ariadne::Widget root);
  // The state prefix the document's relative keys live under (the scene's): `bind: a.b` is the
  // app's `<prefix>.a.b`.
  std::string prefix() const;
  // Run `script` as one of the document's action programs (AppRuntime::run_program), submitted in
  // the next frame(); `done` gets "" or why it did not finish, from a later frame(). (Two
  // overloads, not a default argument: SWIG would write the default into Python as 0.)
  void run_program(const std::string &script);
  void run_program(const std::string &script, std::function<void(const std::string &)> done);
  // Publish (or replace) the picture an `image:` widget with `src: NAME` shows (ImGuiBackend::
  // set_image; copied, uploaded to a texture at the next draw), or forget it.
  void publish_image(const std::string &name, const cvc::image &img);
  void drop_image(const std::string &name);
  // Whether the document's programs can call `name` here (Runtime::has_function).
  bool has_function(const std::string &name) const;

  // --- per-frame ---
  // Host work for one frame (NO draw): pump VTK input, advance the camera, then AppRuntime::drain()
  // (queued actions + scheduler slice + scene visibility/tick). Call once per frame, BEFORE
  // render(). frame(), render(), step() and run() throw std::logic_error when called from inside
  // one of them: from a host handler, verb or function the frame is running.
  void frame(double dt_seconds);
  // The draw: view.render(), which fires the widget-tree walk (rt.render()) through the overlay
  // callback. NEVER call the Runtime's render() directly.
  void render();
  void step(double dt_seconds); // frame(dt) then render()
  // Whether frame() or render() is running: what calls in now is a host handler, verb or function
  // of that frame, which may not start a loop of its own.
  bool in_frame() const { return inFrame_; }
  bool should_close() const;    // a host `quit` OR the window closed
  void run(double fps = 120.0); // optional blocking host loop until should_close()
  void request_close();
  // Wait until no async call is running on the app's async host, or on the document's group host
  // when it is isolated, or in a group a move retired (AppRuntime::wait_idle): before a host lets
  // go of what its async functions use (an interpreter, the app). Not from a frame.
  void wait_idle();

  // --- input seam (document-level on_key/on_pointer residents; VTK-sourced, never SDL) ---
  void post_key(bool down, const std::string &key, int mods = 0, bool repeat = false);
  void post_pointer(int kind, double x, double y, double dx, double dy, int button, int clicks);
  void post_input(const cvc::ariadne::InputEvent &e);
  // Route a signal to the document's on_signal: (AppRuntime::post_signal). False = it declares
  // none, so the host applies the default.
  bool post_signal(const std::string &signal, const std::string &source = "host");
  // A host step frame() runs after the VTK input pump and before the camera update and the drain:
  // where a host feeds its own input (touch gestures, SDL events, trapped OS signals) so the
  // document sees it this same frame.
  void set_input_pump(std::function<void()> pump);
  // Advance the scene clock, and the UI's frame clock (Runtime::set_frame_clock), by frame()'s dt
  // rather than by wall time, so captured frames are reproducible. Off by default. Off, the camera
  // and the viewport widgets' views move by the wall time since the last frame (at most 0.25 s),
  // not by frame()'s dt: a host steps at a nominal rate (arigl's 1 / 120 s) that a heavy scene, or
  // a browser at 15 fps, does not keep, and the camera's speeds are per second.
  void set_fixed_clock(bool fixed);
  // D3 (FLEETS_AND_NIGHT_ROADMAP.md): step the scene's world off the frame's thread, from the next
  // frame. The world is in a local server-role holon either way (cvc::ariadne::world_worker; OW7e,
  // ARIADNE_WORLDS.md §18.11): off, the frame steps that holon where it would follow the world;
  // on, a thread does, and frame() holds the world's lock from its start to its end, so the worker
  // steps while the frame renders and waits. Off by default, and with the fixed clock (a capture's
  // frames stay synchronous). A world no holon can take (no Jolt) is followed by the frame itself;
  // a thread asked for in a build without threads leaves it on the frame's, saying why once.
  void set_world_thread(bool on);
  // OW7f (ARIADNE_WORLDS.md §18.11): the user walking in the scene's world, a participant of its
  // local holon (local_user.h): the movement keys walk them in Orbit, the camera follows them, and
  // they wade and swim where the world has water. `document` (the default): when the document's
  // world: block has avatars: (AppRuntime::avatar_rules); `always`: in any world in a holon, under
  // the default rules where the document gives none; `never`: no user. From the next frame.
  enum class local_walk { document, always, never };
  void set_local_walk(local_walk walk);
  // The user walking now, or null (none asked for, no world in a holon yet, or a relay's room).
  const local_user *local_walker() const;
  // The hand-over back from a relay (ARIADNE_WORLDS.md section 18.11): the next user made stands
  // at START (their feet), where the relay last had them. Once.
  void set_local_walk_start(const cvc::physics::body_state &start);
  // The hand-over back from another document's room: the next user made stands at one of the
  // document's spawns, not where they left the local holon. Once.
  void set_local_walk_respawn();
  // The first gamepad plugged in (null: none, the Controls window waits for a button, or the
  // host's window has not the system's focus): the walking user's, and the document's, at
  // ariadne.input.pad (Runtime::post_pad's slot 0). Called every frame, before frame()'s drain
  // (the input pump), after the gamepad's update(). The document always gets it, the walking user
  // as walk_gamepad() says.
  void set_gamepad(SdlGamepad *pad);
  // The gamepad for whoever walks, here or in a room of the host's: the one last set, or null
  // while the document's own arena reads the user's input (Runtime::outer_arena_reads) and, after
  // that, until set_gamepad finds nothing on it past half way: a button held over from the game
  // does not act twice. It is as the last drain left it, so a host whose walker reads before the
  // drain asks just before that.
  SdlGamepad *walk_gamepad() const;

  // --- the parts a host composes with ---
  cvc::ariadne::AppRuntime &app_runtime(); // e.g. set_document_args before load()
  cvc::gl::ImGuiBackend &backend();        // e.g. register_widget for a custom ImGui widget
  // The last load()'s realized scene (its lighting rigs, ...), or null when it had none.
  const RealizedScene *realized() const;
  // The mounted documents' realized scenes (docs/roadmap/ARIADNE_SHELL.md 4.3): each mount's and
  // each of its scenes:, for a host or a test that waits on their work as on realized()'s.
  std::vector<const RealizedScene *> mounted_scenes() const;
  // OW7g (ARIADNE_WORLDS.md §18.11): the local holon a world other than the main scene's steps in,
  // each world in one of its own: the document's scenes: entry `id`, or with `mount` that mount's
  // own scene (`id` "") or one of its scenes:. Null when none steps it (no world there, none made
  // yet, or one no holon takes). The main scene's is app_runtime().running_worker().
  cvc::ariadne::world_worker *scene_worker(const std::string &mount, const std::string &id) const;
  // The scene that has the focus (docs/roadmap/ARIADNE_SHELL.md 4.4): the mounted application's the
  // Runtime names at <prefix>.ariadne.scene_focus (the one in the main view, or the one whose scene
  // window took the focus), else the document's own. What a host's scene settings act on
  // (register_scene_panels' `focused`).
  cvc::gl::SceneGraph *focused_scene();
  // The document's `viewport` widgets' views of the scene (scene_views.h).
  SceneViews &views();
  // Tagged nodes the host draws into the main scene itself, outside the document's scene: (a
  // relay's entities: room_view::entity_tagged). The viewports' show: / hide: and override:, and
  // the scene's main_view:, reach them by their tags and ids as they do the scene's own nodes
  // (SceneSlot::extra). Held weakly: they lapse when their owner lets the list go. One list: a
  // later call replaces it; an empty pointer clears it. It stays across load()s.
  void set_scene_extras(std::weak_ptr<const std::vector<SceneTaggedNode>> extras);
  // The main scene's world's own entities left out of every view: each vehicle's node (its wheels,
  // model and label with it) and the entity layers (the implicit one, each entity_layer node with
  // its overlays). A world link's room that runs this document draws them live (arigl). Nothing
  // about a node changes: the main view and the viewports leave their props out of each draw while
  // it is on (SceneViews), so turning it off draws them as they are then, and what the document
  // hid stays hidden. The world steps or holds as its clock says. It stays across load()s.
  void set_world_hidden(bool hidden);
  bool world_hidden() const;

  // --- diagnostics / capabilities ---
  std::vector<std::string> take_warnings();
  bool reload_if_changed();
  static bool have_yaml();

private:
  SceneRenderer *view_;
  CameraController *cam_;
  ImGuiOverlay *overlay_;
  cvc::app &app_;
  cvc::gl::ImGuiBackend backend_; // DECLARED BEFORE app_rt_ => the Runtime it points at dies first
  std::unique_ptr<SceneViews> views_; // the viewport widgets' views (they draw in backend_)
  std::weak_ptr<const std::vector<SceneTaggedNode>> sceneExtras_; // set_scene_extras
  std::unique_ptr<cvc::ariadne::SceneAdapter> scene_; // the GL scene seam; before app_rt_
  cvc::ariadne::AppRuntime app_rt_; // owns the neutral bundling; holds scene_.get()
  std::function<void()> inputPump_;
  // OW7f: who walks (set_local_walk), and the default rules `always` walks under.
  const cvc::ariadne::world_rules *walk_rules() const;
  local_walk localWalk_ = local_walk::document;
  SdlGamepad *pad_ = nullptr; // set_gamepad
  bool padHeldOver_ = false;  // the arena read it, and nobody has let go of it since
  mutable std::shared_ptr<const cvc::ariadne::world_rules> defaultRules_;
  bool inFrame_ = false; // inside frame() or render(): neither may be entered again
  bool fixedClock_ = false;
  double fixedSeconds_ = 0.0; // the fixed clock's reading for the next frame
  // The wall time of the last frame (seconds on a steady clock; < 0 before the first): without the
  // fixed clock the camera and the views move by the time that has really passed (frameDt).
  double lastFrameAt_ = -1.0;
  double frameDt(double dt_seconds);
  // Adaptive quality (cvc/ariadne/scene_quality.h, O21): the loop on the frame's wall time, which
  // frame() ticks while the fixed clock is off (a capture's frames stay as asked for) and which
  // publishes quality.tier, quality.scale and quality.frame_ms under prefix().
  std::unique_ptr<cvc::ariadne::AdaptiveQuality> quality_;
  bool qualityHeld_ = true; // quality.adaptive was 0 (or nothing has run yet)
  cvc::state_key qualityAdaptive_, qualityFps_; // the keys it reads each frame, kept resolved
  void tickQuality(double frame_s);
  // The system's dark or light, told to the runtime each frame it is known (ARIADNE_THEMES.md 5.2).
  void pollSystemAppearance();
};

} // namespace ariadne
} // namespace gl
} // namespace cvc

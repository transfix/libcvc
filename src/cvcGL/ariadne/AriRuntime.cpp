// AriRuntime — see inc/cvc/gl/ariadne/AriRuntime.h. The thin cvcGL composer over the
// backend-neutral cvc::ariadne::AppRuntime: an ImGui-over-VTK backend, a GL SceneAdapter
// (realize_scene / tick_scene over the SceneRenderer's SceneGraph), and the AppRuntime
// that owns the neutral bundling. Only the GL-driving frame bits (input pump, camera, the
// draw) live here.

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>                              // std::getenv: CVC_ARIGL_LOD
#include <cvc/ariadne/ariadne.h>                // Runtime::document_scope()
#include <cvc/ariadne/bind.h>                   // sync_scene_visibility
#include <cvc/ariadne/holon.h>                  // kMujocoMenagerieProperty
#include <cvc/ariadne/scene_quality.h>          // AdaptiveQuality (O21)
#include <cvc/ariadne/stream/stream_channel.h>  // subscribe / deliver_mode
#include <cvc/ariadne/stream/stream_registry.h> // stream_registry::for_app / lookup
#include <cvc/ariadne/stream_intrinsics.h>      // register_stream_intrinsics: streams by default
#include <cvc/ariadne/world_rules.h>            // default_world_rules (local_walk::always)
#include <cvc/core/app.h>                       // cvc::app
#include <cvc/core/scene_clocks.h>   // a mounted scene's own world clock (ARIADNE_SHELL.md 4.4)
#include <cvc/core/sim_tick.h>       // sim_quantum: a mounted scene's clock: hz
#include <cvc/gl/CameraController.h> // cam.update / frameBounds
#include <cvc/gl/GeometryNode.h>     // GeometryNode (gl-bind-stream target)
#include <cvc/gl/ImGuiOverlay.h>     // overlay draw callback
#include <cvc/gl/LodPyramidCache.h>  // a document's lod: true meshes' ladders
#include <cvc/gl/SceneGraph.h>       // scene().computeGraphicsBounds()/appContext()/prefix
#include <cvc/gl/SceneRenderer.h>    // view.render()/processUIEvents()/renderer()/windowClosed()
#include <cvc/gl/SdlGamepad.h>       // set_gamepad: its readings, for the document
#include <cvc/gl/Viewport.h>         // a scenes: entry's own viewport
#include <cvc/gl/ViewportManager.h>  // ... added beside the main one
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/gl/ariadne/bundles.h>                // register_streaming / register_window_widgets
#include <cvc/gl/ariadne/extensions.h>             // register_cvcgl_extensions
#include <cvc/gl/ariadne/local_user.h>             // the user walking in the world (OW7f)
#include <cvc/gl/ariadne/scene_realize.h>          // realize_scene / RealizedScene / tick_scene
#include <cvc/gl/ariadne/scene_views.h>            // the viewport widget
#include <cvc/gl/ariadne/stream_node.h>            // register_stream_node_type: type: stream
#include <cvc/gl/ariadne/stream_texture_binding.h> // StreamTextureBinding (gl-bind-stream sink)
#include <cvc/gl/ariadne/stream_verbs.h>     // StreamBindingSink / register_gl_stream_intrinsics
#include <cvc/gl/ariadne/ui_theme_imgui.h>   // ui_page_look: the page's variables (5.3)
#include <cvc/state/state.h>                 // cvc::state::instance: <prefix>.ariadne.scene
#include <cvc/state/state_exec/intrinsics.h> // document_scope::slot
#include <locale> // BackgroundKey: a key's numbers read with a '.', whatever the user's locale
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <vtkRenderWindow.h> // (fullscreen ON): the window covers the screen
#include <vtkRenderer.h>     // the scene background: a gradient reaches the renderer directly
#if defined(CVC_ENABLE_SDL) && !defined(__EMSCRIPTEN__)
#include <SDL3/SDL.h> // SDL_GetSystemTheme: the system's dark or light (ARIADNE_THEMES.md 5.2)
#endif
#ifdef __EMSCRIPTEN__
#include <emscripten.h>
#ifdef CVC_ENABLE_SDL
#include "../SdlWindow.h" // the canvas cvcGL's SDL window draws into
#endif

// clang-format off: JavaScript bodies
// The canvas covers the screen (requestFullscreen), or the page leaves fullscreen: 0 when the
// browser has no such call. A browser grants it only within a user's activation (a click a frame
// ago has it), and says no by rejecting the promise, which is_fullscreen then shows.
EM_JS(int, cvcgl_canvas_fullscreen, (const char *selector, int on), {
  var c = document.querySelector(UTF8ToString(selector));
  try {
    if (on) {
      var req = c && (c.requestFullscreen || c.webkitRequestFullscreen);
      if (!req)
        return 0;
      var p = req.call(c);
      if (p && p.catch)
        p.catch(function() {});
    } else if (document.fullscreenElement || document.webkitFullscreenElement) {
      (document.exitFullscreen || document.webkitExitFullscreen).call(document);
    }
    return 1;
  } catch (e) {
    return 0;
  }
});
EM_JS(int, cvcgl_canvas_is_fullscreen, (), {
  return document.fullscreenElement || document.webkitFullscreenElement ? 1 : 0;
});
// docs/roadmap/ARIADNE_THEMES.md 5.3: the page's CSS variables ("--bg=#171a1f;--fg=...") and its
// color-scheme, from the look.
EM_JS(void, cvcgl_page_look, (const char *vars, const char *scheme), {
  var root = typeof document !== 'undefined' ? document.documentElement : null;
  if (!root)
    return;
  var list = UTF8ToString(vars).split(';');
  for (var i = 0; i < list.length; i++) {
    var eq = list[i].indexOf('=');
    if (eq > 0)
      root.style.setProperty(list[i].slice(0, eq), list[i].slice(eq + 1));
  }
  root.style.colorScheme = UTF8ToString(scheme);
});
// The system's dark or light, as the page's prefers-color-scheme has it: 1 dark, 2 light, 0 when
// the browser cannot tell. The query is made once and read each frame (it follows the system).
EM_JS(int, cvcgl_page_prefers_dark, (), {
  if (typeof window === 'undefined' || !window.matchMedia)
    return 0;
  if (!Module.cvcglDarkQuery)
    Module.cvcglDarkQuery = window.matchMedia('(prefers-color-scheme: dark)');
  return Module.cvcglDarkQuery.matches ? 1 : 2;
});
// clang-format on
#endif

namespace cvc {
namespace gl {
namespace ariadne {

namespace ari = cvc::ariadne;

namespace {

// The GL implementation of the neutral SceneAdapter seam: realize a parsed Ariadne Scene
// into the SceneRenderer's SceneGraph, frame the camera to it, and service it per frame.
// Everything GL/VTK about running an .ari app is confined to this class.
// Also a StreamBindingSink (stream_verbs.h): the (gl-bind-stream) verb, resolved to THIS document
// via its document_scope, calls bind_stream() here on the render thread, and this adapter owns +
// ticks the resulting StreamTextureBinding alongside the declarative ones.
// A scene's background (a view property) on renderer r: a solid colour, or a top-to-bottom
// gradient. False when the scene sets none.
bool apply_background(vtkRenderer *r, const ari::Scene &scene) {
  if (!scene.has_background || !r)
    return false;
  const auto &t = scene.background_top;
  const auto &b = scene.background_bottom;
  r->SetGradientBackground(scene.background_gradient);
  if (scene.background_gradient) {
    r->SetBackground(b[0], b[1], b[2]);  // bottom
    r->SetBackground2(t[0], t[1], t[2]); // top
  } else {
    r->SetBackground(t[0], t[1], t[2]);
  }
  return true;
}

// The colour a view clears to, as a key (viewers.<view>.background, "r,g,b", each 0 to 1), in place
// of its scene's own background, which comes back when the key is empty. A value that is not a
// colour changes nothing. The scene's nodes tick between give_back and follow, over its own
// background: one that changes it (a cloud_sky, toward the fog's colour) finds and changes that.
class BackgroundKey {
public:
  // A scene just realized on the renderer: the key is read afresh.
  void restart() {
    seen_.clear();
    wanted_ = shown_ = false;
  }
  // The scene's own again, while a colour is in its place.
  void give_back(vtkRenderer *r) {
    if (!shown_ || !r)
      return;
    r->SetBackground(bottom_);
    r->SetBackground2(top_);
    r->SetGradientBackground(gradient_);
    shown_ = false;
  }
  // The colour the key holds, if any, over the scene's own, which `r` has now.
  void follow(cvc::app &app, const std::string &scene_prefix, vtkRenderer *r) {
    if (!r)
      return;
    const std::string now =
        ari::read_or<std::string>(app, scene_prefix + ".viewers.main.background", "");
    if (now != seen_) {
      seen_ = now;
      if (now.empty())
        wanted_ = false;
      else
        parse(now);
    }
    if (!wanted_)
      return;
    r->GetBackground(bottom_);
    r->GetBackground2(top_);
    gradient_ = r->GetGradientBackground();
    r->SetGradientBackground(false);
    r->SetBackground(colour_[0], colour_[1], colour_[2]);
    shown_ = true;
  }

  void forget(cvc::app &app, const std::string &scene_prefix) {
    if (!seen_.empty())
      ari::write<std::string>(app, scene_prefix + ".viewers.main.background", "");
    *this = BackgroundKey{};
  }

private:
  void parse(const std::string &text) {
    std::array<double, 3> c{};
    std::istringstream in(text);
    in.imbue(std::locale::classic());
    char comma = ',';
    for (std::size_t k = 0; k < 3; ++k)
      if ((k > 0 && (!(in >> comma) || comma != ',')) || !(in >> c[k]))
        return;
    for (std::size_t k = 0; k < 3; ++k)
      colour_[k] = std::clamp(c[k], 0.0, 1.0);
    wanted_ = true;
  }

  double bottom_[3] = {0.0, 0.0, 0.0}, top_[3] = {0.0, 0.0, 0.0}; // the scene's own, while shown_
  bool gradient_ = false;
  std::array<double, 3> colour_{};
  bool wanted_ = false; // the key holds a colour
  bool shown_ = false;  // the renderer has it
  std::string seen_;
};

class GlSceneAdapter : public ari::SceneAdapter, public StreamBindingSink {
public:
  GlSceneAdapter(SceneRenderer &view, CameraController &cam) : view_(&view), cam_(&cam) {}
  ~GlSceneAdapter() override {
    clear_mounts();
    clear_scenes();
  }

  // A `scenes:` entry: a SceneGraph of its own (its nodes, lights, shadows, background) attached
  // to a viewport of its own, `anchor`, which the views of it mirror. The anchor is not shown; it
  // draws a pixel into a texture of its own when its shadows need baking (scene_views.cpp).
  struct OtherScene {
    std::string id, anchor;
    std::unique_ptr<SceneGraph> sg;
    RealizedScene realized;
    // OW7g: its world in a local holon of its own (start_world_thread), after it: it goes first.
    std::unique_ptr<ari::world_worker> worker;
    bool worker_tried = false;
  };
  const OtherScene *other_scene(const std::string &id) const {
    for (const auto &s : scenes_)
      if (s->id == id)
        return s.get();
    return nullptr;
  }

  // ARIADNE_SHELL.md 4.3 a mounted document's scene: a SceneGraph of its own at the mount's
  // sub-prefix, attached to a viewport of its own, `anchor`, whose camera is
  // <sub>.viewers.main.camera. Its scene window draws that viewport into the window's texture (the
  // scene's own renderer, with its lights, background and shadows); its other views mirror it. Its
  // world steps on a clock of its own (cvc::scene_clock at the sub-prefix). Its scenes: entries are
  // scenes of its own, as a document's are.
  struct MountedScene {
    std::string id, anchor;
    std::unique_ptr<SceneGraph> sg;
    RealizedScene realized; // after sg: it goes first (a rig's lights leave the graph)
    // OW7g: its world in a local holon of its own, on its clock (start_world_thread).
    std::unique_ptr<ari::world_worker> worker;
    bool worker_tried = false;
    std::vector<std::unique_ptr<OtherScene>> scenes;
    SceneAssetCache assets;
    bool hold = false; // its world holds while no view draws it (hold_mount)
    BackgroundKey background;
  };
  const MountedScene *mounted(const std::string &id) const {
    const auto it = mounts_.find(id);
    return it == mounts_.end() ? nullptr : it->second.get();
  }
  // The mount whose scene the widgets at `scope` see as their document's: the deepest realized
  // mount at or above it ("" none).
  std::string mount_at(const std::string &scope) const {
    std::string best;
    for (const auto &[id, m] : mounts_)
      if (id.size() > best.size() &&
          (scope == id || (scope.size() > id.size() && scope.compare(0, id.size(), id) == 0 &&
                           scope[id.size()] == '.')))
        best = id;
    return best;
  }
  // What the views say: whether a view of scene `key` was drawn last frame (a mount's hold), and
  // what to do before a mount's viewports go (its views go first: a mirror's source cannot be
  // removed under it). AriRuntime sets both to its SceneViews'.
  void set_view_hooks(std::function<bool(const std::string &)> drawn,
                      std::function<void(const std::string &)> drop,
                      std::function<void(const std::string &)> front = {}) {
    drawn_ = std::move(drawn);
    drop_views_ = std::move(drop);
    front_views_ = std::move(front);
  }

  // ARIADNE_SHELL.md 4.4 (SH6) mount `id`'s scene in the main view: its own viewport, which its
  // scene window draws into a texture, drawn into the window's frame instead (the views place it:
  // SceneViews::set_front), and the main view's interactor steering that viewport's camera
  // (<sub>.viewers.main.camera). Nothing else moves: the same renderer, graph, world and camera.
  bool show_front(const std::string &id) override {
    if (id == front_)
      return true;
    if (!front_.empty()) { // the one in front goes back to its window
      cam_->setInputTarget(nullptr);
      front_.clear();
      if (front_views_)
        front_views_(std::string());
    }
    if (id.empty())
      return true;
    const auto it = mounts_.find(id);
    if (it == mounts_.end() || view_->isClosed())
      return false;
    ViewportManager &vm = view_->viewportManager();
    if (!vm.hasViewport(it->second->anchor))
      return false;
    front_ = id;
    cam_->setInputTarget(&vm.viewport(it->second->anchor).camera());
    if (front_views_)
      front_views_("mount:" + id);
    return true;
  }
  const std::string &front() const { return front_; }

  bool realize_mount(const std::string &id, const ari::Scene &scene,
                     const std::vector<ari::Scene> &scenes, const std::string &sub_prefix,
                     std::vector<std::string> *warns) override {
    clear_mount(id);
    if (view_->isClosed())
      return false;
    ViewportManager &vm = view_->viewportManager();
    auto m = std::make_unique<MountedScene>();
    m->id = id;
    m->anchor = "mount:" + id;
    if (vm.hasViewport(m->anchor)) {
      if (warns)
        warns->push_back("ari: the host already has a viewport named '" + m->anchor +
                         "': the mounted scene is not drawn");
      return false;
    }
    cvc::app &app = view_->scene().appContext();
    // Its world's clock, before its world is made (a physics step is whole quanta of it): at its
    // own rate (clock: hz), else at the rate of the clock above it, the shell's.
    const double quantum = scene.clock.hz > 0.0 ? cvc::sim_quantum(scene.clock.hz)
                                                : cvc::scene_clock(app, sub_prefix).fixed_dt();
    cvc::add_scene_clock(app, sub_prefix, quantum);
    m->sg = std::make_unique<SceneGraph>(app, sub_prefix);
    const double none[4] = {0.0, 0.0, 0.0, 0.0};
    Viewport &vp = vm.addSceneViewport(m->anchor, *m->sg, none, 1, "main");
    vp.setVisible(false); // shown by its scene window (SceneViews)
    vp.setInputEnabled(false);
    if (!apply_background(vp.renderer(), scene))
      copy_main_background(vp.renderer());
    // Its scene window shows this viewport whole, so it clears its texture to its background (a
    // viewport over the main one keeps what is under it unless it is opaque).
    vp.renderer()->SetPreserveColorBuffer(0);
    RealizeOptions options;
    options.assets = &m->assets;
    options.count = [this](const std::string &expr) { return count(expr); };
    lod_options(options);
    m->realized = realize_scene(*m->sg, scene, sub_prefix, warns, options);
    m->realized.clock.present = true; // every mounted scene has a world clock (4.4)
    // Its camera framed on its scene, and on its cameras: main, as the main view is for a
    // document alone.
    const cvc::bounding_box bb = m->sg->computeGraphicsBounds();
    if (!bb.isNull()) {
      vp.camera().frameBounds(bb.minx, bb.miny, bb.minz, bb.maxx, bb.maxy, bb.maxz);
      for (const ari::SceneCamera &c : scene.cameras)
        if (c.id == "main") {
          const double b[6] = {bb.minx, bb.maxx, bb.miny, bb.maxy, bb.minz, bb.maxz};
          frame_scene_camera(vp.camera(), b, c, *m->sg);
        }
    }
    for (const ari::Scene &sc : scenes) {
      auto s = std::make_unique<OtherScene>();
      s->id = sc.id;
      s->anchor = m->anchor + "|scene." + sc.id;
      if (vm.hasViewport(s->anchor)) {
        if (warns)
          warns->push_back("ari: scenes: '" + sc.id + "' is declared twice; the first is used");
        continue;
      }
      s->sg = std::make_unique<SceneGraph>(app, sub_prefix + ".scenes." + sc.id);
      s->sg->setDiagnosticChromeVisible(false);
      Viewport &sv = vm.addSceneViewport(s->anchor, *s->sg, none, 1);
      sv.setVisible(false);
      sv.setInputEnabled(false);
      if (!apply_background(sv.renderer(), sc))
        copy_background(vp.renderer(), sv.renderer());
      RealizeOptions o;
      o.assets = &m->assets;
      o.count = [this](const std::string &expr) { return count(expr); };
      o.physics_key = "scenes." + sc.id + ".physics";
      lod_options(o);
      s->realized = realize_scene(*s->sg, sc, sub_prefix, warns, o);
      s->realized.follow_clock = true; // the mount's scene drives the clock they share
      m->scenes.push_back(std::move(s));
    }
    m->background.restart();
    mounts_[id] = std::move(m);
    return true;
  }

  void clear_mount(const std::string &id) override {
    const auto it = mounts_.find(id);
    if (it == mounts_.end())
      return;
    if (id == front_)
      show_front(std::string()); // the main view lets go of its camera before it goes (4.4)
    if (drop_views_)
      drop_views_("mount:" + id); // its views first: a mirror's source cannot go under it
    MountedScene &m = *it->second;
    if (!view_->isClosed()) {
      ViewportManager &vm = view_->viewportManager();
      for (auto &s : m.scenes)
        if (vm.hasViewport(s->anchor))
          vm.removeViewport(s->anchor);
      if (vm.hasViewport(m.anchor))
        vm.removeViewport(m.anchor);
    }
    cvc::app &app = view_->scene().appContext();
    mounts_.erase(it); // its graphs, nodes and world, which step on its clock: before the clock
    cvc::remove_scene_clock(app, id);
  }

  void hold_mount(const std::string &id, bool hold) override {
    const auto it = mounts_.find(id);
    if (it != mounts_.end())
      it->second->hold = hold;
  }

  std::vector<const RealizedScene *> mounted_scenes() const {
    std::vector<const RealizedScene *> out;
    for (const auto &[id, m] : mounts_) {
      out.push_back(&m->realized);
      for (const auto &s : m->scenes)
        out.push_back(&s->realized);
    }
    return out;
  }

  // Required scene-node customs (cvcGL's registry) before realizing; a missing one skips the scene.
  bool verify(const ari::LoadResult &loaded, std::vector<std::string> *errors) override {
    return verify_scene_customs(view_->scene().appContext(), loaded, errors);
  }

  // A VTK renderer: a node's shader: block compiles here (gl.scene.shaders).
  bool runs_shaders() const override { return true; }
  bool draws_mounts() const override { return true; } // each in its scene window (SH3)

  // The document's read lane, for a node's repeat: (expr). The scenes count through count(), so a
  // runtime that has gone (an empty count_) is never called.
  void set_count_fn(CountFn count) override { count_ = std::move(count); }
  int count(const std::string &expr) const { return count_ ? count_(expr) : 0; }

  // ARIADNE.md 5.4, Level of detail: a mesh node that says `lod: true` is a LodGraphicsNode
  // ladder, its rungs styled as the node is (texture, shader and clip included), and tick_scene
  // picks each frame the rung each one's distance from its scene's camera affords: the main view's,
  // a scenes: entry's or a mount's viewport. One cache builds the ladders for all of them, so a
  // mesh two scenes draw is built once. CVC_ARIGL_LOD=0 draws them whole.
  void lod_options(RealizeOptions &o) {
    if (const char *e = std::getenv("CVC_ARIGL_LOD"); e && std::string(e) == "0")
      return;
    if (!lod_cache_)
      lod_cache_ = std::make_unique<LodPyramidCache>();
    o.lod = lod_cache_.get();
    o.lod_auto = false;
    o.lod_select = true;
#ifdef __EMSCRIPTEN__
    o.lod_preset = cvc::lod::quality_preset::aggressive;
#else
    o.lod_preset = cvc::lod::quality_preset::balanced;
#endif
  }

  void realize(const ari::Scene &scene, const std::string &prefix,
               std::vector<std::string> *warns) override {
    stop_world_thread(); // the old world's worker goes before the world does
    // A reload rebuilds every node, so drop the imperative (gl-bind-stream) bindings now (render
    // thread) rather than letting them tick a stale node for a frame. They are runtime-only state
    // tied to the previous node graph, not part of the document, so they do NOT survive a reload;
    // re-run the binding action after the reload to re-establish them.
    verb_bindings_.clear();
    SceneGraph &sg = view_->scene();
    save_view(sg);
    RealizeOptions options;
    options.assets = &assets_; // each asset read once, for this scene and the document's scenes:
    options.count = [this](const std::string &expr) { return count(expr); };
    lod_options(options);
    realized_ = realize_scene(sg, scene, prefix, warns, options);
    haveScene_ = true;
    for (const ari::SceneLight &l : scene.lights)
      if (l.rig.empty()) // a rig's lights belong to (and leave with) its StageLighting
        lights_.push_back(l.id);
    const cvc::bounding_box bb = view_->scene().computeGraphicsBounds();
    if (!bb.isNull()) {
      cam_->frameBounds(bb.minx, bb.miny, bb.minz, bb.maxx, bb.maxy, bb.maxz);
      // `cameras:` names one `main`: where the main view starts, as a viewport's camera does.
      for (const ari::SceneCamera &c : scene.cameras)
        if (c.id == "main") {
          const double b[6] = {bb.minx, bb.maxx, bb.miny, bb.maxy, bb.minz, bb.maxz};
          frame_scene_camera(*cam_, b, c, sg);
        }
    }
    // The scene's background (a view property): a solid colour, or a top-to-bottom gradient set on
    // the renderer (SceneRenderer exposes only a flat setBackground).
    background_key_.give_back(view_->renderer());
    apply_background(view_->renderer(), scene);
    background_key_.restart();
  }

  // The document's other scenes: each realized into a SceneGraph of its own, under state
  // <prefix>.scenes.<id> (its nodes at <prefix>.scenes.<id>.graphics...), while its widgets and its
  // nodes' binds share the document's prefix. Its own viewport carries its lights, shadows and
  // background; viewports that name the scene mirror it.
  void realize_scenes(const std::vector<ari::Scene> &scenes, const std::string &prefix,
                      std::vector<std::string> *warns) override {
    ViewportManager &vm = view_->viewportManager();
    for (const ari::Scene &scene : scenes) {
      auto s = std::make_unique<OtherScene>();
      s->id = scene.id;
      s->anchor = "scene." + scene.id;
      if (other_scene(scene.id) || vm.hasViewport(s->anchor)) {
        if (warns)
          warns->push_back("ari: scenes: '" + scene.id + "' is declared twice; the first is used");
        continue;
      }
      s->sg =
          std::make_unique<SceneGraph>(view_->scene().appContext(), prefix + ".scenes." + s->id);
      s->sg->setDiagnosticChromeVisible(false); // its grid and axes only when it asks (chrome:)
      const double none[4] = {0.0, 0.0, 0.0, 0.0};
      Viewport &vp = vm.addSceneViewport(s->anchor, *s->sg, none, 1);
      vp.setVisible(false);
      vp.setInputEnabled(false);
      // The main view's background unless the scene sets its own.
      if (!apply_background(vp.renderer(), scene))
        copy_main_background(vp.renderer());
      RealizeOptions options;
      options.assets = &assets_;
      options.count = [this](const std::string &expr) { return count(expr); };
      options.physics_key = "scenes." + scene.id + ".physics"; // beside its nodes' state
      lod_options(options);
      s->realized = realize_scene(*s->sg, scene, prefix, warns, options);
      scenes_.push_back(std::move(s));
    }
  }

  // The last document's scene comes down as room_view::clear_scene takes a room's down: its nodes
  // and free lights, then the RealizedScene (a rig's own lights leave with its StageLighting, the
  // physics world with its bodies). The view goes back to how the host set it up.
  void clear() override {
    stop_world_thread(); // the world's worker goes before the world does
    verb_bindings_.clear();
    clear_mounts();
    clear_scenes();
    assets_ = SceneAssetCache{};
    if (chromeHidden_) { // no_scene() hid the host's chrome: the next document starts with it again
      view_->scene().setDiagnosticChromeVisible(chrome_);
      chromeHidden_ = false;
    }
    if (!haveScene_)
      return;
    SceneGraph &sg = view_->scene();
    for (const std::string &id : realized_.created)
      sg.removeGraphics(id);
    for (const std::string &id : lights_)
      sg.removeGraphics(id);
    lights_.clear();
    realized_ = RealizedScene{};
    haveScene_ = false;
    // A colour picked for this document's scene goes with it: the next one starts with its own.
    background_key_.forget(sg.appContext(), sg.getStatePrefix());
    if (vtkRenderer *r = view_->renderer())
      r->SetGradientBackground(false);
    view_->setBackground(background_[0], background_[1], background_[2]);
    if (sg.shadowsEnabled() != shadows_)
      sg.setShadowsEnabled(shadows_);
    sg.setDiagnosticChromeVisible(chrome_);
  }

  // A document without a scene (an app's forms) is its widgets alone: no grid, axes or bounds box
  // behind them. A later document's scene sets its own (scene.chrome, on by default); Settings can
  // still turn them on.
  void no_scene() override {
    SceneGraph &sg = view_->scene();
    save_view(sg);
    sg.setDiagnosticChromeVisible(false);
    chromeHidden_ = true;
  }

  // ARIADNE_SHELL.md 4.14 the document's main window covers the main view, or shows it again: its
  // renderer stops drawing and the camera stops taking the pointer, while the scene stays realized
  // and its world runs on (the other views of it still draw, from renderers of their own).
  void show_main_view(bool on) override {
    if (vtkRenderer *r = view_->renderer())
      r->SetDraw(on ? 1 : 0);
    cam_->setPointerEnabled(on);
  }

  const RealizedScene *realized() const { return haveScene_ ? &realized_ : nullptr; }
  void set_tick_dt(double dt) { tick_dt_ = dt; } // < 0: the scene clock measures wall time

  // D3 (AriRuntime::set_world_thread): the main scene's world on a world_worker's thread; off, on
  // one stepped on the frame's thread (OW7e). Either way a holon, made again in the new mode at the
  // next frame.
  void set_world_thread(bool on) {
    if (on != world_thread_)
      stop_world_thread();
    world_thread_ = on;
  }
  // At a frame's start, before its locks: a worker whose step threw goes (tick_scene stopped the
  // physics when it saw it), and a scene with a world gets one, once (OW7e: the host's world is
  // always a local holon's): on a thread of its own when asked and `live` (no fixed clock), else on
  // the frame's thread, stepped where follow() would be (tick_scene). OW7g: every world the
  // adapter draws, each in a holon of its own on its own clock: the main scene's, the document's
  // scenes: entries', and each mounted scene's and its scenes:'.
  void start_world_thread(bool live) {
    // A thread asked for: the host's --world-thread for every world, or a scene's own world: {
    // thread: true } for its world. In a build without threads (single-thread wasm), and on a
    // fixed clock, the frame's thread.
    const bool can = live && ari::world_worker::available();
    const auto threaded_for = [&](const RealizedScene &r) {
      return can && (world_thread_ || r.world_thread);
    };
    const bool threaded = threaded_for(realized_);
    if (world_worker_ && (!world_worker_->error().empty() || world_worker_->threaded() != threaded))
      stop_local_user(); // before its worker
    drop_holon(realized_, world_worker_, world_thread_tried_, threaded);
    if (haveScene_)
      start_holon(realized_, world_worker_, world_thread_tried_, threaded, "the scene's world");
    for (auto &s : scenes_) {
      const bool t = threaded_for(s->realized);
      drop_holon(s->realized, s->worker, s->worker_tried, t);
      start_holon(s->realized, s->worker, s->worker_tried, t,
                  "the world of scenes: '" + s->id + "'");
    }
    for (auto &[id, m] : mounts_) {
      const bool tm = threaded_for(m->realized);
      drop_holon(m->realized, m->worker, m->worker_tried, tm);
      start_holon(m->realized, m->worker, m->worker_tried, tm, "the world mounted at '" + id + "'");
      for (auto &s : m->scenes) {
        const bool ts = threaded_for(s->realized);
        drop_holon(s->realized, s->worker, s->worker_tried, ts);
        start_holon(s->realized, s->worker, s->worker_tried, ts,
                    "the world of scenes: '" + s->id + "' mounted at '" + id + "'");
      }
    }
  }
  // A scene's holon that goes at a frame's start: one whose step threw (not made again: its
  // physics stopped), or one in the other mode (made again in this one, from this frame).
  static void drop_holon(RealizedScene &r, std::unique_ptr<ari::world_worker> &w, bool &tried,
                         bool threaded) {
    if (!w)
      return;
    const bool failed = !w->error().empty();
    if (!failed && w->threaded() == threaded)
      return;
    r.world_worker = nullptr;
    w.reset();
    if (!failed)
      tried = false;
  }
  // A scene's world in a holon of its own (`w`, beside `r`), once: on the clock it follows, which
  // is a mount's own or the app's (RealizedScene::scene_world_clock).
  static void start_holon(RealizedScene &r, std::unique_ptr<ari::world_worker> &w, bool &tried,
                          bool threaded, const std::string &what) {
    if (w || tried || !r.world || !r.physics_binding || !r.app)
      return;
    tried = true;
    RealizedScene *rs = &r; // the adapter's: it doesn't move while the worker runs
    ari::world_worker::options o;
    o.threaded = threaded;
    if (r.clock.max_lag > 0.0) // the scene's clock: { max_lag }, else kSimCatchup
      o.max_lag = r.clock.max_lag;
    o.mujoco_menagerie = r.app->properties(ari::kMujocoMenagerieProperty);
    o.capture = [rs] { // on the worker, under the lock: the binding may be a restart's new one
      if (rs->physics_binding)
        rs->physics_binding->tracker().capture();
    };
    try {
      w = std::make_unique<ari::world_worker>(*r.world, r.scene_world_clock(), o);
      r.world_worker = w.get();
      r.app->log(threaded ? 1 : 2,
                 "ari: " + what +
                     (threaded ? " steps on a thread of its own, in a local holon\n"
                               : " steps in a local holon, on the frame's thread\n"));
    } catch (const std::exception &e) {
      // No holon for it (no Jolt, a quantum no holon runs at): the frame follows the world itself.
      r.app->log(threaded ? 1 : 2,
                 "ari: " + what + " steps on the frame's thread, in no holon: " + e.what() + "\n");
    }
  }
  // Every scene's holon goes (a new scene, the other mode): made again at the next frame.
  void stop_world_thread() {
    stop_local_user(); // before its worker
    realized_.world_worker = nullptr;
    world_worker_.reset();
    world_thread_tried_ = false;
    const auto stop = [](RealizedScene &r, std::unique_ptr<ari::world_worker> &w, bool &tried) {
      r.world_worker = nullptr;
      w.reset();
      tried = false;
    };
    for (auto &s : scenes_)
      stop(s->realized, s->worker, s->worker_tried);
    for (auto &[id, m] : mounts_) {
      stop(m->realized, m->worker, m->worker_tried);
      for (auto &s : m->scenes)
        stop(s->realized, s->worker, s->worker_tried);
    }
  }
  // OW7f: the user walking in the world's holon (local_user.h), made once the worker is there and
  // RULES say how they move (null: no user). Under the frame's lock, after start_world_thread.
  void start_local_user(const ari::world_rules *rules) {
    if (local_user_ || local_user_tried_ || !world_worker_ || !rules || !realized_.app)
      return;
    local_user_tried_ = true;
    try {
      const std::optional<cvc::physics::body_state> start = std::exchange(local_start_, {});
      const bool at_spawn = std::exchange(local_respawn_, false);
      local_user_ =
          std::make_unique<local_user>(*realized_.app, *view_, *cam_, *world_worker_, *rules, "you",
                                       std::string(), start ? &*start : nullptr, at_spawn);
      local_user_->set_gamepad(pad_);
      realized_.app->log(1, "ari: you walk in the scene's world, a participant of its local "
                            "holon\n");
    } catch (const std::exception &e) {
      realized_.app->log(1,
                         std::string("ari: no walking in the scene's world: ") + e.what() + "\n");
    }
  }
  void step_local_user(double wall_dt) {
    if (local_user_)
      local_user_->step(wall_dt);
  }
  void stop_local_user() {
    local_user_.reset();
    local_user_tried_ = false;
  }
  const local_user *local_walker() const { return local_user_.get(); }
  std::optional<cvc::physics::body_state> local_start_; // set_local_walk_start's, once
  // set_local_walk_respawn's, once.
  bool local_respawn_ = false;
  void set_gamepad(SdlGamepad *pad) {
    pad_ = pad;
    if (local_user_)
      local_user_->set_gamepad(pad);
  }
  ari::world_worker::frame_lock lock_world() {
    return world_worker_ ? world_worker_->lock() : ari::world_worker::frame_lock{};
  }
  // OW7g: the frame's hold on every world the adapter draws, the main scene's first.
  std::vector<ari::world_worker::frame_lock> lock_worlds() {
    std::vector<ari::world_worker::frame_lock> held;
    const auto hold = [&held](const std::unique_ptr<ari::world_worker> &w) {
      if (w)
        held.push_back(w->lock());
    };
    hold(world_worker_);
    for (auto &s : scenes_)
      hold(s->worker);
    for (auto &[id, m] : mounts_) {
      hold(m->worker);
      for (auto &s : m->scenes)
        hold(s->worker);
    }
    return held;
  }
  // OW7g: the holon a scene's world steps in: the document's scenes: entry `id`, or with `mount`
  // that mount's own scene ("" id) or one of its scenes:. Null when none steps it.
  ari::world_worker *other_worker(const std::string &mount, const std::string &id) const {
    if (mount.empty()) {
      const OtherScene *s = other_scene(id);
      return s ? s->worker.get() : nullptr;
    }
    const MountedScene *m = mounted(mount);
    if (!m)
      return nullptr;
    if (id.empty())
      return m->worker.get();
    for (const auto &s : m->scenes)
      if (s->id == id)
        return s->worker.get();
    return nullptr;
  }

  void sync_visibility(cvc::app &app) override {
    if (haveScene_)
      ari::sync_scene_visibility(app, realized_.visibility); // bound visible: -> node .visible
    for (auto &s : scenes_)
      ari::sync_scene_visibility(app, s->realized.visibility);
    for (auto &[id, m] : mounts_) {
      ari::sync_scene_visibility(app, m->realized.visibility);
      for (auto &s : m->scenes)
        ari::sync_scene_visibility(app, s->realized.visibility);
    }
  }

  // sim.restart (AppRuntime::restart_world, which holds the main world): the main scene's world,
  // and (OW7g) the document's scenes: worlds, which run on the clock the restart sends back to
  // tick 0: each in its own holon, under its lock. A mount's worlds run on its own clock.
  bool restart(std::vector<std::string> *warns) override {
    bool rebuilt = haveScene_ && restart_scene_world(realized_, warns);
    for (auto &s : scenes_) {
      const ari::world_worker::frame_lock held =
          s->worker ? s->worker->lock() : ari::world_worker::frame_lock{};
      rebuilt = restart_scene_world(s->realized, warns) || rebuilt;
    }
    return rebuilt;
  }

  ari::SceneWorld *scene_world() const override {
    return haveScene_ ? realized_.world.get() : nullptr;
  }
  ari::world_worker *scene_worker() const override { return world_worker_.get(); }

  // AriRuntime::set_world_hidden: given to the main scene each tick, so it outlasts a load().
  void set_world_hidden(bool hidden) { worldHidden_ = hidden; }
  bool world_hidden() const { return worldHidden_; }

  void tick() override {
    if (haveScene_) { // declarative stream / volren / volslice service, and the scene clock
      realized_.world_hidden = worldHidden_;
      background_key_.give_back(view_->renderer());
      tick_scene(realized_, view_->renderer(), tick_dt_);
      background_key_.follow(view_->scene().appContext(), view_->scene().getStatePrefix(),
                             view_->renderer());
    }
    if (!scenes_.empty() && !view_->isClosed()) {
      // One scene drives the document's clock: its main scene when that runs on the clock, else
      // the first scenes: entry that does. The others follow it, so it runs once a frame.
      bool driven = haveScene_ && realized_.clock.present;
      ViewportManager &vm = view_->viewportManager();
      for (auto &s : scenes_)
        if (vm.hasViewport(s->anchor)) {
          s->realized.follow_clock = driven;
          tick_scene(s->realized, vm.viewport(s->anchor).renderer(), tick_dt_);
          driven = driven || s->realized.clock.present;
        }
    }
    // ARIADNE_SHELL.md 4.4 each mount's world steps on its own clock, in the background too,
    // unless it holds while no view drew its scene last frame.
    if (!mounts_.empty() && !view_->isClosed()) {
      ViewportManager &vm = view_->viewportManager();
      for (auto &[id, m] : mounts_) {
        if (!vm.hasViewport(m->anchor))
          continue;
        m->realized.held = m->hold && !(drawn_ && drawn_("mount:" + id));
        m->background.give_back(vm.viewport(m->anchor).renderer());
        tick_scene(m->realized, vm.viewport(m->anchor).renderer(), tick_dt_);
        m->background.follow(view_->scene().appContext(), m->sg->getStatePrefix(),
                             vm.viewport(m->anchor).renderer());
        for (auto &s : m->scenes)
          if (vm.hasViewport(s->anchor))
            tick_scene(s->realized, vm.viewport(s->anchor).renderer(), tick_dt_);
      }
    }
    // Service the imperative (gl-bind-stream) bindings here, on the render thread, right after the
    // declarative ones. They are NOT in realized_.custom_ticks (that vector is rebuilt wholesale on
    // every realize()); this adapter owns them so they survive across frames and are torn down with
    // the adapter. Reap a binding whose node has gone away: a vanished node expires the binding's
    // weak_ptr, its next tick() unsubscribes, subscribed() turns false, and we erase it here (its
    // dtor runs on this render thread) — so repeated binds / node churn can't grow the map forever.
    for (auto it = verb_bindings_.begin(); it != verb_bindings_.end();) {
      it->second->tick();
      if (!it->second->subscribed())
        it = verb_bindings_.erase(it);
      else
        ++it;
    }
  }

  // StreamBindingSink — bind TOKEN's open stream onto the GeometryNode NODE-ID. Render thread
  // (called inline from the action lane). "" on success, else a "gl-bind-stream: ..." diagnostic.
  std::string bind_stream(const std::string &node_id, const std::string &token) override {
    auto node =
        std::dynamic_pointer_cast<cvc::gl::GeometryNode>(view_->scene().getGraphics(node_id));
    if (!node)
      return "gl-bind-stream: no GeometryNode '" + node_id +
             "' in the scene (NODE-ID must name a top-level geometry node)";
    // Resolve + subscribe the NEW token BEFORE touching any existing binding on this node, so a
    // failed rebind (unknown token, or pool full) leaves a working binding intact rather than
    // dropping it. The replace below only happens once the new subscription is in hand.
    cvc::app &app = view_->scene().appContext();
    cvc::ariadne::stream::stream_channel *ch =
        cvc::ariadne::stream::stream_registry::for_app(app).lookup(token);
    if (!ch)
      return "gl-bind-stream: no live stream for token '" + token + "' (open it first)";
    std::shared_ptr<cvc::ariadne::stream::subscription> sub =
        ch->subscribe(cvc::ariadne::stream::deliver_mode::latest);
    if (!sub)
      return "gl-bind-stream: stream '" + token +
             "' cannot admit another subscriber (frame pool full)";
    node->setUseSingleColor(false); // show the streamed texture, not a flat material colour
    // Install the new binding, replacing any prior one on this node. operator[] destroys the old
    // binding (unsubscribing it) only now that the new one holds its subscription, so the swap is
    // non-destructive on failure. A same-token rebind briefly holds two subscribers across this
    // line, so it needs pool room (expected_subscribers >= 2); on a pool sized to one the subscribe
    // above fails cleanly and the existing binding keeps running (rebinding a node to the stream it
    // already shows is a no-op anyway).
    verb_bindings_[node_id] = std::make_shared<StreamTextureBinding>(
        app, token, std::weak_ptr<cvc::gl::GeometryNode>(node), std::move(sub));
    return {}; // ok — first tick() applies a frame this same frame
  }

private:
  // The main view's background (a solid colour or a gradient) on renderer r.
  void copy_main_background(vtkRenderer *r) {
    if (vtkRenderer *main = view_->renderer())
      copy_background(main, r);
  }
  static void copy_background(vtkRenderer *from, vtkRenderer *to) {
    if (!from || !to)
      return;
    double bg[3], bg2[3];
    from->GetBackground(bg);
    from->GetBackground2(bg2);
    to->SetBackground(bg);
    to->SetBackground2(bg2);
    to->SetGradientBackground(from->GetGradientBackground());
  }
  // Every mount's scene comes down (a new document, the adapter going).
  void clear_mounts() {
    while (!mounts_.empty())
      clear_mount(mounts_.begin()->first);
  }
  // The document's other scenes come down: their viewports (the views of them are gone first:
  // AriRuntime::load clears its SceneViews before the load), then their graphs.
  void clear_scenes() {
    if (!view_->isClosed()) {
      ViewportManager &vm = view_->viewportManager();
      for (auto &s : scenes_)
        if (vm.hasViewport(s->anchor))
          vm.removeViewport(s->anchor);
    }
    scenes_.clear();
  }

  // The view as the host set it up, once, for clear() to go back to.
  void save_view(SceneGraph &sg) {
    if (viewSaved_)
      return;
    if (vtkRenderer *r = view_->renderer())
      r->GetBackground(background_);
    shadows_ = sg.shadowsEnabled();
    chrome_ = sg.diagnosticChromeVisible();
    viewSaved_ = true;
  }

  SceneRenderer *view_;
  CameraController *cam_;
  // The ladders of every scene's `lod: true` meshes (lod_options), declared before the scenes so
  // it outlives their builds.
  std::unique_ptr<LodPyramidCache> lod_cache_;
  RealizedScene
      realized_; // owns StageLighting rigs; outlives the render loop (adapter outlives use)
  bool haveScene_ = false;
  bool chromeHidden_ = false; // no_scene() hid the chrome; clear() puts the host's back
  double tick_dt_ = -1.0;
  CountFn count_; // the document's read lane (AppRuntime's), for repeat: expressions
  std::vector<std::string> lights_; // the realized free (non-rig) lights, which clear() removes
  SceneAssetCache assets_;          // the document's assets, read once for all its scenes
  std::vector<std::unique_ptr<OtherScene>> scenes_; // the document's scenes: entries
  std::map<std::string, std::unique_ptr<MountedScene>> mounts_; // by id (the sub-prefix)
  std::function<bool(const std::string &)> drawn_;              // set_view_hooks
  std::function<void(const std::string &)> drop_views_;
  std::function<void(const std::string &)> front_views_;
  std::string front_; // show_front: the mount in the main view ("" none)
  bool worldHidden_ = false; // set_world_hidden
  // D3: the main scene's world on a worker (set_world_thread), declared after realized_ so it goes
  // first; realize() and clear() stop it before they replace the scene.
  bool world_thread_ = false, world_thread_tried_ = false;
  std::unique_ptr<ari::world_worker> world_worker_;
  // OW7f: the user walking in that worker's holon, declared after it so it goes first.
  std::unique_ptr<local_user> local_user_;
  bool local_user_tried_ = false;
  SdlGamepad *pad_ = nullptr; // set_gamepad
  // The view before the first realize(): what clear() restores.
  bool viewSaved_ = false;
  double background_[3] = {0.0, 0.0, 0.0};
  BackgroundKey background_key_; // viewers.main.background
  bool shadows_ = false, chrome_ = true;
  // (gl-bind-stream) bindings, keyed by node id (one per node; a rebind replaces). Owned here — a
  // per-document instance member on the scene seam, NOT realized_.custom_ticks (rebuilt on reload)
  // and NOT a process-static table. Destroyed with the adapter on the render thread.
  std::unordered_map<std::string, std::shared_ptr<StreamTextureBinding>> verb_bindings_;
};

} // namespace

// ── construction / teardown ─────────────────────────────────────────────────────────────────────

AriRuntime::AriRuntime(SceneRenderer &view, CameraController &cam, ImGuiOverlay &ui)
    : view_(&view), cam_(&cam), overlay_(&ui), app_(view.scene().appContext()),
      scene_(std::make_unique<GlSceneAdapter>(view, cam)),
      app_rt_(app_, view.scene().getStatePrefix(), scene_.get()) {
  // set_backend before install (install captures the Runtime and wires the overlay draw callback to
  // rt.render(), so the tree walk is driven by VTK's render pass — never by the host). backend_ is
  // declared before app_rt_, so the Runtime it points at is destroyed first.
  app_rt_.set_backend(backend_);
  backend_.install(app_rt_.runtime(), *overlay_);
#ifdef __EMSCRIPTEN__
  // docs/roadmap/ARIADNE_THEMES.md 5.3: the page follows the look (its loading screen and error
  // lines), and the page's prefers-color-scheme is the system's mode (frame()).
  backend_.set_tells_system_mode(true);
  backend_.set_ui_look_handler([](const ari::UiLook &look) {
    const UiPageLook page = ui_page_look(look);
    cvcgl_page_look(ui_page_vars_text(page).c_str(), page.color_scheme.c_str());
  });
#endif
  // The scene prefix is the document's (arigl), and the camera, touch, lighting, HUD and settings
  // subscribers under it run on this, the render thread: the document is never pumped on a worker
  // (STATE_EXEC_THREADED.md 4.8, S1-Q6). Before any load().
  app_rt_.declare_thread_affine_prefix(view.scene().getStatePrefix());
  // (fullscreen ON) and the §5.13 fullscreen view: the window covers the screen. Natively the VTK
  // window (cvcGL's SDL window: the desktop's mode, borderless); in a browser the canvas, through
  // requestFullscreen, which the page grants within the click's user activation.
  backend_.set_fullscreen_handler(
      [this](bool on) {
        vtkRenderWindow *w = view_->renderWindow();
#ifdef __EMSCRIPTEN__
        const char *canvas = "#canvas";
#ifdef CVC_ENABLE_SDL
        if (const SdlGLRenderWindow *sdl = SdlGLRenderWindow::SafeDownCast(w))
          canvas = sdl->GetCanvasSelector();
#endif
        return cvcgl_canvas_fullscreen(canvas, on ? 1 : 0) != 0;
#else
        if (!w || w->GetOffScreenRendering()) // a snapshot keeps its size
          return false;
        w->SetFullScreen(on ? 1 : 0);
        return true;
#endif
      },
      [this] {
#ifdef __EMSCRIPTEN__
        return cvcgl_canvas_is_fullscreen() != 0;
#else
        vtkRenderWindow *w = view_->renderWindow();
        return w && w->GetFullScreen() != 0;
#endif
      });

  // `type: viewport`: a view of the scene in a window. The draw callback hides, once the walk is
  // done, any view whose widget was not drawn this frame.
  // A viewport's scene: the document's scene: ("") in the main view, or a scenes: entry in its own,
  // or a mounted document's ("mount:<sub>", "mount:<sub>/<id>" for its scenes:) in its own
  // (ARIADNE_SHELL.md 4.3).
  auto scenes = [this](const std::string &id, SceneSlot &out) {
    auto *adapter = static_cast<GlSceneAdapter *>(scene_.get());
    if (id.rfind("mount:", 0) == 0) {
      const std::string rest = id.substr(6);
      const std::size_t bar = rest.find('/');
      const GlSceneAdapter::MountedScene *m = adapter->mounted(rest.substr(0, bar));
      if (!m)
        return false;
      if (bar == std::string::npos) {
        out.sg = m->sg.get();
        out.realized = &m->realized;
        out.source = m->anchor;
        out.anchor = true;
        return true;
      }
      for (const auto &s : m->scenes)
        if (s->id == rest.substr(bar + 1)) {
          out.sg = s->sg.get();
          out.realized = &s->realized;
          out.source = s->anchor;
          out.anchor = true;
          return true;
        }
      return false;
    }
    if (id.empty()) {
      out.sg = &view_->scene();
      out.realized = adapter->realized();
      out.source = view_->viewportManager().primary().name();
      out.anchor = false;
      out.extra = sceneExtras_.lock(); // the host's own nodes in it (set_scene_extras)
      return true;
    }
    const GlSceneAdapter::OtherScene *s = adapter->other_scene(id);
    if (!s)
      return false;
    out.sg = s->sg.get();
    out.realized = &s->realized;
    out.source = s->anchor;
    out.anchor = true;
    return true;
  };
  views_ = std::make_unique<SceneViews>(view, backend_, scenes, &cam);
  views_->register_widget();
  { // ARIADNE_SHELL.md 4.3 the mounts' scenes: which one a widget's scope sees, which were drawn
    // (a world held in the background), and their views going before their viewports.
    auto *adapter = static_cast<GlSceneAdapter *>(scene_.get());
    SceneViews *v = views_.get();
    views_->set_mount_lookup(
        [adapter](const std::string &scope) { return adapter->mount_at(scope); });
    adapter->set_view_hooks([v](const std::string &key) { return v->scene_drawn(key); },
                            [v](const std::string &key) { v->drop_scene(key); },
                            [v](const std::string &key) { v->set_front(key); });
  }
  {
    cvc::ariadne::Runtime *r = &app_rt_.runtime();
    SceneViews *v = views_.get();
    overlay_->setDrawCallback([r, v] {
      r->render();
      v->end_walk();
    });
    // §5.30 the document's right-click menu over the main view picks the main scene.
    r->set_main_view_pick([v] { return v->main_pick_fields(); });
  }

  // cvcGL's custom scene node types and shader presets (forest_trees, mesh_lab, ...), so a
  // Python-hosted document realizes the same node types ariadne_hello does. Idempotent.
  register_cvcgl_extensions(app_);

  // (gl-bind-stream): register the app's verb, and publish THIS document's GL sink (the adapter)
  // into its Runtime's document_scope so the verb routes here via ictx.document — no capture in
  // the provider, correct per-document routing. Teardown order makes this safe: member
  // order (scene_ before app_rt_) means ~AriRuntime destroys app_rt_ (hence the Runtime + its
  // document_scope, dropping this handle, and ~Runtime closes the document's streams) BEFORE
  // scene_, so the handle never outlives the adapter and each verb binding's dtor unsubscribes
  // against an already-closed (null-lookup) channel. Thread contract: this teardown — like the
  // whole scene, the declarative bindings, and StreamTextureBinding in general — must run on the
  // render thread; the host destroys the AriRuntime there (the shared single-thread contract, not
  // new to this verb). Must run before the first load()/drain().
  register_gl_stream_intrinsics(app_);
  // Streams and rasters by default, on every host built on this (arigl, arigl-web, ariglx and
  // pycvc_gl's Host): (stream-open ...) and (raster-open ...), and `type: stream` nodes. A node's
  // material: { texture: { stream } } needs nothing registered. Idempotent.
  cvc::ariadne::register_stream_intrinsics(app_);
  register_stream_node_type(app_);
  if (auto *sink = dynamic_cast<StreamBindingSink *>(scene_.get()))
    app_rt_.runtime().document_scope().slot<GlStreamSinkHandle>(kGlStreamSinkSlot)->sink = sink;
}

AriRuntime::~AriRuntime() {
  // Drop the overlay's draw callback (which captured the Runtime) BEFORE any member is destroyed,
  // so a stray render during Python GC can't call rt.render() on a half-torn-down Runtime.
  if (overlay_)
    overlay_->setDrawCallback([] {});
  app_rt_.runtime().set_main_view_pick({}); // it picks through views_
  static_cast<GlSceneAdapter *>(scene_.get())->show_front(std::string()); // the main camera's own
  views_->clear(); // the viewports, while the view they are in is still the host's
  static_cast<GlSceneAdapter *>(scene_.get())->set_view_hooks({}, {}); // no views from here on
}

// ── setup / document (forward to AppRuntime) ─────────────────────────────────────────────────────

void AriRuntime::add_component_path(const std::string &dir) { app_rt_.add_component_path(dir); }

std::string AriRuntime::enable_net(const cvc::ariadne::NetHostConfig &config) {
  return app_rt_.enable_net(config);
}

void AriRuntime::on(const std::string &event, std::function<void()> handler) {
  app_rt_.on(event, std::move(handler));
}

void AriRuntime::register_verb(const std::string &name, std::function<void()> fn) {
  app_rt_.register_verb(name, std::move(fn));
}

void AriRuntime::register_async_verb(const std::string &name, std::function<std::string()> work) {
  app_rt_.register_async_verb(name, std::move(work));
}

void AriRuntime::register_async_verb(const std::string &name, const std::string &done_channel,
                                     std::function<std::string()> work) {
  app_rt_.register_async_verb(name, done_channel, std::move(work));
}

void AriRuntime::register_function(const std::string &name, cvc::state_exec::native_fn fn) {
  app_rt_.register_function(name, std::move(fn));
}

void AriRuntime::register_async_function(const std::string &name,
                                         cvc::state_exec::async_marshal marshal,
                                         const std::string &done_channel) {
  app_rt_.register_async_function(name, std::move(marshal), done_channel);
}

void AriRuntime::register_quit() { app_rt_.register_quit(); }
int AriRuntime::exit_code() const { return app_rt_.exit_code(); }

void AriRuntime::enable_streaming() {
  register_streaming(app_);
  register_window_widgets(backend_, app_);
}

std::vector<std::string> AriRuntime::load(const std::string &path) {
  views_->clear(); // the last document's views; the new one's widgets make their own
  if (quality_)    // the same machine, so the same tier; the start's cooldown for the new document
    quality_->reset(quality_->tier());
  std::vector<std::string> warnings = app_rt_.load(path);
  // §5.14 a document's panels start shown on a phone as anywhere else, its scene or not; the
  // round button hides them.
  const bool scene = realized() != nullptr;
  overlay_->setPhoneHidesPanels(false);
  // §5.4 whether the document draws a scene, under its own prefix: a host's scene-only menu items
  // (arigl's Settings: Controls..., the scene's display settings) show only then.
  cvc::state::instance(app_)(prefix() + ".ariadne.scene").value(std::string(scene ? "1" : "0"));
  return warnings;
}

void AriRuntime::set_root(ari::Widget root) { app_rt_.set_root(std::move(root)); }

std::string AriRuntime::prefix() const { return view_->scene().getStatePrefix(); }

void AriRuntime::run_program(const std::string &script) { app_rt_.run_program(script); }

void AriRuntime::run_program(const std::string &script,
                             std::function<void(const std::string &)> done) {
  app_rt_.run_program(script, std::move(done));
}

void AriRuntime::publish_image(const std::string &name, const cvc::image &img) {
  backend_.set_image(name, img);
}

void AriRuntime::drop_image(const std::string &name) { backend_.drop_image(name); }

bool AriRuntime::has_function(const std::string &name) const {
  return const_cast<ari::AppRuntime &>(app_rt_).runtime().has_function(name);
}

// ── per-frame (GL driving around the neutral drain) ──────────────────────────────────────────────

namespace {
// frame() and render() each mark the runtime busy for their call. A host handler, verb or function
// runs inside one of them, so one that calls frame(), render(), step() or run() would re-enter the
// drain or the draw mid-walk; it gets a std::logic_error instead.
class FrameGuard {
public:
  FrameGuard(bool &busy, const char *what) : busy_(busy) {
    if (busy_)
      throw std::logic_error(std::string("AriRuntime::") + what +
                             ": called from inside a frame (a host handler, verb or function)");
    busy_ = true;
  }
  ~FrameGuard() { busy_ = false; }
  FrameGuard(const FrameGuard &) = delete;
  FrameGuard &operator=(const FrameGuard &) = delete;

private:
  bool &busy_;
};
} // namespace

double AriRuntime::frameDt(double dt_seconds) {
  const double now =
      std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
  const double last = lastFrameAt_;
  lastFrameAt_ = now;
  if (fixedClock_ || last < 0.0)
    return dt_seconds;
  return std::clamp(now - last, 0.0, 0.25);
}

// One frame of adaptive quality: the loop's keys under the scene's prefix, read each frame and
// written when the loop moves (and each window's mean when it closes).
void AriRuntime::tickQuality(double frame_s) {
  const std::string p = prefix();
  const auto at = [&p](const char *k) { return ari::resolve_bind(p, k); };
  // The keys read each frame, kept resolved (bind_key); seeded while they are empty.
  if (ari::read_or_seed<double>(ari::kept_key(qualityAdaptive_, app_, at("quality.adaptive")),
                                1.0) == 0.0) {
    qualityHeld_ = true; // quality.tier and quality.scale are the keys' own until it runs again
    return;
  }
  const double fps =
      ari::read_or_seed<double>(ari::kept_key(qualityFps_, app_, at("quality.target_fps")), 30.0);
  if (!quality_)
    quality_ = std::make_unique<ari::AdaptiveQuality>();
  if (qualityHeld_) // (re)starting: from the tier the keys hold
    quality_->reset(static_cast<int>(ari::read_or<double>(app_, at("quality.tier"), 0.0)));
  quality_->set_target_ms(1000.0 / std::clamp(fps, 1.0, 1000.0));
  const long long windows = quality_->windows();
  const bool moved = quality_->tick(1000.0 * frame_s);
  if (quality_->windows() != windows)
    ari::write<double>(app_, at("quality.frame_ms"), quality_->mean_ms());
  if (moved || qualityHeld_) {
    ari::write<double>(app_, at("quality.tier"), static_cast<double>(quality_->tier()));
    ari::write<double>(app_, at("quality.scale"), quality_->scale());
  }
  qualityHeld_ = false;
}

void AriRuntime::frame(double dt_seconds) {
  FrameGuard guard(inFrame_, "frame");
  // D3: the scene's world on a worker (set_world_thread) is this frame's from here to its end:
  // the input, the pump and the scene's tick reach it, and the worker steps while it renders.
  auto *adapter = static_cast<GlSceneAdapter *>(scene_.get());
  adapter->start_world_thread(!fixedClock_);
  const std::vector<ari::world_worker::frame_lock> worlds = adapter->lock_worlds(); // OW7g: all
  adapter->start_local_user(walk_rules());
  const bool timed = !fixedClock_ && lastFrameAt_ >= 0.0; // a wall time since the last frame
  const double moveDt = frameDt(dt_seconds); // the camera's and the views' time step
  if (timed)
    tickQuality(moveDt);
  view_->processUIEvents(); // VTK interactor -> ImGui (widget input + camera nav)
  if (inputPump_)
    inputPump_(); // the host's own input, delivered this frame
  pollSystemAppearance();
  cam_->update(moveDt);
  static_cast<GlSceneAdapter *>(scene_.get())->set_tick_dt(fixedClock_ ? dt_seconds : -1.0);
  if (fixedClock_) { // the UI's frame clock (a spinner) advances by dt too
    app_rt_.runtime().set_frame_clock(fixedSeconds_);
    fixedSeconds_ += dt_seconds;
  }
  app_rt_.drain(); // queued Ariadne actions + scheduler slice + (via the adapter) scene sync/tick
  adapter->step_local_user(moveDt); // the user in the world it stepped: their keys, the camera
  views_->update(moveDt); // what each viewport widget's view leaves out, and its camera
}

// docs/roadmap/ARIADNE_THEMES.md 5.2: the system's dark or light, for `mode: system`: the page's
// prefers-color-scheme in a browser, SDL3's system theme once its video is up. Told only when
// known, so a host that tells it some other way keeps its word; the runtime does nothing until it
// changes.
void AriRuntime::pollSystemAppearance() {
  int sys = 0; // 1 dark, 2 light
#if defined(__EMSCRIPTEN__)
  sys = cvcgl_page_prefers_dark();
#elif defined(CVC_ENABLE_SDL)
  if (SDL_WasInit(SDL_INIT_VIDEO) != 0) {
    backend_.set_tells_system_mode(true);
    const SDL_SystemTheme t = SDL_GetSystemTheme();
    sys = t == SDL_SYSTEM_THEME_DARK ? 1 : (t == SDL_SYSTEM_THEME_LIGHT ? 2 : 0);
  }
#endif
  if (sys != 0)
    app_rt_.set_system_appearance(sys == 1 ? "dark" : "light");
}

const ari::world_rules *AriRuntime::walk_rules() const {
  if (localWalk_ == local_walk::never)
    return nullptr;
  if (const ari::world_rules *r = app_rt_.avatar_rules())
    return r;
  if (localWalk_ != local_walk::always)
    return nullptr;
  if (!defaultRules_)
    defaultRules_ = std::make_shared<const ari::world_rules>(ari::default_world_rules());
  return defaultRules_.get();
}

void AriRuntime::set_local_walk(local_walk walk) {
  if (walk == localWalk_)
    return;
  localWalk_ = walk;
  static_cast<GlSceneAdapter *>(scene_.get())->stop_local_user(); // made again at the next frame
}

void AriRuntime::set_local_walk_start(const cvc::physics::body_state &start) {
  static_cast<GlSceneAdapter *>(scene_.get())->local_start_ = start;
}

void AriRuntime::set_local_walk_respawn() {
  static_cast<GlSceneAdapter *>(scene_.get())->local_respawn_ = true;
}

const local_user *AriRuntime::local_walker() const {
  return static_cast<const GlSceneAdapter *>(scene_.get())->local_walker();
}

void AriRuntime::set_gamepad(SdlGamepad *pad) {
  static_cast<GlSceneAdapter *>(scene_.get())->set_gamepad(pad);
  app_rt_.runtime().post_pad(0, pad ? pad->held() : std::map<std::string, double>());
}

void AriRuntime::render() {
  FrameGuard guard(inFrame_, "render");
  view_->render(); // fires rt.render() via the overlay draw callback
}

void AriRuntime::step(double dt_seconds) {
  frame(dt_seconds);
  render();
}

bool AriRuntime::should_close() const { return app_rt_.should_close() || view_->windowClosed(); }

void AriRuntime::request_close() { app_rt_.request_close(); }

void AriRuntime::wait_idle() {
  if (inFrame_)
    throw std::logic_error("AriRuntime::wait_idle: called from inside a frame");
  app_rt_.wait_idle(); // the app's host, and the document's group's when it is isolated
}

void AriRuntime::run(double fps) {
  if (inFrame_)
    throw std::logic_error("AriRuntime::run: called from inside a frame (a host handler, verb or "
                           "function)");
  const double dt = fps > 0.0 ? 1.0 / fps : 1.0 / 120.0;
  while (!should_close())
    step(dt);
}

// ── input seam / diagnostics (forward to AppRuntime) ─────────────────────────────────────────────

void AriRuntime::post_key(bool down, const std::string &key, int mods, bool repeat) {
  app_rt_.post_key(down, key, mods, repeat);
}

void AriRuntime::post_pointer(int kind, double x, double y, double dx, double dy, int button,
                              int clicks) {
  app_rt_.post_pointer(kind, x, y, dx, dy, button, clicks);
}

void AriRuntime::post_input(const ari::InputEvent &e) { app_rt_.runtime().post_input(e); }

bool AriRuntime::post_signal(const std::string &signal, const std::string &source) {
  return app_rt_.post_signal(signal, source);
}

void AriRuntime::set_input_pump(std::function<void()> pump) { inputPump_ = std::move(pump); }
void AriRuntime::set_fixed_clock(bool fixed) { fixedClock_ = fixed; }

void AriRuntime::set_world_thread(bool on) {
  static_cast<GlSceneAdapter *>(scene_.get())->set_world_thread(on);
}

ari::AppRuntime &AriRuntime::app_runtime() { return app_rt_; }
cvc::gl::ImGuiBackend &AriRuntime::backend() { return backend_; }
SceneViews &AriRuntime::views() { return *views_; }

void AriRuntime::set_scene_extras(std::weak_ptr<const std::vector<SceneTaggedNode>> extras) {
  sceneExtras_ = std::move(extras);
}

void AriRuntime::set_world_hidden(bool hidden) {
  static_cast<GlSceneAdapter *>(scene_.get())->set_world_hidden(hidden);
}

bool AriRuntime::world_hidden() const {
  return static_cast<const GlSceneAdapter *>(scene_.get())->world_hidden();
}

const RealizedScene *AriRuntime::realized() const {
  return static_cast<const GlSceneAdapter *>(scene_.get())->realized();
}

std::vector<const RealizedScene *> AriRuntime::mounted_scenes() const {
  return static_cast<const GlSceneAdapter *>(scene_.get())->mounted_scenes();
}

ari::world_worker *AriRuntime::scene_worker(const std::string &mount, const std::string &id) const {
  return static_cast<const GlSceneAdapter *>(scene_.get())->other_worker(mount, id);
}

cvc::gl::SceneGraph *AriRuntime::focused_scene() {
  const std::string p = prefix();
  const std::string rel =
      ari::read_or<std::string>(app_, ari::resolve_bind(p, "ariadne.scene_focus"), std::string());
  if (!rel.empty())
    if (const GlSceneAdapter::MountedScene *m =
            static_cast<const GlSceneAdapter *>(scene_.get())->mounted(ari::resolve_bind(p, rel)))
      return m->sg.get();
  return &view_->scene();
}

std::vector<std::string> AriRuntime::take_warnings() { return app_rt_.take_warnings(); }
bool AriRuntime::reload_if_changed() { return app_rt_.reload_if_changed(); }
bool AriRuntime::have_yaml() { return ari::AppRuntime::have_yaml(); }

} // namespace ariadne
} // namespace gl
} // namespace cvc

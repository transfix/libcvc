// TerminalScene — see inc/cvc/gl/ariadne/TerminalScene.h. An offscreen SceneRenderer whose frames
// become the terminal backend's background image.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>            // std::getenv: CVC_ARIGL_LOD
#include <cvc/ariadne/bind.h> // sync_scene_visibility
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/LodPyramidCache.h> // a document's lod: true meshes' ladders
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/TerminalScene.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <cvc/image/image.h>

namespace cvc {
namespace gl {
namespace ariadne {

namespace ari = cvc::ariadne;

struct TerminalScene::Impl {
  ari::FtxuiBackend &backend;
  int supersample;
  // The ladders of the scene's `lod: true` meshes, before the scene so it outlives their builds.
  std::unique_ptr<LodPyramidCache> lod;
  SceneGraph scene;
  SceneRenderer view;
  CameraController camera;
  RealizedScene realized;
  bool have_scene = false;
  cvc::ariadne::SceneAdapter::CountFn count; // repeat: expressions (AppRuntime's read lane)
  std::chrono::steady_clock::time_point last_tick{};
  // A drag in progress: which button, and where the pointer was (cells).
  int drag_button = 0;
  int last_x = 0, last_y = 0;
  // Pixels of the rendered frame per cell, for turning a drag in cells into the camera's pixels.
  // Half-blocks keep the backend's nominal 8 x 16 cell (the feel of a GUI drag); pixel graphics use
  // the frame's own, so a map pan keeps the grabbed point under the pointer.
  double px_per_col = 8.0, px_per_row = 16.0;

  Impl(cvc::app &app, ari::FtxuiBackend &be, int ss, const std::string &prefix)
      : backend(be), supersample(std::max(1, ss)), scene(app, prefix),
        view(scene, 160, 96, /*offscreen=*/true, "terminal"), camera(view) {
    view.setBackground(0.09, 0.10, 0.12);
  }
};

TerminalScene::TerminalScene(cvc::app &app, ari::FtxuiBackend &backend, int supersample,
                             const std::string &state_prefix)
    : m_(new Impl(app, backend, supersample, state_prefix)) {}

TerminalScene::~TerminalScene() {
  if (m_->have_scene)
    m_->backend.set_background(""); // the image it names is about to stop updating
}

void TerminalScene::realize(const ari::Scene &scene, const std::string &prefix,
                            std::vector<std::string> *warns) {
  // Node realizers seed their state under the scene graph's prefix; a document under another one
  // would read none of it. Construct the TerminalScene with the document's prefix.
  if (warns && prefix != m_->scene.getStatePrefix())
    warns->push_back("TerminalScene: the document's state root '" + prefix +
                     "' is not the scene graph's '" + m_->scene.getStatePrefix() +
                     "', so panels bound to scene-node state will read nothing; pass the "
                     "document's prefix to the TerminalScene constructor");
  RealizeOptions options;
  options.count = [m = m_.get()](const std::string &expr) { return m->count ? m->count(expr) : 0; };
  // ARIADNE.md 5.4, Level of detail: `lod: true` meshes are ladders, their rungs picked in tick()
  // from the terminal's camera at its few pixels, as arigl's window does (CVC_ARIGL_LOD=0: whole).
  if (const char *e = std::getenv("CVC_ARIGL_LOD"); !e || std::string(e) != "0") {
    if (!m_->lod)
      m_->lod = std::make_unique<LodPyramidCache>();
    options.lod = m_->lod.get();
    options.lod_auto = false;
    options.lod_select = true;
  }
  m_->realized = realize_scene(m_->scene, scene, prefix, warns, options);
  m_->have_scene = true;
  const cvc::bounding_box bb = m_->scene.computeGraphicsBounds();
  if (!bb.isNull())
    m_->camera.frameBounds(bb.minx, bb.miny, bb.minz, bb.maxx, bb.maxy, bb.maxz);
  m_->backend.set_background(kImage);
}

void TerminalScene::set_count_fn(CountFn count) { m_->count = std::move(count); }

void TerminalScene::sync_visibility(cvc::app &app) {
  if (m_->have_scene)
    ari::sync_scene_visibility(app, m_->realized.visibility);
}

ari::SceneWorld *TerminalScene::scene_world() const {
  return m_->have_scene ? m_->realized.world.get() : nullptr;
}

void TerminalScene::tick() {
  if (!m_->have_scene)
    return;
  const auto now = std::chrono::steady_clock::now();
  const double dt = m_->last_tick == std::chrono::steady_clock::time_point{}
                        ? 0.0
                        : std::chrono::duration<double>(now - m_->last_tick).count();
  m_->last_tick = now;
  tick_scene(m_->realized, m_->view.renderer(), dt);
  m_->camera.update(dt);
  // The size the backend draws the screen from (FtxuiBackend::image_raster). Half-blocks: a cell is
  // one pixel wide and two tall (square pixels on a 1:2 cell), times the supersample factor the
  // backend's box filter folds back down. Kitty / Sixel / iTerm2: the cells' real pixels (Kitty and
  // iTerm2 capped at the backend's max_image_pixels), so no supersampling.
  using Mode = ari::FtxuiBackend::Options::ImageColor;
  const Mode mode = m_->backend.image_mode();
  const bool pixels = mode == Mode::Kitty || mode == Mode::Sixel || mode == Mode::Iterm;
  const int cols = std::max(1, m_->backend.screen_width());
  const int rows = std::max(1, m_->backend.screen_height());
  int w = 0, h = 0;
  m_->backend.image_raster(cols, rows, w, h);
  if (!pixels) {
    w *= m_->supersample;
    h *= m_->supersample;
  }
  w = std::max(2, w);
  h = std::max(2, h);
  m_->px_per_col = pixels ? double(w) / cols : 8.0;
  m_->px_per_row = pixels ? double(h) / rows : 16.0;
  if (m_->view.frameWidth() != w || m_->view.frameHeight() != h)
    m_->view.resize(w, h);
  std::vector<unsigned char> rgb = m_->view.frameRGB(); // renders; rows bottom-up
  const int fw = m_->view.frameWidth(), fh = m_->view.frameHeight();
  if (rgb.size() < static_cast<std::size_t>(fw) * fh * 3)
    return;
  const cvc::image frame(fw, fh, cvc::image::pixel_format::RGB, cvc::image::data_type::u8,
                         rgb.data());
  m_->backend.set_image(kImage, frame.flipped_vertical());
}

bool TerminalScene::handle_input(const ari::TermEvent &e) {
  if (!m_->have_scene || e.kind != ari::TermEvent::Kind::Mouse)
    return false;
  switch (e.mouse) {
  case ari::TermEvent::Mouse::Press:
    if (e.button != 1 && e.button != 2)
      return false;
    m_->drag_button = e.button;
    m_->last_x = e.x;
    m_->last_y = e.y;
    if (e.button == 2)
      m_->camera.beginPan(); // middle-drag pans, as in every other cvcGL viewer
    m_->camera.beginDrag();
    return true;
  case ari::TermEvent::Mouse::Move:
    if (!m_->drag_button)
      return false;
    m_->camera.mouseLook(static_cast<int>(std::lround((e.x - m_->last_x) * m_->px_per_col)),
                         static_cast<int>(std::lround((e.y - m_->last_y) * m_->px_per_row)));
    m_->last_x = e.x;
    m_->last_y = e.y;
    return true;
  case ari::TermEvent::Mouse::Release:
    if (!m_->drag_button)
      return false;
    m_->camera.endDrag();
    if (m_->drag_button == 2)
      m_->camera.endPan();
    m_->drag_button = 0;
    return true;
  case ari::TermEvent::Mouse::WheelUp:
  case ari::TermEvent::Mouse::WheelDown:
    m_->camera.mouseWheel(e.mouse == ari::TermEvent::Mouse::WheelUp ? 1.0 : -1.0);
    return true;
  }
  return false;
}

void TerminalScene::write_png(const std::string &path) { m_->view.writePNG(path); }

SceneGraph &TerminalScene::scene() { return m_->scene; }
SceneRenderer &TerminalScene::view() { return m_->view; }
CameraController &TerminalScene::camera() { return m_->camera; }

} // namespace ariadne
} // namespace gl
} // namespace cvc

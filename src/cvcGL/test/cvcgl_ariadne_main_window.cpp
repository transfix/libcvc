// cvcgl_ariadne_main_window — the main window behind every window (docs/roadmap/ARIADNE_SHELL.md
// 4.14, docs/ARIADNE.md §5.31), as a host draws it: AriRuntime + ImGuiBackend over an offscreen
// SceneRenderer, the document's main_window: bound to state the test writes. Checked, in the
// frame's pixels:
//   - `scene` shows the main view (a red box fills its middle);
//   - a colour fills the window, the main view's renderer stops drawing and the camera stops taking
//     the pointer, and the box is nowhere;
//   - a gradient at 90, 0 and 135 degrees runs between its colours as CSS's linear-gradient does
//     (each pixel the colour of where it falls on the gradient line, gradient_param);
//   - a picture (red left half, green right half) in each fit: fill, contain (the colour around
//     it), cover (the middle), tile (at its own size, repeated), center (its own size);
//   - a video's newest frame, from a player registered on the app;
//   - back to `scene`, the main view draws again;
//   - a window still draws over the main window.
// Skips (rc 0) where nothing rasterises, unless CVC_REQUIRE_RENDER=1.
#include "../../cvc/tests/temp_path.h"
#include "streaming_test_util.h"

#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/main_window.h>
#include <cvc/ariadne/media_player.h>
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/image/image.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vtkRenderer.h>

namespace fs = std::filesystem;
namespace ari = cvc::ariadne;
using cvcgl_test::check;

namespace {

constexpr int kWidth = 960, kHeight = 720;
constexpr double kDt = 1.0 / 30.0;

const char *kDoc = R"(meta:
  name: main window
  min_libcvc: 3.7.0

main_window:
  bind: desk.mw
  show: scene

windows:
  - window: Note
    id: note
    pos: [20, 40]
    size: [200, 90]
    children:
      - text: "a window over the main window"

scene:
  chrome: false
  background: [0.0, 0.0, 0.0]
  nodes:
    - { node: box, type: geometry, source: { box: { size: [4, 4, 4] } }, material: { color: [0.9, 0.1, 0.1] } }
)";

// The pixel at (x, y), y down (ImGui's).
const unsigned char *px(const cvcgl_test::Frame &f, int x, int ydown) {
  return f.at(x, f.h - 1 - ydown);
}

bool near(const unsigned char *p, int r, int g, int b, int tol = 14) {
  return std::abs(p[0] - r) <= tol && std::abs(p[1] - g) <= tol && std::abs(p[2] - b) <= tol;
}

std::string rgb_text(const unsigned char *p) {
  return std::to_string(p[0]) + "," + std::to_string(p[1]) + "," + std::to_string(p[2]);
}

// The box's red, anywhere outside the Note window.
long red_pixels(const cvcgl_test::Frame &f) {
  long n = 0;
  for (int y = 0; y < f.h; ++y)
    for (int x = 0; x < f.w; ++x) {
      if (x < 240 && y < 150)
        continue; // the Note window
      const unsigned char *p = px(f, x, y);
      n += p[0] > 120 && p[1] < 60 && p[2] < 60 ? 1 : 0;
    }
  return n;
}

// A player that shows one solid blue frame.
class BluePlayer : public ari::media::Player {
public:
  void play() override { state_ = ari::media::PlayerState::Playing; }
  void pause() override { state_ = ari::media::PlayerState::Paused; }
  void seek(double) override {}
  void set_muted(bool) override {}
  ari::media::PlayerState state() const override { return state_; }
  double position() const override { return 0.0; }
  double duration() const override { return 10.0; }
  std::string error() const override { return std::string(); }
  bool frame(cvc::image &out, long &gen) override {
    if (gen >= 1)
      return false;
    out = cvc::image(32, 16, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
    unsigned char *d = out.data();
    for (int i = 0; i < 32 * 16; ++i) {
      d[4 * i] = 20;
      d[4 * i + 1] = 40;
      d[4 * i + 2] = 230;
      d[4 * i + 3] = 255;
    }
    gen = 1;
    return true;
  }

private:
  ari::media::PlayerState state_ = ari::media::PlayerState::Ready;
};

// An offscreen host, as the other Ariadne view tests make one.
struct Host {
  cvc::app app;
  std::unique_ptr<cvc::gl::SceneGraph> sg;
  std::unique_ptr<cvc::gl::SceneRenderer> view;
  std::unique_ptr<cvc::gl::CameraController> cam;
  std::unique_ptr<cvc::gl::ImGuiOverlay> ui;
  explicit Host(const char *prefix) {
    app.properties("system.log_verbosity", "0");
    sg = std::make_unique<cvc::gl::SceneGraph>(app, prefix);
    sg->setDiagnosticChromeVisible(false);
    view = std::make_unique<cvc::gl::SceneRenderer>(*sg, kWidth, kHeight, true, "main");
    view->setBackground(0.0, 0.0, 0.0);
    cam = std::make_unique<cvc::gl::CameraController>(*view);
    ui = std::make_unique<cvc::gl::ImGuiOverlay>(*view);
    if (!ui->enabled())
      return;
    ui->attachCamera(*cam);
    ui->setVisible(true);
    ui->setTouchMode(false);
    ui->setUiScale(1.0f);
    ui->setToggleButtonEnabled(false);
    ui->setPanelsOpen(true);
    ui->setFixedDeltaTime(static_cast<float>(kDt));
  }
};

} // namespace

int main() {
  const bool require = std::getenv("CVC_REQUIRE_RENDER") != nullptr;
#ifndef CVC_ENABLE_IMGUI
  std::printf("SKIP: no ImGui\n");
  return require ? 1 : 0;
#else
  const cvc_test::TempPath dir("cvcgl_ariadne_main_window");
  fs::create_directories(dir);
  const fs::path doc = dir / "desk.ari";
  std::ofstream(doc) << kDoc;

  Host h("desk");
  if (!h.ui->enabled()) {
    std::printf("SKIP: no ImGui overlay\n");
    return require ? 1 : 0;
  }
  ari::media::register_player_factory(
      h.app, [](const ari::media::PlayerSource &) { return std::make_unique<BluePlayer>(); });
  cvc::gl::ariadne::AriRuntime rt(*h.view, *h.cam, *h.ui);
  for (const std::string &w : rt.load(doc.string()))
    check(false, "the document loads without warnings", w);
  cvc::state &tree = cvc::state::instance(h.app);
  const auto set = [&](const std::string &leaf, const std::string &value) {
    tree("desk.desk.mw." + leaf).value(value);
  };
  // A few frames, as a host steps them, then this frame's pixels.
  const auto frames = [&](int n) {
    for (int i = 0; i < n; ++i)
      rt.step(kDt);
    return cvcgl_test::grab(*h.view);
  };
  const int cx = kWidth / 2, cy = kHeight / 2;

  // scene: the main view, the box in its middle.
  cvcgl_test::Frame f = frames(4);
  if (cvcgl_test::litPixels(f) == 0) {
    std::printf("SKIP: nothing rasterises\n");
    return require ? 1 : 0;
  }
  check(red_pixels(f) > 5000, "scene: the main view shows the box", std::to_string(red_pixels(f)));
  check(h.view->renderer()->GetDraw() != 0, "scene: the main view's renderer draws");

  // A colour: the whole window, the main view off.
  set("show", "color");
  set("color", "0.2,0.6,0.3");
  f = frames(3);
  check(near(px(f, cx, cy), 51, 153, 77), "color: the middle is the colour",
        rgb_text(px(f, cx, cy)));
  check(near(px(f, kWidth - 3, kHeight - 3), 51, 153, 77), "color: and a corner",
        rgb_text(px(f, kWidth - 3, kHeight - 3)));
  check(red_pixels(f) == 0, "color: the box is nowhere", std::to_string(red_pixels(f)));
  check(h.view->renderer()->GetDraw() == 0, "color: the main view's renderer does not draw");
  check(!h.cam->pointerEnabled(), "color: the camera takes no pointer");
  check(!near(px(f, 60, 90), 51, 153, 77, 4), "a window draws over the main window",
        rgb_text(px(f, 60, 90)));

  // A gradient, red to blue. Each sample is the blend at the place it falls on CSS's gradient line
  // (below the menu bar, which draws over the main window's top rows).
  set("show", "gradient");
  set("gradient.colors.0", "#ff0000");
  set("gradient.colors.1", "#0000ff");
  const auto blend_at = [&](const cvcgl_test::Frame &fr, float angle, int x, int y) {
    const float t = ari::gradient_param(angle, kWidth, kHeight, x + 0.5f, y + 0.5f);
    const int r = static_cast<int>(255.0f * (1.0f - t) + 0.5f), b = 255 - r;
    return near(px(fr, x, y), r, 0, b, 6);
  };
  const auto gradient_ok = [&](const cvcgl_test::Frame &fr, float angle, std::string &where) {
    for (const auto &[x, y] : {std::pair<int, int>{1, 30},
                               {kWidth - 2, 30},
                               {1, kHeight - 2},
                               {kWidth - 2, kHeight - 2},
                               {cx, cy},
                               {250, 500},
                               {700, 200}})
      if (!blend_at(fr, angle, x, y)) {
        where = std::to_string(x) + "," + std::to_string(y) + ": " + rgb_text(px(fr, x, y));
        return false;
      }
    return true;
  };
  std::string where;
  set("gradient.angle", "90");
  f = frames(2);
  check(near(px(f, 1, cy), 255, 0, 0) && near(px(f, kWidth - 2, cy), 0, 0, 255),
        "gradient 90: red at the left, blue at the right",
        rgb_text(px(f, 1, cy)) + " / " + rgb_text(px(f, kWidth - 2, cy)));
  check(gradient_ok(f, 90.0f, where), "gradient 90: each pixel its place's blend", where);
  set("gradient.angle", "0");
  f = frames(2);
  check(near(px(f, cx, kHeight - 2), 255, 0, 0), "gradient 0: red at the bottom",
        rgb_text(px(f, cx, kHeight - 2)));
  check(gradient_ok(f, 0.0f, where), "gradient 0: each pixel its place's blend", where);
  set("gradient.angle", "135");
  f = frames(2);
  check(near(px(f, kWidth - 2, kHeight - 2), 0, 0, 255), "gradient 135: blue at the bottom right",
        rgb_text(px(f, kWidth - 2, kHeight - 2)));
  check(gradient_ok(f, 135.0f, where), "gradient 135: each pixel its place's blend", where);

  // A picture: 64 x 32, its left half red and its right half green, published by name.
  {
    cvc::image img(64, 32, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
    unsigned char *d = img.data();
    for (int y = 0; y < 32; ++y)
      for (int x = 0; x < 64; ++x) {
        unsigned char *p = d + 4 * (y * 64 + x);
        p[0] = x < 32 ? 230 : 30;
        p[1] = x < 32 ? 30 : 200;
        p[2] = 30;
        p[3] = 255;
      }
    rt.backend().set_image("wall", img);
  }
  const int red[3] = {230, 30, 30}, green[3] = {30, 200, 30}, colour[3] = {51, 153, 77};
  const auto is = [&](const cvcgl_test::Frame &fr, int x, int y, const int c[3]) {
    return near(px(fr, x, y), c[0], c[1], c[2], 24);
  };
  set("show", "image");
  set("image.src", "wall");
  set("image.fit", "fill");
  f = frames(2);
  check(is(f, kWidth / 4, cy, red) && is(f, 3 * kWidth / 4, cy, green) &&
            is(f, kWidth / 4, 400, red) && is(f, 3 * kWidth / 4, 700, green),
        "image fill: stretched over the window",
        rgb_text(px(f, kWidth / 4, cy)) + " / " + rgb_text(px(f, 3 * kWidth / 4, cy)));
  set("image.fit", "contain"); // 960 x 480, from y 120 to 600
  f = frames(2);
  check(is(f, 300, 60, colour) && is(f, 300, 660, colour),
        "image contain: the colour above and below", rgb_text(px(f, 300, 60)));
  check(is(f, 300, cy, red) && is(f, 700, cy, green), "image contain: all of it in between");
  set("image.fit", "cover"); // 1440 x 720, its middle 960 shown
  f = frames(2);
  check(is(f, 5, cy, red) && is(f, cx - 20, cy, red) && is(f, cx + 20, cy, green) &&
            is(f, kWidth - 5, cy, green) && is(f, 300, 200, red) && is(f, 700, 700, green),
        "image cover: the window filled with the picture's middle",
        rgb_text(px(f, 5, cy)) + " / " + rgb_text(px(f, kWidth - 5, cy)));
  set("image.fit", "tile");
  f = frames(2);
  check(is(f, 300, 200, colour) == false, "image tile: no colour shows");
  check(is(f, 16 + 64 * 5, 16 + 32 * 7, red) && is(f, 48 + 64 * 5, 16 + 32 * 7, green) &&
            is(f, 16 + 64 * 6, 16 + 32 * 7, red),
        "image tile: at its own size, repeated",
        rgb_text(px(f, 16 + 64 * 5, 16 + 32 * 7)) + " / " +
            rgb_text(px(f, 48 + 64 * 5, 16 + 32 * 7)));
  set("image.fit", "center"); // 448..512 x 344..376
  f = frames(2);
  check(is(f, 460, cy, red) && is(f, 500, cy, green), "image center: at its own size, centred",
        rgb_text(px(f, 460, cy)) + " / " + rgb_text(px(f, 500, cy)));
  check(is(f, 400, cy, colour) && is(f, cx, 330, colour), "image center: the colour around it");

  // A video: its newest frame, as a picture.
  set("show", "video");
  set("video.src", "file:///nowhere/sea.webm");
  set("video.fit", "fill");
  f = frames(4);
  check(near(px(f, cx, cy), 20, 40, 230, 24) && near(px(f, 700, 600), 20, 40, 230, 24),
        "video: its frame fills the window", rgb_text(px(f, cx, cy)));
  check(h.view->renderer()->GetDraw() == 0, "video: the main view's renderer does not draw");

  // Back to the scene.
  set("show", "scene");
  f = frames(3);
  check(red_pixels(f) > 5000, "scene again: the main view shows the box",
        std::to_string(red_pixels(f)));
  check(h.view->renderer()->GetDraw() != 0 && h.cam->pointerEnabled(),
        "scene again: its renderer draws and the camera takes the pointer");
  std::error_code ec;
  fs::remove_all(dir, ec);
  return cvcgl_test::finish("cvcgl_ariadne_main_window");
#endif
}

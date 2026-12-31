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
//   - a picture by URI, as the Settings page leaves one: a file URI as a browser writes it, and a
//     link on the host's network; and a video from a file's path, its player reading the file;
//   - back to `scene`, the main view draws again;
//   - a window still draws over the main window;
//   - the frame rate (the `fps` leaf, ARIADNE_SHELL.md 4.14): over the main view at its top right
//     below the menu bar, in the monospace face, reading the frame clock (fixed: 30 a second), and
//     the pointer over it is the main view's.
// Skips (rc 0) where nothing rasterises, unless CVC_REQUIRE_RENDER=1.
#include "../../cvc/tests/temp_path.h"
#include "local_http_server.h"
#include "streaming_test_util.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/main_window.h>
#include <cvc/ariadne/media.h>
#include <cvc/ariadne/media_player.h>
#include <cvc/ariadne/net_host.h>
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
#include <functional>
#include <imgui.h>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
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

bool near_rgb(const unsigned char *p, int r, int g, int b, int tol = 14) {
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

// A player that reads its source as cvcMedia's FFmpeg player does (fetch_bytes, as the widget's
// principal), and shows one orange frame once the bytes are `want`; otherwise it fails.
class FetchingPlayer : public ari::media::Player {
public:
  FetchingPlayer(ari::media::PlayerSource src, std::string want)
      : src_(std::move(src)), want_(std::move(want)) {}
  void play() override {
    if (!failed())
      state_ = ari::media::PlayerState::Playing;
  }
  void pause() override {
    if (!failed())
      state_ = ari::media::PlayerState::Paused;
  }
  void seek(double) override {}
  void set_muted(bool) override {}
  ari::media::PlayerState state() const override {
    return failed() ? ari::media::PlayerState::Failed : state_;
  }
  double position() const override { return 0.0; }
  double duration() const override { return 10.0; }
  std::string error() const override { return error_; }
  bool frame(cvc::image &out, long &gen) override {
    if (failed() || gen >= 1)
      return false;
    out = cvc::image(32, 16, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
    unsigned char *d = out.data();
    for (int i = 0; i < 32 * 16; ++i) {
      d[4 * i] = 240;
      d[4 * i + 1] = 140;
      d[4 * i + 2] = 20;
      d[4 * i + 3] = 255;
    }
    gen = 1;
    return true;
  }

private:
  bool failed() const {
    if (!fetched_) {
      fetched_ = true;
      const ari::media::FetchResult r = ari::media::fetch_bytes(
          *src_.app, src_.uri, src_.auth, src_.base, src_.scope, src_.user_link);
      if (!r.ok || r.bytes != want_)
        error_ = r.ok ? "not the video's bytes" : r.error;
    }
    return !error_.empty();
  }
  ari::media::PlayerSource src_;
  std::string want_;
  mutable bool fetched_ = false;
  mutable std::string error_;
  ari::media::PlayerState state_ = ari::media::PlayerState::Ready;
};

// A file URI as a browser or a file manager writes one: file:/// and the path with forward
// slashes (file:///C:/Users/... on Windows), a space and other bytes percent-encoded.
std::string file_uri(const fs::path &p) {
  std::string path = p.generic_string();
  if (path.empty() || path.front() != '/')
    path.insert(path.begin(), '/');
  std::string out = "file://";
  constexpr char hex[] = "0123456789ABCDEF";
  for (unsigned char c : path) {
    if (std::isalnum(c) || std::strchr("/:-._~", c) != nullptr)
      out += static_cast<char>(c);
    else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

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
  // A picture on the host's network: a link the main window's Settings page may be given.
  std::string wall_png;
  cvc_test::LocalHttpServer srv(
      [&](const cvc_test::LocalHttpServer::Request &req) -> cvc_test::LocalHttpServer::Reply {
        if (req.target == "/wall.png")
          return {200, {"Content-Type: image/png"}, wall_png};
        return {404, {}, "missing"};
      });
  cvc::gl::ariadne::AriRuntime rt(*h.view, *h.cam, *h.ui);
  {
    cvc::ariadne::NetHostConfig net;
    net.enabled = true;
    net.allow = {srv.origin()};
    check(rt.enable_net(net).empty(), "the network is on, to the test's server");
  }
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
  check(near_rgb(px(f, cx, cy), 51, 153, 77), "color: the middle is the colour",
        rgb_text(px(f, cx, cy)));
  check(near_rgb(px(f, kWidth - 3, kHeight - 3), 51, 153, 77), "color: and a corner",
        rgb_text(px(f, kWidth - 3, kHeight - 3)));
  check(red_pixels(f) == 0, "color: the box is nowhere", std::to_string(red_pixels(f)));
  check(h.view->renderer()->GetDraw() == 0, "color: the main view's renderer does not draw");
  check(!h.cam->pointerEnabled(), "color: the camera takes no pointer");
  check(!near_rgb(px(f, 60, 90), 51, 153, 77, 4), "a window draws over the main window",
        rgb_text(px(f, 60, 90)));

  // A gradient, red to blue. Each sample is the blend at the place it falls on CSS's gradient line
  // (below the menu bar, which draws over the main window's top rows).
  set("show", "gradient");
  set("gradient.colors.0", "#ff0000");
  set("gradient.colors.1", "#0000ff");
  const auto blend_at = [&](const cvcgl_test::Frame &fr, float angle, int x, int y) {
    const float t = ari::gradient_param(angle, kWidth, kHeight, x + 0.5f, y + 0.5f);
    const int r = static_cast<int>(255.0f * (1.0f - t) + 0.5f), b = 255 - r;
    return near_rgb(px(fr, x, y), r, 0, b, 6);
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
  check(near_rgb(px(f, 1, cy), 255, 0, 0) && near_rgb(px(f, kWidth - 2, cy), 0, 0, 255),
        "gradient 90: red at the left, blue at the right",
        rgb_text(px(f, 1, cy)) + " / " + rgb_text(px(f, kWidth - 2, cy)));
  check(gradient_ok(f, 90.0f, where), "gradient 90: each pixel its place's blend", where);
  set("gradient.angle", "0");
  f = frames(2);
  check(near_rgb(px(f, cx, kHeight - 2), 255, 0, 0), "gradient 0: red at the bottom",
        rgb_text(px(f, cx, kHeight - 2)));
  check(gradient_ok(f, 0.0f, where), "gradient 0: each pixel its place's blend", where);
  set("gradient.angle", "135");
  f = frames(2);
  check(near_rgb(px(f, kWidth - 2, kHeight - 2), 0, 0, 255),
        "gradient 135: blue at the bottom right", rgb_text(px(f, kWidth - 2, kHeight - 2)));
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
    return near_rgb(px(fr, x, y), c[0], c[1], c[2], 24);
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

  // A picture by URI, as the Settings page leaves one (Joe, 2026-12-08: neither showed): a file URI
  // as a browser writes it, of a file in a folder with a space in its name, then a link. Each loads
  // through the picture cache on its own thread, so frames until it is in.
  const auto frames_until = [&](const std::function<bool(const cvcgl_test::Frame &)> &pred) {
    cvcgl_test::Frame fr = frames(1);
    for (int i = 0; i < 300 && !pred(fr); ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      fr = frames(1);
    }
    return fr;
  };
  {
    const fs::path pics = dir / "My Pictures";
    fs::create_directories(pics);
    cvc::image img(64, 32, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
    unsigned char *d = img.data();
    for (int i = 0; i < 64 * 32; ++i) {
      const bool left = (i % 64) < 32;
      d[4 * i] = left ? 230 : 30;
      d[4 * i + 1] = left ? 30 : 200;
      d[4 * i + 2] = left ? 30 : 30;
      d[4 * i + 3] = 255;
    }
    cvc::write_image(h.app, img, (pics / "wall.png").string(), 95);
    std::ifstream in(pics / "wall.png", std::ios::binary);
    wall_png.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  }
  const auto halves = [&](const cvcgl_test::Frame &fr) {
    return is(fr, kWidth / 4, cy, red) && is(fr, 3 * kWidth / 4, cy, green) &&
           is(fr, kWidth / 4, 600, red) && is(fr, 3 * kWidth / 4, 600, green);
  };
  set("image.fit", "fill");
  set("image.src", "wall-gone"); // nothing: the colour, so the next picture is seen arriving
  f = frames(2);
  check(is(f, kWidth / 4, cy, colour), "image: an unknown picture leaves the colour",
        rgb_text(px(f, kWidth / 4, cy)));
  set("image.src", file_uri(dir / "My Pictures" / "wall.png"));
  f = frames_until(halves);
  check(halves(f), "image by a file URI: the file's picture over the window",
        rgb_text(px(f, kWidth / 4, cy)) + " / " + rgb_text(px(f, 3 * kWidth / 4, cy)));
  set("image.src", "wall-gone");
  f = frames(2);
  set("image.src", srv.url("/wall.png"));
  f = frames_until(halves);
  check(halves(f), "image by a link: the link's picture over the window",
        rgb_text(px(f, kWidth / 4, cy)) + " / " + rgb_text(px(f, 3 * kWidth / 4, cy)));

  // A video: its newest frame, as a picture.
  set("show", "video");
  set("video.src", "file:///nowhere/sea.webm");
  set("video.fit", "fill");
  f = frames(4);
  check(near_rgb(px(f, cx, cy), 20, 40, 230, 24) && near_rgb(px(f, 700, 600), 20, 40, 230, 24),
        "video: its frame fills the window", rgb_text(px(f, cx, cy)));
  check(h.view->renderer()->GetDraw() == 0, "video: the main view's renderer does not draw");
  // From a file's path, pasted as it is: its player reads the file.
  {
    const std::string bytes = "the video's own bytes";
    const fs::path clip = dir / "My Videos" / "sea.mp4";
    fs::create_directories(clip.parent_path());
    std::ofstream(clip, std::ios::binary) << bytes;
    ari::media::register_player_factory(h.app, [bytes](const ari::media::PlayerSource &src) {
      return std::make_unique<FetchingPlayer>(src, bytes);
    });
    set("video.src", clip.string());
    const auto orange = [&](const cvcgl_test::Frame &fr) {
      return near_rgb(px(fr, cx, cy), 240, 140, 20, 24) &&
             near_rgb(px(fr, 700, 600), 240, 140, 20, 24);
    };
    f = frames_until(orange);
    check(orange(f), "video by a file's path: its frame fills the window", rgb_text(px(f, cx, cy)));
  }

  // Back to the scene.
  set("show", "scene");
  f = frames(3);
  check(red_pixels(f) > 5000, "scene again: the main view shows the box",
        std::to_string(red_pixels(f)));
  check(h.view->renderer()->GetDraw() != 0 && h.cam->pointerEnabled(),
        "scene again: its renderer draws and the camera takes the pointer");

  // The frame rate over the main view (the `fps` leaf). The frame clock goes by frame()'s dt here,
  // so it reads 30 a second. Its text is the only bright thing in the top strip of the black scene,
  // at its right end below the menu bar, and the pointer over it is not the UI's.
  ImGui::SetCurrentContext(h.ui->imguiContext());
  ImGuiIO &io = ImGui::GetIO();
  ImFont *mono = cvc::gl::ImGuiOverlay::monoFont(io, 0);
  check(mono != nullptr, "fps: the UI has a monospace face");
  if (mono) {
    const auto adv = [&](const char *c) { return mono->CalcTextSizeA(16.0f, 1e9f, 0.0f, c).x; };
    check(adv("1") == adv("8") && adv("8") == adv(".") && adv(".") == adv("f"),
          "fps: its face is monospace",
          std::to_string(adv("1")) + " " + std::to_string(adv("8")) + " " +
              std::to_string(adv(".")));
  }
  const auto bright = [&](const cvcgl_test::Frame &fr, int x0, int y0, int x1, int y1, int *left,
                          int *right, int *top) {
    int n = 0;
    for (int y = y0; y < y1; ++y)
      for (int x = x0; x < x1; ++x) {
        const unsigned char *p = px(fr, x, y);
        if (p[0] > 150 && p[1] > 150 && p[2] > 150) {
          ++n;
          if (left)
            *left = std::min(*left, x);
          if (right)
            *right = std::max(*right, x);
          if (top)
            *top = std::min(*top, y);
        }
      }
    return n;
  };
  // The menu bar's height (0 without one), and what it shows at its right end: unchanged by this.
  const int bar = static_cast<int>(ImGui::GetMainViewport()->WorkPos.y);
  f = frames(2);
  const int on_bar = bright(f, cx, 0, kWidth, bar, nullptr, nullptr, nullptr);
  check(bright(f, cx, bar, kWidth, bar + 60, nullptr, nullptr, nullptr) == 0,
        "fps: off, nothing at the top right");
  rt.set_fixed_clock(true);
  set("fps", "1");
  f = frames(20);
  check(tree("desk.ariadne.main_window.fps").value() == "30.0",
        "fps: the mirror reads the frame clock", tree("desk.ariadne.main_window.fps").value());
  int left = kWidth, right = 0, top = kHeight;
  const int lit = bright(f, cx, bar, kWidth, bar + 60, &left, &right, &top);
  check(lit > 40, "fps: its text at the top right", std::to_string(lit));
  check(right >= kWidth - 40 && left >= kWidth - 260, "fps: at the right end",
        std::to_string(left) + ".." + std::to_string(right));
  check(bright(f, cx, 0, kWidth, bar, nullptr, nullptr, nullptr) == on_bar,
        "fps: not on the menu bar");
  check(bright(f, 260, bar, cx, bar + 60, nullptr, nullptr, nullptr) == 0,
        "fps: nothing else along the top");
  check(red_pixels(f) > 5000, "fps: the main view still draws under it");
  io.AddMousePosEvent(static_cast<float>(right - 4), static_cast<float>(top + 4));
  f = frames(2);
  check(!io.WantCaptureMouse, "fps: the pointer over it is the main view's");
  io.AddMousePosEvent(60.0f, 90.0f);
  f = frames(2);
  check(io.WantCaptureMouse, "fps: (a window takes the pointer, for contrast)");
  io.AddMousePosEvent(-1.0f, -1.0f);
  set("fps", "0");
  f = frames(2);
  check(bright(f, cx, bar, kWidth, bar + 60, nullptr, nullptr, nullptr) == 0,
        "fps: off again, gone");
  check(tree("desk.ariadne.main_window.fps").value().empty(), "fps: the mirror emptied");
  std::error_code ec;
  fs::remove_all(dir, ec);
  return cvcgl_test::finish("cvcgl_ariadne_main_window");
#endif
}

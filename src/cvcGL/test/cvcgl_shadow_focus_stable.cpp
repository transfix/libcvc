// Shadows under a moving focus hold still. SceneGraph::setShadowFocus spends the maps on a
// sphere, and a follow camera moves it every frame (cvcdbg's demo3 does: its centre ahead of the
// chase camera, its radius growing with the camera's distance). A city lit as demo3 lights Austin
// (StageLighting's key low in the west-southwest, 2.2 stage radii out, a spot; then the same key
// as the sun), a few buildings and a vehicle, a still camera looking down on them, and a focus
// that wanders over them, re-baking at every step:
//
//   A. The focus moves a fiftieth of its radius and more, frame after frame, the camera's whole
//      view well inside it: (next to) no pixel changes -- at most a thousandth of the frame, the
//      odd tap that float rounding puts in the next texel. Each re-aim used to turn and move the
//      texel grid by a fraction of a texel (a spot's axis aimed at the sphere, a parallel view
//      centred on it), so every shadow's edge jumped at every re-aim.
//   B. Its radius wobbles by a few percent, as a chase camera's distance does: the map is resized
//      at most once (its size is a step of a ladder, held a step down), and otherwise as few.
//   C. The shadows are where they were: with the focus far off the camera's centre, the ground in
//      a building's shadow reads darker than the sunlit ground beside it, as unfocused.
//
// Renders for real; skips where nothing rasterises (fatal under CVC_REQUIRE_RENDER=1).
// CVCGL_SHADOW_DUMP=<dir>: each frame as a PPM there.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/StageLighting.h>
#include <memory>
#include <string>
#include <vector>
#include <vtkRenderer.h>

using cvc::gl::GeometryNode;
using cvc::gl::SceneGraph;
using cvc::gl::SceneRenderer;

static int fails = 0;
static void chk(bool ok, const std::string &what) {
  std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok)
    ++fails;
}

// A flat n x n grid of quads over [-h, h]^2 at z = 0.
static cvc::geometry ground(double h, int n) {
  cvc::geometry g;
  for (int j = 0; j <= n; ++j)
    for (int i = 0; i <= n; ++i)
      g.points().push_back({-h + 2.0 * h * i / n, -h + 2.0 * h * j / n, 0.0});
  using I = cvc::geometry::index_t;
  for (int j = 0; j < n; ++j)
    for (int i = 0; i < n; ++i) {
      const I a = static_cast<I>(j * (n + 1) + i), b = a + 1, c = a + (n + 1), d = c + 1;
      g.tris().push_back({a, b, d});
      g.tris().push_back({a, d, c});
    }
  return g;
}

// An axis-aligned box [x0, x1] x [y0, y1] x [0, h], outward-wound.
static cvc::geometry box(double x0, double y0, double x1, double y1, double h) {
  cvc::geometry g;
  const double xs[2] = {x0, x1}, ys[2] = {y0, y1}, zs[2] = {0.0, h};
  for (int k = 0; k < 2; ++k)
    for (int j = 0; j < 2; ++j)
      for (int i = 0; i < 2; ++i)
        g.points().push_back({xs[i], ys[j], zs[k]});
  using I = cvc::geometry::index_t;
  const I f[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4},
                     {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
  for (const auto &q : f) {
    g.tris().push_back({q[0], q[1], q[2]});
    g.tris().push_back({q[0], q[2], q[3]});
  }
  return g;
}

// One lighting of the scene: `sun` the key directional, else demo3's spot. Returns false to skip.
static bool run(bool sun, bool require) {
  std::printf("%s\n", sun ? "the key as the sun (directional)" : "demo3's key (a spot)");
  cvc::app app;
  SceneGraph sg(app, "city");
  sg.setGridVisible(false); // the diagnostic grid and axes would cast over the samples
  sg.setAxisVisible(false);
  const double half = 1500.0;
  std::vector<std::shared_ptr<GeometryNode>> nodes;
  auto add = [&](const std::string &name, const cvc::geometry &geo) {
    nodes.push_back(std::dynamic_pointer_cast<GeometryNode>(sg.addGraphics(name, geo)));
  };
  add("ground", ground(half, 60));
  add("tower", box(-12.0, -6.0, 0.0, 6.0, 30.0));
  add("block", box(14.0, -30.0, 26.0, -22.0, 12.0));
  add("hall", box(-30.0, 18.0, -16.0, 26.0, 8.0));
  add("vehicle", box(8.0, -14.0, 12.6, -11.8, 2.0));
  for (auto &n : nodes)
    if (n) {
      n->setUseSingleColor(true);
      n->setColor(0.5, 0.5, 0.5); // the sunlit ground well under full brightness
      n->setAmbient(0.3);
      n->setDiffuse(0.7);
    }

  // demo3's rig: the stage the footprint, the key low in the west-southwest.
  const double az = -60.0, el = 28.0;
  cvc::gl::StageLighting rig(sg);
  rig.setStage(0.0, 0.0, 25.0, std::sqrt(2.0) * half);
  rig.applyPreset(cvc::gl::StageLighting::Preset::ThreePoint);
  rig.setKey(1.3, az, el, 62.0);
  rig.setFill(0.3);
  rig.setEnvironment(0.5);
  rig.setBack(0.0);
  rig.setWash(0.0, 0, 1.0);
  rig.setSun(sun);
  rig.apply();

  SceneRenderer view(sg, 480, 480, true);
  if (!sg.setShadowsEnabled(true)) {
    std::printf("  SKIP  no shadow passes here\n");
    return false;
  }
  sg.setShadowResolution(2048);
  sg.setShadowUpdateInterval(1);
  // Straight down from 120 m: the view spans about +-44 m around the origin.
  view.setCamera(0.0, 0.0, 120.0, 0.0, 0.0, 0.0, 0.0, 1.0, 0.0, 40.0);

  int frame = 0;
  auto shot = [&](double x, double y, double r) {
    sg.setShadowFocus(x, y, 10.0, r);
    for (int i = 0; i < 2; ++i) {
      sg.processEvents();
      view.render();
    }
    std::vector<unsigned char> px = view.frameRGB();
    if (const char *dir = std::getenv("CVCGL_SHADOW_DUMP")) {
      const int w = view.frameWidth(), h = view.frameHeight();
      char name[64];
      std::snprintf(name, sizeof name, "/%s_%02d.ppm", sun ? "sun" : "spot", frame);
      if (px.size() == static_cast<std::size_t>(w) * h * 3)
        if (std::FILE *f = std::fopen((std::string(dir) + name).c_str(), "wb")) {
          std::fprintf(f, "P6\n%d %d\n255\n", w, h);
          for (int yy = h - 1; yy >= 0; --yy) // frameRGB is bottom-up
            std::fwrite(px.data() + static_cast<std::size_t>(yy) * w * 3, 1,
                        static_cast<std::size_t>(w) * 3, f);
          std::fclose(f);
        }
    }
    ++frame;
    return px;
  };
  // Pixels whose colour moved by more than 2 levels in any channel.
  auto changed = [](const std::vector<unsigned char> &a, const std::vector<unsigned char> &b) {
    if (a.size() != b.size() || a.empty())
      return -1L;
    long n = 0;
    for (std::size_t i = 0; i + 2 < a.size(); i += 3)
      for (int c = 0; c < 3; ++c)
        if (std::abs(int(a[i + c]) - int(b[i + c])) > 2) {
          ++n;
          break;
        }
    return n;
  };
  auto luma = [&](const std::vector<unsigned char> &px, double x, double y) {
    const int w = view.frameWidth(), h = view.frameHeight();
    view.renderer()->SetWorldPoint(x, y, 0.0, 1.0);
    view.renderer()->WorldToDisplay();
    double d[3];
    view.renderer()->GetDisplayPoint(d);
    double s = 0.0;
    int n = 0;
    for (int yy = static_cast<int>(d[1]) - 1; yy <= static_cast<int>(d[1]) + 1; ++yy)
      for (int xx = static_cast<int>(d[0]) - 1; xx <= static_cast<int>(d[0]) + 1; ++xx)
        if (xx >= 0 && yy >= 0 && xx < w && yy < h &&
            px.size() == static_cast<std::size_t>(w) * h * 3) {
          const std::size_t o = (static_cast<std::size_t>(yy) * w + xx) * 3;
          s += 0.299 * px[o] + 0.587 * px[o + 1] + 0.114 * px[o + 2];
          ++n;
        }
    return n ? s / n : -1.0;
  };

  // The tower's shadow on the ground, and the sunlit ground beside it (the light travels away
  // from the key: toward -(sin az, -cos az)).
  const double kDeg = 3.14159265358979323846 / 180.0;
  const double dx = -std::sin(az * kDeg), dy = std::cos(az * kDeg);
  const double run = 30.0 / std::tan(el * kDeg);
  const double shadeX = -6.0 + 0.6 * run * dx, shadeY = 0.6 * run * dy;
  const double litX = shadeX + 14.0 * dy, litY = shadeY - 14.0 * dx;

  const double r = 100.0;
  std::vector<unsigned char> prev = shot(-12.0, -4.0, r);
  const double lit0 = luma(prev, litX, litY), shade0 = luma(prev, shadeX, shadeY);
  std::printf("  start: tower shadow %.1f  beside it %.1f\n", shade0, lit0);
  if (lit0 <= 1.0) {
    std::printf("  SKIP  nothing rasterised\n");
    return false;
  }
  chk(shade0 < 0.75 * lit0, "the tower's shadow reads on the ground under the focus");

  const long few = static_cast<long>(view.frameWidth()) * view.frameHeight() / 1000;
  // A. Steps of 2.3 m and 3.1 m (the re-bake threshold is a fiftieth of the radius, 2 m), the
  // view at most 62 + 16 m from the focus' centre: inside its unfaded nine tenths.
  long worstA = 0, totalA = 0;
  for (int k = 1; k <= 8; ++k) {
    std::vector<unsigned char> px = shot(-12.0 + 2.3 * k, -4.0 + 1.1 * k, r);
    const long n = changed(prev, px);
    std::printf("  A step %d: %ld px changed\n", k, n);
    worstA = std::max(worstA, n);
    totalA += n;
    prev = std::move(px);
  }
  chk(worstA <= few, "A: a moving focus moves no shadow (most px changed in a frame: " +
                         std::to_string(worstA) + ", all frames " + std::to_string(totalA) + ")");

  // B. Its radius wobbling between -2.5 and +4 percent around the last centre, as a chase
  // camera's distance does. The map's size is a step of a ladder 9 percent apart, so the wobble
  // may cross one step's edge: the map grows once, then holds (a step of hysteresis down).
  const double cx = -12.0 + 2.3 * 8, cy = -4.0 + 1.1 * 8;
  long worstB = 0;
  int resized = 0;
  for (double rr : {102.5, 98.0, 103.5, 100.5, 97.5, 104.0, 99.0, 103.0}) {
    std::vector<unsigned char> px = shot(cx, cy, rr);
    const long n = changed(prev, px);
    std::printf("  B radius %.1f: %ld px changed\n", rr, n);
    if (n > few)
      ++resized;
    else
      worstB = std::max(worstB, n);
    prev = std::move(px);
  }
  chk(resized <= 1, "B: a wobbling radius resizes the map at most once (frames that changed: " +
                        std::to_string(resized) +
                        " of 8; most px changed in the others: " + std::to_string(worstB) + ")");

  // C. The focus 60 m off the view's centre, the tower's shadow 40 m from the focus: the map's
  // window well off the light's axis, the shadow still where it was.
  std::vector<unsigned char> px = shot(40.0, 40.0, r);
  const double shade = luma(px, shadeX, shadeY), lit = luma(px, litX, litY);
  std::printf("  C focus off centre: tower shadow %.1f  beside it %.1f\n", shade, lit);
  chk(shade < 0.75 * lit && std::fabs(shade - shade0) < 0.06 * lit0,
      "C: with the focus off the view's centre the tower's shadow is where it was");
  sg.clearShadowFocus();
  return true;
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const bool require =
      std::getenv("CVC_REQUIRE_RENDER") && std::string(std::getenv("CVC_REQUIRE_RENDER")) == "1";
  for (bool sun : {false, true})
    if (!run(sun, require))
      return require ? 1 : 0;
  std::printf("%s\n", fails ? "FAILED" : "ok");
  return fails ? 1 : 0;
}

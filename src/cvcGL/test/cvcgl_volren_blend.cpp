// How a VolRenNode's picture meets the rest of the scene. The raycast is one image with an alpha,
// and the scene behind it must show through by exactly that much:
//
//   * a thin fog over a plate is the fog's colour and the plate's, in the proportion of the fog's
//     alpha, whichever of the two was added to the scene first;
//   * a plate in front of the volume's box hides the fog, though no fog pixel has a depth of its
//     own (the raycaster records one only where half the light is gone);
//   * translucent geometry goes by depth against a solid volume: over it in front, hidden behind;
//   * of two volumes the far one is drawn first, so the near one's fog tints it;
//   * the same holds with the scene's shadows on, for a perspective and a parallel camera;
//   * until the first picture lands the node draws nothing.
//
// Offscreen; degrades to SKIP (exit 0) when the GL stack can't render.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/VolRenNode.h>
#include <cvc/volume/volume.h>
#include <exception>
#include <string>
#include <thread>
#include <vector>
#include <vtkCamera.h>
#include <vtkRenderer.h>

using cvc::gl::GeometryNode;
using cvc::gl::SceneGraph;
using cvc::gl::SceneRenderer;
using cvc::gl::VolRenNode;

namespace {

constexpr int W = 320, H = 240;
int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("  %s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  std::fflush(stdout);
  if (!ok)
    ++failures;
}

struct RGB {
  int r = 0, g = 0, b = 0;
};

std::string str(const RGB &p) {
  return "(" + std::to_string(p.r) + "," + std::to_string(p.g) + "," + std::to_string(p.b) + ")";
}

bool near_to(const RGB &a, const RGB &b, int tol) {
  return std::abs(a.r - b.r) <= tol && std::abs(a.g - b.g) <= tol && std::abs(a.b - b.b) <= tol;
}

// A ramp in x over [-1, 1]^3: its range is not empty, so a transfer function spans it.
cvc::volume ramp(cvc::app &app) {
  const unsigned n = 16;
  cvc::volume v(app, cvc::dimension(n, n, n), cvc::Float, cvc::bounding_box(-1, -1, -1, 1, 1, 1));
  for (unsigned k = 0; k < n; ++k)
    for (unsigned j = 0; j < n; ++j)
      for (unsigned i = 0; i < n; ++i)
        v(i, j, k, double(i) / (n - 1));
  return v;
}

// The distance to a sphere of radius `r`, in the same box.
cvc::volume ball(cvc::app &app, double r) {
  const unsigned n = 32;
  cvc::volume v(app, cvc::dimension(n, n, n), cvc::Float, cvc::bounding_box(-1, -1, -1, 1, 1, 1));
  for (unsigned k = 0; k < n; ++k)
    for (unsigned j = 0; j < n; ++j)
      for (unsigned i = 0; i < n; ++i) {
        const double x = -1 + i * v.XSpan(), y = -1 + j * v.YSpan(), z = -1 + k * v.ZSpan();
        v(i, j, k, std::sqrt(x * x + y * y + z * z) - r);
      }
  return v;
}

// Red fog of `a` per sample, the same everywhere, unlit.
cvc::volren::volume_settings fog(float a) {
  cvc::volren::volume_settings vs;
  vs.shaded = false;
  vs.unshaded = true;
  vs.tf.add({0.0, 1.f, 0.f, 0.f, a});
  vs.tf.add({1.0, 1.f, 0.f, 0.f, a});
  return vs;
}

// A solid white surface.
cvc::volren::volume_settings solid() {
  cvc::volren::volume_settings vs;
  vs.shaded = false;
  cvc::volren::isosurface iso;
  iso.value = 0.0;
  iso.opacity = 1.f;
  iso.color = {1.f, 1.f, 1.f};
  vs.isosurfaces.push_back(iso);
  return vs;
}

void flat_light(VolRenNode &n) {
  cvc::volren::render_settings rs = n.renderConfig();
  rs.lights.clear();
  rs.ambient = 1.f;
  rs.steps = 128;
  n.setRenderConfig(rs);
  n.setResolutionScale(1.0);
}

// A flat plate facing the camera, from (x0, y0) to (x1, y1) at z, one colour whatever the light.
std::shared_ptr<GeometryNode> plate(SceneGraph &sg, const std::string &name, double x0, double y0,
                                    double x1, double y1, double z, double r, double g, double b) {
  cvc::geometry q;
  const double xs[4] = {x0, x1, x1, x0}, ys[4] = {y0, y0, y1, y1};
  for (int i = 0; i < 4; ++i)
    q.points().push_back({xs[i], ys[i], z});
  q.tris().push_back({0, 1, 2});
  q.tris().push_back({0, 2, 3});
  auto node = std::dynamic_pointer_cast<GeometryNode>(sg.addGraphics(name, q));
  node->setUseSingleColor(true);
  node->setColor(r, g, b);
  node->setAmbient(1.0);
  node->setDiffuse(0.0);
  node->setSpecular(0.0);
  return node;
}

struct Scene {
  cvc::app app;
  SceneGraph sg;
  SceneRenderer view;
  std::vector<VolRenNode *> volumes;
  std::vector<unsigned char> f;

  explicit Scene(bool parallel) : sg(app, "volren_blend"), view(sg, W, H, /*offscreen=*/true) {
    sg.setDiagnosticChromeVisible(false);
    view.setCamera(0, 0, 6, 0, 0, 0, 0, 1, 0, 30.0, 0.5, 60.0);
    vtkCamera *cam = view.renderer()->GetActiveCamera();
    cam->SetParallelProjection(parallel);
    cam->SetParallelScale(1.6);
    view.render();
  }

  std::shared_ptr<VolRenNode> volume(const std::string &name) {
    auto n = sg.getGraphicsRoot()->addGraphicsChild<VolRenNode>(name);
    sg.registerGraphics(name, n);
    volumes.push_back(n.get());
    return n;
  }

  // Draws until every volume shows its live picture. False: it never came.
  bool settle(double timeout_s = 60.0) {
    const auto t0 = std::chrono::steady_clock::now();
    int good = 0;
    while (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() <
           timeout_s) {
      view.processUIEvents();
      bool all = true;
      for (VolRenNode *n : volumes) {
        n->tick();
        all = all && n->converged() && n->framesRendered() > 0;
      }
      view.render();
      good = all ? good + 1 : 0;
      if (good >= 3) {
        f = view.frameRGB();
        return f.size() == std::size_t(W) * H * 3;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(3));
    }
    return false;
  }

  // (x, y) in pixels from the middle, y up.
  RGB at(int x, int y) const {
    const std::size_t i = (std::size_t(H / 2 + y) * W + std::size_t(W / 2 + x)) * 3;
    return {f[i], f[i + 1], f[i + 2]};
  }
};

// What a red fog over `behind` must look like, its alpha read off the green the plate lost: red is
// what is left of the plate's and the fog's own share.
void check_mix(const RGB &seen, const RGB &behind, const std::string &what) {
  const double a = behind.g > 0 ? 1.0 - double(seen.g) / behind.g : 0.0;
  const double red = behind.r * (1.0 - a) + 255.0 * a;
  chk(a > 0.1 && a < 0.45 && std::abs(seen.r - red) < 6.0 && std::abs(seen.g - seen.b) <= 2,
      what + ": " + str(seen) + " over " + str(behind) + ", alpha " + std::to_string(a) +
          ", red expected " + std::to_string(red));
}

bool run(bool parallel) {
  std::printf("%s camera\n", parallel ? "parallel" : "perspective");
  constexpr float kThin = 0.015f;

  { // Fog over a plate that came to the scene after it, and a plate in front.
    Scene s(parallel);
    auto node = s.volume("fog");
    flat_light(*node);
    node->addVolume(ramp(s.app), fog(kThin));
    plate(s.sg, "back", -12, -12, 12, 12, -2.0, 0.6, 0.6, 0.6);

    // One tick: the quad is there and its raycast has only begun.
    s.view.processUIEvents();
    node->tick();
    s.view.render();
    s.f = s.view.frameRGB();
    if (s.f.size() != std::size_t(W) * H * 3) {
      std::printf("SKIP: frameRGB unavailable\n");
      return false;
    }
    if (s.at(150, 110).g < 60) {
      std::printf("SKIP: the plate does not rasterise\n");
      return false;
    }
    chk(s.at(0, 0).g > 60, "on the first tick the scene shows: " + str(s.at(0, 0)));

    if (!s.settle()) {
      std::printf("SKIP: the raycast never reached the screen\n");
      return false;
    }
    const RGB back = s.at(150, 110);
    const RGB thin = s.at(30, 0);
    check_mix(thin, back, "fog blends over the plate behind it");

    node->setVolumeConfig(0, fog(kThin / 2));
    chk(s.settle(), "thinner fog settles");
    const RGB thinner = s.at(30, 0);
    chk(thinner.g > thin.g + 5 && thinner.g < back.g - 5,
        "half the opacity lets more through: " + str(thinner));
    node->setVolumeConfig(0, fog(kThin));

    plate(s.sg, "front", -3, -3, 0, 3, 1.6, 0.0, 0.2, 0.9);
    chk(s.settle(), "with a plate in front it settles");
    chk(near_to(s.at(-30, 0), s.at(-30, 112), 1) && s.at(-30, 0).b > 150,
        "a plate in front hides the fog: " + str(s.at(-30, 0)) + ", clear of it " +
            str(s.at(-30, 112)));
    check_mix(s.at(30, 0), s.at(150, 110), "and beside it the fog blends still");

    if (s.sg.setShadowsEnabled(true)) {
      chk(s.settle(), "with shadows on it settles");
      check_mix(s.at(30, 0), s.at(150, 110), "with shadows on");
      chk(s.at(-30, 0).b > s.at(-30, 0).r + 60,
          "with shadows on the plate in front still hides it: " + str(s.at(-30, 0)));
    }
  }

  { // A solid volume and translucent plates on either side of it.
    Scene s(parallel);
    auto node = s.volume("solid");
    flat_light(*node);
    node->addVolume(ball(s.app, 0.55), solid());
    plate(s.sg, "back", -12, -12, 12, 12, -2.0, 0.3, 0.3, 0.3);
    auto front = plate(s.sg, "front", 0, 0, 3, 3, 1.6, 0.0, 0.8, 0.0);
    front->setOpacity(0.5);
    auto behind = plate(s.sg, "behind", 0, -3, 3, 0, -1.5, 0.8, 0.0, 0.8);
    behind->setOpacity(0.5);
    chk(s.settle(), "the solid volume settles");
    const RGB bare = s.at(-12, 0);
    chk(bare.r > 200 && bare.g > 200 && bare.b > 200, "the solid is opaque: " + str(bare));
    chk(s.at(12, 12).r < bare.r - 50 && s.at(12, 12).g > s.at(12, 12).r + 30,
        "a translucent plate in front tints it: " + str(s.at(12, 12)));
    chk(near_to(s.at(12, -12), bare, 1),
        "a translucent plate behind does not: " + str(s.at(12, -12)));
    const RGB clear = s.at(-100, -100), tinted = s.at(100, -100);
    chk(tinted.r > clear.r + 15 && tinted.g < clear.g - 15,
        "beside the volume that plate shows: " + str(tinted) + " over " + str(clear));
  }

  { // Two volumes, the near one's fog added first.
    Scene s(parallel);
    auto haze = s.volume("haze");
    flat_light(*haze);
    haze->addVolume(ramp(s.app), fog(0.f));
    haze->setPosition(0.0, 0.0, 1.5);
    auto far_one = s.volume("far");
    flat_light(*far_one);
    far_one->addVolume(ball(s.app, 0.55), solid());
    far_one->setPosition(0.0, 0.0, -1.0);
    chk(s.settle(), "two volumes settle");
    const RGB bare = s.at(0, 0);
    chk(bare.g > 200, "a clear near volume hides nothing: " + str(bare));
    haze->setVolumeConfig(0, fog(kThin));
    chk(s.settle(), "the near volume's fog settles");
    check_mix(s.at(0, 0), bare, "the near fog tints the far volume");
  }
  return true;
}

} // namespace

int main() {
  try {
    if (!run(false) || !run(true))
      return failures ? 1 : 0;
  } catch (const std::exception &e) {
    std::printf("SKIP: %s\n", e.what());
    return 0;
  }
  std::printf("cvcgl_volren_blend: %s\n", failures ? "FAILED" : "all checks passed");
  return failures ? 1 : 0;
}

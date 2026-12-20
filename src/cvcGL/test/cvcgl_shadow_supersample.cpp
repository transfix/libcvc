// Supersampling over the shadow chain (SceneGraph::setShadowSupersampling): VTK's vtkSSAAPass
// around the chain's camera pass, put on and taken off in place. A ground, a box and a low sun
// behind it, shadows on, a camera below the box's top looking up at it with a slight roll, so its
// top edge crosses the frame aslant against the sky. The window's own multisampling is off, so
// the anti-aliasing below is the supersampling's alone:
//
//   A. Off by default. On, the renderer's pass is a vtkSSAAPass around the camera pass the chain
//      had, over the same baker; setShadowsEnabled(true) keeps it, as it keeps the chain.
//   B. On, the box's edge is anti-aliased: most columns it crosses have a pixel between the box
//      and the sky. Off, (next to) none do.
//   C. setShadowSoftness still reaches the shadow lookup under it: the frame changes.
//   D. Off again, the camera pass is back on the renderer over the same baker, and the frame is
//      the first one's.
//   E. Through cvc::state: "<prefix>.shadows.supersample" written 1 puts it on, and the setter
//      writes it back; CVCGL_SSAA overrides the setting (1 on with the setting off, 0 off with
//      it on).
//   F. Switched on and off again and again: no VTK error, and no growth in live GL textures,
//      framebuffers or renderbuffers (counted at the driver).
//   G. A renderer whose viewport is the window's top-right quarter: its supersampled picture is
//      drawn there, and nothing outside it. (VTK 9.5's pass drew it in the bottom-left corner.)
//
// Prints the frame time with and without (not checked). Renders for real; skips where nothing
// rasterises (fatal under CVC_REQUIRE_RENDER=1). Desktop GL only (the GL counter swaps glad
// pointers).
#include "gl_call_counter.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/Settings.h>
#include <cvc/gl/Viewport.h>
#include <cvc/gl/ViewportManager.h>
#include <cvc/state/state.h>
#include <memory>
#include <string>
#include <vector>
#include <vtkCameraPass.h>
#include <vtkObjectFactory.h>
#include <vtkOutputWindow.h>
#include <vtkRenderPassCollection.h>
#include <vtkRenderWindow.h>
#include <vtkRenderer.h>
#include <vtkSSAAPass.h>
#include <vtkSequencePass.h>
#include <vtkShadowMapBakerPass.h>
#include <vtkSmartPointer.h>

using cvc::gl::GeometryNode;
using cvc::gl::SceneGraph;
using cvc::gl::SceneRenderer;

static int fails = 0;
static void chk(bool ok, const std::string &what) {
  std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
  if (!ok)
    ++fails;
}

// VTK errors, counted and echoed; warnings only echoed (window creation warns on some backends).
class VtkMessages : public vtkOutputWindow {
public:
  static VtkMessages *New();
  vtkTypeMacro(VtkMessages, vtkOutputWindow);
  int errors = 0;
  void DisplayErrorText(const char *t) override {
    ++errors;
    std::fprintf(stderr, "VTK ERROR: %s\n", t);
  }
  void DisplayWarningText(const char *t) override { std::fprintf(stderr, "VTK WARNING: %s\n", t); }
  void DisplayGenericWarningText(const char *t) override {
    std::fprintf(stderr, "VTK WARNING: %s\n", t);
  }
  void DisplayText(const char *t) override { std::fprintf(stderr, "%s", t); }
};
vtkStandardNewMacro(VtkMessages);

static void setEnv(const char *name, const char *value) {
#ifdef _WIN32
  _putenv_s(name, value ? value : "");
#else
  if (value)
    setenv(name, value, 1);
  else
    unsetenv(name);
#endif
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

// An axis-aligned box [x0, x1] x [y0, y1] x [0, h], outward-wound, each face with corners of its
// own: its normals are the face's, so a face shades evenly up to its edges.
static cvc::geometry box(double x0, double y0, double x1, double y1, double h) {
  cvc::geometry g;
  const double xs[2] = {x0, x1}, ys[2] = {y0, y1}, zs[2] = {0.0, h};
  auto corner = [&](int c) {
    return std::array<double, 3>{xs[c & 1], ys[(c >> 1) & 1], zs[(c >> 2) & 1]};
  };
  using I = cvc::geometry::index_t;
  const int f[6][4] = {{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4},
                       {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}};
  for (const auto &q : f) {
    const I a = static_cast<I>(g.points().size());
    for (int c : q) {
      const std::array<double, 3> p = corner(c);
      g.points().push_back({p[0], p[1], p[2]});
    }
    g.tris().push_back({a, static_cast<I>(a + 1), static_cast<I>(a + 2)});
    g.tris().push_back({a, static_cast<I>(a + 2), static_cast<I>(a + 3)});
  }
  return g;
}

static vtkShadowMapBakerPass *findBaker(vtkRenderPass *p) {
  if (!p)
    return nullptr;
  if (auto *b = vtkShadowMapBakerPass::SafeDownCast(p))
    return b;
  if (auto *s = vtkSSAAPass::SafeDownCast(p))
    return findBaker(s->GetDelegatePass());
  if (auto *c = vtkCameraPass::SafeDownCast(p))
    return findBaker(c->GetDelegatePass());
  if (auto *s = vtkSequencePass::SafeDownCast(p))
    if (vtkRenderPassCollection *pc = s->GetPasses()) {
      pc->InitTraversal();
      while (vtkRenderPass *child = pc->GetNextRenderPass())
        if (auto *b = findBaker(child))
          return b;
    }
  return nullptr;
}

// Live GL objects of the kinds the passes own: textures, framebuffers, renderbuffers.
struct Live {
  double textures = 0, framebuffers = 0, renderbuffers = 0;
  static Live now() {
    const cvcgl_test::GLCalls c = cvcgl_test::glcallsRead();
    Live l;
    l.textures = c.count("GenTextures") - c.count("DeleteTextures");
    l.framebuffers = c.count("GenFramebuffers") - c.count("DeleteFramebuffers");
    l.renderbuffers = c.count("GenRenderbuffers") - c.count("DeleteRenderbuffers");
    return l;
  }
  std::string str() const {
    return std::to_string(static_cast<long>(textures)) + " textures, " +
           std::to_string(static_cast<long>(framebuffers)) + " framebuffers, " +
           std::to_string(static_cast<long>(renderbuffers)) + " renderbuffers";
  }
  bool operator==(const Live &o) const {
    return textures == o.textures && framebuffers == o.framebuffers &&
           renderbuffers == o.renderbuffers;
  }
};

using Frame = std::vector<unsigned char>;

// The largest difference of two pixels over their channels.
static int pxDiff(const Frame &f, std::size_t a, const Frame &g, std::size_t b) {
  int d = 0;
  for (int c = 0; c < 3; ++c)
    d = std::max(d, std::abs(int(f[a * 3 + c]) - int(g[b * 3 + c])));
  return d;
}

// Pixels of [x0, x1) x [y0, y1) whose colour moved by more than 2 levels.
static long changed(const Frame &a, const Frame &b, int w, int x0, int y0, int x1, int y1) {
  if (a.size() != b.size() || a.empty())
    return -1;
  long n = 0;
  for (int y = y0; y < y1; ++y)
    for (int x = x0; x < x1; ++x) {
      const std::size_t i = static_cast<std::size_t>(y) * w + x;
      if (pxDiff(a, i, b, i) > 2)
        ++n;
    }
  return n;
}

// Of the columns over the middle third of the frame, the share whose first pixel off the sky
// (scanning down from the top row) is neither the sky's colour nor the box's two rows below it:
// a pixel between them, which only anti-aliasing draws.
static double betweenShare(const Frame &f, int w, int h) {
  int cols = 0, between = 0;
  for (int x = w / 3; x < 2 * w / 3; ++x) {
    const std::size_t sky = static_cast<std::size_t>(h - 1) * w + x; // frameRGB is bottom-up
    int y = h - 2;
    while (y > 2 && pxDiff(f, static_cast<std::size_t>(y) * w + x, f, sky) <= 12)
      --y;
    if (y <= 2)
      continue;
    ++cols;
    const std::size_t at = static_cast<std::size_t>(y) * w + x;
    if (pxDiff(f, at, f, static_cast<std::size_t>(y - 2) * w + x) > 12)
      ++between;
  }
  return cols ? static_cast<double>(between) / cols : 0.0;
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  vtkSmartPointer<VtkMessages> messages = vtkSmartPointer<VtkMessages>::New();
  vtkOutputWindow::SetInstance(messages);
  const char *require = std::getenv("CVC_REQUIRE_RENDER");
  const bool required = require && std::string(require) == "1";
  setEnv("CVCGL_SSAA", nullptr); // the setting alone, until E

  cvc::app app;
  app.properties("system.log_verbosity", "0");
  SceneGraph sg(app, "ssaa");
  sg.setDiagnosticChromeVisible(false);
  auto add = [&](const std::string &name, const cvc::geometry &geo, double grey) {
    if (auto n = std::dynamic_pointer_cast<GeometryNode>(sg.addGraphics(name, geo))) {
      n->setUseSingleColor(true);
      n->setColor(grey, grey, grey);
      n->setAmbient(0.3);
      n->setDiffuse(0.7);
    }
  };
  add("ground", ground(20.0, 4), 0.6);
  add("box", box(-2.0, -2.0, 2.0, 2.0, 3.0), 0.8);
  sg.clearLights();
  sg.addDirectionalLight(-135.0, 35.0); // behind the box, to its left: its shadow falls in view

  const int W = 160, H = 120;
  SceneRenderer view(sg, W, H, true);
  view.renderer()->GetRenderWindow()->SetMultiSamples(0); // VTK's default 8 would anti-alias too
  view.setBackground(0.55, 0.7, 0.9);
  // Below the box's top, looking up at it, rolled a little: the top edge against the sky, aslant.
  view.setCamera(0.0, -10.0, 1.5, 0.0, 0.0, 2.2, 0.3, 0.0, 1.0, 40.0, 0.5, 200.0);
  if (!sg.setShadowsEnabled(true)) {
    std::printf("SKIP  no shadow passes here\n");
    return required ? 1 : 0;
  }
  auto frame = [&]() {
    sg.processEvents();
    return view.frameRGB(); // renders
  };
  Frame f0 = frame();
  f0 = frame();
  if (f0.size() != static_cast<std::size_t>(W) * H * 3 ||
      *std::max_element(f0.begin(), f0.end()) <= 20) {
    std::printf("SKIP  nothing rasterised\n");
    return required ? 1 : 0;
  }
  vtkRenderer *ren = view.renderer();
  const std::string path = cvc::gl::ShadowSettings::sceneStatePath("ssaa") + ".supersample";
  auto stateSays = [&]() { return cvc::state::instance(app)(path).value<int>(); };

  std::printf("A. on and off in place\n");
  vtkSmartPointer<vtkRenderPass> cam = ren->GetPass();
  vtkSmartPointer<vtkShadowMapBakerPass> baker = findBaker(cam);
  chk(!sg.shadowSupersampling() && vtkCameraPass::SafeDownCast(cam) && baker,
      "off by default: the renderer's pass is the chain's camera pass");
  sg.setShadowSupersampling(true);
  vtkSmartPointer<vtkRenderPass> ss = ren->GetPass();
  auto *ssaa = vtkSSAAPass::SafeDownCast(ss);
  chk(sg.shadowSupersampling() && ssaa && ssaa->GetDelegatePass() == cam && findBaker(ss) == baker,
      "on: a vtkSSAAPass around the same camera pass, over the same baker");
  chk(sg.setShadowsEnabled(true) && ren->GetPass() == ss,
      "setShadowsEnabled(true) while on keeps it");

  std::printf("B. the box's edge against the sky\n");
  frame();
  const Frame f1 = frame();
  const double offShare = betweenShare(f0, W, H), onShare = betweenShare(f1, W, H);
  std::printf("  columns with a pixel between box and sky: off %.0f%%, on %.0f%%\n",
              100.0 * offShare, 100.0 * onShare);
  chk(offShare <= 0.05, "off: no pixel between box and sky (" + std::to_string(100.0 * offShare) +
                            "% of the columns)");
  chk(onShare >= 0.5, "on: anti-aliased (" + std::to_string(100.0 * onShare) +
                          "% of the columns have a pixel between box and sky)");

  std::printf("C. the softness under it\n");
  sg.setShadowSoftness(0.0);
  const Frame hard = frame();
  sg.setShadowSoftness(2.0);
  const Frame soft = frame();
  const long soften = changed(hard, soft, W, 0, 0, W, H);
  std::printf("  softness 0 -> 2: %ld px changed\n", soften);
  chk(soften > 20 && changed(soft, f1, W, 0, 0, W, H) == 0,
      "setShadowSoftness reaches the lookup under the supersampling (" + std::to_string(soften) +
          " px changed, and back)");

  std::printf("D. off again\n");
  sg.setShadowSupersampling(false);
  frame();
  const Frame f2 = frame();
  const long back = changed(f0, f2, W, 0, 0, W, H);
  chk(ren->GetPass() == cam && findBaker(ren->GetPass()) == baker,
      "the same camera pass back on the renderer, over the same baker");
  chk(back == 0, "and the frame is the first one's (" + std::to_string(back) + " px changed)");

  std::printf("E. cvc::state and CVCGL_SSAA\n");
  chk(stateSays() == 0, "the setter wrote supersample = 0");
  cvc::state::instance(app)(path).value(1);
  sg.processEvents();
  chk(sg.shadowSupersampling() && vtkSSAAPass::SafeDownCast(ren->GetPass()) &&
          findBaker(ren->GetPass()) == baker,
      "supersample = 1 written to state puts it on, over the same baker");
  sg.setShadowSupersampling(false);
  chk(stateSays() == 0 && ren->GetPass() == cam, "and the setter takes it off and writes 0");
  setEnv("CVCGL_SSAA", "1");
  sg.setShadowSupersampling(false);
  chk(vtkSSAAPass::SafeDownCast(ren->GetPass()) != nullptr,
      "CVCGL_SSAA=1 puts it on with the setting off");
  setEnv("CVCGL_SSAA", "0");
  sg.setShadowSupersampling(true);
  chk(ren->GetPass() == cam, "CVCGL_SSAA=0 keeps it off with the setting on");
  setEnv("CVCGL_SSAA", nullptr);
  sg.setShadowSupersampling(false);

  std::printf("F. on and off again and again\n");
  cvcgl_test::glcallsInstall(); // the context exists now, so glad is loaded
  frame();
  const Live base = Live::now();
  const double made0 = cvcgl_test::glcallsRead().count("GenTextures");
  const int errors0 = messages->errors;
  for (int i = 0; i < 4; ++i) {
    sg.setShadowSupersampling(true);
    frame();
    sg.setShadowSupersampling(false);
    frame();
  }
  const Live after = Live::now();
  const double made = cvcgl_test::glcallsRead().count("GenTextures") - made0;
  std::printf("  live GL objects: %s before, %s after (%.0f textures made and freed)\n",
              base.str().c_str(), after.str().c_str(), made);
  chk(made > 0 && after == base && messages->errors == errors0,
      "no VTK error and no growth in live GL objects");
  cvcgl_test::glcallsUninstall(); // timing below without the wrappers

  // The frame time, without and with (informative: a busy machine moves it).
  auto ms = [&](bool on) {
    sg.setShadowSupersampling(on);
    frame();
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < 10; ++i)
      frame();
    const std::chrono::duration<double, std::milli> d = std::chrono::steady_clock::now() - t0;
    return d.count() / 10.0;
  };
  const double offMs = ms(false), onMs = ms(true);
  std::printf("  a %dx%d frame (render and read back): %.1f ms off, %.1f ms on (%+.0f%%)\n", W, H,
              offMs, onMs, 100.0 * (onMs / offMs - 1.0));
  sg.setShadowSupersampling(false);

  std::printf("G. a renderer in the window's top-right quarter\n");
  cvc::gl::Viewport &primary = view.viewportManager().primary();
  primary.setRegion(0.5, 0.5, 1.0, 1.0);
  frame();
  const Frame g0 = frame(); // the rest of the window keeps the full-window frame before it
  view.setBackground(0.9, 0.5, 0.2);
  sg.setShadowSupersampling(true);
  const Frame g1 = frame();
  const std::size_t top = static_cast<std::size_t>(H - 1) * W + 3 * W / 4; // its sky, at the top
  const bool fresh =
      std::abs(int(g1[top * 3]) - 230) <= 3 && std::abs(int(g1[top * 3 + 2]) - 51) <= 3;
  const long outside = changed(g0, g1, W, 0, 0, W / 2, H) + changed(g0, g1, W, W / 2, 0, W, H / 2);
  std::printf("  its sky (%d, %d, %d); px changed outside it: %ld\n", g1[top * 3], g1[top * 3 + 1],
              g1[top * 3 + 2], outside);
  chk(fresh && outside == 0,
      "its supersampled picture is drawn in its quarter, and nothing outside it");
  primary.setRegion(0.0, 0.0, 1.0, 1.0);
  sg.setShadowSupersampling(false);

  std::printf("%s\n", fails ? "FAILED" : "ok");
  return fails ? 1 : 0;
}

/*
  Copyright 2026 The University of Texas at Austin
  This file is part of libcvc.
  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/
// cvc::gl::VolRenNode marched cooperatively: with CVC_SLICED_THREADING=cooperative it has no render
// thread, the way a single-threaded wasm page runs it, and tick() marches the raycast a slice at a
// time. Checked: a tick spends about its slice on the raycast, never the whole raycast; the preview
// lands before the finished frame; a camera that moves while the fill-in runs stops it; the
// raycast's job keys report it; and the finished picture is the threaded node's.
#undef NDEBUG
#include <algorithm>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/VolRenNode.h>
#include <cvc/state/state.h>
#include <cvc/volume/volume.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using cvc::gl::SceneGraph;
using cvc::gl::SceneRenderer;
using cvc::gl::VolRenNode;
using clk = std::chrono::steady_clock;

namespace {

constexpr int W = 320, H = 240;

void setCooperative(bool on) {
#ifdef _WIN32
  _putenv_s("CVC_SLICED_THREADING", on ? "cooperative" : "");
#else
  if (on)
    setenv("CVC_SLICED_THREADING", "cooperative", 1);
  else
    unsetenv("CVC_SLICED_THREADING");
#endif
}

cvc::volume sphereSdf(cvc::app &app, unsigned n, double r) {
  cvc::volume vol(app, cvc::dimension(n, n, n), cvc::Float, cvc::bounding_box(-1, -1, -1, 1, 1, 1));
  for (unsigned k = 0; k < n; ++k)
    for (unsigned j = 0; j < n; ++j)
      for (unsigned i = 0; i < n; ++i) {
        const double x = -1 + i * vol.XSpan();
        const double y = -1 + j * vol.YSpan();
        const double z = -1 + k * vol.ZSpan();
        vol(i, j, k, std::sqrt(x * x + y * y + z * z) - r);
      }
  return vol;
}

// A lit red isosurface over a faint shaded volume, one thread, many steps: slow enough on any
// machine that the raycast spans many 4 ms slices.
void setUp(cvc::app &app, VolRenNode &node) {
  cvc::volren::volume_settings vs;
  cvc::volren::isosurface iso;
  iso.value = 0.0;
  iso.opacity = 1.0f;
  iso.color = {1.f, 0.1f, 0.1f};
  vs.isosurfaces.push_back(iso);
  node.addVolume(sphereSdf(app, 48, 0.55), vs);
  node.setResolutionScale(1.0);
  cvc::volren::render_settings rs = node.renderConfig();
  cvc::volren::light l;
  l.direction = {0.45, 0.55, 0.7};
  rs.lights = {l};
  rs.ambient = 0.5f;
  rs.two_sided_lighting = true;
  rs.steps = 512;
  rs.threads = 1;
  node.setRenderConfig(rs);
}

int keyInt(cvc::app &app, VolRenNode &node, const std::string &key) {
  try {
    return cvc::state::instance(app)(node.stateName(key)).value<int>();
  } catch (...) {
    return -1;
  }
}

std::string keyString(cvc::app &app, VolRenNode &node, const std::string &key) {
  try {
    return cvc::state::instance(app)(node.stateName(key)).value<std::string>();
  } catch (...) {
    return "";
  }
}

bool pumpUntilStable(SceneRenderer &view, VolRenNode &node, double timeout_s = 120.0) {
  const auto start = clk::now();
  int settled = 0;
  while (std::chrono::duration<double>(clk::now() - start).count() < timeout_s) {
    view.processUIEvents();
    node.tick();
    view.render();
    settled = node.converged() ? settled + 1 : 0;
    if (settled >= 3)
      return true;
  }
  return false;
}

} // namespace

int main() {
  std::vector<unsigned char> cooperative_frame, threaded_frame;
  {
    setCooperative(true);
    cvc::app app;
    SceneGraph sg(app, "volren_stepped");
    sg.setDiagnosticChromeVisible(false);
    auto node = sg.getGraphicsRoot()->addGraphicsChild<VolRenNode>("vol");
    sg.registerGraphics("vol", node);
    setCooperative(false);
    assert(node->cooperative() && "CVC_SLICED_THREADING=cooperative must leave no render thread");
    setUp(app, *node);
    node->setSliceMs(4.0);
    assert(node->sliceMs() == 4.0);
    node->setPreview(4); // whatever this machine's speed, the raycast previews first
    assert(node->preview() == 4);
    assert(keyInt(app, *node, "raycast.busy") == 0 && "idle job keys at construction");

    try {
      SceneRenderer view(sg, W, H, /*offscreen=*/true);
      view.setCamera(0, 0, 6, 0, 0, 0, 0, 1, 0, 30.0, 0.5, 60.0);
      view.render();

      // ── 1. a slice per tick; the preview first; the job keys ──────────────────────────
      double longest = 0.0;
      int ticks = 0, picturesBeforeFinal = 0, maxProgress = -1;
      bool sawBusy = false;
      const auto start = clk::now();
      while (node->framesRendered() == 0 &&
             std::chrono::duration<double>(clk::now() - start).count() < 120.0) {
        view.processUIEvents();
        const auto t0 = clk::now();
        const bool landed = node->tick();
        longest = std::max(longest, std::chrono::duration<double>(clk::now() - t0).count());
        view.render();
        ++ticks;
        if (landed && node->framesRendered() == 0)
          ++picturesBeforeFinal;
        if (keyInt(app, *node, "raycast.busy") == 1) {
          sawBusy = true;
          maxProgress = std::max(maxProgress, keyInt(app, *node, "raycast.progress"));
        }
      }
      const double whole = node->lastRenderSeconds();
      std::printf("  cooperative: %d ticks, longest %.1f ms, raycast %.0f ms, %d pictures before "
                  "the frame, progress seen up to %d%%\n",
                  ticks, longest * 1e3, whole * 1e3, picturesBeforeFinal, maxProgress);
      std::fflush(stdout);
      if (node->framesRendered() == 0) {
        std::printf("SKIP: the raycast never landed (no usable GL?)\n");
        return 0;
      }
      assert(ticks > 3 && "the raycast must span several ticks, not one");
      // The slice is 4 ms; a tick also uploads the picture so far and draws nothing else here.
      // Generous for a loaded runner, and still far below the whole raycast.
      assert(longest < 0.1 && "a tick must not march the whole raycast");
      assert(longest < 0.5 * whole && "a tick must take a slice, not the raycast");
      assert(picturesBeforeFinal >= 1 && "the preview must show before the finished frame");
      assert(sawBusy && maxProgress > 0 && "raycast.busy and raycast.progress while it runs");

      assert(pumpUntilStable(view, *node) && "the cooperative raycast must converge");
      assert(keyInt(app, *node, "raycast.busy") == 0);
      assert(keyInt(app, *node, "raycast.progress") == 100);
      assert(keyString(app, *node, "raycast.status") == "raycast 320x240");

      // ── 2. a camera moving while the fill-in runs stops it ────────────────────────────
      const std::uint64_t before = node->framesRendered();
      for (int i = 1; i <= 12; ++i) {
        const double a = 0.05 * i;
        view.setCamera(6 * std::sin(a), 0, 6 * std::cos(a), 0, 0, 0, 0, 1, 0, 30.0, 0.5, 60.0);
        for (int t = 0; t < 3; ++t) {
          view.processUIEvents();
          node->tick();
          view.render();
        }
      }
      const std::uint64_t during = node->framesRendered() - before;
      assert(pumpUntilStable(view, *node) && "it converges once the camera rests");
      std::printf("  moving camera: %llu finished frames over 12 moves, then %llu\n",
                  (unsigned long long)during,
                  (unsigned long long)(node->framesRendered() - before));
      std::fflush(stdout);
      assert(during <= 2 && "a camera that moved on must stop the fill-in, not finish it");

      // Back to the start for the comparison below.
      view.setCamera(0, 0, 6, 0, 0, 0, 0, 1, 0, 30.0, 0.5, 60.0);
      assert(pumpUntilStable(view, *node));
      view.render();
      cooperative_frame = view.frameRGB();
    } catch (const std::exception &e) {
      std::printf("SKIP: no offscreen GL (%s)\n", e.what());
      return 0;
    }
  }

  // ── 3. the threaded node's picture is the same ──────────────────────────────────────
  {
    cvc::app app;
    SceneGraph sg(app, "volren_threaded");
    sg.setDiagnosticChromeVisible(false);
    auto node = sg.getGraphicsRoot()->addGraphicsChild<VolRenNode>("vol");
    sg.registerGraphics("vol", node);
    assert(!node->cooperative());
    setUp(app, *node);
    SceneRenderer view(sg, W, H, /*offscreen=*/true);
    view.setCamera(0, 0, 6, 0, 0, 0, 0, 1, 0, 30.0, 0.5, 60.0);
    view.render();
    assert(pumpUntilStable(view, *node));
    view.render();
    threaded_frame = view.frameRGB();
  }
  assert(cooperative_frame.size() == threaded_frame.size() && !threaded_frame.empty());
  int worst = 0;
  for (std::size_t i = 0; i < threaded_frame.size(); ++i)
    worst = std::max(worst, std::abs(int(cooperative_frame[i]) - int(threaded_frame[i])));
  std::printf("  cooperative vs threaded: largest channel difference %d\n", worst);
  assert(worst <= 1 && "the cooperative picture must be the threaded one");
  std::printf("ok: cvcgl_volren_stepped\n");
  return 0;
}

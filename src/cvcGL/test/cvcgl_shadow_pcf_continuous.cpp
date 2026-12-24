// A receiver crossing a shadow's edge shades smoothly. FilteredShadowMapPass reads a shadow as
// the lit fraction of a 16-tap Poisson disc of Softness texels around the receiver. Each tap used
// to read its one nearest texel, so the fraction was a staircase: it held while the receiver moved
// inside a texel and jumped by a sixteenth wherever a tap crossed a texel's edge. Over a penumbra
// a few texels wide that is sixteen steps, and a moving view or a moving receiver (a vehicle
// passing under a building's shadow) resamples them frame by frame, a grain along every shadow's
// edge. Each tap now blends the four texels around it by where it falls between their centres,
// so the fraction changes continuously with the receiver's position.
//
// A long wall casts a straight-edged shadow on the ground under a sun (directional), then a
// spot, each focused on the edge (setShadowFocus: a texel about 2 r / resolution across the
// light's view). A roof (a low box that casts no shadow) moves across the edge in steps of a
// thirty-second of a texel's footprint on it, with a straight-down parallel camera following it
// so that the centre of the frame, a quarter of a texel across, is the centre of the roof. The
// shade there is read at each step:
//
//   A. The roof runs from the wall's shadow out into full light: the shadow reads.
//   B. No step moves the shade by half a tap's worth (1/32 of the range from shadow to light).
//      With one NEAREST texel a tap, about sixteen steps did, each by a sixteenth or more.
//   C. The shade only brightens on the way out (within a level of 8-bit rounding).
//
// The wall is twelve 5 m boxes end to end, not one 60 m box. Apple's software renderer (the macOS
// CI runners') leaves some of the long box's triangles out of the focused spot's map. Read back
// from its bake, one triangle of the box's top and one of its lit side held nothing at all (2,336
// and 15,376 texels), and the top's other triangle lost 537 of its 2,104; Mesa llvmpipe and
// Windows draw every texel of them. The spot's shadow then fell on the roof only from about five
// to eleven texels in, 54.8 at its darkest where Linux reads 26.0. In 5 m pieces the wall is drawn
// whole there too, and the sweep reads as it does on Linux and Windows. The lookup this test is
// about reads the same map either way.
//
// Renders for real; skips where nothing rasterises (fatal under CVC_REQUIRE_RENDER=1).
// CVCGL_SHADOW_DUMP=<dir>: the shade at every step, as text there.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <memory>
#include <string>
#include <vector>
#include <vtkCamera.h>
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

// The wall: twelve 5 m boxes end to end over y in [-30, 30], x in [-0.5, 0.5], `h` high (one 60 m
// box loses triangles on Apple's software renderer: see the top of this file).
static cvc::geometry wall(double h) {
  cvc::geometry g;
  for (int k = 0; k < 12; ++k) {
    const cvc::geometry b = box(-0.5, -30.0 + 5.0 * k, 0.5, -25.0 + 5.0 * k, h);
    const auto base = static_cast<cvc::geometry::index_t>(g.points().size());
    for (const auto &p : b.points())
      g.points().push_back(p);
    for (const auto &t : b.tris())
      g.tris().push_back({t[0] + base, t[1] + base, t[2] + base});
  }
  return g;
}

// One light: `sun` a directional key, else a spot. Returns false to skip.
static bool run(bool sun) {
  std::printf("%s\n", sun ? "a sun (directional)" : "a spot");
  cvc::app app;
  SceneGraph sg(app, "pcf");
  sg.setGridVisible(false); // the diagnostic grid and axes would cast over the samples
  sg.setAxisVisible(false);
  const double wallH = 4.0, roofH = 0.3; // the wall's top, and the roof's
  auto add = [&](const std::string &name, const cvc::geometry &geo, double grey) {
    auto n = std::dynamic_pointer_cast<GeometryNode>(sg.addGraphics(name, geo));
    if (n) {
      n->setUseSingleColor(true);
      n->setColor(grey, grey, grey);
      n->setAmbient(0.1);
      n->setDiffuse(0.9);
    }
    return n;
  };
  add("ground", ground(40.0, 8), 0.5);
  add("wall", wall(wallH), 0.5); // its shadow's edge runs along y
  auto roof = add("roof", box(-0.3, -0.3, 0.3, 0.3, roofH), 1.0);
  if (!roof) {
    std::printf("  SKIP  no geometry node\n");
    return false;
  }
  roof->setCastsShadow(false); // a receiver only: the maps never hold it

  // Where the shadow of the wall's top edge (x = 0.5, z = wallH) crosses the roof's height: the
  // edge, from shadow (x below it) to light. And how high the light stands over the roof there.
  double edge, rise;
  sg.clearLights();
  if (sun) {
    const double az = -70.0, el = 35.0, kDeg = 3.14159265358979323846 / 180.0;
    sg.addDirectionalLight(az, el);
    // The light travels away from where it hangs, (sin az, -cos az) across the ground.
    edge = 0.5 + (wallH - roofH) / std::tan(el * kDeg) * -std::sin(az * kDeg);
    rise = std::sin(el * kDeg);
  } else {
    const double s[3] = {-30.0, -10.0, 22.0};
    const double t = (s[2] - roofH) / (s[2] - wallH); // the ray through the edge, at roof height
    edge = s[0] + t * (0.5 - s[0]);
    const double y = s[1] + t * (0.0 - s[1]);
    const double run = std::hypot(edge - s[0], y - s[1]);
    rise = (s[2] - roofH) / std::hypot(run, s[2] - roofH);
    sg.addSpotLight(s[0], s[1], s[2], edge, 0.0, roofH, 30.0);
  }

  const int res = 512;
  const double r = 16.0;
  SceneRenderer view(sg, 32, 32, true);
  if (!sg.setShadowsEnabled(true)) {
    std::printf("  SKIP  no shadow passes here\n");
    return false;
  }
  sg.setShadowResolution(res);
  sg.setShadowUpdateInterval(1);
  sg.setShadowFocus(edge, 0.0, roofH, r);
  // A texel across the light's view, and its footprint across the roof (it lies along the
  // light's way over the ground, longer by 1 / sin of the light's height).
  const double texel = 2.0 * r / res / rise;
  const double step = texel / 32.0;

  vtkCamera *cam = view.renderer()->GetActiveCamera();
  auto shade = [&](double x) {
    const double pose[16] = {1, 0, 0, x, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    roof->setPoseMatrix(pose);
    view.setCamera(x, 0.0, roofH + 20.0, x, 0.0, roofH, 0.0, 1.0, 0.0, 30.0, 1.0, 100.0);
    cam->ParallelProjectionOn();
    cam->SetParallelScale(texel / 8.0); // the frame a quarter of a texel tall
    sg.processEvents();
    const std::vector<unsigned char> px = view.frameRGB(); // renders
    const int w = view.frameWidth(), h = view.frameHeight();
    if (px.size() != static_cast<std::size_t>(w) * h * 3)
      return -1.0;
    double sum = 0.0; // the four pixels around the frame's centre
    for (int yy = h / 2 - 1; yy <= h / 2; ++yy)
      for (int xx = w / 2 - 1; xx <= w / 2; ++xx) {
        const std::size_t o = (static_cast<std::size_t>(yy) * w + xx) * 3;
        sum += 0.299 * px[o] + 0.587 * px[o + 1] + 0.114 * px[o + 2];
      }
    return sum / 4.0;
  };

  // Six texels either side of the edge: past the disc (two texels), the normal offset and the
  // bias.
  const int n = 12 * 32;
  const double x0 = edge - 6.0 * texel;
  for (int i = 0; i < 3; ++i) // the first bakes
    shade(x0);
  std::vector<double> L(n + 1);
  for (int k = 0; k <= n; ++k)
    L[k] = shade(x0 + k * step);
  if (const char *dir = std::getenv("CVCGL_SHADOW_DUMP"))
    if (std::FILE *f = std::fopen(
            (std::string(dir) + (sun ? "/pcf_sun.txt" : "/pcf_spot.txt")).c_str(), "w")) {
      for (int k = 0; k <= n; ++k)
        std::fprintf(f, "%.5f %.3f\n", x0 + k * step, L[k]);
      std::fclose(f);
    }
  const double dark = L[0], light = L[n], range = light - dark;
  std::printf("  roof in the wall's shadow %.1f, in the light %.1f (a texel %.4f m on the roof, "
              "%d steps of %.5f m)\n",
              dark, light, texel, n, step);
  if (light <= 1.0) {
    std::printf("  SKIP  nothing rasterised\n");
    return false;
  }
  // Both ends of the sweep flat: it starts wholly in the shadow and ends wholly out of it.
  double endsMove = 0.0;
  for (int k = 0; k < 32; ++k)
    endsMove = std::max({endsMove, std::fabs(L[k] - dark), std::fabs(L[n - k] - light)});
  chk(range > 0.25 * light && endsMove <= 1.0,
      "A: the roof runs from the wall's shadow into full light (shadow " + std::to_string(dark) +
          ", light " + std::to_string(light) + ", the ends move at most " +
          std::to_string(endsMove) + " levels)");

  double worst = 0.0, darken = 0.0;
  int worstAt = 0, halfTaps = 0, moved = 0;
  for (int k = 0; k < n; ++k) {
    const double d = L[k + 1] - L[k];
    if (std::fabs(d) > std::fabs(worst)) {
      worst = d;
      worstAt = k;
    }
    if (range > 0.0 && std::fabs(d) >= range / 32.0)
      ++halfTaps;
    if (std::fabs(d) > 0.5)
      ++moved;
    darken = std::max(darken, -d);
  }
  const double share = range > 0.0 ? std::fabs(worst) / range : 1.0;
  std::printf("  largest step %.2f levels (%.4f of the range: %.2f of a tap) at %.4f m; steps of "
              "half a tap or more: %d; steps that moved at all: %d of %d\n",
              std::fabs(worst), share, 16.0 * share, x0 + worstAt * step, halfTaps, moved, n);
  chk(share < 1.0 / 32.0, "B: no step moves the shade by half a tap (largest " +
                              std::to_string(16.0 * share) + " of a tap; " +
                              std::to_string(halfTaps) + " steps of half a tap or more)");
  chk(darken <= 1.0, "C: the shade only brightens on the way out (most darkening " +
                         std::to_string(darken) + " levels)");
  return true;
}

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const bool require =
      std::getenv("CVC_REQUIRE_RENDER") && std::string(std::getenv("CVC_REQUIRE_RENDER")) == "1";
  for (bool sun : {true, false})
    if (!run(sun))
      return require ? 1 : 0;
  std::printf("%s\n", fails ? "FAILED" : "ok");
  return fails ? 1 : 0;
}

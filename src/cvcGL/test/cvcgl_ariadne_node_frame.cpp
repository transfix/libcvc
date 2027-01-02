// cvcgl_ariadne_node_frame: the water and the cloud_sky in a scene whose frame and units are not
// theirs (src/cvcGL/ariadne/node_frame.h, docs/ARIADNE.md's water and cloud_sky sections).
//
// The two work in metres on a flat plane, Z up. A node's transform, metres_per_unit and anchor say
// where that plane is; drawn there, they must look as they do in their own frame. So most of this
// is pairs of pictures that must match:
//   - the open sea and a deck over it, untransformed, against the same scene turned, moved and in
//     kilometres (metres_per_unit 1000), the camera and the sun taken along;
//   - the open sea with anchor: none against anchor: camera, 12 km out, and again once the anchor
//     has moved (the waves' pattern stays the plane's);
//   - a flat sea and deck against the same under an earth-sized tangent plane (a WGS 84 globe,
//     unit the equatorial radius, anchor: tangent), the camera 300 m over the sea.
// Each pair under both poly-data mappers (VTK's, and the low-memory one WebGL2 uses). Without a
// renderer that rasterises, the pictures are skipped (and said so) and the rest still runs.
//
// On Apple's software renderer (macOS CI) a frame of the sea takes seconds and the clouds do not
// draw the same twice, so the pictures there are fewer and the pairs are of the sea alone (see
// short_run). CVC_NODE_FRAME_SHORT=1 runs that set anywhere, and 0 the whole one.

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/value.h>
#include <cvc/core/app.h>
#include <cvc/gl/GeometryNode.h>
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/LowMemoryPolyDataMapper.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/VolumeNode.h>
#include <cvc/gl/ariadne/extensions.h>
#include <cvc/gl/ariadne/scene_realize.h>
#include <string>
#include <utility>
#include <vector>
#include <vtkCamera.h>
#include <vtkMatrix4x4.h>
#include <vtkOpenGLRenderWindow.h>
#include <vtkProp.h>
#include <vtkRenderer.h>

using cvc::ariadne::Scene;
using cvc::ariadne::SceneLight;
using cvc::ariadne::SceneNode;
using cvc::ariadne::Value;
using cvc::gl::GeometryNode;
using cvc::gl::GraphicsNode;
using cvc::gl::SceneGraph;
using cvc::gl::SceneRenderer;

namespace {

int fails = 0;
void chk(bool ok, const std::string &w) {
  std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", w.c_str());
  if (!ok)
    ++fails;
}

// Seconds since the first call (main's first line), printed with each scene drawn: a run that the
// clock stops then shows what was slow, or where it hung.
double elapsed() {
  static const auto start = std::chrono::steady_clock::now();
  return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

// The short set of pictures. The whole set draws the sea for some 180 frames in 32 scenes, and on
// Apple's software renderer a frame of it takes 1.4-4.5 s (cvcgl_local_user's note in
// CMakeLists.txt): the test never finished in its 900 s there. Nor does that renderer draw the deck
// the same way twice: in 24 drawings of the untransformed scene (macOS CI, 2026-12-31) the sea had
// 7360 pixels each time and the clouds 645 or 738, so a pair of the deck's pictures says nothing
// there about its frame. The short set is 46 frames in 9 scenes: the turned and moved pair under
// both mappers and the globe's under VTK's, compared by the sea alone, and the deck drawn but not
// compared. It leaves out the anchor: camera pairs and the small planet. The structure and anchor
// checks, the deck's own frame among them, always run.
bool short_run = false;

constexpr double kPi = 3.14159265358979323846;
constexpr double kA = 6378137.0;         // WGS 84's equatorial radius, m
constexpr double kB = 6356752.314245179; // ...and its polar
constexpr int kW = 160, kH = 120;

using Props = std::vector<std::pair<std::string, std::string>>;

Value scalar(const std::string &s) {
  Value v;
  v.kind = Value::Kind::Scalar;
  v.scalar = s;
  return v;
}

SceneNode node(const std::string &id, const std::string &type, const Props &props) {
  SceneNode n;
  n.id = id;
  n.type = type;
  n.props.kind = Value::Kind::Map;
  for (const auto &[k, v] : props)
    n.props.entries.emplace_back(k, scalar(v));
  return n;
}

void seq(SceneNode &n, const std::string &key, const std::vector<std::string> &items) {
  Value v;
  v.kind = Value::Kind::Sequence;
  for (const std::string &s : items)
    v.items.push_back(scalar(s));
  n.props.entries.emplace_back(key, v);
}

std::shared_ptr<GraphicsNode> part(SceneGraph &sg, const std::string &id) {
  if (auto g = sg.getGraphics(id))
    return g;
  auto root = sg.getGraphicsRoot();
  return root ? root->findChildByName(id) : nullptr;
}

std::string num(double v) {
  char b[64];
  std::snprintf(b, sizeof b, "%.17g", v);
  return b;
}

using V3 = std::array<double, 3>;
V3 add(V3 a, V3 b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
V3 mul(V3 a, double k) { return {a[0] * k, a[1] * k, a[2] * k}; }
double dot(V3 a, V3 b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
V3 cross(V3 a, V3 b) {
  return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
V3 unit(V3 a) { return mul(a, 1.0 / std::sqrt(dot(a, a))); }

// A direction toward the sun as SceneGraph's azimuth and elevation (0 toward -y, 90 toward +x).
V3 sun_of(double az, double el) {
  const double a = az * kPi / 180.0, e = el * kPi / 180.0;
  return {std::cos(e) * std::sin(a), -std::cos(e) * std::cos(a), std::sin(e)};
}
void az_el(V3 d, double &az, double &el) {
  d = unit(d);
  az = std::atan2(d[0], -d[1]) * 180.0 / kPi;
  el = std::asin(std::clamp(d[2], -1.0, 1.0)) * 180.0 / kPi;
}

struct Camera {
  V3 eye, focal, up;
  double near_, far_;
};

// A scene's picture: realized, its ticks run with the renderer for each stage's frames from its
// camera, at the fixed clock (so two scenes are at the same time), then its colour.
struct Shot {
  std::vector<unsigned char> rgb;
  std::vector<std::string> warnings;
  bool drawn = false;
};
using Stages = std::vector<std::pair<Camera, int>>;
template <class Inspect>
Shot shoot(cvc::app &app, const std::string &name, const Scene &scene, const Stages &stages,
           Inspect inspect) {
  Shot out;
  SceneGraph sg(app, name);
  SceneRenderer view(sg, kW, kH, /*offscreen=*/true, "main");
  auto realized = cvc::gl::ariadne::realize_scene(sg, scene, name, &out.warnings);
  sg.processEvents();
  view.setBackground(0.55, 0.66, 0.80);
  auto aim = [&](const Camera &c) {
    view.setCamera(c.eye[0], c.eye[1], c.eye[2], c.focal[0], c.focal[1], c.focal[2], c.up[0],
                   c.up[1], c.up[2], 50.0, c.near_, c.far_);
  };
  aim(stages.front().first);
  view.render(); // the window up: the water's cascades start on the next tick
  for (const auto &[c, frames] : stages)
    for (int k = 0; k < frames; ++k) {
      aim(c);
      for (auto &t : realized.custom_ticks)
        t(view.renderer());
      sg.processEvents();
      aim(c);
      view.render();
    }
  out.rgb = view.frameRGB();
  for (unsigned char v : out.rgb)
    if (v != out.rgb[0]) {
      out.drawn = true;
      break;
    }
  std::printf("     [%.1f s] %s drawn\n", elapsed(), name.c_str());
  inspect(sg, view);
  return out;
}

// How far two pictures are apart: the mean of |a - b| over the channels (of 255), and the share
// of pixels with a channel more than 32 apart.
struct Diff {
  double mean = 1e9, share = 1.0;
};
Diff diff(const Shot &a, const Shot &b) {
  Diff d;
  if (a.rgb.size() != b.rgb.size() || a.rgb.empty())
    return d;
  double sum = 0.0;
  std::size_t far = 0;
  for (std::size_t p = 0; p + 2 < a.rgb.size(); p += 3) {
    int worst = 0;
    for (int k = 0; k < 3; ++k) {
      const int e = std::abs(int(a.rgb[p + k]) - int(b.rgb[p + k]));
      sum += e;
      worst = std::max(worst, e);
    }
    far += worst > 32 ? 1 : 0;
  }
  d.mean = sum / double(a.rgb.size());
  d.share = double(far) / double(a.rgb.size() / 3);
  return d;
}

// What a picture holds: sea (bluer than red, darker than the sky's backdrop) and cloud (bright,
// near grey) pixels.
void census(const Shot &s, int &sea, int &cloud) {
  sea = cloud = 0;
  for (std::size_t p = 0; p + 2 < s.rgb.size(); p += 3) {
    const int r = s.rgb[p], g = s.rgb[p + 1], b = s.rgb[p + 2];
    if (b > r + 20 && r < 110)
      ++sea;
    if (r > 170 && g > 170 && b > 170 && std::abs(r - b) < 40)
      ++cloud;
  }
}

// CVC_NODE_FRAME_DUMP=<dir> writes each pair as <dir>/<n>a.ppm and <n>b.ppm, to look at.
void dump(const Shot &s, const std::string &name) {
  const char *dir = std::getenv("CVC_NODE_FRAME_DUMP");
  if (!dir || s.rgb.size() != std::size_t(kW) * kH * 3)
    return;
  if (FILE *f = std::fopen((std::string(dir) + "/" + name + ".ppm").c_str(), "wb")) {
    std::fprintf(f, "P6\n%d %d\n255\n", kW, kH);
    for (int y = kH - 1; y >= 0; --y) // frameRGB is bottom-up
      std::fwrite(&s.rgb[std::size_t(y) * kW * 3], 1, std::size_t(kW) * 3, f);
    std::fclose(f);
  }
}

// Prints how far apart a pair is, and checks it unless it is only for the log (`judged` false).
void report(const std::string &what, const Shot &a, const Shot &b, double meanMax, double shareMax,
            bool judged = true) {
  static int pair = 0;
  dump(a, std::to_string(pair) + "a");
  dump(b, std::to_string(pair) + "b");
  ++pair;
  const Diff d = diff(a, b);
  int seaA, cloudA, seaB, cloudB;
  census(a, seaA, cloudA);
  census(b, seaB, cloudB);
  std::printf("     %s: mean |a-b| %.2f, %.2f%% of pixels past 32 (sea %d/%d, cloud %d/%d)\n",
              what.c_str(), d.mean, 100.0 * d.share, seaA, seaB, cloudA, cloudB);
  if (judged)
    chk(d.mean <= meanMax && d.share <= shareMax, what + ": the two pictures match");
}

// The sea and the deck over it, in metres. `frame` adds each node's transform and frame props.
struct Frame {
  bool moved = false;
  float position[3] = {0, 0, 0}, rotation[3] = {0, 0, 0}, scale[3] = {1, 1, 1};
  Props extra;                                // metres_per_unit, anchor, ...
  std::vector<std::string> radii;             // anchor: tangent's
  double sunAz = -40.0, sunEl = 35.0;         // the scene's light
  double deckSunAz = -40.0, deckSunEl = 35.0; // the deck's props (an unturned deck's sun)
};
Scene sea_and_sky(const Frame &f, bool sky = true, double base = 300.0, double top = 450.0) {
  Scene scene;
  SceneLight sun;
  sun.id = "sun";
  sun.kind = "directional";
  sun.azimuth = float(f.sunAz);
  sun.elevation = float(f.sunEl);
  scene.lights.push_back(sun);
  scene.has_chrome = true; // no grid or bounds box
  scene.chrome_visible = false;
  auto place = [&](SceneNode &n) {
    if (f.moved) {
      n.has_transform = true;
      for (int k = 0; k < 3; ++k) {
        n.position[k] = f.position[k];
        n.rotation[k] = f.rotation[k];
        n.scale[k] = f.scale[k];
      }
    }
    for (const auto &[k, v] : f.extra)
      n.props.entries.emplace_back(k, scalar(v));
    if (!f.radii.empty())
      seq(n, "radii", f.radii);
  };
  SceneNode sea = node("sea", "water",
                       {{"wind_speed", "10"},
                        {"wind_dir", "30"},
                        {"cells", "96"},
                        {"far_cells", "80"},
                        {"foam_decay", "0"},
                        {"quality", "0"},
                        {"spray", "0"}});
  place(sea);
  scene.nodes.push_back(sea);
  if (sky) {
    SceneNode deck = node("sky", "cloud_sky",
                          {{"area", "1500"},
                           {"extent", "150"},
                           {"base", num(base)},
                           {"top", num(top)},
                           {"coverage", "0.7"},
                           {"seed", "7"},
                           {"evolve", "0"},
                           {"sun_az", num(f.deckSunAz)},
                           {"sun_el", num(f.deckSunEl)}});
    seq(deck, "receivers", {"sea"});
    place(deck);
    scene.nodes.push_back(deck);
  }
  return scene;
}

// Whether to draw the short set: as CVC_NODE_FRAME_SHORT says, or else on Apple's software
// renderer.
bool wants_short_run(cvc::app &app) {
  SceneGraph sg(app, "nfg");
  SceneRenderer view(sg, 64, 48, /*offscreen=*/true, "main");
  view.render(); // the context up, to name its renderer
  auto *gl = vtkOpenGLRenderWindow::SafeDownCast(view.renderer()->GetRenderWindow());
  const char *caps = gl ? gl->ReportCapabilities() : nullptr;
  const bool apple = caps && std::string(caps).find("Apple Software Renderer") != std::string::npos;
  const char *set = std::getenv("CVC_NODE_FRAME_SHORT");
  return set && *set ? std::string(set) != "0" : apple;
}

// Rz(z) Ry(y) Rx(x), degrees: a node's rotation (GraphicsNode::setRotation).
std::array<V3, 3> rotation(const float r[3]) {
  const double x = r[0] * kPi / 180.0, y = r[1] * kPi / 180.0, z = r[2] * kPi / 180.0;
  const double cx = std::cos(x), sx = std::sin(x), cy = std::cos(y), sy = std::sin(y),
               cz = std::cos(z), sz = std::sin(z);
  // rows of Rz Ry Rx
  return {V3{cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx},
          V3{sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx}, V3{-sy, cy * sx, cy * cx}};
}
V3 apply(const std::array<V3, 3> &m, V3 v) { return {dot(m[0], v), dot(m[1], v), dot(m[2], v)}; }

void structure(cvc::app &app) {
  std::printf("== the nodes' groups and frames ==\n");
  SceneGraph sg(app, "nfs");
  Frame f;
  Scene scene = sea_and_sky(f);
  // a water over a ground keeps no anchor; body: on the open sea is drawn alone
  SceneNode anchored = node("lake", "water", {{"ground", "nowhere"}, {"anchor", "camera"}});
  scene.nodes.push_back(anchored);
  SceneNode bodied = node("bay", "water", {{"anchor", "sideways"}});
  bodied.body.present = true;
  scene.nodes.push_back(bodied);
  std::vector<std::string> warnings;
  auto realized = cvc::gl::ariadne::realize_scene(sg, scene, "nfs", &warnings);
  for (const std::string &w : warnings)
    std::printf("     warning: %s\n", w.c_str());
  auto has = [&](const std::string &s) {
    return std::any_of(warnings.begin(), warnings.end(),
                       [&](const std::string &w) { return w.find(s) != std::string::npos; });
  };
  auto sea = sg.getGraphics("sea");
  auto seaFrame = sea ? sea->findChildByName("frame") : nullptr;
  auto near = seaFrame ? std::dynamic_pointer_cast<GeometryNode>(seaFrame->findChildByName("near"))
                       : nullptr;
  auto far = seaFrame ? std::dynamic_pointer_cast<GeometryNode>(seaFrame->findChildByName("far"))
                      : nullptr;
  chk(sea && seaFrame && near && far,
      "the open sea (no ground:) realized its near and far grids under its group's frame");
  if (far) {
    const cvc::bounding_box b = far->getBoundingBox();
    chk(std::fabs(b.minx + 6000.0) < 1e-6 && std::fabs(b.maxx - 6000.0) < 1e-6 &&
            std::fabs(b.minz) < 1e-9,
        "the open sea's far grid is `outer` (6 km) each way round its centre, at the level");
  }
  chk(!has("'sea'"), "the open sea and its deck realize without a warning");
  chk(has("water 'lake': no height field 'nowhere'"), "a missing ground: still says so");
  chk(has("water 'bay': anchor: 'sideways' is not none, camera or tangent"),
      "an unknown anchor: says so");
  chk(has("water 'bay': body: wants a ground:"), "body: on the open sea is drawn without physics");
  auto sky = sg.getGraphics("sky");
  auto skyFrame = sky ? sky->findChildByName("frame") : nullptr;
  bool volumes = skyFrame != nullptr;
  for (const char *id : {"sky_near0", "sky_near1", "sky_near2", "sky_near3"})
    volumes = volumes && std::dynamic_pointer_cast<cvc::gl::VolumeNode>(
                             skyFrame->findChildByName(id)) != nullptr;
  chk(sky && volumes && skyFrame->findChildByName("sky_far"),
      "the deck's group carries its id, its near volumes and far slices under its frame");

  // The node's transform reaches every volume, not just the first, and the per-frame placing
  // keeps it: a deck moved 10 km east puts its clouds there.
  {
    SceneGraph sg2(app, "nfm");
    SceneRenderer view(sg2, 64, 48, /*offscreen=*/true, "main");
    Frame m;
    m.moved = true;
    m.position[0] = 10000.0f;
    Scene s2 = sea_and_sky(m);
    auto r2 = cvc::gl::ariadne::realize_scene(sg2, s2, "nfm");
    sg2.processEvents();
    view.setCamera(10000, -800, 200, 10000, 0, 350, 0, 0, 1, 50, 1, 20000);
    view.render();
    for (int k = 0; k < 4; ++k)
      for (auto &t : r2.custom_ticks)
        t(view.renderer());
    int shown = 0;
    bool there = true;
    for (const char *id : {"sky_near0", "sky_near1", "sky_near2", "sky_near3"})
      if (auto v = std::dynamic_pointer_cast<cvc::gl::VolumeNode>(part(sg2, id)))
        if (v->isVisible()) {
          ++shown;
          const cvc::bounding_box b = v->getCombinedWorldBoundingBox();
          there = there && std::fabs(0.5 * (b.minx + b.maxx) - 10000.0) < 2500.0;
        }
    chk(shown > 0 && there, "a deck moved 10 km east draws its near clouds there (" +
                                std::to_string(shown) + " shown)");
  }
}

// Anchor: camera, by its numbers: the frame's origin under the camera, the pattern the plane's.
void anchors(cvc::app &app) {
  std::printf("== anchor: camera and anchor: tangent, by the numbers ==\n");
  {
    SceneGraph sg(app, "nfa");
    SceneRenderer view(sg, 64, 48, /*offscreen=*/true, "main");
    Frame f;
    f.extra = {{"anchor", "camera"}, {"anchor_step", "500"}};
    Scene scene = sea_and_sky(f, false);
    auto r = cvc::gl::ariadne::realize_scene(sg, scene, "nfa");
    sg.processEvents();
    auto frameOf = [&]() { return part(sg, "sea")->findChildByName("frame"); };
    auto near = std::dynamic_pointer_cast<GeometryNode>(part(sg, "near"));
    auto at = [&](double x, double y) {
      view.setCamera(x, y, 50, x + 100, y + 300, 0, 0, 0, 1, 50, 1, 20000);
      view.render();
      for (auto &t : r.custom_ticks)
        t(view.renderer());
      const vtkSmartPointer<vtkMatrix4x4> w = frameOf()->getWorldTransform();
      return V3{w->GetElement(0, 3), w->GetElement(1, 3), w->GetElement(2, 3)};
    };
    const V3 o1 = at(12345.6, -7890.1);
    chk(std::fabs(o1[0] - 12345.6) < 1e-6 && std::fabs(o1[1] + 7890.1) < 1e-6 && o1[2] == 0.0,
        "anchor: camera puts the frame's origin at the camera's foot");
    const V3 o2 = at(12345.6 + 400.0, -7890.1);
    chk(o2 == o1, "...and keeps it while the camera is within anchor_step (500 m)");
    const V3 o3 = at(12345.6 + 600.0, -7890.1);
    chk(std::fabs(o3[0] - 12945.6) < 1e-6, "...and moves it to the foot once past it");
    std::array<float, 3> t0{}, pz{};
    if (near && near->shaderUniform3f("uTileOff0", t0) && near->shaderUniform3f("uPatOff", pz)) {
      const double want0 = std::fmod(12945.6, 251.0), want1 = 251.0 + std::fmod(-7890.1, 251.0);
      chk(std::fabs(t0[0] - want0) < 1e-3 && std::fabs(t0[1] - want1) < 1e-3,
          "the long cascade's tile offset is the plane's coordinate there, wrapped in its 251 m");
      chk(std::fabs(pz[0] - 12945.6) < 1e-3 && std::fabs(pz[1] + 7890.1) < 1e-3,
          "the noise's offset is the plane's coordinate (wrapped only past 32 km)");
    } else {
      chk(false, "the near grid carries uTileOff0 and uPatOff (the cascades up)");
    }
  }
  {
    // A WGS 84 globe, its unit the equatorial radius: a camera 1 km over 25 N 40 E.
    SceneGraph sg(app, "nft");
    SceneRenderer view(sg, 64, 48, /*offscreen=*/true, "main");
    Frame f;
    f.extra = {{"anchor", "tangent"}, {"metres_per_unit", num(kA)}};
    f.radii = {"1", "1", num(kB / kA)};
    Scene scene = sea_and_sky(f, false);
    auto r = cvc::gl::ariadne::realize_scene(sg, scene, "nft");
    sg.processEvents();
    const double e2 = 1.0 - (kB / kA) * (kB / kA);
    auto ground = [&](double latD, double lonD, V3 &up, V3 &east) {
      const double la = latD * kPi / 180.0, lo = lonD * kPi / 180.0;
      const double N = 1.0 / std::sqrt(1.0 - e2 * std::sin(la) * std::sin(la));
      up = {std::cos(la) * std::cos(lo), std::cos(la) * std::sin(lo), std::sin(la)};
      east = {-std::sin(lo), std::cos(lo), 0.0};
      return V3{N * std::cos(la) * std::cos(lo), N * std::cos(la) * std::sin(lo),
                N * (1.0 - e2) * std::sin(la)};
    };
    V3 up, east;
    const V3 s = ground(25.0, 40.0, up, east);
    const V3 eye = add(s, mul(up, 1000.0 / kA));
    auto tick = [&](V3 e) {
      const V3 fo = add(e, mul(cross(up, east), 1000.0 / kA));
      view.setCamera(e[0], e[1], e[2], fo[0], fo[1], fo[2], up[0], up[1], up[2], 50, 1e-7, 1e-2);
      view.render();
      for (auto &t : r.custom_ticks)
        t(view.renderer());
    };
    tick(eye);
    auto frame = part(sg, "sea")->findChildByName("frame");
    const vtkSmartPointer<vtkMatrix4x4> w = frame->getWorldTransform();
    const V3 o{w->GetElement(0, 3), w->GetElement(1, 3), w->GetElement(2, 3)};
    const V3 z = unit(V3{w->GetElement(0, 2), w->GetElement(1, 2), w->GetElement(2, 2)});
    const V3 x = unit(V3{w->GetElement(0, 0), w->GetElement(1, 0), w->GetElement(2, 0)});
    std::printf("     origin off the sub-point %.3g m, up off the normal %.3g rad\n",
                std::sqrt(dot(add(o, mul(s, -1.0)), add(o, mul(s, -1.0)))) * kA,
                std::acos(std::clamp(dot(z, up), -1.0, 1.0)));
    chk(std::sqrt(dot(add(o, mul(s, -1.0)), add(o, mul(s, -1.0)))) * kA < 1e-3,
        "anchor: tangent puts the frame's origin at the camera's geodetic sub-point");
    chk(dot(z, up) > 1.0 - 1e-12 && dot(x, east) > 1.0 - 1e-12,
        "...its z up the ellipsoid's normal and its x east");
    const double metre = std::sqrt(w->GetElement(0, 0) * w->GetElement(0, 0) +
                                   w->GetElement(1, 0) * w->GetElement(1, 0) +
                                   w->GetElement(2, 0) * w->GetElement(2, 0));
    chk(std::fabs(metre * kA - 1.0) < 1e-12,
        "...and a metre of it 1 / 6378137 of the node's unit (metres_per_unit)");
    auto near = std::dynamic_pointer_cast<GeometryNode>(part(sg, "near"));
    if (!near) {
      chk(false, "the tangent sea has its near grid");
      return;
    }
    // The surface under the plane: WGS 84's curvatures there, the prime vertical's east (1 / N)
    // and the meridian's north (1 / M), and no twist.
    std::array<float, 3> bend{};
    if (near->shaderUniform3f("uBend", bend)) {
      const double s2 = std::pow(std::sin(25.0 * kPi / 180.0), 2);
      const double Nr = kA / std::sqrt(1.0 - e2 * s2),
                   Mr = kA * (1.0 - e2) / std::pow(1.0 - e2 * s2, 1.5);
      std::printf("     bend %.9g %.9g %.3g; 1/2N %.9g, 1/2M %.9g\n", bend[0], bend[1], bend[2],
                  0.5 / Nr, 0.5 / Mr);
      chk(std::fabs(bend[0] * 2.0 * Nr - 1.0) < 1e-5 &&
              std::fabs(bend[1] * 2.0 * Mr - 1.0) < 1e-5 && std::fabs(bend[2]) < 1e-12,
          "the sea lies on the ellipsoid: its curvature east is 1 / N, north 1 / M, as WGS 84's");
    } else {
      chk(false, "the near grid carries uBend");
    }
    std::array<float, 3> t0{};
    near->shaderUniform3f("uTileOff0", t0);
    // 2 km east along the parallel: one move of the anchor, the plane's x carried 2 km.
    const double dLon = 2000.0 /
                        (kA / std::sqrt(1.0 - e2 * std::pow(std::sin(25.0 * kPi / 180.0), 2)) *
                         std::cos(25.0 * kPi / 180.0)) *
                        180.0 / kPi;
    V3 up2, east2;
    const V3 s2 = ground(25.0, 40.0 + dLon, up2, east2);
    up = up2;
    east = east2;
    tick(add(s2, mul(up2, 1000.0 / kA)));
    std::array<float, 3> t1{};
    near->shaderUniform3f("uTileOff0", t1);
    const double moved = std::fmod(double(t1[0]) - double(t0[0]) + 2.0 * 251.0, 251.0);
    std::printf("     the long cascade's tile offset moved %.3f m (2000 mod 251 = %.3f)\n", moved,
                std::fmod(2000.0, 251.0));
    chk(std::fabs(moved - std::fmod(2000.0, 251.0)) < 0.05,
        "the waves' pattern is carried along the ground track as the anchor moves");
  }
}

// A small planet (a sphere of 20 km: anchor: tangent, radii 1, metres_per_unit 20000), where the
// curvature shows: from 300 m over its sea, the sea's horizon is acos(R / (R + h)) = 9.87 degrees
// below eye level, as a sphere's; and the deck's far clouds, on shells over the sphere, sink below
// eye level past sqrt(2 R (base - h)), 6 km out, which a flat deck 900 m over the camera never
// does.
void planet(cvc::app &app, const char *mapper) {
  std::printf("== a small planet (%s mapper) ==\n", mapper);
  if (short_run) {
    std::printf("     (left out of the short set)\n");
    return;
  }
  constexpr double R = 20000.0, h = 300.0;
  const V3 up{1.0, 0.0, 0.0}, north{0.0, 0.0, 1.0};
  const V3 eye = mul(up, 1.0 + h / R);
  const Camera globe{eye, add(eye, mul(north, 1000.0 / R)), up, 1.0 / R, 40000.0 / R};
  const Camera flat{{0, 0, h}, {0, 1000, h}, {0, 0, 1}, 1.0, 40000.0};
  Frame fg, ff;
  fg.extra = {{"anchor", "tangent"}, {"metres_per_unit", num(R)}};
  fg.radii = {"1"};
  // The sun high behind the camera, the same in both (on the planet: the light toward -north and
  // up, turned into the plane it is the props' azimuth 0, elevation 50).
  ff.sunAz = 0.0;
  ff.sunEl = 50.0;
  ff.deckSunAz = fg.deckSunAz = 0.0;
  ff.deckSunEl = fg.deckSunEl = 50.0;
  const V3 dW =
      add(mul(north, -std::cos(50.0 * kPi / 180.0)), mul(up, std::sin(50.0 * kPi / 180.0)));
  az_el(dW, fg.sunAz, fg.sunEl);
  // The sea alone: its horizon.
  const Shot sea = shoot(app, std::string("nfq_s_") + mapper, sea_and_sky(fg, false), {{globe, 4}},
                         [](SceneGraph &, SceneRenderer &) {});
  if (!sea.drawn) {
    std::printf("     (skipped: this build did not rasterise)\n");
    return;
  }
  auto isSea = [&](const Shot &s, int x, int yTop) {
    const std::size_t p = 3 * (std::size_t(kH - 1 - yTop) * kW + std::size_t(x));
    const int r = s.rgb[p], g = s.rgb[p + 1], b = s.rgb[p + 2];
    (void)g;
    return b > r + 20 && r < 110;
  };
  int row = -1;
  for (int y = 0; y < kH && row < 0; ++y)
    if (isSea(sea, kW / 2, y))
      row = y;
  const double f = (kH / 2) / std::tan(25.0 * kPi / 180.0); // 50 degrees of view, top to bottom
  const double want = kH / 2 + f * std::tan(std::acos(R / (R + h)));
  std::printf(
      "     the sea's horizon at row %d (a sphere's: %.1f; a flat sea's edge 6 km out: %.1f)\n",
      row, want, kH / 2 + f * (h / 6000.0));
  chk(row >= 0 && std::fabs(row - want) < 3.0,
      "the sea's horizon is the sphere's, 9.9 degrees below eye level");
  // The deck: its far clouds below eye level, over the sea's horizon: the sky's pixels the deck
  // changes there (against the same scene without it, so its shade on the sea does not count;
  // faint, as the far clouds fade out with distance).
  auto low = [&](const Shot &s, const Shot &bare) {
    int n = 0;
    if (s.rgb.size() != bare.rgb.size())
      return -1;
    for (int y = kH / 2 + 2; y < int(want) - 2; ++y)
      for (int x = 0; x < kW; ++x) {
        if (isSea(bare, x, y))
          continue;
        const std::size_t p = 3 * (std::size_t(kH - 1 - y) * kW + std::size_t(x));
        int d = 0;
        for (int k = 0; k < 3; ++k)
          d = std::max(d, std::abs(int(s.rgb[p + k]) - int(bare.rgb[p + k])));
        n += d > 12 ? 1 : 0;
      }
    return n;
  };
  Scene curved = sea_and_sky(fg, true, 1200, 1500), level = sea_and_sky(ff, true, 1200, 1500);
  for (Scene *sc : {&curved, &level})
    for (SceneNode &n : sc->nodes)
      if (n.type == "cloud_sky")
        n.props.entries.emplace_back("far_reach", scalar("8000"));
  const Shot onPlanet = shoot(app, std::string("nfq_c_") + mapper, curved, {{globe, 6}},
                              [](SceneGraph &, SceneRenderer &) {});
  const Shot onPlane = shoot(app, std::string("nfq_f_") + mapper, level, {{flat, 6}},
                             [](SceneGraph &, SceneRenderer &) {});
  const Shot planeSea = shoot(app, std::string("nfq_p_") + mapper, sea_and_sky(ff, false),
                              {{flat, 4}}, [](SceneGraph &, SceneRenderer &) {});
  dump(onPlanet, std::string("planet_") + mapper);
  const int a = low(onPlanet, sea), b = low(onPlane, planeSea);
  std::printf(
      "     cloud pixels between eye level and the horizon: %d on the planet, %d on a plane\n", a,
      b);
  chk(a > 100 && b < 10, "on the planet the far clouds sink below eye level, as on shells over it");
}

void pictures(cvc::app &app, const char *mapper) {
  std::printf("== pictures (%s mapper) ==\n", mapper);
  // The short set draws the deck under VTK's mapper alone (volumes do not go through either).
  const bool low = cvc::gl::lowMemoryMapperPolicy(app) == cvc::gl::LowMemoryMapperPolicy::Force;
  const bool deck = !(short_run && low);
  // 1. Untransformed against turned, moved and in kilometres.
  Frame a;
  const Camera ca{{0, -1200, 150}, {0, 0, 250}, {0, 0, 1}, 1.0, 20000.0};
  const Shot sa = shoot(app, std::string("nfp_a_") + mapper, sea_and_sky(a, deck), {{ca, 6}},
                        [](SceneGraph &, SceneRenderer &) {});
  if (!sa.drawn) {
    std::printf("     (skipped: this build did not rasterise)\n");
    return;
  }
  for (const std::string &w : sa.warnings)
    std::printf("     warning: %s\n", w.c_str());
  int sea, cloud;
  census(sa, sea, cloud);
  chk(sea > kW * kH / 10 && (cloud > 20 || !deck),
      std::string(deck ? "the sea and the deck both draw (" : "the sea draws (") +
          std::to_string(sea) + " sea, " + std::to_string(cloud) + " cloud pixels)");
  Frame b;
  b.moved = true;
  b.position[0] = 5000.0f;
  b.position[1] = -3000.0f;
  b.position[2] = 700.0f;
  b.rotation[0] = 25.0f;
  b.rotation[1] = -35.0f;
  b.rotation[2] = 60.0f;
  b.extra = {{"metres_per_unit", "1000"}};
  const auto R = rotation(b.rotation);
  az_el(apply(R, sun_of(a.sunAz, a.sunEl)), b.sunAz, b.sunEl);
  const V3 T{5000.0, -3000.0, 700.0};
  auto toB = [&](V3 p) { return add(T, apply(R, mul(p, 1.0 / 1000.0))); };
  const Camera cb{toB(ca.eye), toB(ca.focal), apply(R, ca.up), 1.0 / 1000.0, 20.0};
  bool rotationAgrees = false;
  const Shot sb =
      shoot(app, std::string("nfp_b_") + mapper, sea_and_sky(b, deck), {{cb, 6}},
            [&](SceneGraph &sg, SceneRenderer &) {
              auto f = part(sg, "sea")->findChildByName("frame");
              const vtkSmartPointer<vtkMatrix4x4> w = f->getWorldTransform();
              double worst = 0.0;
              for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                  worst = std::max(worst, std::fabs(w->GetElement(i, j) * 1000.0 - R[i][j]));
              rotationAgrees = worst < 1e-9;
            });
  chk(rotationAgrees, "the frame's world matrix is the node's turn and move, a metre 1/1000");
  report("turned, moved and in km against untransformed", sa, sb, 1.0, 0.005, !short_run || low);
  if (short_run && deck) {
    census(sb, sea, cloud);
    chk(sea > kW * kH / 10 && cloud > 20, "turned, moved and in km, both still draw (" +
                                              std::to_string(sea) + " sea, " +
                                              std::to_string(cloud) + " cloud pixels)");
    const Shot wa = shoot(app, std::string("nfp_as_") + mapper, sea_and_sky(a, false), {{ca, 4}},
                          [](SceneGraph &, SceneRenderer &) {});
    const Shot wb = shoot(app, std::string("nfp_bs_") + mapper, sea_and_sky(b, false), {{cb, 4}},
                          [](SceneGraph &, SceneRenderer &) {});
    report("the sea alone, turned, moved and in km against untransformed", wa, wb, 1.0, 0.005);
  }
  if (short_run && low) {
    std::printf("     (the other pairs are left out of the short set)\n");
    return;
  }

  // 2. The open sea 12 km out, then the deck over its own area: anchor none against anchor
  // camera, from where the anchor is first placed and again after the camera has gone on past
  // anchor_step (one move of the anchor: the waves and the clouds stay the plane's).
  if (short_run)
    std::printf("     (the anchor: camera pairs are left out of the short set)\n");
  for (const bool sky : {false, true}) {
    if (short_run)
      break;
    const V3 e0 = sky ? V3{300.0, -200.0, 150.0} : V3{12345.6, -7890.1, 60.0};
    const V3 look = sky ? V3{100.0, 1200.0, 120.0} : V3{300.0, 900.0, -60.0};
    auto at = [&](double dx) {
      const V3 e = add(e0, V3{dx, 0.0, 0.0});
      return Camera{e, add(e, look), {0, 0, 1}, 1.0, 20000.0};
    };
    for (const bool on : {false, true}) {
      Stages st{{at(0.0), 4}};
      if (on)
        st.push_back({at(700.0), 4});
      Frame none, cam;
      cam.extra = {{"anchor", "camera"}};
      const std::string tag = std::string(mapper) + (sky ? "s" : "w") + (on ? "1" : "0");
      Shot s0 = shoot(app, "nfp_n_" + tag, sea_and_sky(none, sky), st,
                      [](SceneGraph &, SceneRenderer &) {});
      Shot s1 = shoot(app, "nfp_c_" + tag, sea_and_sky(cam, sky), st,
                      [](SceneGraph &, SceneRenderer &) {});
      report(std::string(sky ? "the deck over its area" : "the open sea 12 km out") +
                 ", anchor: none against camera" + (on ? " (the anchor moved 700 m)" : ""),
             s0, s1, 1.0, 0.005);
    }
  }

  // 3. A WGS 84 globe (unit the equatorial radius, anchor: tangent) against the flat sea and
  // deck, the camera 300 m over 25 N 40 E looking north-east and a little up under the deck.
  {
    const double e2 = 1.0 - (kB / kA) * (kB / kA);
    const double la = 25.0 * kPi / 180.0, lo = 40.0 * kPi / 180.0;
    const double N = 1.0 / std::sqrt(1.0 - e2 * std::sin(la) * std::sin(la));
    const V3 up{std::cos(la) * std::cos(lo), std::cos(la) * std::sin(lo), std::sin(la)};
    const V3 east{-std::sin(lo), std::cos(lo), 0.0};
    const V3 north = cross(up, east);
    const V3 s{N * std::cos(la) * std::cos(lo), N * std::cos(la) * std::sin(lo),
               N * (1.0 - e2) * std::sin(la)};
    const V3 fwdL = unit(V3{0.45, 0.85, 0.12}); // east, north, up
    auto toG = [&](V3 l) {
      return add(s, mul(add(add(mul(east, l[0]), mul(north, l[1])), mul(up, l[2])), 1.0 / kA));
    };
    const V3 eyeL{0.0, 0.0, 300.0};
    const Camera flat{eyeL, add(eyeL, mul(fwdL, 1000.0)), {0, 0, 1}, 1.0, 40000.0};
    const Camera globe{toG(eyeL), toG(add(eyeL, mul(fwdL, 1000.0))), up, 1.0 / kA, 40000.0 / kA};
    // The sun: one world direction; the flat scene's is it in the plane's east, north and up.
    Frame fg, ff;
    fg.sunAz = 150.0;
    fg.sunEl = 40.0;
    const V3 dW = sun_of(fg.sunAz, fg.sunEl);
    az_el(V3{dot(dW, east), dot(dW, north), dot(dW, up)}, ff.sunAz, ff.sunEl);
    ff.deckSunAz = fg.deckSunAz = ff.sunAz; // (the globe's deck takes the light, turned)
    ff.deckSunEl = fg.deckSunEl = ff.sunEl;
    fg.extra = {{"anchor", "tangent"}, {"metres_per_unit", num(kA)}};
    fg.radii = {"1", "1", num(kB / kA)};
    // (The short set's pair is of the sea alone; its deck is drawn on the globe only.)
    const Shot sf =
        shoot(app, std::string("nfp_f_") + mapper, sea_and_sky(ff, !short_run, 1200, 1500),
              {{flat, short_run ? 4 : 6}}, [](SceneGraph &, SceneRenderer &) {});
    const Shot sg = shoot(app, std::string("nfp_g_") + mapper, sea_and_sky(fg, true, 1200, 1500),
                          {{globe, 6}}, [](SceneGraph &, SceneRenderer &) {});
    for (const std::string &w : sg.warnings)
      std::printf("     warning: %s\n", w.c_str());
    int seaG, cloudG;
    census(sg, seaG, cloudG);
    chk(seaG > kW * kH / 10 && cloudG > 20, "a globe's tangent plane draws the sea and the deck (" +
                                                std::to_string(seaG) + " sea, " +
                                                std::to_string(cloudG) + " cloud pixels)");
    if (short_run) {
      const Shot wg = shoot(app, std::string("nfp_gs_") + mapper, sea_and_sky(fg, false),
                            {{globe, 4}}, [](SceneGraph &, SceneRenderer &) {});
      // 0.11 when right (GPU and llvmpipe), 1.14 with the node's unit 10% off.
      report("the sea alone, a WGS 84 tangent plane against the flat sea", sf, wg, 0.5, 0.005);
    } else {
      report("a WGS 84 tangent plane against the flat sea and deck", sf, sg, 1.5, 0.01);
    }
  }
}

} // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0); // each line out before a timeout's kill
  elapsed();
  cvc::app app;
  app.properties("system.log_verbosity", "0");
  cvc::gl::ariadne::register_cvcgl_extensions(app);
  short_run = wants_short_run(app);
  std::printf("the %s set of pictures\n", short_run ? "short" : "whole");
  structure(app);
  anchors(app);
  cvc::gl::setLowMemoryMapperPolicy(app, cvc::gl::LowMemoryMapperPolicy::Off);
  pictures(app, "VTK's");
  planet(app, "VTK's");
  cvc::gl::setLowMemoryMapperPolicy(app, cvc::gl::LowMemoryMapperPolicy::Force);
  pictures(app, "the low-memory");
  planet(app, "the low-memory");
  std::printf("\n%s (%d failure%s)\n", fails ? "FAILED" : "PASSED", fails, fails == 1 ? "" : "s");
  return fails ? 1 : 0;
}

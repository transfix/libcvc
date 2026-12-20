// Restyling volumes in views (ARIADNE_SHELL.md 4.4 and SH5, docs/ARIADNE.md 5.18): a viewport
// `override:` entry's transfer_function, color and opacity on the three volume kinds, run as a host
// runs a document (AriRuntime + ImGuiBackend over an offscreen SceneRenderer).
//
// The scene is one ball volume three ways, side by side: a `type: volume` node (VTK's GPU
// raycaster), a `volslice` node and a `volren` node, each with a grayscale transfer function. Four
// views follow the main camera: one with another preset (hot), one in one colour, one at half the
// opacity, and one plain; a fifth binds the GPU volume's transfer function to a state key. Checked:
//   - each kind in each restyled view: the GPU volume's stand-in carries the look (its colour
//     points in one colour, its opacity points halved, the preset's colours), the volslice node
//     draws slices of its own, and every view raycasts the volren node; the pixels of each third of
//     a restyled view (one node each) against the plain view: hot is red, the colour is cyan, half
//     the opacity is darker;
//   - the main view is unchanged: its pixels outside the windows are those of the same document
//     without the overrides, and the nodes keep their own transfer functions;
//   - a `type: volume` node restyled in several views uploads its volume once (with cvcpkg's VTK
//     9.5.0+cvc.8, vtkGPUVolumeRayCastMapper::TransferFunctionsPerProperty: the node's one mapper
//     draws every stand-in); with an older VTK each restyled view has a mapper of its own;
//   - transfer_function: { bind: <key> } follows the model string at that key, frame by frame;
//   - a volslice node's sample shader that reads volsliceEye / volsliceView is lit by the view's
//     own camera in a view from another camera: its pixels are those the main view draws from
//     that camera, not the main camera's.
// Skips (rc 0) where nothing rasterises, unless CVC_REQUIRE_RENDER=1.
#include "../../cvc/tests/temp_path.h"
#include "streaming_test_util.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/bind.h> // resolve_bind
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/Viewport.h>
#include <cvc/gl/ViewportManager.h>
#include <cvc/gl/VolRenNode.h>
#include <cvc/gl/VolSliceNode.h>
#include <cvc/gl/VolumeNode.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/gl/ariadne/scene_views.h>
#include <cvc/state/state.h>
#include <cvc/tf/model.h>
#include <cvc/volume/volume.h>
#include <cvc/volume/volume_file_io.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <vtkActor.h>
#include <vtkCamera.h>
#include <vtkColorTransferFunction.h>
#include <vtkOpenGLGPUVolumeRayCastMapper.h>
#include <vtkPiecewiseFunction.h>
#include <vtkPropCollection.h>
#include <vtkRenderer.h>
#include <vtkSmartVolumeMapper.h>
#include <vtkVolume.h>
#include <vtkVolumeInputHelper.h>
#include <vtkVolumeProperty.h>
#include <vtkVolumeTexture.h>

namespace fs = std::filesystem;
using cvcgl_test::check;

namespace {

constexpr int kWidth = 960, kHeight = 720;
constexpr double kDt = 1.0 / 30.0;

// The views: four following the main camera at one size, and the bound one. The GPU volume is
// white through a thin opacity ramp, so its brightness is its opacity and half of it shows (VTK's
// opacity is per voxel, as volren's and volslice's are: the ball's core is some 20 voxels deep, so
// a dense ramp saturates either way, and a grey ramp's bright core makes up for a thinner front);
// volren's alpha test needs a dense one.
const char *kDoc = R"(meta:
  name: volume restyle test
  min_libcvc: 4.0.12

windows:
  - window: Preset
    id: w_preset
    pos: [10, 10]
    size: [300, 240]
    children:
      - type: viewport
        view: preset
        camera: main
        shadows: false
        width: 280
        height: 190
        override:
          "*": { transfer_function: { preset: hot, alpha: [[0, 0], [0.3, 0], [1, 0.8]] } }
  - window: Tint
    id: w_tint
    pos: [330, 10]
    size: [300, 240]
    children:
      - type: viewport
        view: tint
        camera: main
        shadows: false
        width: 280
        height: 190
        override:
          "*": { color: [0.2, 0.8, 1.0] }
  - window: Half
    id: w_half
    pos: [650, 10]
    size: [300, 240]
    children:
      - type: viewport
        view: half
        camera: main
        shadows: false
        width: 280
        height: 190
        override:
          "*": { opacity: 0.5 }
  - window: Plain
    id: w_plain
    pos: [10, 470]
    size: [300, 240]
    children:
      - { type: viewport, view: plain, camera: main, shadows: false, width: 280, height: 190 }
  - window: Bound
    id: w_bound
    pos: [650, 470]
    size: [300, 240]
    children:
      - type: viewport
        view: bound
        camera: main
        shadows: false
        width: 280
        height: 190
        override:
          vol: { transfer_function: { bind: restyle.tf } }

scene:
  chrome: false
  background: { top: [0.02, 0.02, 0.03], bottom: [0.02, 0.02, 0.03] }
  nodes:
    - node: vol
      type: volume
      source: { file: VOLFILE }
      transform: { position: [-2.4, 0, 0] }
      volume: { shaded: false, transfer_function: { color: [[0, 1, 1, 1], [1, 1, 1, 1]], alpha: [[0, 0], [0.3, 0], [1, 0.1]] } }
    - node: slices
      type: volslice
      source: { file: VOLFILE }
      volslice: { transfer_function: { preset: grayscale, alpha: [[0, 0], [0.3, 0], [1, 0.8]] } }
    - node: raycast
      type: volren
      source: { file: VOLFILE }
      transform: { position: [2.4, 0, 0] }
      volren:
        shaded: false
        unshaded: true
        resolution_scale: 1.0
        transfer_function: { preset: grayscale, alpha: [[0, 0], [0.3, 0], [1, 0.8]] }
)";

// A volslice node seen from the main camera and from a view with a camera of its own; a sample
// shader is set on it from the test.
const char *kShaderDoc = R"(meta:
  name: volslice view shader test
  min_libcvc: 4.0.12

windows:
  - window: Own eye
    id: w_own
    pos: [10, 10]
    size: [300, 240]
    children:
      - { type: viewport, view: own, shadows: false, chrome: false, width: 280, height: 190 }
  - window: Main eye
    id: w_main
    pos: [330, 10]
    size: [300, 240]
    children:
      - { type: viewport, view: same, camera: main, shadows: false, chrome: false, width: 280, height: 190 }

scene:
  chrome: false
  background: { top: [0.0, 0.0, 0.0], bottom: [0.0, 0.0, 0.0] }
  nodes:
    - node: slices
      type: volslice
      source: { file: VOLFILE }
      volslice: { transfer_function: { preset: grayscale } }
)";

// The sample shader: the slices coloured by where the eye is, seen from the fragment
// (|normalize(eye - p)| as RGB), at the transfer function's opacity: red seen from +-x, blue from
// +-z. Lit by the camera, as a lighting shader is.
const char *kEyeShader =
    "  float vsD = texture(volsliceVolumeTex, volsliceSTP).r;\n"
    "  vec4 vsC = texture(volsliceTfTex, vec2((vsD * 255.0 + 0.5) / 256.0, 0.5));\n"
    "  vec3 vsToEye = normalize(volsliceEye - volsliceMC);\n"
    "  gl_FragData[0] = vec4(abs(vsToEye), vsC.a > 0.02 ? 0.25 : 0.0);\n";

std::string with_volume(std::string text, const std::string &path) {
  for (std::size_t at; (at = text.find("VOLFILE")) != std::string::npos;)
    text.replace(at, 7, path);
  return text;
}

bool has_prop(vtkRenderer *r, vtkProp *p) {
  return r && p && r->GetViewProps()->IsItemPresent(p) != 0;
}

// The props of `r` that are vtkVolumes other than `orig`.
vtkVolume *volume_stand_in(vtkRenderer *r, vtkVolume *orig) {
  vtkPropCollection *props = r->GetViewProps();
  vtkCollectionSimpleIterator it;
  props->InitTraversal(it);
  while (vtkProp *p = props->GetNextProp(it))
    if (auto *v = vtkVolume::SafeDownCast(p))
      if (v != orig)
        return v;
  return nullptr;
}

// A pixel window of an RGB frame (rows bottom-up) at the normalized y-up rect `reg`.
struct Region {
  int x0 = 0, y0 = 0, w = 0, h = 0;
};
Region region_of(const double reg[4]) {
  Region r;
  r.x0 = static_cast<int>(std::lround(reg[0] * kWidth));
  r.y0 = static_cast<int>(std::lround(reg[1] * kHeight));
  r.w = static_cast<int>(std::lround((reg[2] - reg[0]) * kWidth));
  r.h = static_cast<int>(std::lround((reg[3] - reg[1]) * kHeight));
  return r;
}

// Mean colour, over the pixels of the third `third` (0 left, 1 middle, 2 right) of `r` that are
// not the background (any channel above 24), and how many there are.
struct Mean {
  double r = 0.0, g = 0.0, b = 0.0, lum = 0.0;
  int n = 0;
};
Mean mean_of(const std::vector<unsigned char> &rgb, const Region &reg, int third) {
  Mean m;
  const int x0 = reg.x0 + third * reg.w / 3, x1 = reg.x0 + (third + 1) * reg.w / 3;
  double lumAll = 0.0;
  int all = 0;
  for (int y = reg.y0; y < reg.y0 + reg.h; ++y)
    for (int x = x0; x < x1; ++x) {
      if (x < 0 || y < 0 || x >= kWidth || y >= kHeight)
        continue;
      const unsigned char *p = &rgb[(static_cast<std::size_t>(y) * kWidth + x) * 3];
      lumAll += p[0] + p[1] + p[2];
      ++all;
      if (p[0] <= 24 && p[1] <= 24 && p[2] <= 24)
        continue;
      m.r += p[0];
      m.g += p[1];
      m.b += p[2];
      ++m.n;
    }
  if (m.n > 0) {
    m.r /= m.n;
    m.g /= m.n;
    m.b /= m.n;
  }
  m.lum = all > 0 ? lumAll / all : 0.0; // over the whole third, background included
  return m;
}

std::string str(const Mean &m) {
  char buf[96];
  std::snprintf(buf, sizeof buf, "(%.0f, %.0f, %.0f) over %d px, mean lum %.1f", m.r, m.g, m.b, m.n,
                m.lum);
  return buf;
}

// The pixels of two frames outside the given window rects (ImGui's px from the top-left, grown by
// `pad`) that differ by more than 8 in a channel.
int differ_outside(const std::vector<unsigned char> &a, const std::vector<unsigned char> &b,
                   const std::vector<std::array<int, 4>> &windows, int pad) {
  int n = 0;
  for (int y = 0; y < kHeight; ++y)
    for (int x = 0; x < kWidth; ++x) {
      const int ty = kHeight - 1 - y; // ImGui's row
      bool inside = false;
      for (const auto &w : windows)
        if (x >= w[0] - pad && x < w[0] + w[2] + pad && ty >= w[1] - pad && ty < w[1] + w[3] + pad)
          inside = true;
      if (inside)
        continue;
      const std::size_t i = (static_cast<std::size_t>(y) * kWidth + x) * 3;
      for (int c = 0; c < 3; ++c)
        if (std::abs(int(a[i + c]) - int(b[i + c])) > 8) {
          ++n;
          break;
        }
    }
  return n;
}

// The GPU ray cast mapper a vtkSmartVolumeMapper renders with: its protected getter, through a
// pointer to member named in a class derived from it (no cast of the object).
struct GpuMapperOf : vtkSmartVolumeMapper {
  static vtkGPUVolumeRayCastMapper *get(vtkSmartVolumeMapper *m) {
    vtkGPUVolumeRayCastMapper *(vtkSmartVolumeMapper::*fn)() = &GpuMapperOf::GetGPUMapper;
    return m ? (m->*fn)() : nullptr;
  }
};

// When the GPU mapper last uploaded its input 0 (0: never), and which texture holds it.
std::pair<vtkMTimeType, const void *> upload_of(vtkSmartVolumeMapper *m) {
  auto *gpu = vtkOpenGLGPUVolumeRayCastMapper::SafeDownCast(GpuMapperOf::get(m));
  if (!gpu)
    return {0, nullptr};
  auto it = gpu->AssembledInputs.find(0);
  if (it == gpu->AssembledInputs.end() || !it->second.Texture)
    return {0, nullptr};
  return {it->second.Texture->UploadTime.GetMTime(), it->second.Texture.GetPointer()};
}

} // namespace

int main() {
  const bool require = std::getenv("CVC_REQUIRE_RENDER") != nullptr;
  const cvc_test::TempPath dir("cvcgl_ariadne_volume_restyle");
  fs::create_directories(dir);

  cvc::app app;
  app.properties("system.log_verbosity", "0");
  cvc::state &st = cvc::state::instance(app);

  // A ball whose value falls from 1 at its centre to 0 at 0.9 of its half-width.
  const fs::path volPath = dir / "ball.rawiv";
  {
    const unsigned n = 32;
    cvc::volume vol(app, cvc::dimension(n, n, n), cvc::Float,
                    cvc::bounding_box(-1, -1, -1, 1, 1, 1));
    for (unsigned k = 0; k < n; ++k)
      for (unsigned j = 0; j < n; ++j)
        for (unsigned i = 0; i < n; ++i) {
          const double x = -1.0 + 2.0 * i / (n - 1), y = -1.0 + 2.0 * j / (n - 1),
                       z = -1.0 + 2.0 * k / (n - 1);
          const double r = std::sqrt(x * x + y * y + z * z);
          vol(i, j, k, r >= 0.9 ? 0.0 : 1.0 - r / 0.9);
        }
    vol.min(0.0);
    vol.max(1.0);
    cvc::writeVolumeFile(app, vol, volPath.string());
  }
  const fs::path doc = dir / "restyle.ari", plainDoc = dir / "plain.ari",
                 shaderDoc = dir / "shader.ari";
  const std::string text = with_volume(kDoc, volPath.generic_string());
  std::ofstream(doc) << text;
  // The same document without any override: what the main view must draw either way.
  {
    std::string plain = text;
    for (std::size_t at; (at = plain.find("        override:\n")) != std::string::npos;) {
      std::size_t end = plain.find('\n', at + 18); // the entry line under it
      plain.erase(at, end + 1 - at);
    }
    std::ofstream(plainDoc) << plain;
  }
  std::ofstream(shaderDoc) << with_volume(kShaderDoc, volPath.generic_string());

  cvc::gl::SceneGraph sg(app, "views");
  sg.setDiagnosticChromeVisible(false);
  cvc::gl::SceneRenderer view(sg, kWidth, kHeight, /*offscreen=*/true, "main");
  view.setBackground(0.0, 0.0, 0.0);
  cvc::gl::CameraController cam(view);
  cvc::gl::ImGuiOverlay ui(view);
  if (!ui.enabled()) {
    std::printf("SKIP: no ImGui overlay\n");
    return require ? 1 : 0;
  }
  ui.attachCamera(cam);
  ui.setVisible(true);
  ui.setTouchMode(false);
  ui.setUiScale(1.0f);
  ui.setToggleButtonEnabled(false);
  ui.setPanelsOpen(true);
  ui.setFixedDeltaTime(static_cast<float>(kDt));
  cvc::gl::ariadne::AriRuntime rt(view, cam, ui);
  cvc::gl::ViewportManager &vm = view.viewportManager();

  // Frames until every volren raycast (the main view's and each view's) has landed and matches its
  // camera, three frames running (bounded: a raycast on a slow machine takes frames).
  const auto settle = [&](const char *what) {
    auto vr = std::dynamic_pointer_cast<cvc::gl::VolRenNode>(sg.getGraphics("raycast"));
    int settled = 0, f = 0;
    for (; f < 3000 && settled < 3; ++f) {
      rt.step(kDt);
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
      settled = !vr || vr->converged() ? settled + 1 : 0;
    }
    check(settled >= 3, std::string(what) + ": every volren raycast lands",
          std::to_string(f) + " frames");
    for (int k = 0; k < 4; ++k) // and a few more, for the views drawn from them
      rt.step(kDt);
  };

  // ── the plain document: the main view's reference ────────────────────────────────────────────
  for (const std::string &w : rt.load(plainDoc.string()))
    check(false, "the plain document loads without warnings", w);
  for (int f = 0; f < 6; ++f)
    rt.step(kDt);
  if (!ui.enabled()) { // ImGui's GL backend could not start: nothing rasterises here
    std::printf("SKIP: nothing rasterises\n");
    return require ? 1 : 0;
  }
  cvcgl_test::printRenderer(view);
  settle("the plain document");
  const std::vector<unsigned char> plainFrame = view.frameRGB();
  std::vector<double> ownColor, ownOpacity;
  {
    auto vn = std::dynamic_pointer_cast<cvc::gl::VolumeNode>(sg.getGraphics("vol"));
    if (vn) {
      ownColor = vn->getTransferFunctionColorTable();
      ownOpacity = vn->getTransferFunctionOpacityTable();
    }
  }

  // ── the restyled document ────────────────────────────────────────────────────────────────────
  for (const std::string &w : rt.load(doc.string()))
    check(false, "the restyle document loads without warnings", w);
  settle("the restyle document");
  const char *names[] = {"preset", "tint", "half", "plain", "bound"};
  for (const char *n : names)
    check(vm.hasViewport(n), std::string("the ") + n + " view exists");
  for (const char *n : names)
    if (!vm.hasViewport(n))
      return cvcgl_test::finish("cvcgl_ariadne_volume_restyle");

  auto vn = std::dynamic_pointer_cast<cvc::gl::VolumeNode>(sg.getGraphics("vol"));
  auto sn = std::dynamic_pointer_cast<cvc::gl::VolSliceNode>(sg.getGraphics("slices"));
  auto rn = std::dynamic_pointer_cast<cvc::gl::VolRenNode>(sg.getGraphics("raycast"));
  check(vn && sn && rn, "the three volume nodes are realized");
  if (!vn || !sn || !rn)
    return cvcgl_test::finish("cvcgl_ariadne_volume_restyle");
  auto *volA = vtkVolume::SafeDownCast(vn->prop());
  auto *slicesA = vtkActor::SafeDownCast(sn->prop());
  vtkRenderer *main = view.renderer();
  vtkRenderer *rPreset = vm.viewport("preset").renderer(), *rTint = vm.viewport("tint").renderer(),
              *rHalf = vm.viewport("half").renderer(), *rPlain = vm.viewport("plain").renderer(),
              *rBound = vm.viewport("bound").renderer();

  // The main view: every node its own, drawn as the plain document draws it.
  check(has_prop(main, volA) && has_prop(main, slicesA),
        "the main view draws the nodes themselves");
  const std::vector<unsigned char> frame = view.frameRGB();
  {
    std::vector<std::array<int, 4>> windows = {{10, 10, 300, 240},
                                               {330, 10, 300, 240},
                                               {650, 10, 300, 240},
                                               {10, 470, 300, 240},
                                               {650, 470, 300, 240}};
    const int differ = differ_outside(frame, plainFrame, windows, 8);
    check(differ == 0, "the main view is unchanged by the restyled views (outside the windows)",
          std::to_string(differ) + " px differ");
  }
  check(vn->getTransferFunctionColorTable() == ownColor &&
            vn->getTransferFunctionOpacityTable() == ownOpacity,
        "the volume node keeps its own transfer function");

  // type: volume: each restyled view draws a stand-in with a property of its own; the plain view
  // and the bound one (nothing at its key yet) the node itself.
  vtkVolume *tPreset = volume_stand_in(rPreset, volA), *tTint = volume_stand_in(rTint, volA),
            *tHalf = volume_stand_in(rHalf, volA);
  check(tPreset && tTint && tHalf && !has_prop(rPreset, volA) && !has_prop(rTint, volA) &&
            !has_prop(rHalf, volA),
        "type: volume: each restyled view draws a stand-in, not the node's volume");
  check(has_prop(rPlain, volA) && !volume_stand_in(rPlain, volA),
        "type: volume: the plain view draws the node's volume");
  check(has_prop(rBound, volA), "transfer_function: { bind }: nothing at the key, the node's own");
  double lo = 0.0, hi = 1.0;
  vn->dataRange(lo, hi);
  if (tPreset && tTint && tHalf) {
    vtkVolumeProperty *ap = volA->GetProperty();
    check(tPreset->GetProperty() != ap && tTint->GetProperty() != ap && tHalf->GetProperty() != ap,
          "type: volume: each stand-in's property is its own");
    // Another preset: hot, lowered over the node's data range.
    const cvc::tf::model hot = cvc::tf::model::preset("hot");
    bool hotOk = true;
    for (double t : {0.0, 0.4, 0.8, 1.0}) {
      float want[3];
      hot.color_at(t, want);
      double got[3];
      tPreset->GetProperty()->GetRGBTransferFunction()->GetColor(lo + t * (hi - lo), got);
      for (int c = 0; c < 3; ++c)
        hotOk = hotOk && std::fabs(got[c] - want[c]) < 0.02;
    }
    check(hotOk, "transfer_function: preset: the stand-in's colours are the preset's");
    // One colour: every colour point (0.2, 0.8, 1.0), the opacity kept.
    vtkColorTransferFunction *tc = tTint->GetProperty()->GetRGBTransferFunction();
    bool tintOk = tc && tc->GetSize() > 0;
    for (int i = 0; tintOk && i < tc->GetSize(); ++i) {
      double node[6];
      tc->GetNodeValue(i, node);
      tintOk = std::fabs(node[1] - 0.2) < 1e-9 && std::fabs(node[2] - 0.8) < 1e-9 &&
               std::fabs(node[3] - 1.0) < 1e-9;
    }
    check(tintOk, "color: every colour point of the stand-in in one colour");
    vtkPiecewiseFunction *f = ap->GetScalarOpacity(), *g = tTint->GetProperty()->GetScalarOpacity();
    bool keep = f && g && f->GetSize() == g->GetSize();
    for (int i = 0; keep && i < f->GetSize(); ++i) {
      double a[4], b[4];
      f->GetNodeValue(i, a);
      g->GetNodeValue(i, b);
      keep = a[0] == b[0] && a[1] == b[1];
    }
    check(keep, "color: the opacity is the node's");
    // Half the opacity: every opacity point halved.
    g = tHalf->GetProperty()->GetScalarOpacity();
    bool half = f && g && f->GetSize() == g->GetSize() && f->GetSize() > 0;
    for (int i = 0; half && i < f->GetSize(); ++i) {
      double a[4], b[4];
      f->GetNodeValue(i, a);
      g->GetNodeValue(i, b);
      half = std::fabs(b[1] - 0.5 * a[1]) < 1e-9;
    }
    check(half, "opacity: every opacity point of the stand-in halved");

    // One upload of the volume, however many views restyle it.
    auto *nodeMapper = vtkSmartVolumeMapper::SafeDownCast(volA->GetMapper());
#ifdef CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY
    check(tPreset->GetMapper() == volA->GetMapper() && tTint->GetMapper() == volA->GetMapper() &&
              tHalf->GetMapper() == volA->GetMapper(),
          "type: volume: every stand-in drawn by the node's own mapper "
          "(TransferFunctionsPerProperty)");
    check(nodeMapper && nodeMapper->GetTransferFunctionsPerProperty(),
          "type: volume: the node's mapper keeps a property's tables per property");
    const auto first = upload_of(nodeMapper);
    for (int k = 0; k < 10; ++k)
      rt.step(kDt);
    const auto later = upload_of(nodeMapper);
    check(first.first != 0 && first == later,
          "type: volume restyled in three views: its volume uploaded once (no upload in 10 frames "
          "of four views drawing it)",
          std::to_string(first.first) + " -> " + std::to_string(later.first));
#else
    std::printf("  SKIP: one upload for every view: this VTK has no TransferFunctionsPerProperty "
                "(cvcpkg vtk 9.5.0+cvc.8); each restyled view draws with a mapper of its own\n");
    check(tPreset->GetMapper() != volA->GetMapper() && tTint->GetMapper() != volA->GetMapper() &&
              tHalf->GetMapper() != volA->GetMapper(),
          "type: volume: without TransferFunctionsPerProperty a restyled stand-in has its own "
          "mapper");
    const auto first = upload_of(nodeMapper);
    for (int k = 0; k < 10; ++k)
      rt.step(kDt);
    check(first.first != 0 && first == upload_of(nodeMapper),
          "type: volume: the node's own mapper still uploads its volume once");
#endif
  }

  // volslice: every restyled view draws slices of its own (its transfer-function texture), even on
  // the main camera; the plain view on the main camera draws the node's own.
  for (vtkRenderer *r : {rPreset, rTint, rHalf})
    check(!has_prop(r, slicesA), "volslice: a restyled view draws slices of its own");
  check(has_prop(rPlain, slicesA), "volslice: the plain view on the main camera draws the node's");
  // volren: a raycast in every view.
  check(rn->viewCount() == 5, "volren: a raycast for each view", std::to_string(rn->viewCount()));

  // The pixels, third by third (vol, slices, raycast), against the plain view.
  double reg[4];
  vm.viewport("plain").region(reg);
  const Region gPlain = region_of(reg);
  vm.viewport("preset").region(reg);
  const Region gPreset = region_of(reg);
  vm.viewport("tint").region(reg);
  const Region gTint = region_of(reg);
  vm.viewport("half").region(reg);
  const Region gHalf = region_of(reg);
  const char *kinds[] = {"type: volume", "volslice", "volren"};
  const std::vector<unsigned char> now = view.frameRGB();
  for (int third = 0; third < 3; ++third) {
    const Mean p = mean_of(now, gPlain, third), h = mean_of(now, gPreset, third),
               t = mean_of(now, gTint, third), o = mean_of(now, gHalf, third);
    check(p.n > 50, std::string(kinds[third]) + ": the plain view shows it", str(p));
    check(h.n > 50 && h.r > h.b + 30, std::string(kinds[third]) + ": hot is red in its view",
          str(h));
    check(t.n > 50 && t.b > t.r + 30 && t.g > t.r + 20,
          std::string(kinds[third]) + ": one colour, cyan, in its view", str(t));
    if (third < 2) { // blended over the background: half as dense is darker
      check(o.lum < p.lum * 0.92, std::string(kinds[third]) + ": half the opacity is darker",
            str(o) + " vs " + str(p));
    } else { // volren's quad is opaque, alpha-tested and unpremultiplied: another picture
      int differ = 0, total = 0;
      for (int y = 0; y < std::min(gPlain.h, gHalf.h); ++y)
        for (int x = 2 * gPlain.w / 3; x < std::min(gPlain.w, gHalf.w); ++x) {
          ++total;
          const unsigned char *a =
              &now[(static_cast<std::size_t>(gPlain.y0 + y) * kWidth + gPlain.x0 + x) * 3];
          const unsigned char *b =
              &now[(static_cast<std::size_t>(gHalf.y0 + y) * kWidth + gHalf.x0 + x) * 3];
          for (int c = 0; c < 3; ++c)
            if (std::abs(int(a[c]) - int(b[c])) > 8) {
              ++differ;
              break;
            }
        }
      check(differ * 20 > total, "volren: half the opacity raycasts another picture",
            std::to_string(differ) + " of " + std::to_string(total) + " px differ");
    }
  }

  // transfer_function: { bind: <key> }: the model string at the key, followed.
  const std::string tfKey = cvc::ariadne::resolve_bind("views", "restyle.tf");
  for (const char *preset : {"hot", "cool"}) {
    st(tfKey).value(cvc::tf::to_string(cvc::tf::model::preset(preset)));
    for (int k = 0; k < 3; ++k)
      rt.step(kDt);
    vtkVolume *tb = volume_stand_in(rBound, volA);
    bool follows = tb && tb->GetProperty() != volA->GetProperty();
    const cvc::tf::model m = cvc::tf::model::preset(preset);
    for (double t : {0.0, 0.5, 1.0}) {
      if (!follows)
        break;
      float want[3];
      m.color_at(t, want);
      double got[3];
      tb->GetProperty()->GetRGBTransferFunction()->GetColor(lo + t * (hi - lo), got);
      for (int c = 0; c < 3; ++c)
        follows = follows && std::fabs(got[c] - want[c]) < 0.02;
    }
    check(follows,
          std::string("transfer_function: { bind }: the view draws the model at its key (") +
              preset + ")");
  }
  st(tfKey).value(std::string());
  for (int k = 0; k < 3; ++k)
    rt.step(kDt);
  check(has_prop(rBound, volA),
        "transfer_function: { bind }: the key emptied, the node's own again");

  // ── a volslice sample shader lit in a view ───────────────────────────────────────────────────
  for (const std::string &w : rt.load(shaderDoc.string()))
    check(false, "the shader document loads without warnings", w);
  for (int f = 0; f < 6; ++f)
    rt.step(kDt);
  auto ss = std::dynamic_pointer_cast<cvc::gl::VolSliceNode>(sg.getGraphics("slices"));
  check(ss && vm.hasViewport("own") && vm.hasViewport("same"), "the shader document's views exist");
  if (ss && vm.hasViewport("own") && vm.hasViewport("same")) {
    ss->setSampleShader("", kEyeShader);
    const double fromX[3] = {6.0, 0.0, 0.0}, fromZ[3] = {0.0, 0.0, 6.0}, at[3] = {0.0, 0.0, 0.0};
    // The main camera on +z, the view's own on +x.
    cam.lookAt(fromZ, at);
    vm.viewport("own").camera().lookAt(fromX, at);
    for (int f = 0; f < 6; ++f)
      rt.step(kDt);
    vm.viewport("own").region(reg);
    const Region gOwn = region_of(reg);
    vm.viewport("same").region(reg);
    const Region gSame = region_of(reg);
    std::vector<unsigned char> f1 = view.frameRGB();
    const Mean own = mean_of(f1, gOwn, 1), same = mean_of(f1, gSame, 1);
    check(own.n > 50 && own.r > own.b + 40,
          "volslice shader: the view from +x is lit by its own eye (red: the eye along x)",
          str(own));
    check(same.n > 50 && same.b > same.r + 40,
          "volslice shader: the main camera's view from +z is lit by the main eye (blue)",
          str(same));
    // Lit right: the main camera moved to the view's pose draws what the view drew.
    std::vector<unsigned char> ownPx;
    for (int y = gOwn.y0; y < gOwn.y0 + gOwn.h; ++y)
      for (int x = gOwn.x0; x < gOwn.x0 + gOwn.w; ++x)
        for (int c = 0; c < 3; ++c)
          ownPx.push_back(f1[(static_cast<std::size_t>(y) * kWidth + x) * 3 + c]);
    cam.lookAt(fromX, at);
    for (int f = 0; f < 6; ++f)
      rt.step(kDt);
    std::vector<unsigned char> f2 = view.frameRGB();
    int differ = 0, total = 0;
    for (int y = 0; y < std::min(gOwn.h, gSame.h); ++y)
      for (int x = 0; x < std::min(gOwn.w, gSame.w); ++x) {
        ++total;
        const unsigned char *a = &ownPx[(static_cast<std::size_t>(y) * gOwn.w + x) * 3];
        const unsigned char *b =
            &f2[(static_cast<std::size_t>(gSame.y0 + y) * kWidth + gSame.x0 + x) * 3];
        for (int c = 0; c < 3; ++c)
          if (std::abs(int(a[c]) - int(b[c])) > 24) {
            ++differ;
            break;
          }
      }
    check(total > 0 && differ * 100 < total,
          "volslice shader: the view from +x draws what the main view draws from +x",
          std::to_string(differ) + " of " + std::to_string(total) + " px differ");
  }

  return cvcgl_test::finish("cvcgl_ariadne_volume_restyle");
}

// The Ariadne `viewport` widget and node `tags:` (scene_views.h, docs/ARIADNE.md §5.18), run as a
// host runs a document: AriRuntime + ImGuiBackend over an offscreen SceneRenderer.
//
// The scene is a red box (untagged), a blue box tagged sim with a sphere under it tagged debug,
// and a yellow ball tagged debug. One window's viewport shows [sim], another's hides [sim].
// Checked:
//   - each widget makes a mirror viewport where it is drawn, with its own camera state;
//   - a view draws the untagged nodes and those its show: / hide: allow, and a node's tags hold for
//     its subtree (the sphere under the blue box is in neither view);
//   - the pixels: the [sim] view shows red and blue and no yellow where the main view has yellow;
//   - closing a viewport's window hides its view, and opening it again shows it; hiding the UI
//     hides every view;
//   - a new document removes the last one's views;
//   - a second document: an override's transform: moves, turns and scales a group's actors in the
//     group's frame, mode: replace starts over from the node's own look, a `type: volume` node's
//     opacity override draws a stand-in volume with its opacity scaled, and the volumes drawn for
//     the main camera's eye: a view from its own camera draws a volslice node's slices swept for
//     its camera, a `camera: main` view the node's own slices, and every view a volren node's
//     raycast of its own (its camera, its size), on a quad of its own; a view whose camera does
//     not move does not raycast again, one whose camera moves does and leaves the others be; on
//     CUDA every view's job runs on the device; a view released, or gone, takes its raycast and
//     quad with it;
//   - a node the host draws into the scene itself, outside the document's scene: (a relay's
//     entities), handed over with AriRuntime::set_scene_extras: show: / hide: and override: reach
//     it by its tags as they do the scene's own, and once its list lapses it is untagged again;
//   - a hidden world (AriRuntime::set_world_hidden): its vehicles, those with nodes of their own
//     and the rest as copies in their layer's mesh, left out of the main view and of each
//     viewport, their nodes kept, a view's hide: kept, and drawn again as they were; one promoted
//     to its own node while hidden is not drawn either.
// Skips (rc 0) where nothing rasterises, unless CVC_REQUIRE_RENDER=1.
#include "../../cvc/tests/temp_path.h"
#include "streaming_test_util.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/bind.h>           // resolve_bind
#include <cvc/ariadne/scene_world.h>    // the hidden world's vehicles (entities)
#include <cvc/ariadne/world_vehicles.h> // entity_info
#include <cvc/core/app.h>
#include <cvc/core/world_clock.h> // the hidden world's tick
#include <cvc/geometry/geometry.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/GraphicsNode.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/Viewport.h>
#include <cvc/gl/ViewportManager.h>
#include <cvc/gl/VolRenNode.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/gl/ariadne/scene_realize.h> // has_scene_node_type
#include <cvc/gl/ariadne/scene_tagged.h>  // set_scene_extras
#include <cvc/gl/ariadne/scene_views.h>
#include <cvc/physics/backend.h> // backend_available: the hidden world needs Jolt
#include <cvc/state/state.h>
#include <cvc/volren/raycaster_cuda.h> // raycast_cuda_available
#include <cvc/volume/volume.h>
#include <cvc/volume/volume_file_io.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#include <vtkActor.h>
#include <vtkCallbackCommand.h>
#include <vtkCamera.h>
#include <vtkCollection.h>
#include <vtkMapper.h>
#include <vtkMatrix4x4.h>
#include <vtkNew.h>
#include <vtkPiecewiseFunction.h>
#include <vtkPolyData.h>
#include <vtkPropCollection.h>
#include <vtkProperty.h>
#include <vtkRenderer.h>
#include <vtkVolume.h>
#include <vtkVolumeProperty.h>
#include <vtkWeakPointer.h>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#endif

namespace fs = std::filesystem;
using cvcgl_test::check;

namespace {

constexpr int kWidth = 960, kHeight = 720;
constexpr double kDt = 1.0 / 30.0;

const char *kDoc = R"(meta:
  name: views test
  min_libcvc: 3.7.0

windows:
  - window: Sim view
    id: sim_view
    pos: [20, 20]
    size: [400, 340]
    children:
      - type: viewport
        view: sim
        show: [sim]
        width: 360
        height: 270
  - window: No sim
    id: no_sim
    pos: [520, 20]
    size: [400, 340]
    children:
      - type: viewport
        view: nosim
        hide: sim
        width: 360
        height: 270
  - window: Restyled
    id: restyled
    pos: [520, 380]
    size: [400, 320]
    children:
      - type: viewport
        view: restyled
        azimuth: 45
        elevation: 20
        override:
          "*": { opacity: 0.5 }
          debug: { color: [0.1, 0.1, 0.9], drawstyle: wireframe }
        shadows: false
        width: 360
        height: 270
  - window: Shared
    id: shared
    pos: [20, 380]
    size: [480, 200]
    children:
      - type: group
        layout: { kind: grid, col_widths: [auto, auto, auto] }
        children:
          - { type: viewport, view: pair_a, camera: pair, width: 140, height: 105 }
          - { type: viewport, view: pair_b, camera: pair, hide: debug, width: 140, height: 105 }
          - { type: viewport, view: follow, camera: main, width: 140, height: 105 }

scene:
  chrome: false
  shadows: { enabled: true }
  cameras:
    - camera: pair
      azimuth: -30
      elevation: 40
  nodes:
    - node: red
      type: geometry
      source: { box: { size: [1.5, 1.5, 1.5] } }
      transform: { position: [-3.0, 0.0, 0.0] }
      material: { color: [0.9, 0.1, 0.1] }
    - node: blue
      type: geometry
      tags: [sim]
      source: { box: { size: [1.5, 1.5, 1.5] } }
      transform: { position: [0.0, 0.0, 0.0] }
      material: { color: [0.1, 0.1, 0.9] }
      children:
        - node: antenna
          type: geometry
          tags: [debug]
          source: { sphere: 0.3 }
          transform: { position: [0.0, 0.0, 1.2] }
          material: { color: [0.1, 0.9, 0.1] }
    - node: yellow
      type: geometry
      tags: debug
      source: { sphere: 0.8 }
      transform: { position: [3.0, 0.0, 0.0] }
      material: { color: [0.9, 0.9, 0.1] }
)";

const char *kOtherDoc = R"(meta:
  name: no views
  min_libcvc: 3.7.0
windows:
  - window: Plain
    id: plain
    children:
      - text: "No viewport here."
)";

// The looks document: overrides with a transform and mode: replace, and the three volume kinds in
// a view with its own camera and one on the main camera. VOLFILE is a small ball volume.
const char *kLooksDoc = R"(meta:
  name: looks test
  min_libcvc: 3.7.0

windows:
  - window: Looks
    id: looks
    pos: [20, 20]
    size: [920, 300]
    children:
      - type: group
        layout: { kind: grid, col_widths: [auto, auto, auto] }
        children:
          - type: viewport
            view: moved
            override:
              "*": { opacity: 0.5 }
              pack: { transform: { position: [0, 0, 4], scale: 2 } }
              red: { mode: replace, material: { color: [0.2, 0.9, 0.2] } }
              vol: { opacity: 0.25 }
            shadows: false
            width: 280
            height: 210
          - { type: viewport, view: other_eye, azimuth: 60, shadows: false, width: 280, height: 210 }
          - { type: viewport, view: same_eye, camera: main, shadows: false, width: 280, height: 210 }

scene:
  chrome: false
  nodes:
    - { node: red, type: geometry, source: { box: { size: [1, 1, 1] } }, transform: { position: [-3, 0, 0] }, material: { color: [0.9, 0.1, 0.1] } }
    - node: pack
      type: group
      transform: { position: [3, 0, 0] }
      children:
        - { node: crate, type: geometry, source: { box: { size: [1, 1, 1] } }, transform: { position: [1, 0, 0] } }
    - { node: vol, type: volume, source: { file: VOLFILE } }
    - node: slices
      type: volslice
      source: { file: VOLFILE }
      transform: { position: [0, 3, 0] }
    - node: raycast
      type: volren
      source: { file: VOLFILE }
      transform: { position: [0, -3, 0] }
      volren:
        ambient: 0.5
        isosurfaces: [ { value: 0.5, color: [1, 1, 1], opacity: 1.0 } ]
)";

// The parts of a mesh_lab node (a CVC_ENABLE_LIBIGL build): its own surface is tagged surface
// (its props alone) and its skeleton children skeleton, on top of the node's own tags, which hold
// for its subtree. `plain` is untagged, `lab` is tagged lab. Each takes the skeleton of its
// decimated bunny at once, so its children have something to draw.
const char *kPartsDoc = R"(meta:
  name: parts test
  min_libcvc: 4.0.0
customs:
  - node: mesh_lab
    required: true
init: |
  (begin
    (state-set "graphics.root.children.plain.mesh_ops.request" "decimate skeleton")
    (state-set "graphics.root.children.lab.mesh_ops.request" "decimate skeleton"))
windows:
  - window: Parts
    id: parts
    pos: [20, 20]
    size: [920, 300]
    children:
      - type: group
        layout: { kind: grid, col_widths: [auto, auto, auto] }
        children:
          - { type: viewport, view: skeleton_only, show: [skeleton], shadows: false, width: 280, height: 210 }
          - { type: viewport, view: no_surface, hide: [surface], shadows: false, width: 280, height: 210 }
          - { type: viewport, view: lab_only, show: [lab], shadows: false, width: 280, height: 210 }
scene:
  chrome: false
  nodes:
    - { node: plain, type: mesh_lab, source: { file: stanford.bunny }, fit: { height: 2 }, target_faces: 1000, transform: { position: [-2, 0, 0] } }
    - { node: lab, type: mesh_lab, tags: [lab], source: { file: stanford.bunny }, fit: { height: 2 }, target_faces: 1000, transform: { position: [2, 0, 0] } }
)";

// A world of 40 vehicles (more than a layer draws as nodes: the nearest 8 have their own, the rest
// are copies in the layer's mesh) on a ground tagged static, a viewport of it and one that hides
// static.
const char *kWorldDoc = R"(meta: { name: hidden world, min_libcvc: "0.0.0" }
requires: [scene.physics]
windows:
  - window: Map
    id: map_win
    pos: [20, 20]
    size: [300, 680]
    children:
      - { type: viewport, view: map, width: 260, height: 220 }
      - { type: viewport, view: nostatic, hide: [static], width: 260, height: 220 }
      - { type: viewport, view: slow, refresh_hz: 0.05, width: 120, height: 90 }
world:
  vehicles:
    archetypes:
      humvee: { vehicle: humvee, controllers: [nav@1, none] }
    start:
      - { fleet: city, archetype: humvee, plant: kinematic, count: 40, spawn: opposed, seed: 3,
          rally: { count: 4 }, policy: builtin, keys: summary }
scene:
  clock: {}
  physics: {}
  world: { source: square, cell: 4 }
  nodes:
    - node: square
      world: square
      tags: [static]
      source: { box: { size: [120, 120, 1] } }
      transform: { position: [0, 0, -0.5] }
      body: static
)";

bool has_prop(vtkRenderer *r, vtkProp *p) {
  return r && p && r->GetViewProps()->IsItemPresent(p) != 0;
}

struct Counts {
  int red = 0, blue = 0, yellow = 0;
};

// Pixels by colour inside the normalized y-up rect `reg` of an RGB frame (rows bottom-up).
Counts count(const std::vector<unsigned char> &rgb, int w, int h, const double reg[4]) {
  Counts c;
  const int x0 = static_cast<int>(reg[0] * w), x1 = static_cast<int>(reg[2] * w);
  const int y0 = static_cast<int>(reg[1] * h), y1 = static_cast<int>(reg[3] * h);
  for (int y = y0; y < y1; ++y)
    for (int x = x0; x < x1; ++x) {
      const unsigned char *p = &rgb[(static_cast<std::size_t>(y) * w + x) * 3];
      const int r = p[0], g = p[1], b = p[2];
      if (r > 60 && r > 2 * g && r > 2 * b)
        ++c.red;
      else if (b > 60 && b > 2 * r && b > 2 * g)
        ++c.blue;
      else if (r > 60 && g > 60 && r > 2 * b && g > 2 * b)
        ++c.yellow;
    }
  return c;
}

} // namespace

int main() {
  const bool require = std::getenv("CVC_REQUIRE_RENDER") != nullptr;
  const cvc_test::TempPath dir("cvcgl_ariadne_views");
  fs::create_directories(dir);
  const fs::path doc = dir / "views.ari", other = dir / "other.ari";
  std::ofstream(doc) << kDoc;
  std::ofstream(other) << kOtherDoc;

  cvc::app app;
  app.properties("system.log_verbosity", "0");
  cvc::state &st = cvc::state::instance(app);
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
  for (const std::string &w : rt.load(doc.string()))
    check(false, "the document loads without warnings", w);
  for (int f = 0; f < 6; ++f)
    rt.step(kDt);
  if (!ui.enabled()) { // ImGui's GL backend could not start: nothing rasterises here
    std::printf("SKIP: nothing rasterises\n");
    return require ? 1 : 0;
  }

  cvc::gl::ViewportManager &vm = view.viewportManager();
  check(rt.views().size() == 6, "each viewport widget made a view",
        std::to_string(rt.views().size()));
  check(vm.hasViewport("sim") && vm.hasViewport("nosim"), "the views are the manager's viewports");
  if (!vm.hasViewport("sim") || !vm.hasViewport("nosim"))
    return cvcgl_test::finish("cvcgl_ariadne_views");
  cvc::gl::Viewport &sim = vm.viewport("sim"), &nosim = vm.viewport("nosim");
  check(sim.isMirror() && sim.visible(), "the sim view is a mirror and shows");
  double reg[4];
  sim.region(reg);
  check(reg[2] > reg[0] && reg[3] > reg[1] && reg[2] < 0.5 && reg[1] > 0.4,
        "the sim view is where its widget is, in the first window",
        std::to_string(reg[0]) + " " + std::to_string(reg[1]) + " " + std::to_string(reg[2]) + " " +
            std::to_string(reg[3]));

  auto prop = [&](const std::string &id) {
    std::shared_ptr<cvc::gl::GraphicsNode> n = sg.getGraphics(id);
    return n ? n->prop() : nullptr;
  };
  std::shared_ptr<cvc::gl::GraphicsNode> blue = sg.getGraphics("blue");
  std::shared_ptr<cvc::gl::GraphicsNode> antenna =
      blue ? blue->findChildByName("antenna") : nullptr;
  check(antenna != nullptr, "the tagged child is realized under its parent");
  vtkProp *antennaProp = antenna ? antenna->prop() : nullptr;
  vtkRenderer *main = view.renderer();
  check(has_prop(main, prop("red")) && has_prop(main, prop("blue")) &&
            has_prop(main, prop("yellow")) && has_prop(main, antennaProp),
        "the main view draws every node");
  check(has_prop(sim.renderer(), prop("red")), "show [sim]: the untagged node is in");
  check(has_prop(sim.renderer(), prop("blue")), "show [sim]: the sim node is in");
  check(!has_prop(sim.renderer(), prop("yellow")), "show [sim]: the debug node is out");
  check(!has_prop(sim.renderer(), antennaProp),
        "show [sim]: the debug child of the sim node is out");
  check(has_prop(nosim.renderer(), prop("red")), "hide sim: the untagged node is in");
  check(has_prop(nosim.renderer(), prop("yellow")), "hide sim: the debug node is in");
  check(!has_prop(nosim.renderer(), prop("blue")), "hide sim: the sim node is out");
  check(!has_prop(nosim.renderer(), antennaProp),
        "hide sim: the sim node's child goes with it, whatever its own tags");

  // Each view's camera is its own, at <prefix>.viewers.<name>.camera.
  const std::string poseKey = cvc::ariadne::resolve_bind("views", "viewers.sim.camera");
  check(st(poseKey).children().size() > 0, "the sim view's camera is in the state tree", poseKey);

  // override: the restyled view draws a twin of each actor (its own property, the SAME mapper, so
  // no geometry is copied); "*" restyles everything and a later tag entry adds to it; the main
  // view's actors keep their own look.
  if (vm.hasViewport("restyled")) {
    cvc::gl::Viewport &restyled = vm.viewport("restyled");
    auto twin_of = [&](vtkProp *orig) -> vtkActor * {
      vtkActor *a = vtkActor::SafeDownCast(orig);
      vtkPropCollection *props = restyled.renderer()->GetViewProps();
      vtkCollectionSimpleIterator it;
      props->InitTraversal(it);
      while (vtkProp *p = props->GetNextProp(it))
        if (vtkActor *b = vtkActor::SafeDownCast(p))
          if (a && b != a && b->GetMapper() == a->GetMapper())
            return b;
      return nullptr;
    };
    vtkActor *redA = vtkActor::SafeDownCast(prop("red"));
    vtkActor *yellowA = vtkActor::SafeDownCast(prop("yellow"));
    vtkActor *redTwin = twin_of(redA), *yellowTwin = twin_of(yellowA);
    check(!has_prop(restyled.renderer(), redA) && !has_prop(restyled.renderer(), yellowA),
          "override: the restyled view draws twins, not the main view's actors");
    check(redTwin && yellowTwin, "override: each twin shares its original's mapper");
    if (redTwin && yellowTwin && redA && yellowA) {
      double c[3];
      redTwin->GetProperty()->GetColor(c);
      check(std::fabs(redTwin->GetProperty()->GetOpacity() - 0.5) < 1e-9 && c[0] > 0.8 &&
                c[2] < 0.2,
            "override \"*\": half opacity, the node's own colour kept");
      yellowTwin->GetProperty()->GetColor(c);
      check(std::fabs(yellowTwin->GetProperty()->GetOpacity() - 0.5) < 1e-9 && c[2] > 0.8 &&
                c[0] < 0.2 && yellowTwin->GetProperty()->GetRepresentation() == VTK_WIREFRAME,
            "override debug: blue wireframe, on top of \"*\"'s opacity");
      yellowA->GetProperty()->GetColor(c);
      check(yellowA->GetProperty()->GetOpacity() == 1.0 && c[0] > 0.8 && c[1] > 0.8 &&
                yellowA->GetProperty()->GetRepresentation() == VTK_SURFACE,
            "the main view's yellow ball keeps its own look");
    }
    // azimuth: / elevation: are where its orbit starts.
    const std::string orbit = cvc::ariadne::resolve_bind("views", "viewers.restyled.camera.orbit");
    double az = 0.0, el = 0.0;
    try {
      az = st(orbit + ".azimuth").value<double>();
      el = st(orbit + ".elevation").value<double>();
    } catch (...) {
    }
    check(std::fabs(az - 45.0) < 1e-6 && std::fabs(el - 20.0) < 1e-6,
          "azimuth / elevation: the orbit starts where the widget says",
          std::to_string(az) + " " + std::to_string(el));
  } else {
    check(false, "the restyled view exists");
  }

  // A node the host draws into the scene itself (as relay_entities_view draws a relay's entities),
  // tagged debug through the runtime's scene extras: out of the sim view, in the nosim view,
  // restyled by the restyled view's debug: entry; and once the host lets its list go, untagged
  // (in every view, restyled only by "*").
  {
    // How many nodes the restyled view's override: entries reach (debug: the antenna and the
    // yellow ball; "*" is not counted), as the view writes it beside its camera.
    const std::string reachedKey =
        cvc::ariadne::resolve_bind("views", "viewers.restyled.override_nodes");
    const auto reached = [&] {
      try {
        return st(reachedKey).value<std::string>();
      } catch (...) {
        return std::string();
      }
    };
    check(reached() == "2", "override_nodes: debug: reaches the scene's two debug nodes",
          reached());
    cvc::geometry quad;
    for (int k = 0; k < 4; ++k)
      quad.points().push_back({0.6 * (k & 1), 0.6 * ((k >> 1) & 1), -2.0});
    quad.tris() = {{{0, 1, 3}}, {{0, 3, 2}}};
    std::shared_ptr<cvc::gl::GraphicsNode> hostNode = sg.addGraphics("host_quad", quad);
    auto extras = std::make_shared<std::vector<cvc::gl::ariadne::SceneTaggedNode>>();
    cvc::gl::ariadne::SceneTaggedNode t;
    t.id = "host_quad";
    t.tags = {"debug"};
    t.node = hostNode;
    extras->push_back(t);
    rt.set_scene_extras(extras);
    for (int f = 0; f < 4; ++f)
      rt.step(kDt);
    vtkProp *hostProp = hostNode ? hostNode->prop() : nullptr;
    check(hostProp && has_prop(view.renderer(), hostProp), "the main view draws the host's node");
    check(!has_prop(sim.renderer(), hostProp),
          "show [sim]: the host's node tagged debug is out, as the scene's own are");
    check(has_prop(nosim.renderer(), hostProp), "hide sim: the host's node tagged debug is in");
    if (vm.hasViewport("restyled")) {
      vtkActor *a = vtkActor::SafeDownCast(hostProp);
      vtkActor *twin = nullptr;
      vtkPropCollection *props = vm.viewport("restyled").renderer()->GetViewProps();
      vtkCollectionSimpleIterator it;
      props->InitTraversal(it);
      while (vtkProp *p = props->GetNextProp(it))
        if (vtkActor *b = vtkActor::SafeDownCast(p))
          if (a && b != a && b->GetMapper() == a->GetMapper())
            twin = b;
      check(twin && twin->GetProperty()->GetRepresentation() == VTK_WIREFRAME,
            "override debug: reaches the host's node by its tag (a wireframe twin)");
    }
    check(reached() == "3", "override_nodes: the host's node counted with the scene's", reached());
    extras.reset(); // the host lets its list go: the runtime's hold was weak
    for (int f = 0; f < 4; ++f)
      rt.step(kDt);
    check(has_prop(sim.renderer(), hostProp),
          "once the list lapses the host's node is untagged: in the sim view too");
    check(reached() == "2", "override_nodes: and no longer counted", reached());
    rt.set_scene_extras({});
    sg.removeGraphics("host_quad");
    for (int f = 0; f < 2; ++f)
      rt.step(kDt);
  }

  // The pixels: the sim view's rect shows red and blue and no yellow (the main view's yellow ball
  // would be under it otherwise; the window's background is cut away there).
  std::vector<unsigned char> rgb = view.frameRGB();
  const int W = view.frameWidth(), H = view.frameHeight();
  const Counts inSim = count(rgb, W, H, reg);
  const double whole[4] = {0.0, 0.0, 1.0, 1.0};
  const Counts all = count(rgb, W, H, whole);
  std::printf("  sim view: red %d blue %d yellow %d; whole frame: yellow %d\n", inSim.red,
              inSim.blue, inSim.yellow, all.yellow);
  check(inSim.red > 50 && inSim.blue > 50, "the sim view draws the red and blue boxes");
  check(inSim.yellow == 0, "the sim view draws no yellow");
  check(all.yellow > 50, "the main view draws the yellow ball");
  if (const char *png = std::getenv("CVC_VIEWS_PNG")) // the frame, to look at
    view.writePNG(png);

#ifdef CVC_ENABLE_IMGUI
  // A drag in the sim view turns its camera and not the main one; the wheel there zooms it.
  {
    ImGui::SetCurrentContext(ui.imguiContext());
    ImGuiIO &io = ImGui::GetIO();
    const float cx = static_cast<float>(0.5 * (reg[0] + reg[2]) * W);
    const float cy = static_cast<float>((1.0 - 0.5 * (reg[1] + reg[3])) * H);
    double mainEye[3], mainFocal[3], mainUp[3], eye[3], focal[3], up[3];
    cam.getPose(mainEye, mainFocal, mainUp);
    sim.camera().getPose(eye, focal, up);
    const double dist = sim.camera().orbitDistance();
    io.AddMousePosEvent(cx, cy);
    rt.step(kDt);
    io.AddMouseButtonEvent(0, true);
    rt.step(kDt);
    for (int i = 1; i <= 4; ++i) {
      io.AddMousePosEvent(cx + 15.0f * i, cy);
      rt.step(kDt);
    }
    io.AddMouseButtonEvent(0, false);
    rt.step(kDt);
    double mainEye2[3], eye2[3];
    cam.getPose(mainEye2, mainFocal, mainUp);
    sim.camera().getPose(eye2, focal, up);
    auto moved = [](const double a[3], const double b[3]) {
      return std::fabs(a[0] - b[0]) + std::fabs(a[1] - b[1]) + std::fabs(a[2] - b[2]) > 1e-6;
    };
    check(moved(eye, eye2), "a drag in the sim view turns its camera");
    check(!moved(mainEye, mainEye2), "a drag in the sim view leaves the main camera alone");
    // At once: a glide still under way would move the sim view during the checks below.
    sim.camera().setZoomSmoothing(0.0);
    io.AddMouseWheelEvent(0.0f, 2.0f);
    rt.step(kDt);
    rt.step(kDt);
    check(sim.camera().orbitDistance() < dist, "the wheel over the sim view zooms it in",
          std::to_string(dist) + " -> " + std::to_string(sim.camera().orbitDistance()));
    io.AddMousePosEvent(-1.0f, -1.0f);
    rt.step(kDt);
  }

  // Named cameras: pair_a and pair_b draw from one camera, so a drag in one moves both and nothing
  // else; `camera: main` draws from the main view's camera, and a drag there moves the main view.
  if (vm.hasViewport("pair_a") && vm.hasViewport("pair_b") && vm.hasViewport("follow")) {
    cvc::gl::Viewport &pa = vm.viewport("pair_a"), &pb = vm.viewport("pair_b");
    cvc::gl::Viewport &follow = vm.viewport("follow");
    vtkCamera *shared = pa.renderer()->GetActiveCamera();
    check(shared == pb.renderer()->GetActiveCamera(),
          "camera: pair: both views draw from one camera");
    check(shared != view.renderer()->GetActiveCamera() &&
              shared != sim.renderer()->GetActiveCamera(),
          "camera: pair: not the main view's, nor another view's");
    check(follow.renderer()->GetActiveCamera() == view.renderer()->GetActiveCamera(),
          "camera: main: the view draws from the main view's camera");
    const std::string pairAz = cvc::ariadne::resolve_bind("views", "viewers.pair.camera.orbit");
    double az = 0.0;
    try {
      az = st(pairAz + ".azimuth").value<double>();
    } catch (...) {
    }
    check(std::fabs(az - (-30.0)) < 1e-6, "the named camera starts where cameras: says",
          std::to_string(az));
    ImGui::SetCurrentContext(ui.imguiContext());
    ImGuiIO &io = ImGui::GetIO();
    auto drag = [&](cvc::gl::Viewport &vp) {
      double r[4];
      vp.region(r);
      const float x = static_cast<float>(0.5 * (r[0] + r[2]) * W);
      const float y = static_cast<float>((1.0 - 0.5 * (r[1] + r[3])) * H);
      io.AddMousePosEvent(x, y);
      rt.step(kDt);
      io.AddMouseButtonEvent(0, true);
      rt.step(kDt);
      for (int i = 1; i <= 4; ++i) {
        io.AddMousePosEvent(x + 10.0f * i, y);
        rt.step(kDt);
      }
      io.AddMouseButtonEvent(0, false);
      rt.step(kDt);
      io.AddMousePosEvent(-1.0f, -1.0f);
      rt.step(kDt);
    };
    double before[3], after[3], mainBefore[3], mainAfter[3], simBefore[3], simAfter[3];
    shared->GetPosition(before);
    view.renderer()->GetActiveCamera()->GetPosition(mainBefore);
    sim.renderer()->GetActiveCamera()->GetPosition(simBefore);
    drag(pb);
    shared->GetPosition(after);
    view.renderer()->GetActiveCamera()->GetPosition(mainAfter);
    sim.renderer()->GetActiveCamera()->GetPosition(simAfter);
    auto moved = [](const double a[3], const double b[3]) {
      return std::fabs(a[0] - b[0]) + std::fabs(a[1] - b[1]) + std::fabs(a[2] - b[2]) > 1e-6;
    };
    check(moved(before, after), "a drag in pair_b moves the shared camera, so pair_a moves too");
    check(!moved(mainBefore, mainAfter) && !moved(simBefore, simAfter),
          "a drag in pair_b leaves the main view and the sim view alone");
    view.renderer()->GetActiveCamera()->GetPosition(mainBefore);
    drag(follow);
    view.renderer()->GetActiveCamera()->GetPosition(mainAfter);
    check(moved(mainBefore, mainAfter), "a drag in the camera: main view moves the main view");
  } else {
    check(false, "the shared-camera views exist");
  }
#endif

  // Shadows: a view receives the scene's shadows through a pass of its own (reading the main
  // view's maps); `shadows: false` leaves it without.
  check(sim.renderer()->GetPass() != nullptr, "a view draws the scene's shadows (it has a pass)");
  if (vm.hasViewport("restyled"))
    check(vm.viewport("restyled").renderer()->GetPass() == nullptr,
          "shadows: false: that view has no shadow pass");

  // Closing the window hides its view; opening it shows it again.
  const std::string open = cvc::ariadne::resolve_bind("views", "tree.sim_view.open");
  st(open).value(0);
  for (int f = 0; f < 3; ++f)
    rt.step(kDt);
  check(!sim.visible(), "a closed window's view is hidden");
  check(nosim.visible(), "the other window's view still shows");
  st(open).value(1);
  for (int f = 0; f < 3; ++f)
    rt.step(kDt);
  check(sim.visible(), "an opened window's view shows again");

  // The host hiding the whole UI hides the views with it.
  ui.setVisible(false);
  for (int f = 0; f < 3; ++f)
    rt.step(kDt);
  check(!sim.visible() && !nosim.visible(), "hiding the UI hides every view");
  ui.setVisible(true);
  for (int f = 0; f < 3; ++f)
    rt.step(kDt);
  check(sim.visible() && nosim.visible(), "showing the UI again shows them");

  // A new document takes the last one's views with it.
  rt.load(other.string());
  for (int f = 0; f < 3; ++f)
    rt.step(kDt);
  check(rt.views().size() == 0 && !vm.hasViewport("sim") && !vm.hasViewport("nosim"),
        "a new document removes the last one's views");

  // A host that closes the view before the runtime goes (cvcgl_ari_switch, arigl at exit): the
  // views went with the view's viewport manager, and the runtime's teardown must not reach for it.
  rt.load(doc.string());
  for (int f = 0; f < 3; ++f)
    rt.step(kDt);
  check(rt.views().size() == 6, "the views are back with the document");

  // ── the looks document: transform:, mode: replace, volumes ───────────────────────────────────
  {
    const fs::path volPath = dir / "ball.rawiv";
    {
      const unsigned n = 24;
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
    std::string text = kLooksDoc;
    for (std::size_t at; (at = text.find("VOLFILE")) != std::string::npos;)
      text.replace(at, 7, volPath.generic_string());
    const fs::path looks = dir / "looks.ari";
    std::ofstream(looks) << text;
    for (const std::string &w : rt.load(looks.string()))
      std::printf("  (looks document: %s)\n", w.c_str());
    for (int f = 0; f < 6; ++f)
      rt.step(kDt);
    check(vm.hasViewport("moved") && vm.hasViewport("other_eye") && vm.hasViewport("same_eye"),
          "the looks document's views exist");
    if (vm.hasViewport("moved") && vm.hasViewport("other_eye") && vm.hasViewport("same_eye")) {
      vtkRenderer *moved = vm.viewport("moved").renderer();
      vtkRenderer *other_eye = vm.viewport("other_eye").renderer();
      vtkRenderer *same_eye = vm.viewport("same_eye").renderer();
      auto stand_in = [](vtkRenderer *r, vtkProp *orig) -> vtkProp * {
        vtkPropCollection *props = r->GetViewProps();
        vtkCollectionSimpleIterator it;
        props->InitTraversal(it);
        while (vtkProp *p = props->GetNextProp(it)) {
          if (p == orig)
            continue;
          auto *a = vtkActor::SafeDownCast(orig), *b = vtkActor::SafeDownCast(p);
          if (a && b && b->GetMapper() == a->GetMapper())
            return b;
        }
        return nullptr;
      };
      std::shared_ptr<cvc::gl::GraphicsNode> pack = sg.getGraphics("pack");
      std::shared_ptr<cvc::gl::GraphicsNode> crate =
          pack ? pack->findChildByName("crate") : nullptr;
      vtkProp *crateA = crate ? crate->prop() : nullptr;
      auto *crateTwin = vtkActor::SafeDownCast(stand_in(moved, crateA));
      check(crateTwin != nullptr, "transform: the moved view draws a twin of the group's actor");
      if (crateTwin) {
        const double *b = crateTwin->GetBounds();
        const double c[3] = {0.5 * (b[0] + b[1]), 0.5 * (b[2] + b[3]), 0.5 * (b[4] + b[5])};
        // The crate sits 1 m along x in the pack (at x = 3); scaled 2x in the pack's frame and
        // raised 4 m: its centre at (3 + 2, 0, 4), twice its size.
        check(std::fabs(c[0] - 5.0) < 1e-6 && std::fabs(c[1]) < 1e-6 &&
                  std::fabs(c[2] - 4.0) < 1e-6 && std::fabs((b[1] - b[0]) - 2.0) < 1e-6,
              "transform: in the named group's frame (scaled about its origin, then moved)",
              std::to_string(c[0]) + " " + std::to_string(c[1]) + " " + std::to_string(c[2]) +
                  " size " + std::to_string(b[1] - b[0]));
        check(std::fabs(crateTwin->GetProperty()->GetOpacity() - 0.5) < 1e-9,
              "transform: the \"*\" entry's opacity still applies");
        const double *ob = crateA->GetBounds();
        check(std::fabs(0.5 * (ob[0] + ob[1]) - 4.0) < 1e-6 &&
                  std::fabs(0.5 * (ob[4] + ob[5])) < 1e-6,
              "transform: the main view's crate stays where it is");
      }
      vtkProp *redA = sg.getGraphics("red") ? sg.getGraphics("red")->prop() : nullptr;
      auto *redTwin = vtkActor::SafeDownCast(stand_in(moved, redA));
      if (redTwin) {
        double c[3];
        redTwin->GetProperty()->GetColor(c);
        check(std::fabs(redTwin->GetProperty()->GetOpacity() - 1.0) < 1e-9 && c[1] > 0.8 &&
                  c[0] < 0.3,
              "mode: replace: the node's own opacity, not \"*\"'s, and the entry's colour "
              "(material: spelling)");
      } else {
        check(false, "mode: replace: the moved view draws a twin of the red box");
      }

      // type: volume, opacity: a stand-in volume over a mapper of its own, its opacity scaled.
      vtkProp *volA = sg.getGraphics("vol") ? sg.getGraphics("vol")->prop() : nullptr;
      auto *volOrig = vtkVolume::SafeDownCast(volA);
      vtkVolume *volTwin = nullptr;
      {
        vtkPropCollection *props = moved->GetViewProps();
        vtkCollectionSimpleIterator it;
        props->InitTraversal(it);
        while (vtkProp *p = props->GetNextProp(it))
          if (auto *v = vtkVolume::SafeDownCast(p))
            if (v != volOrig)
              volTwin = v;
      }
#ifdef CVC_VTK_HAS_TRANSFER_FUNCTIONS_PER_PROPERTY
      // cvcpkg's VTK keeps a mapper's transfer-function tables per property: one mapper, one
      // upload of the volume, draws the node and its stand-ins.
      check(volOrig && volTwin && !has_prop(moved, volOrig) &&
                volTwin->GetMapper() == volOrig->GetMapper() &&
                volTwin->GetProperty() != volOrig->GetProperty(),
            "volume opacity: a stand-in over the node's own mapper, with a property of its own");
#else
      check(volOrig && volTwin && !has_prop(moved, volOrig) &&
                volTwin->GetMapper() != volOrig->GetMapper() &&
                volTwin->GetProperty() != volOrig->GetProperty(),
            "volume opacity: a stand-in with a mapper and property of its own");
#endif
      if (volOrig && volTwin) {
        vtkPiecewiseFunction *f = volOrig->GetProperty()->GetScalarOpacity();
        vtkPiecewiseFunction *g = volTwin->GetProperty()->GetScalarOpacity();
        bool scaled = f && g && f != g && f->GetSize() == g->GetSize() && f->GetSize() > 0;
        double maxA = 0.0;
        for (int i = 0; scaled && i < f->GetSize(); ++i) {
          double a[4], b[4];
          f->GetNodeValue(i, a);
          g->GetNodeValue(i, b);
          scaled = std::fabs(b[1] - 0.25 * a[1]) < 1e-9;
          maxA = std::max(maxA, a[1]);
        }
        check(scaled && maxA > 0.0, "volume opacity: every opacity point scaled by the override");
        check(has_prop(other_eye, volOrig), "a view without overrides draws the volume itself");
      }

      // The eye-bound volumes: volslice slices for the view's own camera, volren only from the main
      // camera's eye.
      vtkProp *slicesA = sg.getGraphics("slices") ? sg.getGraphics("slices")->prop() : nullptr;
      vtkProp *raycastA = sg.getGraphics("raycast") ? sg.getGraphics("raycast")->prop() : nullptr;
      check(slicesA && raycastA, "the volslice and volren nodes are realized");
      vtkActor *ownSlices = nullptr;
      {
        vtkPropCollection *props = other_eye->GetViewProps();
        vtkCollectionSimpleIterator it;
        props->InitTraversal(it);
        auto *sa = vtkActor::SafeDownCast(slicesA);
        while (vtkProp *p = props->GetNextProp(it))
          if (auto *a = vtkActor::SafeDownCast(p))
            if (sa && a != sa && a->GetShaderProperty() == sa->GetShaderProperty() &&
                a->GetMapper() != sa->GetMapper())
              ownSlices = a;
      }
      vtkPolyData *own =
          ownSlices ? vtkPolyData::SafeDownCast(ownSlices->GetMapper()->GetInputDataObject(0, 0))
                    : nullptr;
      check(!has_prop(other_eye, slicesA) && own && own->GetNumberOfPoints() > 0,
            "own camera: the volslice node draws slices of its own, over its shaders",
            own ? std::to_string(own->GetNumberOfPoints()) + " points" : "none");
      check(has_prop(same_eye, slicesA),
            "camera: main: the volslice node drawn as the main view draws it");

      // The volren node: a raycast of its own in every view, camera: main too (its size is its
      // own), on a quad of its own over the node's shaders. Until every renderer's raycast has
      // landed and matches its camera (bounded: a raycast on a slow machine takes frames).
      auto vr = std::dynamic_pointer_cast<cvc::gl::VolRenNode>(sg.getGraphics("raycast"));
      check(vr != nullptr, "the volren node is a VolRenNode");
      const auto settle = [&](const char *what) {
        int settled = 0, f = 0;
        for (; f < 3000 && settled < 3; ++f) {
          rt.step(kDt);
          std::this_thread::sleep_for(std::chrono::milliseconds(2));
          settled = vr && vr->converged() ? settled + 1 : 0;
        }
        check(settled >= 3, std::string("volren: ") + what + ", every renderer's raycast lands",
              std::to_string(f) + " frames");
      };
      settle("the looks document");
      const auto own_quad = [&](vtkRenderer *r) -> vtkActor * {
        auto *own = vtkActor::SafeDownCast(raycastA);
        vtkPropCollection *props = r->GetViewProps();
        vtkCollectionSimpleIterator it;
        props->InitTraversal(it);
        while (vtkProp *p = props->GetNextProp(it))
          if (auto *a = vtkActor::SafeDownCast(p))
            if (own && a != own && a->GetShaderProperty() == own->GetShaderProperty())
              return a;
        return nullptr;
      };
      if (vr) {
        check(vr->viewCount() == 3, "volren: a raycast for each of the three views",
              std::to_string(vr->viewCount()));
        for (vtkRenderer *r : {moved, other_eye, same_eye}) {
          cvc::gl::VolRenNode::view_stats s;
          const bool held = vr->viewStats(r, s);
          vtkActor *quad = own_quad(r);
          check(held && s.applied >= 1 && s.converged && s.width >= 2 && s.height >= 2,
                "volren: the view shows a raycast of its camera at its size",
                std::to_string(s.applied) + " applied, " + std::to_string(s.width) + "x" +
                    std::to_string(s.height));
          auto *ownActor = vtkActor::SafeDownCast(raycastA);
          check(!has_prop(r, raycastA) && quad && ownActor &&
                    quad->GetMapper() != ownActor->GetMapper(),
                "volren: the view draws a quad of its own over the node's shaders, not the node's");
        }
        // Its raster is the view's size times resolution_scale, not the main view's.
        cvc::gl::VolRenNode::view_stats so;
        vr->viewStats(other_eye, so);
        const int *osz = other_eye->GetSize();
        check(so.width ==
                      std::max(2, static_cast<int>(std::lround(osz[0] * vr->resolutionScale()))) &&
                  so.height ==
                      std::max(2, static_cast<int>(std::lround(osz[1] * vr->resolutionScale()))),
              "volren: a view's raster is its own size times resolution_scale",
              std::to_string(so.width) + "x" + std::to_string(so.height) + " for a " +
                  std::to_string(osz[0]) + "x" + std::to_string(osz[1]) + " view");

        // A view whose camera does not move does not raycast again, however many frames draw.
        for (int f = 0; f < 20; ++f)
          rt.step(kDt);
        cvc::gl::VolRenNode::view_stats later;
        vr->viewStats(other_eye, later);
        check(later.launched == so.launched && later.applied == so.applied,
              "volren: a view whose camera does not move does not raycast again",
              std::to_string(so.launched) + " -> " + std::to_string(later.launched) +
                  " launched over 20 frames");
        // ... and one whose camera moves does, while the others stay as they are.
        cvc::gl::VolRenNode::view_stats sameBefore;
        vr->viewStats(same_eye, sameBefore);
        vm.viewport("other_eye").camera().dolly(1.0);
        settle("the other_eye view's camera dollied");
        vr->viewStats(other_eye, later);
        cvc::gl::VolRenNode::view_stats sameAfter;
        vr->viewStats(same_eye, sameAfter);
        check(later.launched > so.launched && later.applied > so.applied,
              "volren: a view whose camera moves raycasts again",
              std::to_string(so.launched) + " -> " + std::to_string(later.launched) + " launched");
        check(sameAfter.launched == sameBefore.launched,
              "volren: another view's camera moving does not raycast this one",
              std::to_string(sameBefore.launched) + " -> " + std::to_string(sameAfter.launched));

        // On CUDA, the views' jobs share the node's raycaster and the device.
        if (cvc::volren::raycast_cuda_available()) {
          vr->setBackend(cvc::volren::backend::cuda);
          cvc::gl::VolRenNode::view_stats cpu[3];
          vtkRenderer *rs3[3] = {moved, other_eye, same_eye};
          for (int i = 0; i < 3; ++i)
            vr->viewStats(rs3[i], cpu[i]);
          vr->invalidateVolumeData(); // every renderer raycasts again
          settle("on CUDA");
          bool all = true;
          for (int i = 0; i < 3; ++i) {
            cvc::gl::VolRenNode::view_stats s;
            all = all && vr->viewStats(rs3[i], s) && s.applied > cpu[i].applied && s.converged;
          }
          check(all && vr->backendUsed() == cvc::volren::backend::cuda,
                "volren on CUDA: every view raycasts again on the device",
                vr->backendUsed() == cvc::volren::backend::cuda ? "cuda" : "not cuda");
          vr->setBackend(cvc::volren::backend::cpu);
        } else {
          std::printf(
              "  (no CUDA device in this build or machine: the CUDA views check skipped)\n");
        }

        // A view that goes releases its prop: explicitly, and when its renderer goes.
        vr->releaseViewProp(same_eye);
        cvc::gl::VolRenNode::view_stats gone;
        check(vr->viewCount() == 2 && !vr->viewStats(same_eye, gone),
              "volren: releaseViewProp drops that view's raycast",
              std::to_string(vr->viewCount()) + " views");
        vtkWeakPointer<vtkActor> otherQuad = own_quad(other_eye);
        vtkWeakPointer<vtkRenderer> otherRenderer = other_eye;
        rt.views().clear(); // the document's views go (a new document does this)
        vr->tick();
        check(!otherRenderer && vr->viewCount() == 0,
              "volren: a view that goes away takes its raycast with it",
              std::to_string(vr->viewCount()) + " views left");
        check(!otherQuad, "volren: ... and its quad is released");
      }
    }
    rt.load(doc.string()); // back to the main document for the teardown below
    for (int f = 0; f < 3; ++f)
      rt.step(kDt);
  }

  // ── a mesh_lab node's parts: its surface tagged surface, its skeleton children skeleton ───────
  if (cvc::gl::ariadne::has_scene_node_type(app, "mesh_lab")) {
    const fs::path parts = dir / "parts.ari";
    std::ofstream(parts) << kPartsDoc;
    for (const std::string &w : rt.load(parts.string()))
      check(false, "the parts document loads without warnings", w);
    // Until both skeletons are drawn (bounded; the run is a sliced task on the app's scheduler).
    const auto drawn = [&](const std::string &id) {
      std::shared_ptr<cvc::gl::GraphicsNode> n = sg.getGraphics(id);
      if (!n)
        return true; // reported below
      const std::string sk = n->stateName("mesh_ops") + ".skeleton";
      return st(sk + ".busy").value() == "0" && st(sk + ".status").value() != "idle";
    };
    for (int f = 0; f < 6000 && !(f > 4 && drawn("plain") && drawn("lab")); ++f) {
      rt.step(kDt);
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    for (int f = 0; f < 3; ++f)
      rt.step(kDt);
    const bool made = vm.hasViewport("skeleton_only") && vm.hasViewport("no_surface") &&
                      vm.hasViewport("lab_only");
    check(made, "the parts document's views exist");
    if (made) {
      vtkRenderer *skel = vm.viewport("skeleton_only").renderer(),
                  *nosurf = vm.viewport("no_surface").renderer(),
                  *lab = vm.viewport("lab_only").renderer();
      // The node's surface and its two children, as props.
      auto parts_of = [&](const std::string &id) {
        std::array<vtkProp *, 3> p{nullptr, nullptr, nullptr};
        if (std::shared_ptr<cvc::gl::GraphicsNode> n = sg.getGraphics(id)) {
          p[0] = n->prop();
          if (auto c = n->findChildByName(id + "_strands"))
            p[1] = c->prop();
          if (auto c = n->findChildByName(id + "_sheets"))
            p[2] = c->prop();
        }
        return p;
      };
      const std::array<vtkProp *, 3> P = parts_of("plain"), L = parts_of("lab");
      check(P[0] && P[1] && P[2] && L[0] && L[1] && L[2],
            "each mesh_lab has its surface and its two skeleton children");
      const auto in = [&](vtkRenderer *r, const std::array<vtkProp *, 3> &p, bool surface,
                          bool children) {
        return has_prop(r, p[0]) == surface && has_prop(r, p[1]) == children &&
               has_prop(r, p[2]) == children;
      };
      check(in(skel, P, false, true), "show [skeleton]: an untagged mesh_lab's skeleton alone");
      check(in(skel, L, false, false),
            "show [skeleton]: a mesh_lab tagged lab is out, children and all (its tags hold for "
            "its subtree)");
      check(in(nosurf, P, false, true) && in(nosurf, L, false, true),
            "hide [surface]: every mesh_lab's skeleton without its surface, tagged or not");
      check(in(lab, P, false, false), "show [lab]: the untagged mesh_lab's parts are out");
      check(in(lab, L, true, true), "show [lab]: the mesh_lab tagged lab is in, surface and all");
      // show [skeleton] is framed on the skeleton, which has bounds only once its run is done:
      // the view waits for them rather than framing on whatever else it holds first.
      double lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
      bool any = false;
      if (std::shared_ptr<cvc::gl::GraphicsNode> n = sg.getGraphics("plain"))
        for (const char *part : {"_strands", "_sheets"})
          if (auto c = n->findChildByName(std::string("plain") + part)) {
            const cvc::bounding_box bb = c->getWorldBoundingBox();
            if (bb.isNull())
              continue;
            const double b[6] = {bb.minx, bb.maxx, bb.miny, bb.maxy, bb.minz, bb.maxz};
            for (int i = 0; i < 3; ++i) {
              lo[i] = any ? std::min(lo[i], b[2 * i]) : b[2 * i];
              hi[i] = any ? std::max(hi[i], b[2 * i + 1]) : b[2 * i + 1];
            }
            any = true;
          }
      double eye[3], focal[3], up[3];
      vm.viewport("skeleton_only").camera().getPose(eye, focal, up);
      double off = 0.0, size = 0.0;
      for (int i = 0; i < 3; ++i) {
        off = std::max(off, std::fabs(focal[i] - 0.5 * (lo[i] + hi[i])));
        size = std::max(size, hi[i] - lo[i]);
      }
      check(any && off <= 0.01 * size, "show [skeleton] is framed on the skeleton, once it has one",
            "focal (" + std::to_string(focal[0]) + ", " + std::to_string(focal[1]) + ", " +
                std::to_string(focal[2]) + "), skeleton centre (" +
                std::to_string(0.5 * (lo[0] + hi[0])) + ", " +
                std::to_string(0.5 * (lo[1] + hi[1])) + ", " +
                std::to_string(0.5 * (lo[2] + hi[2])) + ")");
    }
    rt.load(doc.string()); // back to the main document for the teardown below
    for (int f = 0; f < 3; ++f)
      rt.step(kDt);
  }

  // A hidden world (AriRuntime::set_world_hidden, a world link's room drawing the document's
  // world): its vehicles are left out of the main view and of every viewport of the main scene,
  // each draw, while their nodes stay as they are; the document's own hide: still holds; turning
  // it off draws them again as they were.
  if (cvc::physics::backend_available(cvc::physics::backend::jolt)) {
    const fs::path world = dir / "world.ari";
    std::ofstream(world) << kWorldDoc;
    for (const std::string &w : rt.load(world.string()))
      check(false, "the world document loads without warnings", w);
    const cvc::gl::ariadne::RealizedScene *rs = rt.realized();
    for (int f = 0;
         f < 400 && rs && (rs->vehicle_markers.size() < 8 || !sg.getGraphics("entities")); ++f)
      rt.step(kDt);
    rt.app_runtime().pause_world(true); // still, so the frames compare
    for (int f = 0; f < 4; ++f)
      rt.step(kDt);
    rs = rt.realized();
    const bool have = rs && rs->vehicle_markers.size() >= 8 && sg.getGraphics("entities") &&
                      vm.hasViewport("map") && vm.hasViewport("nostatic") && vm.hasViewport("slow");
    check(have, "hidden world: 8 vehicles have nodes, the rest a layer, and the views are there");
    if (have) {
      cvc::gl::Viewport &map = vm.viewport("map"), &nostatic = vm.viewport("nostatic");
      // The vehicles' props: each promoted one's node, and the layer's group (its copies).
      const auto vehicle_props = [&] {
        std::vector<vtkProp *> out;
        for (const auto &[id, chassis] : rs->vehicle_markers)
          if (std::shared_ptr<cvc::gl::GraphicsNode> n = sg.getGraphics(id))
            n->collectViewProps(out, true);
        if (std::shared_ptr<cvc::gl::GraphicsNode> g = sg.getGraphics("entities"))
          g->collectViewProps(out, true);
        return out;
      };
      std::vector<vtkProp *> vprops = vehicle_props();
      const auto in = [&vprops](vtkRenderer *r) {
        std::size_t k = 0;
        for (vtkProp *p : vprops)
          k += has_prop(r, p) ? 1 : 0;
        return k;
      };
      vtkProp *ground = prop("square");
      // A layer's mesh holds more props (its rungs) than a renderer draws: each renderer's own
      // count while the world is drawn is the baseline.
      const std::size_t in_main = in(main), in_map = in(map.renderer());
      std::printf("  hidden world: %zu props, %zu in the main renderer, %zu in the map's\n",
                  vprops.size(), in_main, in_map);
      check(in_main > 0 && in_map > 0,
            "hidden world: drawn, the main view and the map draw its vehicles",
            std::to_string(in_main) + " and " + std::to_string(in_map) + " props");
      check(rt.views().world_hidden_nodes() == 0, "hidden world: drawn, nothing is left out");
      // The pixels of two frames that differ.
      const auto differ = [&](const std::vector<unsigned char> &a,
                              const std::vector<unsigned char> &b) {
        const int W = view.frameWidth(), H = view.frameHeight();
        long n = 0;
        if (a.size() != b.size())
          return -1L;
        for (int y = 0; y < H; ++y)
          for (int x = 0; x < W; ++x) {
            const std::size_t i = (static_cast<std::size_t>(y) * W + x) * 3;
            n += (std::abs(a[i] - b[i]) + std::abs(a[i + 1] - b[i + 1]) +
                  std::abs(a[i + 2] - b[i + 2])) > 24
                     ? 1
                     : 0;
          }
        return n;
      };
      // The world steps on its holon's thread, so on a slow machine (Linux CI's software GL) the
      // pause lands some frames late: step until the frame stops changing before taking the one
      // the checks below compare against.
      {
        std::vector<unsigned char> last = view.frameRGB();
        int still = 0, f = 0;
        for (; f < 300 && still < 3; ++f) {
          rt.step(kDt);
          std::vector<unsigned char> now = view.frameRGB();
          still = differ(last, now) == 0 ? still + 1 : 0;
          last = std::move(now);
        }
        check(still >= 3, "hidden world: the paused world's frame settles",
              std::to_string(f) + " frames");
      }
      const std::vector<unsigned char> drawn = view.frameRGB();
      // Where the world's vehicles are, and the clock's tick: if the main view is not as it was
      // once the world is drawn again, these say whether the world moved meanwhile.
      const auto poses = [&] {
        std::vector<double> out;
        for (const cvc::ariadne::entity_info &e : rs->world->vehicles()->entities()) {
          out.push_back(e.x);
          out.push_back(e.y);
        }
        return out;
      };
      const std::vector<double> drawn_poses = poses();
      const std::uint64_t drawn_tick = app.world_clock().tick();
      // The main renderer's props in the order it draws them: hiding the world and drawing it
      // again must leave them in it (the order decides how coplanar and translucent props blend).
      const auto prop_order = [&] {
        std::vector<vtkProp *> out;
        vtkPropCollection *pc = main->GetViewProps();
        pc->InitTraversal();
        while (vtkProp *q = pc->GetNextProp())
          out.push_back(q);
        return out;
      };
      const std::vector<vtkProp *> drawn_order = prop_order();
      // Inside the main renderer's own draw: an observer after the main view's (lower priority)
      // counts the vehicles' props the draw holds.
      struct peek_t {
        const std::vector<vtkProp *> *props;
        vtkRenderer *r;
        long draws = 0;
        std::size_t most = 0;
      } peek{&vprops, main};
      vtkNew<vtkCallbackCommand> peeker;
      peeker->SetClientData(&peek);
      peeker->SetCallback([](vtkObject *, unsigned long, void *cd, void *) {
        peek_t &k = *static_cast<peek_t *>(cd);
        std::size_t n = 0;
        for (vtkProp *p : *k.props)
          n += has_prop(k.r, p) ? 1 : 0;
        k.most = std::max(k.most, n);
        ++k.draws;
      });
      const unsigned long peek_tag = main->AddObserver(vtkCommand::StartEvent, peeker, -1.0f);
      rt.step(kDt);
      check(peek.draws > 0 && peek.most == in_main,
            "hidden world: drawn, the main view's draw holds its vehicles",
            std::to_string(peek.most) + " props in " + std::to_string(peek.draws) + " draws");

      // A throttled view (refresh_hz: 0.05) shows its last pixels between draws: hiding the world
      // draws it at once, not 20 s on.
      cvc::gl::Viewport &slow = vm.viewport("slow");
      for (int f = 0; f < 3; ++f)
        rt.step(kDt);
      const long slow0 = slow.draws();
      for (int f = 0; f < 3; ++f)
        rt.step(kDt);
      const long slow_idle = slow.draws() - slow0;
      peek.draws = 0;
      peek.most = 0;
      rt.set_world_hidden(true);
      for (int f = 0; f < 4; ++f)
        rt.step(kDt);
      const long slow_hid = slow.draws() - slow0 - slow_idle;
      check(slow_idle == 0 && slow_hid >= 1,
            "hidden world: a throttled view draws at once when the world is hidden",
            std::to_string(slow_idle) + " draws idle, " + std::to_string(slow_hid) + " after");
      check(peek.draws > 0 && peek.most == 0,
            "hidden world: the main view's draw holds none of them",
            std::to_string(peek.most) + " props in " + std::to_string(peek.draws) + " draws");
      check(rt.world_hidden() && rt.views().world_hidden_nodes() >= rs->vehicle_markers.size(),
            "hidden world: its entities' nodes are left out",
            std::to_string(rt.views().world_hidden_nodes()) + " nodes, " +
                std::to_string(rs->vehicle_markers.size()) + " vehicles");
      check(in(map.renderer()) == 0, "hidden world: the map draws none of its vehicles");
      check(in(main) == in_main,
            "hidden world: they are back in the main renderer after its draw (nothing removed)",
            std::to_string(in(main)) + " of " + std::to_string(in_main));
      check(has_prop(map.renderer(), ground) && !has_prop(nostatic.renderer(), ground),
            "hidden world: the ground is drawn, and a view's hide: [static] still holds");
      const long gone = differ(drawn, view.frameRGB());
      check(gone > 50, "hidden world: the frame changes", std::to_string(gone) + " pixels");

      rt.set_world_hidden(false);
      for (int f = 0; f < 4; ++f)
        rt.step(kDt);
      check(slow.draws() > slow0 + slow_idle + slow_hid,
            "hidden world: ... and again when it is drawn again");
      check(!rt.world_hidden() && rt.views().world_hidden_nodes() == 0 &&
                in(map.renderer()) == in_map && !has_prop(nostatic.renderer(), ground),
            "hidden world: drawn again, the map draws its vehicles and hide: still holds");
      {
        const std::vector<vtkProp *> order = prop_order();
        std::size_t moved_props = 0;
        for (std::size_t i = 0; i < order.size() && i < drawn_order.size(); ++i)
          moved_props += order[i] != drawn_order[i] ? 1 : 0;
        check(order.size() == drawn_order.size() && moved_props == 0,
              "hidden world: drawn again, the main renderer draws its props in the order it did",
              std::to_string(moved_props) + " of " + std::to_string(order.size()) +
                  " props in another place");
      }
      const long back = differ(drawn, view.frameRGB());
      double moved = 0.0;
      if (const std::vector<double> now = poses(); now.size() == drawn_poses.size())
        for (std::size_t i = 0; i < now.size(); ++i)
          moved += std::fabs(now[i] - drawn_poses[i]);
      else
        moved = -1.0; // the fleet changed size
      check(back >= 0 && back <= 20, "hidden world: drawn again, the main view is as it was",
            std::to_string(back) + " pixels differ; the vehicles moved " + std::to_string(moved) +
                " m in all, the clock " + std::to_string(app.world_clock().tick() - drawn_tick) +
                " ticks");

      // Promoted while hidden: a camera that follows the farthest gives it a node, not drawn.
      double eye[3];
      main->GetActiveCamera()->GetPosition(eye);
      std::string far;
      double far_d = -1.0;
      for (const cvc::ariadne::entity_info &e : rs->world->vehicles()->entities())
        if (const double d = std::hypot(e.x - eye[0], e.y - eye[1]); d > far_d) {
          far_d = d;
          far = "vehicle_" + std::to_string(e.id);
        }
      rt.set_world_hidden(true);
      cvc::state::instance(app)(sg.getStatePrefix() + ".viewers.main.camera.track.target")
          .value(far);
      for (int f = 0; f < 4; ++f)
        rt.step(kDt);
      const bool promoted = !far.empty() && sg.getGraphics(far) != nullptr;
      vprops = vehicle_props(); // its node's props too
      peek.draws = 0;
      peek.most = 0;
      rt.step(kDt);
      check(promoted && in(map.renderer()) == 0 && peek.draws > 0 && peek.most == 0,
            "hidden world: one promoted while hidden is drawn by neither the main view nor the map",
            far + (promoted ? " has its node, " : " has no node, ") + std::to_string(peek.most) +
                " props in the main view's draw");
      main->RemoveObserver(peek_tag);
      cvc::state::instance(app)(sg.getStatePrefix() + ".viewers.main.camera.track.target")
          .value("");
      rt.set_world_hidden(false);
    }
    rt.load(doc.string()); // back to the main document for the teardown below
    for (int f = 0; f < 3; ++f)
      rt.step(kDt);
  }

  view.close(); // ~AriRuntime runs after the return below, with the view closed
  return cvcgl_test::finish("cvcgl_ariadne_views");
}

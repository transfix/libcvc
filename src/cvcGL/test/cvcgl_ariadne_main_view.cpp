// cvcgl_ariadne_main_view — an application's scene in the main view (docs/roadmap/ARIADNE_SHELL.md
// 4.4, SH6), run as a host runs a document: AriRuntime + ImGuiBackend over an offscreen
// SceneRenderer. A shell document with a front: key opens two applications with scenes in a
// `mounts:` slot. Checked:
//   - (app-view AS "main") draws that application's scene in the main view: its own viewport
//     (the one its scene window draws into a texture) into the window's frame, the whole window;
//     its scene window is hidden, the document's own main view stops drawing, and the main view's
//     pointer reaches its camera (<sub>.viewers.main.camera);
//   - back in its window, the camera is where the main view left it and the world went on: the
//     same graph, the same clock, never realized again;
//   - putting the other application in the main view sends the first back to its window;
//   - giving the main view back draws the document's own main view again;
//   - closing the application in front lets the main view go;
//   - (ARIADNE_SHELL_SH20.md F7) the main view's camera takes keys only while the main view has the
//     keyboard focus, with arigl's key gate: not while b's window has it, again after a press on
//     the main view, and not while a message box shows;
//   - (ARIADNE_CANVAS_CV10.md 5.4) nor while the document's own arena reads them: A moves the
//     paddle, and not the camera, which lets go of an A it had from before the game.
// Skips (rc 0) where nothing rasterises, unless CVC_REQUIRE_RENDER=1.
#include "../../cvc/tests/temp_path.h"
#include "streaming_test_util.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/arena_host.h>
#include <cvc/ariadne/arena_world.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/input.h>
#include <cvc/core/app.h>
#include <cvc/core/scene_clocks.h>
#include <cvc/core/world_clock.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/Viewport.h>
#include <cvc/gl/ViewportManager.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/gl/ariadne/scene_views.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <imgui_internal.h>
#include <memory>
#include <string>
#include <vector>
#include <vtkCamera.h>
#include <vtkCommand.h>
#include <vtkGenericRenderWindowInteractor.h>
#include <vtkNew.h>
#include <vtkRenderWindow.h>
#include <vtkRenderWindowInteractor.h>
#include <vtkRenderer.h>
#include <vtkSmartPointer.h>

namespace fs = std::filesystem;
using cvcgl_test::check;

namespace {

constexpr int kWidth = 960, kHeight = 720;
constexpr double kDt = 1.0 / 30.0;

// The shell: no scene of its own (the host's black background is its main view), a front: key,
// and the slot. b's scene window is seeded out of the way of the probe point.
const char *kShellDoc = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
front: front
state:
  includes:
    a: { tree: { ariadne_scene: { geometry: "20,40,300,220" } } }
    b: { tree: { ariadne_scene: { geometry: "640,460,300,220" } } }
root:
  - mounts: apps
)";

// An application: a box of its own colour, which its camera frames at the centre, on a dark
// background, and a world clock at 30 Hz with a world (an empty physics one), so its clock ticks.
std::string app_doc(const std::string &name, const char *rgb) {
  return "meta: { name: " + name + ", min_libcvc: \"0.0.0\" }\nscene:\n  chrome: false\n" +
         "  clock: { hz: 30 }\n  physics: { backend: \"null\" }\n" +
         "  background: { top: [0.15, 0.15, 0.15], bottom: [0.15, 0.15, 0.15] }\n" +
         "  nodes:\n    - { node: box, source: { box: { size: [1, 1, 1] } }, material: { color: [" +
         rgb + "] } }\n";
}

struct Host {
  cvc::app app;
  std::unique_ptr<cvc::gl::SceneGraph> sg;
  std::unique_ptr<cvc::gl::SceneRenderer> view;
  std::unique_ptr<cvc::gl::CameraController> cam;
  // The main view's interactor (offscreen there is none): one that runs no loop, as a window's
  // would be, made before the overlay, which takes its events first.
  vtkSmartPointer<vtkGenericRenderWindowInteractor> iren;
  std::unique_ptr<cvc::gl::ImGuiOverlay> ui;
  explicit Host(const char *prefix) {
    app.properties("system.log_verbosity", "0");
    sg = std::make_unique<cvc::gl::SceneGraph>(app, prefix);
    sg->setDiagnosticChromeVisible(false);
    view = std::make_unique<cvc::gl::SceneRenderer>(*sg, kWidth, kHeight, true, "main");
    view->setBackground(0.0, 0.0, 0.0);
    cam = std::make_unique<cvc::gl::CameraController>(*view);
    iren = vtkSmartPointer<vtkGenericRenderWindowInteractor>::New();
    iren->SetRenderWindow(view->renderWindow());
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

// The colour at (x, y) from the top left of the window, 0..255 a channel.
struct Rgb {
  int r = 0, g = 0, b = 0;
};
Rgb pixel(cvc::gl::ViewportManager &vm, int x, int y) {
  const std::vector<unsigned char> rgb = vm.frameRGB(); // rows bottom-up
  const int w = vm.frameWidth(), h = vm.frameHeight();
  Rgb p;
  if (rgb.size() < static_cast<std::size_t>(w) * h * 3 || x < 0 || y < 0 || x >= w || y >= h)
    return p;
  const std::size_t at = (static_cast<std::size_t>(h - 1 - y) * w + x) * 3;
  p.r = rgb[at];
  p.g = rgb[at + 1];
  p.b = rgb[at + 2];
  return p;
}
bool near(const Rgb &p, int r, int g, int b, int tol = 12) {
  return std::abs(p.r - r) <= tol && std::abs(p.g - g) <= tol && std::abs(p.b - b) <= tol;
}
bool reddish(const Rgb &p) { return p.r > p.g + 40 && p.r > p.b + 40; }
bool bluish(const Rgb &p) { return p.b > p.r + 40 && p.b > p.g + 40; }
std::string str(const Rgb &p) {
  return std::to_string(p.r) + "," + std::to_string(p.g) + "," + std::to_string(p.b);
}

bool whole(cvc::gl::Viewport &vp) {
  double r[4];
  vp.region(r);
  return std::fabs(r[0]) < 1e-9 && std::fabs(r[1]) < 1e-9 && std::fabs(r[2] - 1.0) < 1e-9 &&
         std::fabs(r[3] - 1.0) < 1e-9;
}

struct Pose {
  double pos[3] = {0, 0, 0}, focal[3] = {0, 0, 0};
};
Pose pose(cvc::gl::Viewport &vp) {
  Pose p;
  if (vtkCamera *c = vp.renderer()->GetActiveCamera()) {
    c->GetPosition(p.pos);
    c->GetFocalPoint(p.focal);
  }
  return p;
}
bool same(const Pose &a, const Pose &b) {
  for (int i = 0; i < 3; ++i)
    if (std::fabs(a.pos[i] - b.pos[i]) > 1e-6 || std::fabs(a.focal[i] - b.focal[i]) > 1e-6)
      return false;
  return true;
}

#ifdef CVC_ENABLE_IMGUI
// ARIADNE_CANVAS_CV10.md 5.4 the outermost document's arena on the main view: A is the paddle's and
// not the camera's, whose own key it is too. The document has no window, so the main view keeps the
// focus and ImGui wants no key: what stops the camera is the arena.
void arena_keys(const fs::path &dir) {
  std::ofstream(dir / "tier.ari") << R"(meta: { name: Tier, min_libcvc: "0.0.0" }
scene: { chrome: false }
arena:
  kind: bricks@1
  rules: { autolaunch_s: 0 }
  draw: { bind: game }
)";
  Host g("tier");
  if (!g.ui->enabled())
    return; // main() says so
  cvc::gl::ariadne::AriRuntime rt(*g.view, *g.cam, *g.ui);
  rt.set_fixed_clock(true); // the game counts each frame's kDt
  for (const std::string &w : rt.load((dir / "tier.ari").string()))
    check(false, "the document with an arena loads without warnings", w);
  g.cam->attach(g.iren);
  cvc::ariadne::Runtime &core = rt.app_runtime().runtime();
  g.ui->setKeyGate([&core] { return !core.main_view_has_keys(); }); // arigl's

  // A key as arigl's window sends it: to VTK's interactor (the overlay, then the camera), and to
  // the document.
  const auto to_camera = [&g](bool down) {
    g.iren->SetKeyEventInformation(0, 0, 'a', 1, "a");
    g.iren->InvokeEvent(down ? vtkCommand::KeyPressEvent : vtkCommand::KeyReleaseEvent);
  };
  const auto to_document = [&rt](bool down) {
    cvc::ariadne::InputEvent e;
    e.kind = down ? cvc::ariadne::InputEvent::Kind::KeyDown : cvc::ariadne::InputEvent::Kind::KeyUp;
    e.key = "A";
    rt.post_input(e);
  };
  const auto view = [&g] {
    Pose p;
    double up[3];
    g.cam->getPose(p.pos, p.focal, up);
    return p;
  };
  // The game, asked for each time: one that stops goes.
  const auto reads = [&rt] {
    const cvc::ariadne::arena_host *h = rt.app_runtime().arena("tier");
    return h && h->reads_input();
  };
  const auto paddle = [&rt] { // seat 4's, yours, which starts at 12; -1 without a game
    const cvc::ariadne::arena_host *h = rt.app_runtime().arena("tier");
    return h && h->game() ? h->game()->state().seats[3].x : -1.0;
  };

  to_camera(true);
  check(g.cam->keyHeld("a"), "before the game's first frame A reaches the camera");
  rt.step(kDt);
  check(reads(), "the first frame starts the game, which reads the keys");
  to_camera(true); // the key's repeat: the overlay asks the gate as an event comes
  check(!g.cam->keyHeld("a"), "the camera lets go of the A it had");
  to_camera(false);
  rt.step(kDt);
  check(!g.ui->imguiContext()->IO.WantCaptureKeyboard, "ImGui does not want the keyboard");

  const Pose still = view();
  const double from = paddle();
  to_camera(true);
  to_document(true);
  bool held = false;
  for (int i = 0; i < 15; ++i) {
    held = held || g.cam->keyHeld("a");
    rt.step(kDt);
  }
  const double to = paddle();
  check(to > 0.0 && to < from - 1.0, "A moves the paddle",
        std::to_string(from) + " -> " + std::to_string(to));
  check(!held && same(still, view()), "and not the camera");
  to_document(false);
  to_camera(false);

  // The window without the focus: the game reads nothing, and the same A is the camera's.
  core.post_focus_lost();
  rt.step(kDt);
  check(paddle() > 0.0 && !reads(), "the game reads no key behind another window");
  to_camera(true);
  check(g.cam->keyHeld("a"), "A reaches the camera again");
  rt.step(kDt);
  check(!same(still, view()), "and moves it");
  to_camera(false);
  g.ui->setKeyGate({});
}
#endif

} // namespace

int main() {
  const bool require = std::getenv("CVC_REQUIRE_RENDER") != nullptr;
#ifndef CVC_ENABLE_IMGUI
  std::printf("SKIP: no ImGui\n");
  return require ? 1 : 0;
#else
  const cvc_test::TempPath dir("cvcgl_ariadne_main_view");
  fs::create_directories(dir);
  std::ofstream(dir / "shell.ari") << kShellDoc;
  std::ofstream(dir / "a.ari") << app_doc("Red", "0.8, 0.1, 0.1");
  std::ofstream(dir / "b.ari") << app_doc("Blue", "0.1, 0.1, 0.8");

  if (cvc::gl::ariadne::AriRuntime::have_yaml())
    arena_keys(dir);

  Host h("shell");
  if (!h.ui->enabled()) {
    std::printf("SKIP: no ImGui overlay\n");
    return require ? 1 : 0;
  }
  cvc::gl::ariadne::AriRuntime rt(*h.view, *h.cam, *h.ui);
  for (const std::string &w : rt.load((dir / "shell.ari").string()))
    check(false, "the shell loads without warnings", w);
  cvc::state &tree = cvc::state::instance(h.app);
  for (const char *as : {"a", "b"})
    tree(std::string("shell.apps.") + as + ".uri")
        .value((dir / (std::string(as) + ".ari")).generic_string());

  cvc::gl::ViewportManager &vm = h.view->viewportManager();
  const std::string sa = "shell.includes.a", sb = "shell.includes.b";
  bool both = false;
  for (int frame = 0; frame < 20 && !both; ++frame) {
    rt.step(kDt);
    both = vm.hasViewport("mount:" + sa) && vm.hasViewport("mount:" + sb);
  }
  check(both, "both applications' scenes are realized");
  if (!both)
    return cvcgl_test::finish("cvcgl_ariadne_main_view");
  for (int frame = 0; frame < 4; ++frame)
    rt.step(kDt);
  for (const std::string &w : rt.take_warnings())
    check(false, "no warnings while they open", w);
  cvc::gl::ariadne::SceneViews &views = rt.views();
  cvc::gl::Viewport &va = vm.viewport("mount:" + sa);
  cvc::gl::Viewport &vb = vm.viewport("mount:" + sb);
  vtkRenderer *main = h.view->renderer();
  // The centre of the main view, where each scene's camera frames its box, and no window is.
  constexpr int kProbeX = kWidth / 2, kProbeY = kHeight / 2;

  // ── both in their windows ───────────────────────────────────────────────────────────────────
  check(tree(sa + ".ariadne.scene").value() == "1" && tree(sb + ".ariadne.scene").value() == "1",
        "both start in their windows");
  check(va.textured() && vb.textured(), "each drawn into its window's texture");
  check(views.front().empty() && h.cam->inputTarget() == nullptr, "nothing is in front");
  check(near(pixel(vm, kProbeX, kProbeY), 0, 0, 0), "the main view shows the shell's own",
        str(pixel(vm, kProbeX, kProbeY)));

  // a's camera turned in its window, and its world's clock and graph, before the switch.
  va.camera().beginDrag(); // a drag in its window turns it
  va.camera().mouseLook(60, 20);
  va.camera().endDrag();
  rt.step(kDt);
  const Pose before = pose(va);
  cvc::gl::ariadne::SceneSlot slot;
  views.scene("mount:" + sa, slot);
  const cvc::gl::SceneGraph *graph = slot.sg;
  const std::vector<const cvc::gl::ariadne::RealizedScene *> realized = rt.mounted_scenes();
  rt.set_fixed_clock(true);
  const std::uint64_t t0 = cvc::scene_clock(h.app, sa).tick();

  // ── a in the main view ──────────────────────────────────────────────────────────────────────
  rt.run_program("(app-view \"a\" \"main\")");
  for (int i = 0; i < 4; ++i)
    rt.step(kDt);
  check(tree("shell.front").value() == "a", "front: names a", tree("shell.front").value());
  check(tree(sa + ".ariadne.scene").value() == "main", "a's scene is in the main view",
        tree(sa + ".ariadne.scene").value());
  check(views.front() == "mount:" + sa, "the views draw a's scene in the main view", views.front());
  check(va.visible() && !va.textured() && whole(va),
        "its own viewport draws into the window's frame, the whole window");
  check(main && main->GetDraw() == 0, "the shell's own main view is not drawn under it");
  check(h.cam->inputTarget() == &va.camera(), "the main view's pointer reaches a's camera");
  check(same(before, pose(va)), "its camera is where its window left it");
  check(reddish(pixel(vm, kProbeX, kProbeY)), "the main view shows a's scene (its red box)",
        str(pixel(vm, kProbeX, kProbeY)));
  check(vb.textured() && tree(sb + ".ariadne.scene").value() == "1", "b stays in its window");
  // The main view's interactor turns a's camera, not the host's.
  vtkGenericRenderWindowInteractor *iren = h.iren;
  h.cam->attach(iren);
  check(h.cam->inputTarget() == &va.camera(), "attached, it still hands its input to a's camera");
  {
    const double d0 = va.camera().orbitDistance(), host0 = h.cam->orbitDistance();
    iren->SetEventPosition(kProbeX, kHeight - 1 - kProbeY);
    iren->InvokeEvent(vtkCommand::MouseWheelForwardEvent);
    for (int i = 0; i < 10; ++i)
      rt.step(kDt);
    check(va.camera().orbitDistance() < d0, "a wheel over the main view zooms a's camera",
          std::to_string(d0) + " -> " + std::to_string(va.camera().orbitDistance()));
    check(std::fabs(h.cam->orbitDistance() - host0) < 1e-9, "and not the host's");
  }

  // ── SH20 F7: the camera takes keys only while the main view has the focus ────────────────────
  const auto key = [&](bool down) {
    iren->SetKeyEventInformation(0, 0, 'w', 1, "w");
    iren->InvokeEvent(down ? vtkCommand::KeyPressEvent : vtkCommand::KeyReleaseEvent);
  };
  {
    h.ui->setKeyGate([&rt] { return !rt.app_runtime().runtime().main_view_has_keys(); });
    // A press as arigl posts it: the overlay (ImGui) first, then the document, marked ui when ImGui
    // wanted the pointer there; at (x, y) from the window's top left. ImGui takes its queued input
    // a little at a time (it trickles events: the keys before it hold the press back a frame or
    // two), so the frames run until one has seen the press where it was; its answer is read then,
    // as arigl reads the answer of a frame that saw the pointer.
    const auto press = [&](int x, int y) {
      iren->SetEventPosition(x, kHeight - 1 - y);
      iren->InvokeEvent(vtkCommand::MouseMoveEvent);
      iren->InvokeEvent(vtkCommand::LeftButtonPressEvent);
      const ImGuiIO &io = h.ui->imguiContext()->IO;
      for (int i = 0; i < 10 && !(io.MouseDown[0] && io.MousePos.x == static_cast<float>(x)); ++i)
        rt.step(kDt);
      cvc::ariadne::InputEvent e;
      e.kind = cvc::ariadne::InputEvent::Kind::MouseButtonDown;
      e.button = 1;
      e.x = static_cast<float>(x);
      e.y = static_cast<float>(y);
      e.ui = h.ui->wantsMouse();
      rt.post_input(e);
      iren->InvokeEvent(vtkCommand::LeftButtonReleaseEvent);
      for (int i = 0; i < 3; ++i)
        rt.step(kDt);
    };
    cvc::ariadne::Runtime &core = rt.app_runtime().runtime();
    check(core.focus() == "shell.includes.a" && core.focus_on_main(),
          "a put in front has the focus on the main view", core.focus());
    key(true);
    check(va.camera().keyHeld("w"), "W reaches a's camera");
    key(false);
    press(700, 470); // b's window, in its title bar
    check(core.focus() == "shell.includes.b" && !core.focus_on_main(),
          "b's window clicked: b's focus", core.focus());
    key(true);
    check(!va.camera().keyHeld("w"), "W does not move a's camera");
    key(false);
    press(kProbeX, kProbeY);
    check(core.focus() == "shell.includes.a" && core.focus_on_main(),
          "a press on the main view: a's again", core.focus());
    key(true);
    check(va.camera().keyHeld("w"), "W reaches a's camera again");
    key(false);
    h.ui->setKeyGate({});
  }
  // Where the zoom's glide comes to rest.
  Pose moved = pose(va);
  for (int i = 0; i < 120; ++i) {
    rt.step(kDt);
    const Pose now = pose(va);
    if (same(now, moved))
      break;
    moved = now;
  }

  // ── b takes the main view: a goes back to its window ────────────────────────────────────────
  rt.run_program("(app-view \"b\" \"main\")");
  for (int i = 0; i < 4; ++i)
    rt.step(kDt);
  check(tree("shell.front").value() == "b", "front: names b");
  check(tree(sa + ".ariadne.scene").value() == "1" && tree(sb + ".ariadne.scene").value() == "main",
        "a is back in its window, b in the main view");
  check(va.visible() && va.textured(), "a's window draws its scene into its texture again");
  check(!vb.textured() && whole(vb), "b's own viewport draws the whole frame");
  check(h.cam->inputTarget() == &vb.camera(), "the main view steers b's camera now");
  check(same(moved, pose(va)), "a's camera kept what the main view did to it");
  check(bluish(pixel(vm, kProbeX, kProbeY)), "the main view shows b's scene (its blue box)",
        str(pixel(vm, kProbeX, kProbeY)));
  // SH20 F2 a's scene window came back as a left the main view: behind, without ImGui's focus,
  // asking for nothing; b, put there by the shell, has the focus on the main view (F1).
  const auto nav_name = [&] {
    const ImGuiWindow *nav = h.ui->imguiContext()->NavWindow;
    return std::string(nav ? nav->Name : "-");
  };
  {
    cvc::ariadne::Runtime &core = rt.app_runtime().runtime();
    check(core.focus() == sb && core.focus_on_main(), "b in front has the focus on the main view",
          core.focus());
    check(nav_name().find("@" + sa) == std::string::npos,
          "a's scene window came back without ImGui's focus", nav_name());
    check(tree("shell.ariadne.apps.a.attention").value() != "1", "a asks for no attention");
  }

  // ── the world went on, the same one ─────────────────────────────────────────────────────────
  views.scene("mount:" + sa, slot);
  check(slot.sg == graph, "a's graph is the one it had");
  check(rt.mounted_scenes() == realized, "neither scene was realized again");
  check(cvc::scene_clock(h.app, sa).tick() > t0 + 6, "a's world stepped through the switches",
        std::to_string(cvc::scene_clock(h.app, sa).tick() - t0));
  rt.set_fixed_clock(false);

  // ── given back: the shell's own main view ───────────────────────────────────────────────────
  rt.run_program("(app-view \"b\" \"window\")");
  for (int i = 0; i < 4; ++i)
    rt.step(kDt);
  check(tree("shell.front").value().empty(), "front: is empty");
  check(views.front().empty() && h.cam->inputTarget() == nullptr, "nothing is in front");
  check(tree(sb + ".ariadne.scene").value() == "1" && vb.textured(), "b is back in its window");
  {
    // SH20 F4b b had the focus on the main view: its scene window comes back with it, raised by
    // the Runtime, and ImGui's focus is in it.
    cvc::ariadne::Runtime &core = rt.app_runtime().runtime();
    check(core.focus() == sb && !core.focus_on_main(), "b keeps the focus, in its window",
          core.focus());
    check(nav_name().find("ariadne_scene@" + sb) != std::string::npos,
          "ImGui's focus is in b's scene window", nav_name());
  }
  check(main && main->GetDraw() == 1, "the shell's own main view draws again");
  check(near(pixel(vm, kProbeX, kProbeY), 0, 0, 0), "the main view shows the shell's own again",
        str(pixel(vm, kProbeX, kProbeY)));

  // ── closing the application in front lets the main view go ──────────────────────────────────
  rt.run_program("(app-view \"a\" \"main\")");
  for (int i = 0; i < 4; ++i)
    rt.step(kDt);
  check(h.cam->inputTarget() == &va.camera(), "a in front again");
  tree("shell.apps").removeChild("a");
  for (int i = 0; i < 6; ++i)
    rt.step(kDt);
  check(!vm.hasViewport("mount:" + sa), "closed: its viewport is gone");
  check(tree("shell.front").value().empty(), "front: is empty");
  check(views.front().empty() && h.cam->inputTarget() == nullptr,
        "the main view's pointer is the host camera's again");
  check(main && main->GetDraw() == 1, "the shell's own main view draws again");

  // ── SH20 F7: with a message box up the camera takes no key ──────────────────────────────────
  rt.run_program("(app-view \"b\" \"main\")");
  for (int i = 0; i < 4; ++i)
    rt.step(kDt);
  h.ui->setKeyGate([&rt] { return !rt.app_runtime().runtime().main_view_has_keys(); });
  key(true);
  check(vb.camera().keyHeld("w"), "b in front: W reaches its camera");
  key(false);
  rt.run_program("(message-box \"Sure?\")"); // left up: the test ends with it
  for (int i = 0; i < 4; ++i)
    rt.step(kDt);
  key(true);
  check(!vb.camera().keyHeld("w"), "with a message box up W does not");
  key(false);
  h.ui->setKeyGate({});
  return cvcgl_test::finish("cvcgl_ariadne_main_view");
#endif
}

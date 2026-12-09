// cvcgl_ariadne_shell_apps — the Ariadne shell in place of arigl's gallery (docs/roadmap/
// ARIADNE_SHELL.md SH10), run as `arigl --shell` runs it: AriRuntime + ImGuiBackend over an
// offscreen SceneRenderer, the real components/shell.ari on a catalog of three example documents
// with scenes, driven through ImGui's own input (the pointer on the menu items the backend says it
// drew, ImGuiBackend::set_menu_item_probe). Checked:
//   - nothing in the catalog is loaded at start;
//   - picking each of the three from the Apps menu opens it: its menu joins the bar and its scene
//     is realized at its own sub-prefix, with a viewport of its own, the others still running;
//   - Close, picked from the application's own menu (Apps > its row > Close: ARIADNE_SHELL.md 4.9,
//     SH19, the running application's row is its menu), frees it: its scene and viewport go, the
//     other two run on, and its entry stays in the Apps menu;
//   - picking it from the Apps menu again opens it again, its scene realized anew;
//   - each catalog entry is drawn with an icon or its letter (menu.icon on ImGui).
// Skips (rc 0) where nothing rasterises, unless CVC_REQUIRE_RENDER=1.
#include "../../cvc/tests/temp_path.h"
#include "streaming_test_util.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/ViewportManager.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <string>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#endif

namespace fs = std::filesystem;
using cvcgl_test::check;

namespace {

constexpr int kWidth = 1280, kHeight = 800;
constexpr double kDt = 1.0 / 30.0;

// The three examples: light documents with a scene each.
struct Example {
  const char *slug, *title, *doc;
};
const Example kExamples[] = {
    {"hello", "Hello", "hello.ari"},
    {"clip_planes", "Clip planes", "clip_planes.ari"},
    {"terminal_scene", "Terminal scene", "terminal_scene.ari"},
};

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

#ifdef CVC_ENABLE_IMGUI
// Where each menu title and item was drawn the last time it was (the backend's probe).
struct Drawn {
  struct Rect {
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  };
  std::map<std::string, Rect> at;
  std::map<std::string, int> frame; // the frame it was last drawn in
  int now = 0;
};
#endif

} // namespace

int main() {
  const bool require = std::getenv("CVC_REQUIRE_RENDER") != nullptr;
#ifndef CVC_ENABLE_IMGUI
  std::printf("SKIP: no ImGui\n");
  return require ? 1 : 0;
#else
  const fs::path src = fs::path(__FILE__).parent_path().parent_path().parent_path();
  const fs::path shell = src / "cvc" / "ariadne" / "components" / "shell.ari";
  const fs::path docs = src.parent_path() / "examples" / "ariadne" / "documents";
  if (!fs::exists(shell) || !fs::exists(docs / "hello.ari")) {
    std::printf("SKIP: the sources are not at %s\n", src.string().c_str());
    return 0;
  }
  const cvc_test::TempPath dir("cvcgl_ariadne_shell_apps");
  fs::create_directories(dir);
  {
    std::ofstream cat(dir / "catalog.json");
    cat << "{\"demos\": [\n";
    for (std::size_t i = 0; i < std::size(kExamples); ++i)
      cat << "  {\"slug\": \"" << kExamples[i].slug << "\", \"title\": \"" << kExamples[i].title
          << "\", \"doc\": \"" << (docs / kExamples[i].doc).generic_string() << "\"}"
          << (i + 1 < std::size(kExamples) ? "," : "") << "\n";
    cat << "]}\n";
  }

  Host h("ui"); // the shell's keys are ui.shell.*, its applications ui.includes.<id>
  if (!h.ui->enabled()) {
    std::printf("SKIP: no ImGui overlay\n");
    return require ? 1 : 0;
  }
  cvc::gl::ariadne::AriRuntime rt(*h.view, *h.cam, *h.ui);
  rt.add_component_path((src / "cvc" / "ariadne").string());
  rt.app_runtime().set_document_args({"--catalog", (dir / "catalog.json").string()},
                                     "arigl --shell", true);
  Drawn drawn;
  rt.backend().set_menu_item_probe([&drawn](const std::string &label, const float r[4]) {
    drawn.at[label] = Drawn::Rect{r[0], r[1], r[2], r[3]};
    drawn.frame[label] = drawn.now;
  });
  for (const std::string &w : rt.load(shell.string()))
    check(false, "the shell loads without warnings", w);

  cvc::state &tree = cvc::state::instance(h.app);
  const auto value = [&](const std::string &key) {
    cvc::state *n = tree.findDescendant("ui.shell." + key);
    return n ? n->value() : std::string();
  };
  cvc::gl::ViewportManager &vm = h.view->viewportManager();
  const auto sub = [](const std::string &as) { return "ui.includes." + as; };
  const auto step = [&] {
    ++drawn.now;
    rt.step(kDt);
  };
  // Frames until `done`, or 20 s of the wall: the catalog and each document load on the app's
  // pool, which takes time, not frames.
  const auto step_until = [&](const std::function<bool()> &done) {
    const auto start = std::chrono::steady_clock::now();
    while (!done() && std::chrono::steady_clock::now() - start < std::chrono::seconds(20))
      step();
    return done();
  };
  // A click on `label` as the backend last drew it (this frame or the one before): the pointer
  // there, pressed, released, one event a frame as ImGui takes them. False when it was not drawn.
  const auto click = [&](const std::string &label) {
    const auto it = drawn.at.find(label);
    if (it == drawn.at.end() || drawn.frame[label] < drawn.now - 1)
      return false;
    const float x = (it->second.x0 + it->second.x1) * 0.5f;
    const float y = (it->second.y0 + it->second.y1) * 0.5f;
    ImGui::SetCurrentContext(h.ui->imguiContext());
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(x, y);
    step();
    io.AddMouseButtonEvent(0, true);
    step();
    io.AddMouseButtonEvent(0, false);
    step();
    step();
    return true;
  };
  // Apps > `title`: open the menu, then pick the entry.
  const auto pick = [&](const std::string &menu, const std::string &item) {
    if (!click(menu))
      return false;
    return click(item);
  };

  if (!step_until([&] { return value("catalog") == "3"; })) {
    check(false, "the catalog is read", "shell.catalog = " + value("catalog"));
    return cvcgl_test::finish("cvcgl_ariadne_shell_apps");
  }
  step();
  if (!h.ui->enabled()) { // ImGui's GL backend could not start on this context
    std::printf("SKIP: nothing rasterises\n");
    return require ? 1 : 0;
  }
  check(tree.findDescendant("ui.shell.apps") == nullptr ||
            tree.findDescendant("ui.shell.apps")->childNames().empty(),
        "nothing in the catalog is loaded at start");
  check(drawn.at.count("Apps") == 1, "the Apps menu is in the bar");

  // ── three examples opened from the Apps menu ────────────────────────────────────────────────
  for (const Example &e : kExamples) {
    check(pick("Apps", e.title), std::string("Apps > ") + e.title + " is picked from the menu");
    const bool open = step_until([&] {
      return value(std::string("apps.") + e.slug + ".status") == "open" &&
             vm.hasViewport("mount:" + sub(e.slug));
    });
    check(open, std::string(e.title) + " opens, its scene realized with a viewport of its own",
          "status " + value(std::string("apps.") + e.slug + ".status") + ", error " +
              value(std::string("apps.") + e.slug + ".error"));
  }
  for (const Example &e : kExamples)
    check(vm.hasViewport("mount:" + sub(e.slug)), std::string(e.title) + " runs beside the others");
  for (const Example &e : kExamples)
    check(drawn.at.count(e.title) == 1,
          std::string(e.title) + " is drawn in the Apps menu (with its icon or its letter)");

  // ── Close one from its own menu ──────────────────────────────────────────────────────────────
  const Example &closed = kExamples[1];
  const std::string name = [&] {
    cvc::state *n = tree.findDescendant(std::string("ui.ariadne.apps.") + closed.slug + ".name");
    return n ? n->value() : std::string();
  }();
  check(!name.empty(), "the application's name is mirrored (ariadne.apps.<id>.name)", name);
  // SH19 no title of its own in the bar: Apps > its row (the catalog's title) > Close.
  check(click("Apps") && pick(closed.title, "Close " + name), "Apps > its row > Close is picked",
        name);
  const bool freed = step_until([&] {
    return value(std::string("apps.") + closed.slug + ".uri").empty() &&
           !vm.hasViewport("mount:" + sub(closed.slug));
  });
  check(freed, std::string(closed.title) + " is closed: its scene and its viewport are freed");
  for (const Example &e : kExamples)
    if (&e != &closed)
      check(vm.hasViewport("mount:" + sub(e.slug)), std::string(e.title) + " runs on");
  check(click("Apps") && drawn.frame[closed.title] >= drawn.now - 2,
        "its entry stays in the Apps menu");
  click("Apps"); // and shut it again

  // ── and open again ───────────────────────────────────────────────────────────────────────────
  check(pick("Apps", closed.title), std::string("Apps > ") + closed.title + " again");
  check(step_until([&] {
          return value(std::string("apps.") + closed.slug + ".status") == "open" &&
                 vm.hasViewport("mount:" + sub(closed.slug));
        }),
        std::string(closed.title) + " opens again, its scene realized anew");
  for (const std::string &w : rt.take_warnings())
    std::printf("  warning: %s\n", w.c_str());
  fs::remove_all(dir);
  return cvcgl_test::finish("cvcgl_ariadne_shell_apps");
#endif
}

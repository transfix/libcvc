// The order of applications' windows when each application runs in a process of its own
// (docs/roadmap/ARIADNE_SHELL_SH17.md 4.2) and the first one's process answers last, on a bare
// ImGui context (no GL). ari-sandbox-test holds the first application's process until this test
// lets it go (--test-hold), so which one is slow is never a matter of time. The second is open
// and has the keyboard by then: the first opens behind it and leaves the keyboard where it is, its
// scene's window too, which comes some frames later. What it opens after that is in front.
#include "../../cvc/tests/temp_path.h"

#include <chrono>
#include <cstdio>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/sandbox_process.h>
#include <cvc/ariadne/scene.h>
#include <cvc/ariadne/scene_adapter.h>
#include <cvc/core/app.h>
#include <cvc/core/process.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h> // ImGuiWindow: display order, NavWindow
#endif

namespace ari = cvc::ariadne;
namespace fs = std::filesystem;

namespace {

int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++failures;
}

#ifdef CVC_ENABLE_IMGUI
const char *const kShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    processes: { own: true }
)";

// A host that draws every application's scene, as far as the shell can tell: each one's scene
// window shows once it has, some frames after the application opens.
struct Scenes : ari::SceneAdapter {
  void realize(const ari::Scene &, const std::string &, std::vector<std::string> *) override {}
  bool draws_mounts() const override { return true; }
  bool realize_mount(const std::string &, const ari::Scene &, const std::vector<ari::Scene> &,
                     const std::string &, std::vector<std::string> *) override {
    return true;
  }
  void sync_visibility(cvc::app &) override {}
  void tick() override {}
};

// An application with a window, a second one it keeps closed, and a scene.
std::string document(const std::string &name) {
  return "meta: { name: " + name + R"(, min_libcvc: "0.0.0" }
scene:
  nodes:
    - node: ball
      type: geometry
      source: { sphere: 0.5 }
windows:
  - window: )" +
         name + R"(
    id: main
    pos: [200, 160]
    size: [320, 200]
    children:
      - text: body
  - window: )" +
         name + R"( details
    id: details
    pos: [240, 200]
    size: [320, 200]
    children:
      - text: details
)";
}

// The ImGui window of window `id` in application `as`.
ImGuiWindow *window_of(const std::string &as, const std::string &id = "main") {
  return ImGui::FindWindowByName(("###" + id + "@ui.shell.includes." + as).c_str());
}

// `a` is drawn over `b`: later in ImGui's display order.
bool in_front(ImGuiWindow *a, ImGuiWindow *b) {
  return a && b && a->WasActive && b->WasActive &&
         ImGui::FindWindowDisplayIndex(a) > ImGui::FindWindowDisplayIndex(b);
}

struct Session {
  ImGuiContext *ctx = ImGui::CreateContext();
  cvc_test::TempPath dir{"cvcgl_own_process_order"};
  cvc::app app;
  cvc::gl::ImGuiBackend be;
  Scenes scenes;
  ari::AppRuntime art{app, "ui.shell", &scenes};
  Session() {
    cvc::gl::ImGuiBackend::setImGuiContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1000.0f, 700.0f);
    io.IniFilename = nullptr;
    unsigned char *px = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h); // builds the font atlas; no renderer needed
    fs::create_directories(dir);
    std::ofstream(dir / "shell.ari", std::ios::binary) << kShell;
    for (const char *as : {"first", "second", "third"})
      std::ofstream(dir / (std::string(as) + ".ari"), std::ios::binary) << document(as);
    ari::SandboxOptions o;
    o.binary = cvc::process::self_path().parent_path() / "ari-sandbox-test";
#ifdef _WIN32
    o.binary += ".exe";
#endif
    o.extra_args = {"--test-hold", "first", (dir / "go").string()};
    o.confine = false;       // the file is read before the process would confine itself, either way
    o.hello_timeout = 120.0; // held for as long as this test takes to look
    art.set_backend(be);
    art.runtime().set_sandbox_options(o);
    art.load((dir / "shell.ari").string());
  }
  ~Session() {
    cvc::gl::ImGuiBackend::setImGuiContext(nullptr); // with a shared imgui this clears ours too
    ImGui::DestroyContext(ctx);
  }
  std::string val(const std::string &path) {
    const cvc::state *n = cvc::state::instance(app).findDescendant(path);
    return n ? const_cast<cvc::state *>(n)->value() : std::string();
  }
  void put(const std::string &path, const std::string &value) {
    cvc::state::instance(app)(path).value(value);
  }
  void ask(const std::string &as) {
    put("ui.shell.apps." + as + ".uri", (dir / (as + ".ari")).generic_string());
  }
  std::string status(const std::string &as) { return val("ui.shell.apps." + as + ".status"); }
  void frame() {
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(990.0f, 690.0f);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    art.runtime().render();
    ImGui::Render();
    art.drain(); // realizes the scenes of the applications that opened
  }
  void frames(int n) {
    for (int i = 0; i < n; ++i)
      frame();
  }
  template <class Pred> bool until(Pred pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!pred() && std::chrono::steady_clock::now() < deadline) {
      frame();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    frames(3);
    return pred();
  }
  bool opened(const std::string &as) {
    const bool open = until([&] { return status(as) == "open" || status(as) == "refused"; }) &&
                      status(as) == "open";
    if (!open)
      std::printf("     %s: %s %s\n", as.c_str(), status(as).c_str(),
                  val("ui.shell.apps." + as + ".error").c_str());
    return open;
  }
};
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  if (!ari::sandbox_processes_available()) {
    std::printf("skip: libcvc built without sandbox processes\n");
    return 0;
  }
  Session s;
  for (const char *as : {"first", "second", "third"})
    s.put(std::string("ui.shell.includes.") + as + ".tree.details.open", "0");
  s.ask("first");
  s.ask("second");
  chk(s.opened("second"), "the second application opens");
  chk(s.status("first") == "starting", "while the first one's process is held");
  ImGuiWindow *const second = window_of("second");
  ImGuiWindow *const second_scene = window_of("second", "ariadne_scene");
  chk(in_front(second_scene, second), "its window is drawn, and its scene's in front of it");
  chk(!window_of("first") && !window_of("first", "ariadne_scene"), "and none of the first one's");
  chk(second_scene && GImGui->NavWindow == second_scene, "the second has the keyboard");

  std::ofstream(s.dir / "go").put('1');
  chk(s.opened("first"), "the first application opens once its process answers");
  ImGuiWindow *const first = window_of("first");
  chk(in_front(second, first), "behind the second, which was asked for after it");
  chk(in_front(second_scene, first), "and behind its scene's window");
  ImGuiWindow *const first_scene = window_of("first", "ariadne_scene");
  chk(in_front(second, first_scene) && in_front(second_scene, first_scene),
      "its scene's window, which comes later, is behind them too");
  chk(in_front(first_scene, first), "in front of its own");
  chk(second_scene && GImGui->NavWindow == second_scene, "the keyboard stays where it was");

  // From now on its windows are as any other's.
  s.put("ui.shell.includes.first.tree.details.open", "1");
  s.frames(3);
  chk(in_front(window_of("first", "details"), second_scene), "a window it opens later is in front");
  s.put("ui.shell.includes.first.tree.main.raise", "1");
  s.frames(3);
  chk(in_front(first, second_scene), "and one that is raised");

  s.ask("third");
  chk(s.opened("third"), "a third application, asked for last, opens");
  chk(in_front(window_of("third"), first) && in_front(window_of("third"), second_scene),
      "in front of both");

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}

// ImGuiBackend and request.open (docs/roadmap/ARIADNE_SHELL.md 4.12, transfix/libcvc#2029) on a
// bare ImGui context (no GL), clicked through ImGui's own input. Two catalog applications are open
// at the same place, and a document waits on the opening sheet. The feed asks for the other one,
// which is open already: it is raised behind the sheet, in front of the feed and under the sheet,
// and ImGui's focus (NavWindow) stays where it was, on the sheet or on the feed.
#include "../../cvc/tests/temp_path.h"

#include <chrono>
#include <cstdio>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/core/app.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <map>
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
// The shell: a slot that grants request.open and puts keys to the user (the sheet, for a document
// from a file); the feed asks it to open its link 0.3 s after its button is clicked.
const char *const kShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
root:
  - mounts: apps
    grants:
      grant: [request.open]
      ask: [delegate.keys]
    opening: { bind: settings.opening }
)";
const char *const kFeed = R"(meta: { name: Feed, min_libcvc: "0.0.0" }
requires: [{name: request.open, optional: true}]
windows:
  - window: Feed
    pos: [520, 220]
    size: [320, 200]
    children:
      - button: Open it soon
        on: |
          (begin
            (sleep 0.3)
            (set r (app-open (state-get "link")))
            (state-set "front" (if (get-attr r "front") "yes" "no"))
            (state-set "why" (get-attr r "error")))
)";
const char *const kPlain = R"(meta: { name: Plain, min_libcvc: "0.0.0" }
windows:
  - window: Plain
    pos: [520, 220]
    size: [320, 200]
    children:
      - text: plain body
)";
const char *const kKeys = R"(meta: { name: Keys, min_libcvc: "0.0.0" }
requires: [delegate.keys]
root:
  - text: keys
)";

// The ImGui backend, noting where it drew each button, so the test can click it.
struct RecordingBackend : cvc::gl::ImGuiBackend {
  std::map<std::string, ImVec2> at;
  void mark(const char *label) {
    const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    at[label] = ImVec2((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
  }
  bool button(const char *label) override {
    const bool hit = ImGuiBackend::button(label);
    mark(label);
    return hit;
  }
  bool button_with(const char *label, const ari::ButtonLook &look) override {
    const bool hit = ImGuiBackend::button_with(label, look);
    mark(label);
    return hit;
  }
};

// The ImGui window whose visible title is `title` ("<title>###<backend id>").
ImGuiWindow *window_titled(const std::string &title) {
  for (ImGuiWindow *w : GImGui->Windows)
    if (std::string(w->Name).rfind(title + "###", 0) == 0)
      return w;
  return nullptr;
}

// `a` is drawn over `b`: later in ImGui's display order.
bool in_front(const ImGuiWindow *a, const ImGuiWindow *b) {
  return a && b &&
         GImGui->Windows.index_from_ptr(GImGui->Windows.find(const_cast<ImGuiWindow *>(a))) >
             GImGui->Windows.index_from_ptr(GImGui->Windows.find(const_cast<ImGuiWindow *>(b)));
}

struct Session {
  ImGuiContext *ctx = ImGui::CreateContext();
  cvc_test::TempPath dir{"cvcgl_app_open_front"};
  cvc::app app;
  RecordingBackend be;
  ari::AppRuntime art{app, "ui.shell"};
  Session() {
    cvc::gl::ImGuiBackend::setImGuiContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1000.0f, 700.0f);
    io.IniFilename = nullptr;
    unsigned char *px = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h); // builds the font atlas; no renderer needed
    fs::create_directories(dir);
    for (const auto &[name, text] : {std::pair{"shell.ari", kShell}, std::pair{"feed.ari", kFeed},
                                     std::pair{"plain.ari", kPlain}, std::pair{"keys.ari", kKeys}})
      std::ofstream(dir / name, std::ios::binary) << text;
    art.set_backend(be);
    art.load((dir / "shell.ari").string());
    cvc::state::instance(app)("ariadne.limits.action_max_time").value(30.0);
    frame();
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
  void frame(ImVec2 mouse = ImVec2(990.0f, 690.0f), bool down = false) {
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, down);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    art.runtime().render();
    ImGui::Render();
    art.runtime().drain();
  }
  template <class Pred> bool until(Pred pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!pred() && std::chrono::steady_clock::now() < deadline) {
      frame();
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    frame();
    return pred();
  }
  // Press and release at `p`, and let the UI settle a frame.
  void click_at(ImVec2 p) {
    frame(p, false);
    frame(p, true);
    frame(p, false);
    frame(p, false);
  }
  bool click(const std::string &label) {
    const auto it = be.at.find(label);
    if (it == be.at.end())
      return false;
    click_at(it->second);
    return true;
  }
  bool open(const std::string &as) {
    put("ui.shell.apps." + as + ".catalog", "1");
    put("ui.shell.apps." + as + ".uri", (dir / (as + ".ari")).generic_string());
    return until([&] { return val("ui.shell.apps." + as + ".status") == "open"; });
  }
};
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  {
    Session s;
    chk(s.open("plain") && s.open("feed"), "the two catalog applications open");
    s.put("ui.shell.includes.feed.link", (s.dir / "plain.ari").generic_string());
    s.put("ui.shell.apps.keys.uri", (s.dir / "keys.ari").generic_string());
    chk(s.until([&] { return window_titled("Open Keys?") != nullptr; }), "the sheet shows");
    const ImGuiWindow *feed = window_titled("Feed"), *plain = window_titled("Plain");
    const ImGuiWindow *sheet = window_titled("Open Keys?");
    chk(feed && plain && sheet, "the feed's, the plain application's and the sheet's windows");
    chk(in_front(feed, plain), "the feed, opened last, in front of the plain one");

    // The feed is clicked, then the sheet's title: the sheet has the keys when the request comes.
    chk(s.click("Open it soon"), "click the feed's button");
    chk(sheet && GImGui->NavWindow != sheet, "the feed took the keys");
    if (sheet)
      s.click_at(ImVec2(sheet->Pos.x + sheet->Size.x * 0.5f, sheet->Pos.y + 6.0f));
    chk(sheet && GImGui->NavWindow == sheet, "the sheet has the keys");
    chk(s.until([&] { return !s.val("ui.shell.includes.feed.front").empty(); }), "answered");
    chk(s.val("ui.shell.includes.feed.front") == "yes",
        "front #t (" + s.val("ui.shell.includes.feed.why") + ")");
    s.frame();
    chk(in_front(plain, feed), "raised over the feed");
    chk(in_front(sheet, plain), "behind the sheet");
    chk(sheet && GImGui->NavWindow == sheet, "and the sheet keeps the keys");

    // The feed in front with the keys when the request comes: they stay with it.
    s.put("ui.shell.includes.feed.tree.Feed.raise", "1");
    s.put("ui.shell.includes.feed.front", "");
    s.frame();
    s.frame();
    chk(feed && GImGui->NavWindow == feed && in_front(feed, plain), "the feed in front, with keys");
    chk(s.click("Open it soon"), "click the feed's button again");
    chk(s.until([&] { return !s.val("ui.shell.includes.feed.front").empty(); }), "answered");
    chk(s.val("ui.shell.includes.feed.front") == "yes", "front #t again");
    s.frame();
    chk(in_front(plain, feed) && in_front(sheet, plain), "raised over the feed, behind the sheet");
    chk(feed && GImGui->NavWindow == feed, "and the keys stay with the feed");
  }

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}

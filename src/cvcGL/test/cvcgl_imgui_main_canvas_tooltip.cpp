// ImGuiBackend and the main window's canvas's tooltip (ARIADNE_SPEC.md §8.4, docs/roadmap/
// ARIADNE_CANVAS.md 5.1 and 5.2) on a bare ImGui context (no GL). The pointer rests as arigl moves
// it: ImGui sees it, and the document gets each move marked ui when ImGui wanted the pointer
// there. Over a shape and no window, the canvas shows its tooltip as a canvas: widget does: the
// block's tooltip:, its {shape}, {cx}, {cy} and {tip} filled in, else the shape's tip, and a map's
// options (§10.2) with it. Over a window, it shows none. Checked for the document's own canvas, and
// for an application's canvas in front of the shell (CV6), whose tip is its own.
//
// A tooltip is a window ImGui draws on its own, as wide as its text; the test names the text by
// that width, which differs for each tooltip it expects.
#include "../../cvc/tests/temp_path.h"

#include <cfloat>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/core/app.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h> // ImGuiWindow: the tooltip's window and its size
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
// The document's own canvas, one unit a px of the 1000 x 700 window: home a square at 100..300 x
// 100..250 with a tip, docs a circle about (600, 500) with one, and a window over home's right
// half.
const char *const kDesk = R"(meta: { name: Desk, min_libcvc: "0.0.0" }
main_window:
  show: canvas
  color: "#102030"
  canvas:
    bind: icons
    tooltip: "{shape} at {cx},{cy}: {tip}"
state:
  icons:
    shapes:
      home: { kind: rect, x: 100, y: 100, w: 200, h: 150, fill: "#ff0000", tip: the home square }
      docs: { kind: circle, cx: 600, cy: 500, r: 60, fill: "#00ff00", tip: docs }
windows:
  - window: Notes
    pos: [200, 120]
    size: [250, 150]
    children:
      - text: notes body
)";

// A shell whose slot grants request.main_view, and an application whose main_window: shows a
// canvas with no tooltip: home a square at 500..800 x 300..500 with a tip.
const char *const kShell = R"(meta: { name: Shell, min_libcvc: "0.0.0" }
front: shell.front
main_window:
  bind: shell.settings.main_window
  show: color
root:
  - mounts: shell.apps
    grants: [extend.tray, extend.settings, request.main_view]
)";
const char *const kDeskApp = R"(meta: { name: Desk, min_libcvc: "0.0.0" }
requires:
  - {name: request.main_view, optional: true}
main_window:
  show: canvas
  color: "#203040"
  canvas:
    bind: icons
state:
  icons:
    shapes:
      home: { kind: rect, x: 500, y: 300, w: 300, h: 200, fill: "#ff0000", tip: the desk's home }
)";

struct Session {
  ImGuiContext *ctx = ImGui::CreateContext();
  cvc_test::TempPath dir;
  cvc::app app;
  ari::AppRuntime art;
  cvc::gl::ImGuiBackend be;
  Session(const std::string &name, const std::string &scope) : dir(name), art(app, scope) {
    cvc::gl::ImGuiBackend::setImGuiContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1000.0f, 700.0f);
    io.IniFilename = nullptr;
    unsigned char *px = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h); // builds the font atlas; no renderer needed
    fs::create_directories(dir);
    art.set_backend(be);
  }
  ~Session() {
    cvc::gl::ImGuiBackend::setImGuiContext(nullptr); // with a shared imgui this clears ours too
    ImGui::DestroyContext(ctx);
  }
  fs::path write(const std::string &file, const char *text) {
    std::ofstream(dir / file, std::ios::binary) << text;
    return dir / file;
  }
  std::string val(const std::string &path) {
    cvc::state *n = cvc::state::instance(app).findDescendant(path);
    return n ? n->value() : std::string();
  }
  // One frame with the pointer at `p`, as arigl draws it: ImGui sees the pointer, and the move
  // reaches the document marked ui where ImGui wants the pointer. (-1, -1): no pointer, no move.
  void frame(ImVec2 p) {
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(p.x, p.y);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    if (p.x >= 0.0f) {
      ari::InputEvent e;
      e.kind = ari::InputEvent::Kind::MouseMove;
      e.x = p.x;
      e.y = p.y;
      e.ui = io.WantCaptureMouse;
      art.runtime().post_input(e);
    }
    art.runtime().render();
    ImGui::Render();
    for (int i = 0; i < 20; ++i)
      art.runtime().drain();
  }
  // One frame with the pointer still at `p` and no move posted, as arigl posts none for a pointer
  // that does not move, or that left its window (-FLT_MAX: ImGui's no pointer); `ui` runs in it.
  void still(ImVec2 p, const std::function<void()> &ui = {}) {
    ImGuiIO &io = ImGui::GetIO();
    io.AddMousePosEvent(p.x, p.y);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    if (ui)
      ui();
    art.runtime().render();
    ImGui::Render();
    for (int i = 0; i < 20; ++i)
      art.runtime().drain();
  }
  // The pointer resting at `p` long enough for a tooltip to show and settle at its size.
  void rest(ImVec2 p) {
    for (int i = 0; i < 6; ++i)
      frame(p);
  }
  bool until(const std::function<bool()> &pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < deadline) {
      frame(ImVec2(-1.0f, -1.0f));
      if (pred())
        return true;
    }
    return false;
  }
};

// The tooltip showing now, if any: its window (ImGui names them ##Tooltip_<n>).
ImGuiWindow *tooltip() {
  for (ImGuiWindow *w : GImGui->Windows)
    if ((w->Flags & ImGuiWindowFlags_Tooltip) && w->Active && !w->Hidden)
      return w;
  return nullptr;
}

// A tooltip is showing, as wide as `text` and its padding (`pad_x` px a side, else the style's):
// that text, on one line.
bool shows(const std::string &text, float pad_x = -1.0f) {
  const ImGuiWindow *t = tooltip();
  const float pad = pad_x >= 0.0f ? pad_x : ImGui::GetStyle().WindowPadding.x;
  const float want = ImGui::CalcTextSize(text.c_str()).x + 2.0f * pad;
  return t && std::fabs(t->SizeFull.x - want) < 1.5f;
}

std::string seen() {
  const ImGuiWindow *t = tooltip();
  if (!t)
    return "no tooltip";
  char b[64];
  std::snprintf(b, sizeof b, "a tooltip %.0f px wide", t->SizeFull.x);
  return b;
}

void own_canvas() {
  Session s("cvcgl_main_canvas_tip", "ui.desk");
  s.art.load(s.write("desk.ari", kDesk).string());
  s.rest(ImVec2(-1.0f, -1.0f));
  chk(s.val("ui.desk.ariadne.main_window.shows") == "canvas", "the document's canvas is shown");

  s.rest(ImVec2(150.0f, 160.0f)); // home, left of the window
  const std::string home = "home at 150,160: the home square";
  chk(shows(home), "over home and no window: '" + home + "' (" + seen() + ")");
  s.rest(ImVec2(600.0f, 500.0f)); // docs
  const std::string docs = "docs at 600,500: docs";
  chk(shows(docs), "over docs: '" + docs + "' (" + seen() + ")");
  s.rest(ImVec2(260.0f, 200.0f)); // home, under the window
  chk(!tooltip(), "over the window, none (" + seen() + ")");

  // The core's last event says over the canvas, but no move comes: ImGui is asked this frame.
  s.rest(ImVec2(150.0f, 160.0f));
  chk(shows(home), "back over home (" + seen() + ")");
  for (int i = 0; i < 3; ++i)
    s.still(ImVec2(-FLT_MAX, -FLT_MAX)); // it left the OS window, or a finger lifted
  chk(!tooltip(), "the pointer gone, none (" + seen() + ")");
  s.rest(ImVec2(150.0f, 160.0f));
  chk(shows(home), "over home again (" + seen() + ")");
  bool opened = false;
  const auto menu = [&] {
    if (!opened)
      ImGui::OpenPopup("a menu");
    opened = true;
    if (ImGui::BeginPopup("a menu")) {
      ImGui::TextUnformatted("an entry");
      ImGui::EndPopup();
    }
  };
  for (int i = 0; i < 3; ++i)
    s.still(ImVec2(150.0f, 160.0f), menu); // a menu opens under the resting pointer
  chk(!tooltip(), "a menu open under the pointer, none over it (" + seen() + ")");
}

// §10.2 its tooltip: as a map keeps its options: 40 px of padding a side widens it by as much.
void options() {
  Session s("cvcgl_main_canvas_tip_options", "ui.desk");
  std::string doc = kDesk;
  const std::string from = "    tooltip: \"{shape} at {cx},{cy}: {tip}\"\n";
  const std::size_t at = doc.find(from);
  chk(at != std::string::npos, "the document has a tooltip: to give options");
  if (at == std::string::npos)
    return;
  doc.replace(at, from.size(), "    tooltip: { text: \"{tip}\", padding: [40, 6] }\n");
  s.art.load(s.write("desk.ari", doc.c_str()).string());
  s.rest(ImVec2(150.0f, 160.0f)); // home
  chk(shows("the home square", 40.0f), "its padding: 40 px a side (" + seen() + ")");
}

void front_canvas() {
  Session s("cvcgl_main_canvas_tip_front", "ui.shell");
  const fs::path app = s.write("desk.ari", kDeskApp);
  s.art.load(s.write("shell.ari", kShell).string());
  cvc::state::instance(s.app)("ariadne.limits.action_max_time").value(30.0);
  s.frame(ImVec2(-1.0f, -1.0f));
  cvc::state::instance(s.app)("ui.shell.shell.apps.desk.uri").value(app.generic_string());
  const bool open = s.until([&] { return s.val("ui.shell.shell.apps.desk.status") == "open"; });
  chk(open, "the desk opens (" + s.val("ui.shell.shell.apps.desk.status") + ")");
  if (!open)
    return;
  cvc::state::instance(s.app)("ui.shell.shell.settings.main_window.override").value("always");
  ari::LaneProcess p;
  p.program = "(state-set \"answer\" (app-request-view \"main\"))";
  p.name = "ask";
  p.scope = "ui.shell.includes.desk";
  s.art.runtime().start_process(std::move(p));
  const bool front = s.until([&] { return s.val("ui.shell.shell.front") == "desk"; });
  chk(front, "the desk is in front (" + s.val("ui.shell.includes.desk.answer") + ")");
  if (!front)
    return;
  s.rest(ImVec2(-1.0f, -1.0f));
  const std::string shown = s.val("ui.shell.ariadne.main_window.shows");
  chk(shown == "front", "the shell shows it in front (" + shown + ")");

  s.rest(ImVec2(650.0f, 400.0f)); // home
  chk(shows("the desk's home"), "over its home and no window: its tip (" + seen() + ")");
  s.rest(ImVec2(100.0f, 600.0f)); // no shape
  chk(!tooltip(), "over no shape, none (" + seen() + ")");
}
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  own_canvas();
  options();
  front_canvas();
  std::printf("%s (%d failures)\n", failures ? "FAILED" : "PASSED", failures);
  return failures ? 1 : 0;
#endif
}

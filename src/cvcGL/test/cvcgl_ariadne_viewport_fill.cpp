// cvcgl_ariadne_viewport_fill — an Ariadne `viewport`'s `fill:` (docs/ARIADNE.md §5.18): `true`
// makes it the room across by the room left below it in its window, a share ("N%" or a number
// between 0 and 1) the room across by that share of the room below. Run as a host runs a document:
// AriRuntime + ImGuiBackend over an offscreen SceneRenderer. Checked, on the views' regions and the
// windows ImGui keeps:
//   - two views stacked in a grid's first column (the volume_grid component's layout), the first
//     `fill: 50%`, the second `fill: true`, are as wide as the column, the first half the room
//     below it, and the second ends at the window's bottom: the window does not scroll;
//   - the column beside them keeps its width, and the views stay beside it;
//   - when the window is made larger, then smaller, the views follow it, and it never scrolls;
//   - `fill: 0.25` alone in a window is a quarter of its height;
//   - in a window that fits its content a filling view is its width by its height, and the window
//     keeps its size from frame to frame;
//   - so does one that fits a grid of a filling column and a px one holding tabs too wide for it:
//     the tabs do not widen the window, frame after frame, to the view's width; the tabs' group
//     scrolls (scroll: true), and in a window that fits its content it is drawn inline;
//   - a group's scroll: true beside a filling view, its lines taller than the window: the group is
//     a region to the window's bottom that scrolls them, and the window does not scroll.
// Skips (rc 0) where nothing rasterises, unless CVC_REQUIRE_RENDER=1.
#include "../../cvc/tests/temp_path.h"
#include "streaming_test_util.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/gl/CameraController.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/SceneGraph.h>
#include <cvc/gl/SceneRenderer.h>
#include <cvc/gl/Viewport.h>
#include <cvc/gl/ViewportManager.h>
#include <cvc/gl/ariadne/AriRuntime.h>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h> // the windows' rects, scroll and size
#endif

namespace fs = std::filesystem;
using cvcgl_test::check;

namespace {

constexpr int kWidth = 960, kHeight = 720;
constexpr double kDt = 1.0 / 30.0;

// Stack: a grid of a filling column and a 200 px one; in the first, a line of text, a view at half
// the room below, another line, and a view to the bottom. Quarter: one view at a quarter of the
// room. Fits: a window with no size, its view filling. Fit grid: a window with no size and Stack's
// grid, its px column holding a tab bar wider than the column, in a group that scrolls. Scroll:
// Stack's grid, the px column a group that scrolls forty lines.
const char *kDoc = R"(meta:
  name: viewport fill
  min_libcvc: 3.7.0

windows:
  - window: Stack
    id: stack_window
    pos: [10, 10]
    size: [600, 620]
    children:
      - type: group
        id: body
        layout: { kind: grid, col_widths: ["100%", 200] }
        children:
          - type: group
            id: views
            children:
              - text: above
              - { type: viewport, view: top, chrome: false, shadows: false, input: false, width: 150, height: 150, fill: 50% }
              - text: between
              - { type: viewport, view: bottom, chrome: false, shadows: false, input: false, width: 150, height: 150, fill: true }
          - type: group
            id: tools
            children:
              - text: tools
  - window: Quarter
    id: quarter_window
    pos: [630, 300]
    size: [300, 400]
    children:
      - { type: viewport, view: quarter, chrome: false, shadows: false, input: false, fill: 0.25 }
  - window: Fits
    id: fits_window
    pos: [630, 10]
    children:
      - { type: viewport, view: fit, chrome: false, shadows: false, input: false, width: 160, height: 120, fill: true }
  - window: Fit grid
    id: fitgrid_window
    pos: [10, 420]
    children:
      - type: group
        id: fit_body
        layout: { kind: grid, col_widths: ["100%", 200] }
        children:
          - { type: viewport, view: fitgrid, chrome: false, shadows: false, input: false, width: 150, height: 100, fill: true }
          - type: group
            id: fit_tools
            scroll: true
            children:
              - type: tabs
                id: fit_tabs
                children:
                  - { type: group, tab: Probe, children: [ { text: one } ] }
                  - { type: group, tab: Point classes, children: [ { text: two } ] }
                  - { type: group, tab: Contours, children: [ { text: three } ] }
                  - { type: group, tab: Transfer function, children: [ { text: four } ] }
                  - { type: group, tab: Segmentation, children: [ { text: five } ] }
  - window: Scroll
    id: scroll_window
    pos: [480, 420]
    size: [460, 280]
    children:
      - type: group
        id: scroll_body
        layout: { kind: grid, col_widths: ["100%", 160] }
        children:
          - { type: viewport, view: beside, chrome: false, shadows: false, input: false, width: 150, height: 150, fill: true }
          - type: group
            id: scroll_tools
            scroll: true
            children:
              - text: "line {i}"
                repeat: 40

scene:
  chrome: false
  nodes:
    - { node: box, type: geometry, source: { box: { size: [2, 2, 2] } }, material: { color: [0.95, 0.85, 0.1] } }
)";

struct Rect {
  double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  double w() const { return x1 - x0; }
  double h() const { return y1 - y0; }
};

// Where a view shows: its region, y down, in the frame's pixels (UI scale 1).
Rect viewRect(cvc::gl::Viewport &vp) {
  double r[4];
  vp.region(r);
  return {r[0] * kWidth, (1.0 - r[3]) * kHeight, r[2] * kWidth, (1.0 - r[1]) * kHeight};
}

std::string str(const Rect &r) {
  char b[128];
  std::snprintf(b, sizeof b, "[%.1f, %.1f]-[%.1f, %.1f] (%.1f x %.1f)", r.x0, r.y0, r.x1, r.y1,
                r.w(), r.h());
  return b;
}

#ifdef CVC_ENABLE_IMGUI
// The region a group with scroll: true opened in `win` (a child window named "##scroll.<id>").
const ImGuiWindow *scrollRegion(const ImGuiWindow *win) {
  ImGuiContext &g = *ImGui::GetCurrentContext();
  for (int i = 0; i < g.Windows.Size; ++i)
    if (g.Windows[i]->ParentWindow == win && g.Windows[i]->Active &&
        std::string(g.Windows[i]->Name).find("##scroll.") != std::string::npos)
      return g.Windows[i];
  return nullptr;
}

ImGuiWindow *findWindow(const char *id) {
  ImGuiContext &g = *ImGui::GetCurrentContext();
  const std::string tail = std::string("###") + id;
  for (int i = 0; i < g.Windows.Size; ++i) {
    ImGuiWindow *w = g.Windows[i];
    const std::string name = w->Name;
    if (name.size() >= tail.size() &&
        name.compare(name.size() - tail.size(), tail.size(), tail) == 0)
      return w;
  }
  return nullptr;
}
#endif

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

} // namespace

int main() {
  const bool require = std::getenv("CVC_REQUIRE_RENDER") != nullptr;
#ifndef CVC_ENABLE_IMGUI
  std::printf("SKIP: no ImGui\n");
  return require ? 1 : 0;
#else
  const cvc_test::TempPath dir("cvcgl_ariadne_viewport_fill");
  fs::create_directories(dir);
  const fs::path doc = dir / "fill.ari";
  std::ofstream(doc) << kDoc;

  Host h("fill");
  if (!h.ui->enabled()) {
    std::printf("SKIP: no ImGui overlay\n");
    return require ? 1 : 0;
  }
  cvc::gl::ariadne::AriRuntime rt(*h.view, *h.cam, *h.ui);
  for (const std::string &w : rt.load(doc.string()))
    check(false, "the document loads without warnings", w);
  for (int frame = 0; frame < 6; ++frame)
    rt.step(kDt);
  if (!h.ui->enabled()) {
    std::printf("SKIP: nothing rasterises\n");
    return require ? 1 : 0;
  }
  cvc::gl::ViewportManager &vm = h.view->viewportManager();
  std::string names;
  for (const std::string &n : vm.viewportNames())
    names += " " + n;
  for (const char *v : {"top", "bottom", "quarter", "fit", "fitgrid", "beside"})
    if (!check(vm.hasViewport(v), std::string("the view ") + v + " exists", "views:" + names))
      return cvcgl_test::finish("cvcgl_ariadne_viewport_fill");
  ImGui::SetCurrentContext(h.ui->imguiContext());
  ImGuiWindow *stack = findWindow("stack_window");
  ImGuiWindow *quarter = findWindow("quarter_window");
  ImGuiWindow *fits = findWindow("fits_window");
  ImGuiWindow *fitGrid = findWindow("fitgrid_window");
  ImGuiWindow *scroll = findWindow("scroll_window");
  if (!check(stack && quarter && fits && fitGrid && scroll, "the five windows are ImGui's"))
    return cvcgl_test::finish("cvcgl_ariadne_viewport_fill");
  const float pad = ImGui::GetStyle().CellPadding.y;

  // The stacked views, at the window's size and after it is resized: as wide as the column, the
  // top one half the room below it, the bottom one to the window's bottom, and no scroll.
  const auto stacked = [&](const char *when) {
    const Rect top = viewRect(vm.viewport("top")), bottom = viewRect(vm.viewport("bottom"));
    const std::string at = std::string(" (") + when + "): top " + str(top) + ", bottom " +
                           str(bottom) + ", window " + std::to_string(stack->Size.x) + " x " +
                           std::to_string(stack->Size.y);
    const double inner = stack->ContentRegionRect.Max.y; // the content's bottom, unscrolled
    const double column = stack->ContentRegionRect.GetWidth() - 200.0; // less the px column
    check(std::fabs(top.w() - bottom.w()) <= 1.0, "the two views are as wide" + std::string(at));
    check(top.w() > column - 40.0 && top.w() <= column,
          "the views are as wide as their column (" + std::to_string(column) + ")" + at);
    check(top.x0 >= stack->Pos.x && top.x1 < stack->Pos.x + stack->Size.x - 200.0,
          "the views are beside the 200 px column, in the window" + at);
    const double half = 0.5 * (inner - pad - top.y0); // the view floors it
    check(top.h() <= half + 0.01 && top.h() > half - 1.01,
          "fill: 50% is half the room below it (" + std::to_string(half) + ")" + at);
    check(bottom.y0 > top.y1, "the second view is under the first" + at);
    check(std::fabs(bottom.y1 - (inner - pad)) <= 1.0,
          "fill: true runs to the window's bottom, less the cell's padding" + at);
    check(stack->ScrollMax.y == 0.0f && !stack->ScrollbarY,
          "the window does not scroll (" + std::to_string(stack->ScrollMax.y) + ")" + at);
    check(stack->ScrollMax.x == 0.0f, "nor sideways" + at);
  };
  stacked("as authored");

  // Resized larger, then smaller: the views follow.
  const Rect before = viewRect(vm.viewport("top"));
  ImGui::SetWindowSize(stack, ImVec2(720.0f, 700.0f), ImGuiCond_Always);
  for (int frame = 0; frame < 4; ++frame)
    rt.step(kDt);
  const Rect larger = viewRect(vm.viewport("top"));
  check(larger.w() > before.w() + 100.0 && larger.h() > before.h() + 30.0,
        "a larger window gives the views more room: " + str(before) + " -> " + str(larger));
  stacked("larger");
  ImGui::SetWindowSize(stack, ImVec2(420.0f, 360.0f), ImGuiCond_Always);
  for (int frame = 0; frame < 4; ++frame)
    rt.step(kDt);
  const Rect smaller = viewRect(vm.viewport("top"));
  check(smaller.w() < before.w() - 100.0 && smaller.h() < before.h() - 60.0,
        "a smaller window gives them less: " + str(before) + " -> " + str(smaller));
  stacked("smaller");

  // A quarter of the room.
  const Rect q = viewRect(vm.viewport("quarter"));
  const double qTop = q.y0 - quarter->DC.CursorStartPos.y; // what is above it: nothing
  check(std::fabs(qTop) <= 1.0, "the quarter view starts at its window's content: " + str(q));
  const double quarterOf = 0.25 * quarter->ContentRegionRect.GetHeight(); // floored by the view
  check(q.h() <= quarterOf + 0.01 && q.h() > quarterOf - 1.01,
        "fill: 0.25 is a quarter of the room below it: " + str(q) + " of " +
            std::to_string(quarter->ContentRegionRect.GetHeight()));
  check(std::fabs(q.w() - quarter->ContentRegionRect.GetWidth()) <= 1.0,
        "and as wide as the window's content: " + str(q));

  // A window that fits its content: the view is its px size, and the window holds still.
  const Rect f = viewRect(vm.viewport("fit"));
  check(std::fabs(f.w() - 160.0) <= 0.5 && std::fabs(f.h() - 120.0) <= 0.5,
        "in a window that fits its content a filling view is its width by its height: " + str(f));
  const ImVec2 fitSize = fits->Size, gridSize = fitGrid->Size;
  for (int frame = 0; frame < 8; ++frame)
    rt.step(kDt);
  check(fits->Size.x == fitSize.x && fits->Size.y == fitSize.y,
        "and the window keeps its size: " + std::to_string(fitSize.x) + " x " +
            std::to_string(fitSize.y) + " -> " + std::to_string(fits->Size.x) + " x " +
            std::to_string(fits->Size.y));

  // The grid in a window that fits it: its columns' widths, the tabs cut to theirs.
  const Rect fg = viewRect(vm.viewport("fitgrid"));
  const std::string grid = "window " + std::to_string(gridSize.x) + " x " +
                           std::to_string(gridSize.y) + " -> " + std::to_string(fitGrid->Size.x) +
                           " x " + std::to_string(fitGrid->Size.y) + ", view " + str(fg);
  check(std::fabs(fg.w() - 150.0) <= 0.5 && std::fabs(fg.h() - 100.0) <= 0.5,
        "a filling view in a grid in a window that fits it is its width by its height: " + grid);
  check(fitGrid->Size.x == gridSize.x && fitGrid->Size.y == gridSize.y,
        "the window that fits the grid keeps its size: " + grid);
  check(fitGrid->Size.x < 150.0f + 200.0f + 80.0f,
        "and is as wide as its columns, not its tabs at their full widths: " + grid);
  check(scrollRegion(fitGrid) == nullptr,
        "a group that scrolls is drawn inline in a window that fits its content");

  // A group that scrolls beside a filling view: a region to the window's bottom, which scrolls its
  // forty lines; the window does not scroll, and the view runs to its bottom too.
  const ImGuiWindow *region = scrollRegion(scroll);
  const Rect beside = viewRect(vm.viewport("beside"));
  const double scrollBottom = scroll->ContentRegionRect.Max.y - pad;
  if (check(region != nullptr, "a group with scroll: true is a region of its window")) {
    const std::string r = "region " + std::to_string(region->Pos.y) + " + " +
                          std::to_string(region->Size.y) + ", window content to " +
                          std::to_string(scroll->ContentRegionRect.Max.y) + ", view " + str(beside);
    check(std::fabs(region->Pos.y + region->Size.y - scrollBottom) <= 1.0,
          "the region runs to the window's bottom, less the cell's padding: " + r);
    check(region->ScrollMax.y > 0.0f,
          "and scrolls its lines (" + std::to_string(region->ScrollMax.y) + "): " + r);
    check(region->Size.x <= 160.0f + 1.0f && region->Size.x > 120.0f,
          "as wide as its column: " + std::to_string(region->Size.x));
  }
  check(scroll->ScrollMax.y == 0.0f && !scroll->ScrollbarY,
        "the window does not scroll for them (" + std::to_string(scroll->ScrollMax.y) + ")");
  check(std::fabs(beside.y1 - scrollBottom) <= 1.0,
        "the filling view beside them runs to the window's bottom: " + str(beside));

  h.view->close(); // ~AriRuntime runs with the view closed
  return cvcgl_test::finish("cvcgl_ariadne_viewport_fill");
#endif
}

// ImGuiBackend's tables that fill their window (Layout::fill, a type: table's fill:) and the user's
// resize of a window that fits its content, on a bare ImGui context (no GL):
//  - in a window that fits its content, a filling table is its columns' widths, as without fill:,
//    and no rows fit past it (tree.<id>.fit is 0);
//  - a drag of that window's bottom-right corner gives it the user's size: it no longer fits;
//  - then the table's px columns share the window's width in proportion to their widths, its
//    rows' area runs down to what the window draws after it, and the rows that fit are written;
//  - a press on the corner with no drag changes nothing; a double click fits the window again.
#include <cmath>
#include <cstdio>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/state/state.h>
#include <functional>
#include <map>
#include <string>
#include <vector>

#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h> // ImGuiWindow: its flags, size and position
#endif

namespace ari = cvc::ariadne;

namespace {

int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++failures;
}

#ifdef CVC_ENABLE_IMGUI
// The ImGui backend, noting where each text line was drawn (a table's cells are text lines).
struct RecordingBackend : cvc::gl::ImGuiBackend {
  std::map<std::string, ImRect> at;
  void text_line(const char *text) override {
    ImGuiBackend::text_line(text);
    at[text] = ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
  }
};

// Window "Builds" (id "w"), with no size: a filling table "t" of three px columns, 100, 200 and
// 100 wide, over `rows` rows ("a<i>", "b<i>", "c<i>"), and a line after it.
ari::Widget doc(int rows) {
  ari::Widget t =
      ari::table("t",
                 {ari::TableColumn{"one", ari::Track{ari::Unit::Px, 100.0f}, ""},
                  ari::TableColumn{"two", ari::Track{ari::Unit::Px, 200.0f}, ""},
                  ari::TableColumn{"three", ari::Track{ari::Unit::Px, 100.0f}, ""}},
                 std::to_string(rows), {ari::text("a{i}"), ari::text("b{i}"), ari::text("c{i}")});
  t.layout.fill = true;
  ari::Widget w = ari::window("Builds", {t, ari::text("after")});
  w.id = "w";
  w.closable = false;
  w.has_pos = true;
  w.pos_x = 20.0f;
  w.pos_y = 20.0f;
  return ari::group({w});
}

ImGuiWindow *find(const char *id) {
  return ImGui::FindWindowByName((std::string("###") + id).c_str());
}

bool fits(const ImGuiWindow *w) { return (w->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0; }
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  ImGuiContext *ctx = ImGui::CreateContext();
  // libcvcGL may carry its own copy of imgui (a static imgui, as on Windows): hand it this context.
  cvc::gl::ImGuiBackend::setImGuiContext(ctx);
  ImGuiIO &io = ImGui::GetIO();
  io.DisplaySize = ImVec2(1200.0f, 900.0f);
  io.IniFilename = nullptr;
  unsigned char *px = nullptr;
  int w = 0, h = 0;
  io.Fonts->GetTexDataAsRGBA32(&px, &w, &h); // builds the font atlas; no renderer needed
  {
    cvc::app app;
    ari::Runtime rt(app, "ui");
    RecordingBackend be;
    rt.set_backend(&be);
    rt.set_root(doc(3));
    const auto frames = [&](int n, const std::function<void(int)> &input = {}) {
      for (int f = 0; f < n; ++f) {
        io.DeltaTime = 1.0f / 60.0f;
        if (input)
          input(f);
        ImGui::NewFrame();
        rt.render();
        ImGui::Render();
      }
    };
    const auto fit = [&] { return cvc::state::instance(app)("ui.tree.t.fit").value(); };
    const auto col = [&](const char *a, const char *b) { // from one cell's left to the next's
      return be.at[b].Min.x - be.at[a].Min.x;
    };
    frames(4);
    ImGuiWindow *win = find("w");
    chk(win != nullptr, "the window was drawn");
    if (!win)
      return 1;
    chk(fits(win), "a window with no size fits its content");
    const float one = col("a0", "b0"), two = col("b0", "c0");
    chk(std::fabs(one - two / 2.0f) < 12.0f && one > 100.0f && one < 130.0f,
        "in it the columns are their widths: " + std::to_string(int(one)) + " and " +
            std::to_string(int(two)) + " px");
    chk(fit() == "0", "and no rows fit past the table: tree.t.fit " + fit());
    const ImVec2 size0 = win->Size;

    // A press on the corner with no drag: nothing changes.
    const ImVec2 corner(win->Pos.x + win->Size.x - 3.0f, win->Pos.y + win->Size.y - 3.0f);
    frames(3, [&](int f) {
      io.AddMousePosEvent(corner.x, corner.y);
      if (f == 1)
        io.AddMouseButtonEvent(0, true);
      if (f == 2)
        io.AddMouseButtonEvent(0, false);
    });
    frames(30); // half a second: the drag's press below is not a double click with this one
    chk(fits(win) && win->Size.x == size0.x && win->Size.y == size0.y,
        "a press on the corner with no drag leaves the window fitting");

    // A drag of the corner by (300, 240): the window's size is the user's.
    frames(8, [&](int f) {
      const float k = f < 2 ? 0.0f : std::min(1.0f, (f - 1) / 5.0f);
      io.AddMousePosEvent(corner.x + 300.0f * k, corner.y + 240.0f * k);
      if (f == 1)
        io.AddMouseButtonEvent(0, true);
      if (f == 7)
        io.AddMouseButtonEvent(0, false);
    });
    frames(4);
    chk(!fits(win), "dragged by its corner, it no longer fits its content");
    chk(std::fabs(win->Size.x - (size0.x + 300.0f)) < 2.0f &&
            std::fabs(win->Size.y - (size0.y + 240.0f)) < 2.0f,
        "and is the size the drag gave it: " + std::to_string(int(win->Size.x)) + " x " +
            std::to_string(int(win->Size.y)) + " from " + std::to_string(int(size0.x)) + " x " +
            std::to_string(int(size0.y)));
    const float one2 = col("a0", "b0"), two2 = col("b0", "c0");
    chk(one2 > one + 50.0f && std::fabs(two2 / one2 - 2.0f) < 0.15f,
        "the table's columns widen with it, in proportion: " + std::to_string(int(one2)) + " and " +
            std::to_string(int(two2)) + " px");
    const float bottom = win->Pos.y + win->Size.y - ImGui::GetStyle().WindowPadding.y;
    chk(be.at.count("after") && std::fabs(be.at["after"].Max.y - bottom) < 8.0f,
        "the line after the table is at the window's bottom: " +
            std::to_string(int(be.at["after"].Max.y)) + " for " + std::to_string(int(bottom)));
    const int rows = fit().empty() ? -1 : std::stoi(fit());
    chk(rows > 3, "more rows than the three shown fit: tree.t.fit " + fit());

    // A page of the rows that fit: the line after the table stays where it is.
    rt.set_root(doc(rows));
    frames(3);
    chk(std::fabs(be.at["after"].Max.y - bottom) < 8.0f && !win->ScrollbarY,
        "a page of the rows that fit fills the window, with no scroll bar");
    chk(be.at.count("a" + std::to_string(rows - 1)) &&
            be.at["a" + std::to_string(rows - 1)].Max.y <= be.at["after"].Min.y,
        "the last row is above the line after the table");

    // A double click on the corner: it fits its content again.
    const ImVec2 corner2(win->Pos.x + win->Size.x - 3.0f, win->Pos.y + win->Size.y - 3.0f);
    frames(6, [&](int f) {
      io.AddMousePosEvent(corner2.x, corner2.y);
      if (f == 1 || f == 3)
        io.AddMouseButtonEvent(0, true);
      if (f == 2 || f == 4)
        io.AddMouseButtonEvent(0, false);
    });
    frames(4);
    chk(fits(win), "a double click on the corner fits the window to its content again");
    chk(fit() == "0", "and no rows fit past the table again: tree.t.fit " + fit());
  }
  cvc::gl::ImGuiBackend::setImGuiContext(nullptr); // with a shared imgui this clears ours too
  ImGui::DestroyContext(ctx);
  std::printf("cvcgl_imgui_table_fill: %s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}

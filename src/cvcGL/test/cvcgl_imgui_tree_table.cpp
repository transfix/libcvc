// ImGuiBackend's selectable table rows and its tree (SDK-7) on a bare ImGui context (no GL),
// through ImGui's own mouse input:
//   - a click on a row's text selects the row (one Selectable spanning every column under its
//     cells), Ctrl+click toggles one in a multi table (Cmd+click with a Mac's conventions, where
//     Ctrl+click is a right-click), a double-click activates it, and a button in a cell keeps its
//     own click;
//   - a right-click on a row opens the table's menu with that row in `event`, selecting it;
//   - a row is as tall as its tallest cell, from the frame after it first draws;
//   - the tree's nodes: a click on a branch's arrow opens it (its children listed under it), on a
//     node's text selects it, a double-click activates it, a right-click opens the tree's menu.
#include <cstdio>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/state/state.h>
#include <map>
#include <string>
#include <vector>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h>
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
// The ImGui backend, noting each row's Selectable (its rect, whether it was drawn selected), each
// text drawn (its rect), the tree's rect and the nodes it was handed, and the menu items drawn.
struct RecordingBackend : cvc::gl::ImGuiBackend {
  struct Rect {
    ImVec2 min, max;
    ImVec2 centre() const { return ImVec2(0.5f * (min.x + max.x), 0.5f * (min.y + max.y)); }
  };
  std::map<int, Rect> rows;
  std::map<int, bool> row_selected;
  std::map<std::string, Rect> texts;
  Rect tree_rect;
  ari::TreeView view;
  std::vector<std::string> menu_items;
  ari::TableRowEvent begin_table_row(const char *id, int row,
                                     const ari::TableRowOptions &o) override {
    // The Selectable is the last item begin_table_row submits: its rect is the row's.
    const ari::TableRowEvent e = ImGuiBackend::begin_table_row(id, row, o);
    rows[row] = Rect{ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
    row_selected[row] = o.selected;
    return e;
  }
  void text_line(const char *t) override {
    ImGuiBackend::text_line(t);
    texts[t] = Rect{ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
  }
  ari::TreeEvent tree(const char *label, const char *id, const ari::TreeView &v) override {
    const ari::TreeEvent e = ImGuiBackend::tree(label, id, v);
    tree_rect = Rect{ImGui::GetItemRectMin(), ImGui::GetItemRectMax()}; // its group: all of it
    view = v;
    return e;
  }
  std::map<std::string, Rect> menu_rects; // each menu item drawn, its rect (kept across frames)
  bool menu_item_action(const char *label) override {
    menu_items.push_back(label);
    const bool hit = ImGuiBackend::menu_item_action(label);
    menu_rects[label] = Rect{ImGui::GetItemRectMin(), ImGui::GetItemRectMax()};
    return hit;
  }
};

const char *kDoc = R"(meta: { name: tree_table, min_libcvc: 4.0.0 }
state:
  files: { "0": { name: a.raw }, "1": { name: b.raw }, "2": { name: c.raw }, "3": { name: d.raw } }
  data:
    meshes: { skull: { verts: 100 } }
    notes: hi
    volumes: { bunny: { dims: 64 }, head: { dims: 128 } }
windows:
  - window: Files
    id: files_win
    pos: [10, 10]
    size: [420, 300]
    children:
      - type: table
        id: t
        rows: 4
        select: multi
        row_key: files.{i}.name
        on_activate: (state-set "opened" (get-attr event "key"))
        columns:
          - { label: name, width: 160 }
          - { label: open, width: 80 }
          - { label: note, width: 120 }
        cells:
          - text: n{i}
          - type: button
            label: Go
            on: (state-set "pressed" "{i}")
          - text: "{i}"
        context_menu:
          - { menu_item: Remove, on: (state-set "removed" (get-attr event "key")) }
  - window: Data
    id: data_win
    pos: [450, 10]
    size: [300, 400]
    children:
      - type: tree
        id: browser
        bind: data
        on_activate: (state-set "activated" (get-attr event "path"))
        context_menu:
          - { menu_item: Show, on: (state-set "shown" (get-attr event "path")) }
)";

struct Session {
  ImGuiContext *ctx = ImGui::CreateContext();
  cvc::app app;
  ari::Runtime rt{app, "ui"};
  RecordingBackend be;
  // The physical modifier keys held, as a backend reports them: Ctrl (ImGuiMod_Ctrl) and Cmd /
  // Super (ImGuiMod_Super). With `mac` (ImGui's ConfigMacOSXBehaviors, its default on Apple) ImGui
  // swaps them, so Cmd is what reads as io.KeyCtrl, and a Ctrl+click is a right-click; without it
  // Ctrl is io.KeyCtrl. Each session says which, so it runs the same on every platform.
  bool ctrl = false, cmd = false;
  explicit Session(bool mac) {
    cvc::gl::ImGuiBackend::setImGuiContext(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.ConfigMacOSXBehaviors = mac;
    io.DisplaySize = ImVec2(1000.0f, 700.0f);
    io.IniFilename = nullptr;
    unsigned char *px = nullptr;
    int w = 0, h = 0;
    io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    const ari::LoadResult r = ari::load_string(app, kDoc);
    for (const std::string &warn : r.warnings)
      chk(false, "loads without warnings: " + warn);
    ari::seed_state(app, "ui", r.state_seeds); // the state: block, as AppRuntime seeds it
    rt.set_backend(&be);
    rt.set_root(r.root);
    for (int f = 0; f < 4; ++f)
      frame(ImVec2(990.0f, 690.0f), false, false);
  }
  ~Session() {
    cvc::gl::ImGuiBackend::setImGuiContext(nullptr);
    ImGui::DestroyContext(ctx);
  }
  void frame(ImVec2 mouse, bool left, bool right) {
    be.texts.clear();
    be.menu_items.clear();
    ImGuiIO &io = ImGui::GetIO();
    io.AddKeyEvent(ImGuiMod_Ctrl, ctrl);
    io.AddKeyEvent(ImGuiMod_Super, cmd);
    io.AddMousePosEvent(mouse.x, mouse.y);
    io.AddMouseButtonEvent(ImGuiMouseButton_Left, left);
    io.AddMouseButtonEvent(ImGuiMouseButton_Right, right);
    io.DeltaTime = 1.0f / 60.0f;
    ImGui::NewFrame();
    rt.render();
    ImGui::Render();
    rt.drain();
  }
  // The pointer rests on `p` for two frames before it presses, as a hand's does: an item that
  // others may overlap (a row's Selectable) is hovered from the frame after the pointer reaches it,
  // and ImGui's input queue may hold the move back a frame behind a key's change (Ctrl).
  void hover(ImVec2 p) {
    frame(p, false, false);
    frame(p, false, false);
  }
  void click(ImVec2 p) {
    hover(p);
    frame(p, true, false);
    frame(p, false, false);
    frame(p, false, false);
  }
  void double_click(ImVec2 p) {
    hover(p);
    frame(p, true, false);
    frame(p, false, false);
    frame(p, true, false);
    frame(p, false, false);
    frame(p, false, false);
  }
  void right_click(ImVec2 p) {
    hover(p);
    frame(p, false, true);
    frame(p, false, false);
    frame(p, false, false);
  }
  std::string val(const std::string &key) { return cvc::state::instance(app)("ui." + key).value(); }
  // Node i of the tree, as drawn: its line's centre y and its left edge (after the indent).
  ImVec2 node_at(int i, bool arrow) {
    const ImGuiStyle &st = ImGui::GetStyle();
    const int n = static_cast<int>(be.view.nodes.size());
    const RecordingBackend::Rect &r = be.tree_rect;
    const float step = (r.max.y - r.min.y + st.ItemSpacing.y) / static_cast<float>(n > 0 ? n : 1);
    const float y = r.min.y + step * static_cast<float>(i) + 0.5f * (step - st.ItemSpacing.y);
    const float left = r.min.x + st.IndentSpacing * static_cast<float>(be.view.nodes[i].depth);
    const float x = arrow ? left + 0.5f * ImGui::GetFontSize()
                          : left + ImGui::GetTreeNodeToLabelSpacing() + 6.0f;
    return ImVec2(x, y);
  }
  int node(const std::string &id) {
    for (std::size_t i = 0; i < be.view.nodes.size(); ++i)
      if (be.view.nodes[i].id == id)
        return static_cast<int>(i);
    return -1;
  }
};

// The conventions off a Mac (Windows, Linux, the web on them): Ctrl toggles a row.
void desktop_conventions() {
  Session s(false);
  chk(s.be.rows.size() == 4, "a Selectable a row (" + std::to_string(s.be.rows.size()) + ")");
  chk(s.be.rows[0].max.y <= s.be.rows[1].min.y + 1.0f, "row 0 above row 1");
  chk(s.be.rows[1].max.x - s.be.rows[1].min.x > 300.0f,
      "a row's Selectable spans every column (" +
          std::to_string(s.be.rows[1].max.x - s.be.rows[1].min.x) + " px)");

  // A click on a row's text: that row alone; Ctrl+click: toggled; selected rows drawn so.
  s.click(s.be.texts["n1"].centre());
  chk(s.val("tree.t.selected") == "b.raw",
      "a click selects the row (" + s.val("tree.t.selected") + ")");
  chk(s.be.row_selected[1] && !s.be.row_selected[0], "the row is drawn selected");
  s.ctrl = true;
  s.click(s.be.texts["3"].centre()); // the last column's text: the Selectable spans every column
  s.ctrl = false;
  chk(s.val("tree.t.selected") == "b.raw\nd.raw",
      "Ctrl+click on another cell's text adds its row (" + s.val("tree.t.selected") + ")");

  // A button in a row keeps its click: it runs, the selection stays.
  {
    const RecordingBackend::Rect r0 = s.be.rows[0];
    const RecordingBackend::Rect n0 = s.be.texts["n0"];
    // The button cell is the second column: just right of the first column's 160 px.
    s.click(ImVec2(n0.min.x + 160.0f + 20.0f, 0.5f * (r0.min.y + r0.max.y)));
    chk(s.val("pressed") == "0", "the row's button ran (" + s.val("pressed") + ")");
    chk(s.val("tree.t.selected") == "b.raw\nd.raw", "and selected nothing");
  }

  // A double-click activates the row.
  s.double_click(s.be.texts["n2"].centre());
  chk(s.val("opened") == "c.raw", "a double-click activates the row (" + s.val("opened") + ")");

  // A right-click on a row: the table's menu, the row in `event`, the row selected.
  s.right_click(s.be.texts["n0"].centre());
  bool shown = false;
  for (const std::string &m : s.be.menu_items)
    shown = shown || m == "Remove";
  chk(shown, "a right-click on a row opens the table's menu");
  chk(s.val("tree.t.selected") == "a.raw",
      "asked for on a row not selected, it selects it (" + s.val("tree.t.selected") + ")");
  s.click(s.be.menu_rects["Remove"].centre()); // the open menu's item, where it was drawn
  chk(s.val("removed") == "a.raw", "its item runs with the row (" + s.val("removed") + ")");

  // The tree: three top nodes; the arrow opens volumes, its children listed under it.
  chk(s.be.view.nodes.size() == 3,
      "the tree's top nodes (" + std::to_string(s.be.view.nodes.size()) + ")");
  s.click(s.node_at(s.node("volumes"), true));
  chk(s.val("tree.browser.expanded") == "volumes",
      "a click on the arrow opens it (" + s.val("tree.browser.expanded") + ")");
  chk(s.be.view.nodes.size() == 5 && s.node("volumes.head") == 4,
      "its children follow it (" + std::to_string(s.be.view.nodes.size()) + " nodes)");
  chk(s.val("tree.browser.selected").empty(),
      "the arrow selects nothing (" + s.val("tree.browser.selected") + ")");
  s.click(s.node_at(s.node("volumes.bunny"), false));
  chk(s.val("tree.browser.selected") == "volumes.bunny",
      "a click on its text selects it (" + s.val("tree.browser.selected") + ")");
  chk(s.be.view.nodes[static_cast<std::size_t>(s.node("volumes.bunny"))].selected,
      "and it is drawn selected");
  s.double_click(s.node_at(s.node("notes"), false));
  chk(s.val("activated") == "data.notes",
      "a double-click activates it (" + s.val("activated") + ")");
  s.right_click(s.node_at(s.node("volumes.head"), false));
  shown = false;
  for (const std::string &m : s.be.menu_items)
    shown = shown || m == "Show";
  chk(shown, "a right-click on a node opens the tree's menu");
  chk(s.val("tree.browser.selected") == "volumes.head",
      "for that node, selected (" + s.val("tree.browser.selected") + ")");
}

// A Mac's conventions (ConfigMacOSXBehaviors, on Apple by default; any platform here): Cmd+click
// toggles a row, and Ctrl+click is a right-click, so it opens the row's menu.
void mac_conventions() {
  Session m(true);
  m.click(m.be.texts["n1"].centre());
  m.cmd = true;
  m.click(m.be.texts["n3"].centre());
  m.cmd = false;
  chk(m.val("tree.t.selected") == "b.raw\nd.raw",
      "mac: Cmd+click adds the row (" + m.val("tree.t.selected") + ")");
  m.ctrl = true;
  m.click(m.be.texts["n0"].centre());
  m.ctrl = false;
  bool menu = false;
  for (const std::string &item : m.be.menu_items)
    menu = menu || item == "Remove";
  chk(menu, "mac: Ctrl+click opens the row's menu");
  chk(m.val("tree.t.selected") == "a.raw",
      "mac: for that row, selected alone (" + m.val("tree.t.selected") + ")");
}
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("skip: cvcGL built without ImGui\n");
  return 0;
#else
  std::setvbuf(stdout, nullptr, _IONBF, 0); // each line out before anything that might crash
  desktop_conventions();
  mac_conventions();
  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}

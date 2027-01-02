// Ariadne canvas: (Kind::Canvas, docs/roadmap/ARIADNE_CANVAS.md CV2) through the real Runtime walk,
// with a backend that records the CanvasSpec it is handed and reports the pointer over the box.
// Covers reading the list (again only the shapes a program wrote, the whole list after a shape is
// added or deleted, every frame through a link, nothing while it is not drawn), the pointer in
// canvas units and the shape under it in every handler's `event`, pick: and pointer:'s writes, a
// gesture keeping the shape it began on, a disabled canvas, two instances in a repeat:, the text
// form and its lines' clicks, the tooltip, pictures' status, the loader's keys and warnings, and
// two apps each drawing its own canvas on its own thread. CV3: the terminals (FTXUI, tvision) draw
// it as a picture of cells with its texts as cells, rasterized again only when it changed, and hit
// where they drew it.

#include "temp_path.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/canvas.h>
#include <cvc/ariadne/controls.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/input.h>
#include <cvc/ariadne/keys.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/tvision_backend.h>
#include <cvc/ariadne/ui_theme.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace cvc::ariadne;

namespace {

// What a test reads of a spec after the frame (the spec's pointers do not outlive the call).
struct Seen {
  float w = 0, h = 0;
  double fill = 0;
  CanvasView view;
  CanvasFit fit = CanvasFit::Contain;
  bool y_up = false;
  std::size_t shapes = 0, prims = 0;
  std::uint64_t revision = 0;
  std::size_t shapes_read = 0;
  CanvasBuildStats build;
  bool interactive = false;
  int selected = -1;
  CanvasTerminal terminal = CanvasTerminal::Picture;
  std::unordered_map<std::string, std::string> pictures;
  std::vector<std::string> names; // the drawn shapes' names, in drawing order
};

// The least backend the walk needs, recording each canvas's spec, the tooltips and lines. `reports`
// are what the next canvas calls return, in turn (then nothing); `use_default` draws with
// Backend::canvas (the text form), whose buttons report `press_line` as clicked.
struct CanvasBackend : Backend {
  std::vector<Seen> seen;
  std::vector<std::string> lines, tips, buttons;
  std::vector<CanvasEvent> reports;
  bool use_default = false;
  std::string press_line;
  std::string open_menu, pick_item; // a context menu opened this frame, and the item it picks
  float bold_em = 0.6f;             // a bold character's width: another font's may differ alone

  Capabilities capabilities() const override { return {}; }
  bool begin_main_menu_bar() override { return true; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return true; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const Size &, float, bool *) override {
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *t) override { lines.emplace_back(t); }
  void text_value(const char *l, const std::string &v) override {
    lines.push_back(std::string(l) + ": " + v);
  }
  void separator() override {}
  bool button(const char *l) override {
    buttons.emplace_back(l);
    return press_line == l;
  }
  bool menu_item_action(const char *l) override { return !pick_item.empty() && pick_item == l; }
  bool begin_context_menu(const char *, ContextMenuOver, ContextMenuOpen &opened) override {
    if (open_menu.empty())
      return false;
    opened.now = true;
    opened.via = "pointer";
    open_menu.clear();
    return true;
  }
  BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  BoolEdit checkbox(const char *, bool) override { return {}; }
  IntEdit slider_int(const char *, const char *, int, int, int) override { return {}; }
  DoubleEdit slider_double(const char *, const char *, double, double, double,
                           const char *) override {
    return {};
  }
  IndexEdit combo(const char *, int, const std::vector<std::string> &) override { return {}; }
  StringEdit input_text(const char *, const char *, const std::string &, bool) override {
    return {};
  }
  std::array<float, 2> measure_styled_text(const std::string &t, float size_px,
                                           unsigned style) const override {
    std::array<float, 2> m = measure_text(t, size_px);
    if (style & text_style::bold)
      m[0] = bold_em * size_px * static_cast<float>(t.size());
    return m;
  }
  void set_tooltip(const char *t) override { tips.emplace_back(t ? t : ""); }
  CanvasEvent canvas(const char *label, const CanvasSpec &spec) override {
    Seen s;
    s.w = spec.w;
    s.h = spec.h;
    s.fill = spec.fill;
    s.view = spec.view;
    s.fit = spec.fit;
    s.y_up = spec.y_up;
    s.shapes = spec.geo ? spec.geo->shapes.size() : 0;
    s.prims = spec.prims ? spec.prims->size() : 0;
    s.revision = spec.revision;
    s.shapes_read = spec.shapes_read;
    s.build = spec.build;
    s.interactive = spec.interactive;
    s.selected = spec.selected;
    s.terminal = spec.terminal;
    s.pictures = spec.pictures;
    if (spec.geo)
      for (int i : spec.geo->order)
        s.names.push_back(spec.geo->shapes[i].name);
    seen.push_back(std::move(s));
    if (use_default)
      return Backend::canvas(label, spec);
    if (reports.empty())
      return {};
    CanvasEvent e = reports.front();
    reports.erase(reports.begin());
    return e;
  }
  const Seen &last() const { return seen.back(); }
};

void put(cvc::app &app, const std::string &path, const std::string &v) {
  cvc::state::instance(app)(path).value(v);
}
std::string get(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

// A rect `name` at x, y, w, h under doc.<bind>.shapes.
void rect(cvc::app &app, const std::string &bind, const std::string &name, double x, double y,
          double w, double h) {
  const std::string at = "doc." + bind + ".shapes." + name + ".";
  put(app, at + "kind", "rect");
  put(app, at + "x", std::to_string(x));
  put(app, at + "y", std::to_string(y));
  put(app, at + "w", std::to_string(w));
  put(app, at + "h", std::to_string(h));
}

// A canvas of 200 x 200 px showing [0, 0, 100, 100]: two px a unit.
Widget plan(const std::string &bind = "plan") {
  Widget w = canvas("Plan", bind);
  w.canvas.w = 200;
  w.canvas.h = 200;
  w.canvas.view_given = true;
  w.canvas.view = CanvasView{0, 0, 100, 100};
  return w;
}

// A Runtime over a CanvasBackend. Member order: the backend outlives the Runtime.
struct Doc {
  cvc::app app;
  CanvasBackend be;
  Runtime rt{app, "doc"};
  explicit Doc(Widget w) {
    rt.set_backend(&be);
    rt.set_root(group({window("W", {std::move(w)})}));
  }
  explicit Doc(std::vector<Widget> ws) {
    rt.set_backend(&be);
    rt.set_root(group({window("W", std::move(ws))}));
  }
  const Seen &frame() {
    be.seen.clear();
    be.tips.clear();
    rt.render();
    EXPECT_GE(be.seen.size(), 1u);
    return be.last();
  }
  // Drain until `path` holds `want` (a program's writes land a pump or two after it is queued).
  void drain_until(const std::string &path, const std::string &want) {
    for (int i = 0; i < 20 && get(app, path) != want; ++i)
      rt.drain();
  }
};

// Whether the loader reads YAML here (libcvc can be built without yaml-cpp).
bool have_yaml() {
  cvc::app app;
  return load_string(app, "windows: []\n").ok;
}

CanvasEvent at(float x, float y) {
  CanvasEvent e;
  e.hovered = true;
  e.x = x;
  e.y = y;
  return e;
}
CanvasEvent click(float x, float y) {
  CanvasEvent e = at(x, y);
  e.clicked = true;
  e.button = 1;
  return e;
}

// ── 1. reading the list ─────────────────────────────────────────────────────────────────────────

// The backend's font can change under a kept canvas (a `font:` around it, a theme): the texts are
// laid out again, from the shapes as read, even where only one style of it measures another width.
TEST(AriadneCanvas, ANewFontLaysTheTextsOutAgain) {
  Doc d(plan());
  put(d.app, "doc.plan.shapes.t.kind", "text");
  put(d.app, "doc.plan.shapes.t.x", "10");
  put(d.app, "doc.plan.shapes.t.y", "10");
  put(d.app, "doc.plan.shapes.t.runs.0.text", "bold");
  put(d.app, "doc.plan.shapes.t.runs.0.style", "bold");
  put(d.app, "doc.plan.shapes.t.runs.1.text", " and plain");
  const Seen first = d.frame();
  EXPECT_EQ(first.prims, 1u);
  EXPECT_EQ(d.frame().revision, first.revision);
  d.be.bold_em = 0.7f;
  const Seen other = d.frame();
  EXPECT_NE(other.revision, first.revision) << "the plain run starts where the wider bold ends";
  EXPECT_EQ(other.shapes_read, first.shapes_read) << "nothing read again";
  EXPECT_EQ(d.frame().revision, other.revision);
}

// The list is read once; a frame with no write reads nothing; a write to one shape reads that shape
// alone; adding or deleting a shape reads the names again and only the new shape.
TEST(AriadneCanvas, ReadsAgainOnlyTheShapeAProgramWrote) {
  Doc d(plan());
  rect(d.app, "plan", "a", 0, 0, 10, 10);
  rect(d.app, "plan", "b", 20, 0, 10, 10);
  rect(d.app, "plan", "c", 40, 0, 10, 10);
  const Seen first = d.frame();
  EXPECT_EQ(first.shapes_read, 3u);
  EXPECT_EQ(first.names, (std::vector<std::string>{"a", "b", "c"}));
  const Seen same = d.frame();
  EXPECT_EQ(same.shapes_read, 3u) << "nothing written, nothing read";
  EXPECT_EQ(same.revision, first.revision);
  put(d.app, "doc.plan.shapes.b.x", "25");
  const Seen moved = d.frame();
  EXPECT_EQ(moved.shapes_read, 4u) << "b alone";
  EXPECT_NE(moved.revision, first.revision);
  EXPECT_EQ(moved.build.shapes_built, 1u) << "b's leaf changed: built again";
  EXPECT_EQ(moved.build.shapes_placed, 2u) << "a and c re-placed, not built";
  rect(d.app, "plan", "d", 60, 0, 10, 10);
  const Seen added = d.frame();
  EXPECT_EQ(added.shapes_read, 5u) << "d alone";
  EXPECT_EQ(added.names.size(), 4u);
  cvc::state::instance(d.app)("doc.plan.shapes").removeChild("a");
  const Seen gone = d.frame();
  EXPECT_EQ(gone.shapes_read, 5u) << "a deleted: nothing to read";
  EXPECT_EQ(gone.names, (std::vector<std::string>{"b", "c", "d"}));
}

// A shape that follows a link is read every frame: a write to the link's target is signalled under
// the target's path.
TEST(AriadneCanvas, ThroughALinkEveryFrame) {
  Doc d(plan());
  rect(d.app, "plan", "a", 0, 0, 10, 10);
  put(d.app, "data.w", "30");
  cvc::state::instance(d.app)("doc.plan.shapes.a.w")
      .linkTo("data.w", cvc::state::link_mode::transparent);
  const Seen first = d.frame();
  const Seen second = d.frame();
  EXPECT_GT(second.shapes_read, first.shapes_read);
  put(d.app, "data.w", "40");
  const Seen third = d.frame();
  EXPECT_NE(third.revision, second.revision) << "the target's write reached the shape";
}

// ── 2. not drawn ────────────────────────────────────────────────────────────────────────────────

TEST(AriadneCanvas, NotDrawnReadsNothing) {
  Widget w = plan();
  w.visible_when = R"((= (state-get "show") "1"))";
  Doc d(std::move(w));
  rect(d.app, "plan", "a", 0, 0, 10, 10);
  d.be.seen.clear();
  d.rt.render();
  EXPECT_TRUE(d.be.seen.empty()) << "hidden: no canvas call";
  put(d.app, "doc.show", "1");
  const Seen s = d.frame();
  EXPECT_EQ(s.shapes_read, 1u) << "read when first drawn, once";
}

// ── 3. the pointer and the handlers ─────────────────────────────────────────────────────────────

// on_click gets the pointer in px and in canvas units, the shape under it, its own units and its
// groups; the generic pointer handlers do not also fire.
TEST(AriadneCanvas, AClickGetsTheShapeAndThePointInCanvasUnits) {
  Widget w = plan();
  w.on_click = R"((state-set "got" (string.join (list (get-attr event "shape")
      (if (= (int (get-attr event "cx")) 25) "cx" "?")
      (if (= (int (get-attr event "cy")) 30) "cy" "?")
      (if (= (int (get-attr event "lx")) 5) "lx" "?")
      (if (= (int (get-attr event "ly")) 10) "ly" "?")
      (if (= (int (get-attr event "x")) 50) "x" "?") (string.join (get-attr event "parents") "/")
      (str (get-attr event "index")) (str (get-attr event "button"))) " ")))";
  Doc d(std::move(w));
  put(d.app, "doc.plan.shapes.g.kind", "group");
  put(d.app, "doc.plan.shapes.g.translate", "20, 20");
  rect(d.app, "plan", "a", 0, 0, 10, 20);
  put(d.app, "doc.plan.shapes.a.parent", "g");
  d.frame();
  d.be.reports = {click(50, 60)}; // (25, 30) in canvas units: (5, 10) in a's
  d.frame();
  d.drain_until("doc.got", "a cx cy lx ly x g -1 1");
  EXPECT_EQ(get(d.app, "doc.got"), "a cx cy lx ly x g -1 1");
}

// pick: writes .x, .y, .index and .href, then the name, then runs on:; a click on empty space
// writes "" (deselects); the spec names the picked shape.
TEST(AriadneCanvas, PickWritesThePointThenTheNameThenRunsOn) {
  Widget w = plan();
  w.pick = "sel";
  w.on = R"((state-set "seen" (string.join (list (state-get "sel") (state-get "sel.x")) " ")))";
  Doc d(std::move(w));
  rect(d.app, "plan", "a", 10, 10, 10, 10);
  const Seen s = d.frame();
  EXPECT_TRUE(s.interactive);
  EXPECT_EQ(s.selected, -1);
  d.be.reports = {click(30, 30)};
  d.frame();
  EXPECT_EQ(get(d.app, "doc.sel"), "a");
  EXPECT_EQ(get(d.app, "doc.sel.x"), "15");
  EXPECT_EQ(get(d.app, "doc.sel.y"), "15");
  EXPECT_EQ(get(d.app, "doc.sel.index"), "-1");
  d.drain_until("doc.seen", "a 15");
  EXPECT_EQ(get(d.app, "doc.seen"), "a 15") << "on: ran after the writes";
  EXPECT_EQ(d.frame().selected, 0);
  d.be.reports = {click(180, 180)};
  d.frame();
  EXPECT_EQ(get(d.app, "doc.sel"), "") << "empty space deselects";
  EXPECT_EQ(get(d.app, "doc.sel.x"), "90");
}

// pointer: is written while the pointer is over the canvas, only when it changes, and emptied when
// it leaves.
TEST(AriadneCanvas, PointerIsWrittenOnChangeAndEmptiedOnLeaving) {
  Widget w = plan();
  w.canvas.pointer = "hover";
  Doc d(std::move(w));
  rect(d.app, "plan", "a", 10, 10, 10, 10);
  d.frame();
  d.be.reports = {at(30, 30)};
  d.frame();
  EXPECT_EQ(get(d.app, "doc.hover"), "a");
  EXPECT_EQ(get(d.app, "doc.hover.x"), "15");
  put(d.app, "doc.hover.x", "kept"); // written again only on a change
  d.be.reports = {at(30, 30)};
  d.frame();
  EXPECT_EQ(get(d.app, "doc.hover.x"), "kept") << "unchanged: not written";
  d.be.reports = {at(100, 100)};
  d.frame();
  EXPECT_EQ(get(d.app, "doc.hover"), "");
  EXPECT_EQ(get(d.app, "doc.hover.x"), "50");
  d.frame(); // the pointer left
  EXPECT_EQ(get(d.app, "doc.hover.x"), "");
}

// ── 4. a gesture ────────────────────────────────────────────────────────────────────────────────

// A drag names the shape its press landed on for the whole gesture, with the drag in canvas units,
// even once the pointer leaves the shape.
TEST(AriadneCanvas, ADragKeepsItsShapeAfterThePointerLeavesIt) {
  Widget w = plan();
  w.on_drag_start = R"((state-set "start" (get-attr event "shape")))";
  w.on_drag = R"((state-set "drag" (string.join (list (get-attr event "shape")
      (if (= (int (get-attr event "dcx")) 40) "dcx" "?")
      (if (= (int (get-attr event "cx")) 55) "cx" "?"))
      " ")))";
  w.on_drag_end = R"((state-set "end" (get-attr event "shape")))";
  Doc d(std::move(w));
  rect(d.app, "plan", "a", 10, 10, 10, 10);
  d.frame();
  CanvasEvent press = at(30, 30);
  press.drag_started = true;
  press.button = 1;
  CanvasEvent drag = at(110, 30); // off the shape: (55, 15)
  drag.dragging = true;
  drag.dx = 80;
  drag.button = 1;
  CanvasEvent end = at(110, 30);
  end.drag_ended = true;
  end.dx = 80;
  end.button = 1;
  d.be.reports = {press};
  d.frame();
  d.be.reports = {drag};
  d.frame();
  d.be.reports = {end};
  d.frame();
  d.drain_until("doc.end", "a");
  EXPECT_EQ(get(d.app, "doc.start"), "a");
  EXPECT_EQ(get(d.app, "doc.drag"), "a dcx cx");
  EXPECT_EQ(get(d.app, "doc.end"), "a");
}

// A disabled canvas fires nothing and writes nothing.
TEST(AriadneCanvas, ADisabledCanvasFiresNothing) {
  Widget w = plan();
  w.enabled_when = R"((= (state-get "on") "1"))";
  w.pick = "sel";
  w.on_click = R"((state-set "clicked" "1"))";
  Doc d(std::move(w));
  rect(d.app, "plan", "a", 10, 10, 10, 10);
  d.frame();
  d.be.reports = {click(30, 30)};
  d.frame();
  for (int i = 0; i < 5; ++i)
    d.rt.drain();
  EXPECT_EQ(get(d.app, "doc.sel"), "");
  EXPECT_EQ(get(d.app, "doc.clicked"), "");
}

// ── 5. instances ────────────────────────────────────────────────────────────────────────────────

// Two canvases on one list keep their caches and their gestures apart.
TEST(AriadneCanvas, TwoInstancesKeepTheirGesturesApart) {
  Widget a = plan();
  a.id = "one";
  a.on_drag = R"((state-set "one" (get-attr event "shape")))";
  Widget b = plan();
  b.id = "two";
  b.on_drag = R"((state-set "two" (get-attr event "shape")))";
  Doc d(std::vector<Widget>{std::move(a), std::move(b)});
  rect(d.app, "plan", "a", 10, 10, 10, 10);
  rect(d.app, "plan", "b", 50, 50, 10, 10);
  d.frame();
  CanvasEvent pa = at(30, 30), pb = at(110, 110);
  pa.drag_started = pb.drag_started = true;
  d.be.reports = {pa, pb};
  d.frame();
  CanvasEvent da = at(150, 150), db = at(20, 20);
  da.dragging = db.dragging = true;
  d.be.reports = {da, db};
  d.frame();
  d.drain_until("doc.two", "b");
  EXPECT_EQ(get(d.app, "doc.one"), "a");
  EXPECT_EQ(get(d.app, "doc.two"), "b");
}

// In a repeat:, each instance reads its own list and writes its own pick: and pointer: ({i} in
// bind:, pick: and pointer:).
TEST(AriadneCanvas, EachRowOfARepeatHasItsOwn) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  LoadResult r = load_string(app, R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - type: group
        repeat: 2
        children:
          - canvas: Plan
            bind: plans.{i}
            size: [200, 200]
            view: [0, 0, 100, 100]
            pick: plans.{i}.selected
            pointer: plans.{i}.hover
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << (r.warnings.empty() ? "" : r.warnings[0]);
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_root(r.root);
  rect(app, "plans.0", "a", 0, 0, 50, 50);
  rect(app, "plans.1", "b", 50, 50, 50, 50);
  rt.render();
  ASSERT_EQ(be.seen.size(), 2u);
  EXPECT_EQ(be.seen[0].names, std::vector<std::string>{"a"});
  EXPECT_EQ(be.seen[1].names, std::vector<std::string>{"b"});
  be.reports = {CanvasEvent{}, click(150, 150)};
  rt.render();
  EXPECT_EQ(get(app, "doc.plans.1.selected"), "b");
  EXPECT_EQ(get(app, "doc.plans.1.hover"), "b");
  EXPECT_EQ(cvc::state::instance(app).findDescendant("doc.plans.0.selected"), nullptr)
      << "the first row was not clicked";
}

// A mounted fragment's canvas reads its list and writes its pick: under the mount's scope.
TEST(AriadneCanvas, AMountedFragmentsCanvasBindsInItsScope) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const cvc_test::TempPath dir("ariadne_canvas_mounted");
  std::filesystem::create_directories(dir);
  const std::filesystem::path frag = dir / "plan.ari";
  std::ofstream(frag) << "meta: { min_libcvc: \"4.0.10\" }\n"
                         "root:\n"
                         "  - canvas: Plan\n"
                         "    bind: plan\n"
                         "    size: [200, 200]\n"
                         "    view: [0, 0, 100, 100]\n"
                         "    pick: plan.selected\n";
  cvc::app app;
  LoadResult r = load_string(app, "meta: { name: T, min_libcvc: \"4.0.10\" }\n"
                                  "windows:\n  - window: W\n    children:\n      - load: " +
                                      frag.generic_string() + "\n        as: f\n");
  ASSERT_TRUE(r.ok) << r.error;
  for (const std::string &w : r.warnings)
    ADD_FAILURE() << w;
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_root(r.root);
  rect(app, "includes.f.plan", "a", 10, 10, 20, 20);
  rt.render();
  ASSERT_EQ(be.seen.size(), 1u);
  EXPECT_EQ(be.last().names, std::vector<std::string>{"a"});
  be.reports = {click(40, 40)};
  rt.render();
  EXPECT_EQ(get(app, "doc.includes.f.plan.selected"), "a");
  EXPECT_EQ(cvc::state::instance(app).findDescendant("doc.plan.selected"), nullptr);
}

// Its right-click menu's items see the shape under the pointer and the point, in canvas units.
TEST(AriadneCanvas, ItsContextMenuNamesTheShape) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  LoadResult r = load_string(app, R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - canvas: Plan
        bind: plan
        size: [200, 200]
        view: [0, 0, 100, 100]
        context_menu:
          - menu_item: Remove
            on: (state-set "removed" (str-concat (get-attr event "on") ":"
                  (get-attr event "shape") ":" (str (get-attr event "cx"))))
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << (r.warnings.empty() ? "" : r.warnings[0]);
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_root(r.root);
  rect(app, "plan", "a", 10, 10, 20, 20);
  rt.render();
  be.reports = {at(40, 40)};
  be.open_menu = "1";
  be.pick_item = "Remove";
  rt.render();
  be.pick_item.clear();
  for (int i = 0; i < 20 && get(app, "doc.removed").empty(); ++i)
    rt.drain();
  EXPECT_EQ(get(app, "doc.removed").substr(0, 9), "canvas:a:");
  EXPECT_DOUBLE_EQ(std::stod(get(app, "doc.removed").substr(9)), 20.0);
}

// ── 6. the text form ────────────────────────────────────────────────────────────────────────────

// The base class draws the label, the size and count, then a line for each shape with a tip or a
// text; with pick:, each line is a button that picks its shape.
TEST(AriadneCanvas, TheTextFormAndItsLinesPick) {
  Widget w = plan();
  w.pick = "sel";
  Doc d(std::move(w));
  d.be.use_default = true;
  rect(d.app, "plan", "a", 10, 10, 10, 10);
  put(d.app, "doc.plan.shapes.a.tip", "the sofa");
  rect(d.app, "plan", "b", 40, 10, 10, 10);
  put(d.app, "doc.plan.shapes.t.kind", "text");
  put(d.app, "doc.plan.shapes.t.text", "Kitchen");
  d.frame();
  EXPECT_EQ(d.be.lines, (std::vector<std::string>{"Plan", "canvas 200x200, 3 shapes"}));
  EXPECT_EQ(d.be.buttons, (std::vector<std::string>{"a: the sofa", "t: Kitchen"}));
  d.be.press_line = "t: Kitchen";
  d.be.lines.clear();
  d.frame();
  EXPECT_EQ(get(d.app, "doc.sel"), "t");
}

// Without pick: or a handler the lines are text, and past 32 they are counted.
TEST(AriadneCanvas, TheTextFormCountsPastThirtyTwo) {
  Doc d(plan());
  d.be.use_default = true;
  for (int i = 0; i < 40; ++i) {
    const std::string at = "doc.plan.shapes.s" + std::to_string(100 + i) + ".";
    put(d.app, at + "kind", "circle");
    put(d.app, at + "r", "1");
    put(d.app, at + "tip", "dot");
  }
  d.frame();
  ASSERT_EQ(d.be.lines.size(), 2u + 32u + 1u);
  EXPECT_EQ(d.be.lines.back(), "... and 8 more");
  EXPECT_TRUE(d.be.buttons.empty());
}

// ── the tooltip, pictures and the box ───────────────────────────────────────────────────────────

// The hovered shape's tip, else its group's; the document's tooltip with its tokens filled in.
TEST(AriadneCanvas, TheTooltipIsTheShapesOrTheDocumentsWithItsTokens) {
  Doc d(plan());
  put(d.app, "doc.plan.shapes.g.kind", "group");
  put(d.app, "doc.plan.shapes.g.tip", "the group");
  rect(d.app, "plan", "a", 10, 10, 10, 10);
  put(d.app, "doc.plan.shapes.a.parent", "g");
  rect(d.app, "plan", "b", 50, 50, 10, 10);
  put(d.app, "doc.plan.shapes.b.tip", "b's own");
  d.frame();
  d.be.reports = {at(30, 30)};
  d.frame();
  EXPECT_EQ(d.be.tips, (std::vector<std::string>{"the group"}));
  d.be.reports = {at(110, 110)};
  d.frame();
  EXPECT_EQ(d.be.tips, (std::vector<std::string>{"b's own"}));

  Widget w = plan();
  w.tooltip = "{shape} at {cx}, {cy}: {tip}";
  Doc e(std::move(w));
  rect(e.app, "plan", "b", 50, 50, 10, 10);
  put(e.app, "doc.plan.shapes.b.tip", "b's own");
  e.frame();
  e.be.reports = {at(110, 116)};
  e.frame();
  EXPECT_EQ(e.be.tips, (std::vector<std::string>{"b at 55, 58: b's own"}));
}

// size: a width alone takes the view's shape; fill:, fit:, y_up: and terminal: reach the spec; with
// no view: one unit is a px.
TEST(AriadneCanvas, TheBoxAndTheView) {
  Widget w = canvas("C", "c");
  w.canvas.w = 300;
  w.canvas.view_given = true;
  w.canvas.view = CanvasView{0, 0, 30, 10};
  w.canvas.fit = CanvasFit::Cover;
  w.canvas.y_up = true;
  w.canvas.terminal = CanvasTerminal::Text;
  Doc d(std::move(w));
  const Seen s = d.frame();
  EXPECT_FLOAT_EQ(s.w, 300.0f);
  EXPECT_FLOAT_EQ(s.h, 100.0f) << "the view's shape";
  EXPECT_EQ(s.fit, CanvasFit::Cover);
  EXPECT_TRUE(s.y_up);
  EXPECT_EQ(s.terminal, CanvasTerminal::Text);

  Doc e(canvas("D", "c"));
  const Seen t = e.frame();
  EXPECT_FLOAT_EQ(t.w, 320.0f);
  EXPECT_FLOAT_EQ(t.h, 240.0f);
  EXPECT_DOUBLE_EQ(t.view.w, 320.0) << "one unit a px";
}

// view: as a key: read each frame.
TEST(AriadneCanvas, AViewFromAKeyFollowsIt) {
  Widget w = canvas("C", "c");
  w.canvas.w = 100;
  w.canvas.h = 100;
  w.canvas.view_src = "cam";
  Doc d(std::move(w));
  put(d.app, "doc.cam", "0, 0, 50, 50");
  EXPECT_DOUBLE_EQ(d.frame().view.w, 50.0);
  put(d.app, "doc.cam", "10, 10, 20, 20");
  EXPECT_DOUBLE_EQ(d.frame().view.x, 10.0);
}

// A host-published picture is drawn under its own name; status: says ready.
TEST(AriadneCanvas, APublishedPictureAndTheStatus) {
  Widget w = plan();
  w.canvas.status = "pics";
  Doc d(std::move(w));
  const std::string at = "doc.plan.shapes.p.";
  put(d.app, at + "kind", "image");
  put(d.app, at + "src", "sheet");
  put(d.app, at + "w", "10");
  put(d.app, at + "h", "10");
  const Seen s = d.frame();
  ASSERT_EQ(s.pictures.count("sheet"), 1u);
  EXPECT_EQ(s.pictures.at("sheet"), "sheet");
  EXPECT_EQ(get(d.app, "doc.pics"), "ready");
}

// ── 7. the loader ───────────────────────────────────────────────────────────────────────────────

TEST(AriadneCanvas, FromADocument) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  LoadResult r = load_string(app, R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - canvas: Plan
        bind: plan
        size: [480, 300]
        view: [0, 0, 16, 10]
        fit: cover
        y_up: true
        pick: plan.selected
        pointer: plan.hover
        status: plan.pictures
        terminal: text
        on: (state-set "picked" "1")
      - type: canvas
        title: Plain
        bind: plain
        size: 200
        fill: 50%
        view: (string.join (list "0,0" "10,10") ",")
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << (r.warnings.empty() ? "" : r.warnings[0]);
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_root(r.root);
  rt.render();
  ASSERT_EQ(be.seen.size(), 2u);
  const Seen &a = be.seen[0];
  EXPECT_FLOAT_EQ(a.w, 480.0f);
  EXPECT_FLOAT_EQ(a.h, 300.0f);
  EXPECT_DOUBLE_EQ(a.view.w, 16.0);
  EXPECT_EQ(a.fit, CanvasFit::Cover);
  EXPECT_TRUE(a.y_up);
  EXPECT_EQ(a.terminal, CanvasTerminal::Text);
  EXPECT_TRUE(a.interactive);
  const Seen &b = be.seen[1];
  EXPECT_FLOAT_EQ(b.w, 200.0f);
  EXPECT_DOUBLE_EQ(b.fill, 0.5);
  EXPECT_DOUBLE_EQ(b.view.w, 10.0)
      << "an expression: " << ::testing::PrintToString(rt.take_reactive_warnings());
  EXPECT_FALSE(b.interactive);
  EXPECT_TRUE(is_builtin_widget_type("canvas"));
}

TEST(AriadneCanvas, TheLoadersWarnings) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  LoadResult r = load_string(app, R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - canvas: NoBind
      - canvas: Bad
        bind: b
        fit: stretch
        terminal: braille
        view: [0, 0, 0, 10]
        on: (state-set "x" "1")
)");
  ASSERT_TRUE(r.ok) << r.error;
  std::string all;
  for (const std::string &m : r.warnings)
    all += m + "\n";
  EXPECT_NE(all.find("'NoBind' has no bind:"), std::string::npos) << all;
  EXPECT_NE(all.find("fit: 'stretch'"), std::string::npos) << all;
  EXPECT_NE(all.find("terminal: 'braille'"), std::string::npos) << all;
  EXPECT_NE(all.find("view:"), std::string::npos) << all;
  EXPECT_NE(all.find("on: but no pick:"), std::string::npos) << all;
}

// ── 8. two apps ─────────────────────────────────────────────────────────────────────────────────

// Two apps, each with its own canvas and list, drawn on two threads: each hit is its own.
TEST(AriadneCanvas, TwoAppsEachDrawTheirOwnOnTheirOwnThread) {
  const auto run = [](const std::string &shape, std::string *out) {
    Widget w = plan();
    w.pick = "sel";
    Doc d(std::move(w));
    rect(d.app, "plan", shape, 10, 10, 10, 10);
    for (int i = 0; i < 50; ++i) {
      d.be.reports = {click(30, 30)};
      d.frame();
    }
    *out = get(d.app, "doc.sel");
  };
  std::string one, two;
  std::thread a(run, "first", &one), b(run, "second", &two);
  a.join();
  b.join();
  EXPECT_EQ(one, "first");
  EXPECT_EQ(two, "second");
}

} // namespace

// ── 13.6 a game's clock and keys ────────────────────────────────────────────────────────────────

// Before each drain's tick: ariadne.frame.index counts the ticking frames from 1, .time is the
// seconds since the first and .dt since the last; on_tick: sees this frame's.
TEST(AriadneGameClock, TheFrameIsWrittenBeforeEachTick) {
  cvc::app app;
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_tick_program(R"((state-set "seen" (state-get "ariadne.frame.index")))");
  rt.drain();
  EXPECT_EQ(get(app, "doc.ariadne.frame.index"), "1");
  EXPECT_EQ(get(app, "doc.seen"), "1") << "the tick saw its own frame";
  EXPECT_DOUBLE_EQ(std::stod(get(app, "doc.ariadne.frame.time")), 0.0);
  EXPECT_DOUBLE_EQ(std::stod(get(app, "doc.ariadne.frame.dt")), 0.0);
  std::this_thread::sleep_for(std::chrono::milliseconds(5));
  rt.drain();
  EXPECT_EQ(get(app, "doc.ariadne.frame.index"), "2");
  EXPECT_EQ(get(app, "doc.seen"), "2");
  const double dt = std::stod(get(app, "doc.ariadne.frame.dt"));
  EXPECT_GT(dt, 0.0);
  EXPECT_DOUBLE_EQ(std::stod(get(app, "doc.ariadne.frame.time")), dt);
}

// Without an on_tick: there is no clock to write.
TEST(AriadneGameClock, NoTickNoClock) {
  cvc::app app;
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.drain();
  rt.drain();
  EXPECT_EQ(cvc::state::instance(app).findDescendant("doc.ariadne.frame.index"), nullptr);
}

InputEvent key(InputEvent::Kind kind, const std::string &name, bool ui = false) {
  InputEvent e;
  e.kind = kind;
  e.key = name;
  e.ui = ui;
  return e;
}

// ariadne.input.keys is the keys held now, in the order pressed, as a list (json-parse) a program
// reads; a repeat is not a second key; a key the host's UI took is not the document's; losing the
// focus lets every key go.
TEST(AriadneGameClock, TheKeysHeldNow) {
  using K = InputEvent::Kind;
  cvc::app app;
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_tick_program(
      R"((state-set "held" (length (json-parse (state-get "ariadne.input.keys")))))");
  rt.post_input(key(K::KeyDown, "Left"));
  rt.post_input(key(K::KeyDown, "Space"));
  InputEvent again = key(K::KeyDown, "Left");
  again.repeat = true;
  rt.post_input(again);
  rt.post_input(key(K::KeyDown, "A", /*ui=*/true));
  rt.drain();
  EXPECT_EQ(get(app, "doc.ariadne.input.keys"), R"(["Left","Space"])");
  EXPECT_EQ(get(app, "doc.held"), "2") << "the tick read them as a list";
  rt.post_input(key(K::KeyUp, "Left"));
  rt.post_input(key(K::KeyUp, "A")); // never held: nothing to let go
  rt.drain();
  EXPECT_EQ(get(app, "doc.ariadne.input.keys"), R"(["Space"])");
  rt.post_focus_lost();
  rt.drain();
  EXPECT_EQ(get(app, "doc.ariadne.input.keys"), "[]");
  EXPECT_EQ(get(app, "doc.held"), "0");
}

// A document without on_tick: still gets the keys it holds, written when they change.
TEST(AriadneGameClock, TheKeysWithoutATick) {
  cvc::app app;
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  put(app, "doc.ready", "1"); // its state, which a document has
  rt.post_input(key(InputEvent::Kind::KeyDown, "Up"));
  rt.drain();
  EXPECT_EQ(get(app, "doc.ariadne.input.keys"), R"(["Up"])");
  EXPECT_EQ(cvc::state::instance(app).findDescendant("doc.ariadne.frame.index"), nullptr);
}

// CV10 5.4 ariadne.input.pads.<slot> is what the gamepad in that slot reads now, by its inputs'
// names, leaving out what is zero; ariadne.input.pad is slot 0's. A tick reads it as a dict.
TEST(AriadneGameClock, TheGamepadsReadings) {
  cvc::app app;
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_tick_program(
      R"((state-set "x" (get-attr (json-parse (state-get "ariadne.input.pad")) "LeftX")))");
  rt.post_pad(0, {{"LeftX", -0.5}, {"A", 1.0}, {"RT", 0.0}, {"LeftY", 0.0004}});
  rt.drain();
  EXPECT_EQ(get(app, "doc.ariadne.input.pad"), R"({"A":1,"LeftX":-0.5})");
  EXPECT_EQ(get(app, "doc.ariadne.input.pads.0"), R"({"A":1,"LeftX":-0.5})");
  EXPECT_DOUBLE_EQ(std::stod(get(app, "doc.x")), -0.5) << "the tick read this frame's";
  // To a thousandth, inside [-1, 1]; a reading that is no number, or has no name, is none.
  rt.post_pad(0, {{"LT", 0.0625},
                  {"LeftX", -1.5},
                  {"LeftY", 0.9996},
                  {"RightX", 0.02},
                  {"RightY", std::nan("")},
                  {"", 1.0}});
  rt.drain();
  EXPECT_EQ(get(app, "doc.ariadne.input.pad"),
            R"({"LT":0.063,"LeftX":-1,"LeftY":1,"RightX":0.02})");
  // Another slot's leaf is its own; a slot out of range is nobody's.
  rt.post_pad(1, {{"B", 1.0}});
  rt.post_pad(Runtime::kPadSlots, {{"Y", 1.0}});
  rt.post_pad(-1, {{"Y", 1.0}});
  rt.post_pad(0, {});
  rt.drain();
  EXPECT_EQ(get(app, "doc.ariadne.input.pads.1"), R"({"B":1})");
  EXPECT_EQ(get(app, "doc.ariadne.input.pads.0"), "{}");
  EXPECT_EQ(get(app, "doc.ariadne.input.pad"), "{}") << "slot 0's, not slot 1's";
  cvc::state &root = cvc::state::instance(app);
  EXPECT_EQ(root.findDescendant("doc.ariadne.input.pads.4"), nullptr);
  EXPECT_EQ(root.findDescendant("doc.ariadne.input.pads.-1"), nullptr);
}

// The guide's program (docs/ARIADNE.md 2.3): a ship steered by the stick, at rest with no gamepad's
// leaf, an empty one, and one that says nothing of the stick.
TEST(AriadneGameClock, TheGuidesProgramSteersByTheStick) {
  cvc::app app;
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  put(app, "doc.ship.x", "0");
  rt.set_tick_program(R"((begin
(let ((pad (state-get "ariadne.input.pad")))
  (let ((x (if (is-null pad)
               0.0
               (try (float (get-attr (json-parse pad) "LeftX")) (catch (KeyError e) 0.0)))))
    (state-set "ship.x" (+ (float (state-get "ship.x"))
                           (* 120.0 (float (state-get "ariadne.frame.dt"))
                              (if (< (math.abs x) 0.15) 0.0 x))))))
(state-set "ticks" (state-get "ariadne.frame.index"))))");
  const auto frame = [&](const std::map<std::string, double> &inputs) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5)); // so frame.dt is not 0
    rt.post_pad(0, inputs);
    rt.drain();
    return std::stod(get(app, "doc.ship.x"));
  };
  EXPECT_DOUBLE_EQ(frame({}), 0.0);
  EXPECT_DOUBLE_EQ(frame({}), 0.0) << "no gamepad";
  EXPECT_DOUBLE_EQ(frame({{"A", 1.0}}), 0.0) << "a button only";
  EXPECT_DOUBLE_EQ(frame({{"LeftX", 0.031}}), 0.0) << "a stick that rests off its centre";
  const double right = frame({{"LeftX", 1.0}});
  EXPECT_GT(right, 0.0);
  const double left = frame({{"LeftX", -1.0}});
  EXPECT_LT(left, right);
  EXPECT_DOUBLE_EQ(frame({}), left) << "let go";
  EXPECT_EQ(get(app, "doc.ticks"), "7") << "every tick ran to its end";
  // A tick that raises is given up after a few seconds of frames: this one goes on.
  for (int i = 0; i < 200; ++i) {
    rt.post_pad(0, {});
    rt.drain();
  }
  EXPECT_EQ(get(app, "doc.ticks"), "207");
  EXPECT_GT(frame({{"LeftX", 1.0}}), left);
  EXPECT_TRUE(rt.take_reactive_warnings().empty());
}

// A gamepad's leaf is written when it changes, not each frame the host posts it, and never for a
// document no gamepad was held in; one without an on_tick: has it too.
TEST(AriadneGameClock, TheGamepadIsWrittenOnlyWhenItChanges) {
  cvc::app app;
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  put(app, "doc.ready", "1");
  for (int i = 0; i < 3; ++i) {
    rt.post_pad(0, {});
    rt.drain();
  }
  cvc::state &root = cvc::state::instance(app);
  EXPECT_EQ(root.findDescendant("doc.ariadne.input.pad"), nullptr) << "no gamepad: never written";
  int writes = 0;
  const auto watch = root("doc.ariadne.input.pad").valueChanged.connect([&] { ++writes; });
  const auto frame = [&](const std::map<std::string, double> &inputs) {
    rt.post_pad(0, inputs);
    rt.drain();
  };
  frame({{"LeftX", 0.25}});
  EXPECT_EQ(writes, 1);
  frame({{"LeftX", 0.25}});
  frame({{"LeftX", 0.2502}}); // a resting stick's noise, under a thousandth
  EXPECT_EQ(writes, 1);
  frame({{"LeftX", 0.75}});
  EXPECT_EQ(writes, 2);
  frame({});
  EXPECT_EQ(writes, 3);
  EXPECT_EQ(get(app, "doc.ariadne.input.pad"), "{}");
  frame({});
  EXPECT_EQ(writes, 3) << "{} once";
  watch.disconnect();
}

// The host's window losing the focus empties the gamepads' leaves with the held keys; the readings
// come back when the host posts them again, as it does once it has the focus.
TEST(AriadneGameClock, FocusLostEmptiesTheKeysAndTheGamepads) {
  cvc::app app;
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  put(app, "doc.ready", "1");
  rt.post_input(key(InputEvent::Kind::KeyDown, "A"));
  rt.post_pad(0, {{"LeftX", 1.0}});
  rt.post_pad(2, {{"DPadLeft", 1.0}});
  rt.drain();
  EXPECT_EQ(get(app, "doc.ariadne.input.keys"), R"(["A"])");
  EXPECT_EQ(get(app, "doc.ariadne.input.pad"), R"({"LeftX":1})");
  EXPECT_EQ(get(app, "doc.ariadne.input.pads.2"), R"({"DPadLeft":1})");
  rt.post_focus_lost();
  rt.drain();
  EXPECT_EQ(get(app, "doc.ariadne.input.keys"), "[]");
  EXPECT_EQ(get(app, "doc.ariadne.input.pad"), "{}");
  EXPECT_EQ(get(app, "doc.ariadne.input.pads.0"), "{}");
  EXPECT_EQ(get(app, "doc.ariadne.input.pads.2"), "{}");
  rt.post_pad(0, {{"LeftX", 1.0}});
  rt.drain();
  EXPECT_EQ(get(app, "doc.ariadne.input.pad"), R"({"LeftX":1})");
}

// A game's paddle reads both leaves: the held keys match the scheme's bindings whichever way a
// host names a key (canonical_key), and the gamepad's inputs are the names a binding uses.
TEST(AriadneGameClock, ThePaddleSchemeReadsTheLeaves) {
  cvc::app app;
  CanvasBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  put(app, "doc.ready", "1");
  const auto step = [&](control_resolver &r) {
    rt.drain();
    std::vector<std::string> keys;
    std::map<std::string, double> pad;
    // The names between the quotes, and in the gamepad's the number after each: these hold none
    // that JSON escapes.
    const std::string held = get(app, "doc.ariadne.input.keys");
    for (std::size_t i = held.find('"'); i != std::string::npos;) {
      const std::size_t end = held.find('"', i + 1);
      keys.push_back(held.substr(i + 1, end - i - 1));
      i = held.find('"', end + 1);
    }
    const std::string readings = get(app, "doc.ariadne.input.pad");
    for (std::size_t i = readings.find('"'); i != std::string::npos;) {
      const std::size_t end = readings.find('"', i + 1);
      pad[readings.substr(i + 1, end - i - 1)] = std::stod(readings.substr(end + 2));
      i = readings.find('"', end + 1);
    }
    r.update(
        [&](const std::string &bound) {
          return std::any_of(keys.begin(), keys.end(),
                             [&](const std::string &k) { return key_matches(bound, k); });
        },
        1.0,
        [&](const std::string &n) {
          const auto it = pad.find(n);
          return it == pad.end() ? 0.0 : it->second;
        });
  };
  using K = InputEvent::Kind;
  // SDL's names and VTK's X11 keysyms, for the same keys.
  for (const auto &[left, right, launch] :
       std::vector<std::array<const char *, 3>>{{"A", "D", "Space"}, {"a", "d", "space"}}) {
    control_resolver r(default_control_scheme("paddle"));
    rt.post_input(key(K::KeyDown, left));
    rt.post_input(key(K::KeyDown, launch));
    step(r);
    EXPECT_DOUBLE_EQ(r.paddle_axis(), 1.0) << left;
    EXPECT_TRUE(r.held("launch")) << launch;
    rt.post_input(key(K::KeyUp, left));
    rt.post_input(key(K::KeyUp, launch));
    rt.post_input(key(K::KeyDown, right));
    step(r);
    EXPECT_DOUBLE_EQ(r.paddle_axis(), -1.0) << right;
    EXPECT_FALSE(r.held("launch"));
    rt.post_input(key(K::KeyUp, right));
    step(r);
    EXPECT_DOUBLE_EQ(r.paddle_axis(), 0.0);
  }
  control_resolver r(default_control_scheme("paddle"));
  rt.post_pad(0, {{"LeftX", -0.575}, {"A", 1.0}});
  step(r);
  EXPECT_NEAR(r.paddle_axis(), 0.5, 1e-9);
  EXPECT_TRUE(r.held("launch"));
}

// Two apps, each with its Runtime on a thread of its own, in both orders: each keeps its own
// gamepad's leaves.
TEST(AriadneGameClock, TwoAppsKeepTheirOwnGamepads) {
  for (const bool a_first : {true, false}) {
    const auto play = [](double x, std::string *now, std::string *after) {
      cvc::app app;
      CanvasBackend be;
      Runtime rt(app, "doc");
      rt.set_backend(&be);
      put(app, "doc.ready", "1");
      for (int i = 1; i <= 50; ++i) {
        rt.post_pad(0, {{"LeftX", x * i / 50.0}});
        rt.drain();
      }
      *now = get(app, "doc.ariadne.input.pad");
      rt.post_focus_lost();
      rt.drain();
      *after = get(app, "doc.ariadne.input.pad");
    };
    std::string a, a_after, b, b_after;
    std::thread first(play, a_first ? 1.0 : -0.5, a_first ? &a : &b, a_first ? &a_after : &b_after);
    std::thread second(play, a_first ? -0.5 : 1.0, a_first ? &b : &a,
                       a_first ? &b_after : &a_after);
    first.join();
    second.join();
    EXPECT_EQ(a, R"({"LeftX":1})") << a_first;
    EXPECT_EQ(b, R"({"LeftX":-0.5})") << a_first;
    EXPECT_EQ(a_after, "{}");
    EXPECT_EQ(b_after, "{}");
  }
}

// ── the core: what a backend drew is what is hit ───────────────────────────────────────────────

// A backend that lays the box out at another size draws the spec's view in it (map_for), and the
// press is hit there: without view:, a 200 x 200 canvas drawn at 400 x 400 is two box px a unit.
TEST(AriadneCanvas, AReportedBoxIsHitWithTheSpecsView) {
  Widget w = canvas("C", "plan");
  w.canvas.w = 200;
  w.canvas.h = 200;
  w.pick = "sel";
  Doc d(std::move(w));
  rect(d.app, "plan", "inside", 25, 25, 10, 10);
  rect(d.app, "plan", "identity", 55, 55, 10, 10);
  d.frame();
  CanvasEvent e = click(60, 60);
  e.box_w = 400;
  e.box_h = 400;
  d.be.reports = {e};
  d.frame();
  EXPECT_EQ(get(d.app, "doc.sel"), "inside") << "(60, 60) in a 400 px box is (30, 30)";
  EXPECT_EQ(get(d.app, "doc.sel.x"), "30");
}

// fill: the backend gets size:'s box every frame, and the box it drew last is the default view.
// When it no longer has the room (it reports size:'s box, or none), the view goes back to size:.
TEST(AriadneCanvas, FillsBoxGoesBackToSizeWithoutRoom) {
  Widget w = canvas("C", "plan");
  w.canvas.w = 160;
  w.canvas.h = 64;
  w.canvas.fill = 1.0;
  Doc d(std::move(w));
  rect(d.app, "plan", "a", 0, 0, 10, 10);
  CanvasEvent roomy;
  roomy.box_w = 624;
  roomy.box_h = 336;
  d.be.reports = {roomy};
  d.frame();
  Seen s = d.frame();
  EXPECT_FLOAT_EQ(s.w, 160) << "the backend still gets size:";
  EXPECT_FLOAT_EQ(s.h, 64);
  EXPECT_DOUBLE_EQ(s.view.w, 624) << "one unit a px of the box it drew";
  EXPECT_DOUBLE_EQ(s.view.h, 336);
  CanvasEvent sized;
  sized.box_w = 160;
  sized.box_h = 64;
  d.be.reports = {sized};
  d.frame();
  s = d.frame();
  EXPECT_FLOAT_EQ(s.w, 160);
  EXPECT_DOUBLE_EQ(s.view.w, 160) << "no room: size: again";
  EXPECT_DOUBLE_EQ(s.view.h, 64);
}

// A frame whose backend reports no box drew in size:'s: its press is hit there, through the view
// the spec gave (the box filled the frame before, contained in 160 x 64), not through that box.
TEST(AriadneCanvas, NoReportedBoxIsHitInSizesBox) {
  Widget w = canvas("C", "plan");
  w.canvas.w = 160;
  w.canvas.h = 64;
  w.canvas.fill = 1.0;
  w.pick = "sel";
  Doc d(std::move(w));
  rect(d.app, "plan", "a", 0, 0, 10, 10);
  put(d.app, "doc.sel", "none");
  CanvasEvent roomy;
  roomy.box_w = 624;
  roomy.box_h = 336;
  d.be.reports = {roomy};
  d.frame();
  d.be.reports = {click(5, 5)}; // box 0: drawn in 160 x 64, the 624 x 336 view centred in it
  d.frame();
  EXPECT_EQ(get(d.app, "doc.sel"), "") << "(5, 5) is left of the view there, not on a";
}

// revision is the primitives' hash: a frame through a link whose value is the same draws the same
// and keeps it; a new value moves it.
TEST(AriadneCanvas, TheRevisionMovesOnlyWithWhatIsDrawn) {
  Doc d(plan());
  rect(d.app, "plan", "a", 0, 0, 10, 10);
  put(d.app, "data.w", "30");
  cvc::state::instance(d.app)("doc.plan.shapes.a.w")
      .linkTo("data.w", cvc::state::link_mode::transparent);
  const Seen first = d.frame();
  const Seen second = d.frame();
  EXPECT_GT(second.shapes_read, first.shapes_read) << "read again through the link";
  EXPECT_EQ(second.revision, first.revision) << "the same rect";
  EXPECT_NE(second.revision, 0u);
  put(d.app, "data.w", "40");
  EXPECT_NE(d.frame().revision, second.revision);
}

// ── CV3 the terminals ───────────────────────────────────────────────────────────────────────────

namespace {

#define REQUIRE_FTXUI()                                                                            \
  do {                                                                                             \
    if (!FtxuiBackend::available())                                                                \
      GTEST_SKIP() << "libcvc built without FTXUI";                                                \
  } while (0)

using ImageColor = FtxuiBackend::Options::ImageColor;
using Mouse = TermEvent::Mouse;
const std::string kHalf = "\xe2\x96\x80";            // ▀
const std::string kPlaceholder = "\xf4\x8e\xbb\xae"; // U+10EEEE, a kitty placeholder

// Shape `name` under doc.<bind>.shapes, its leaves `kv`.
void shape(cvc::app &app, const std::string &bind, const std::string &name,
           const std::vector<std::pair<std::string, std::string>> &kv) {
  for (const auto &[k, v] : kv)
    put(app, "doc." + bind + ".shapes." + name + "." + k, v);
}
void box(cvc::app &app, const std::string &bind, const std::string &name, int x, int y, int w,
         int h, const std::string &fill) {
  shape(app, bind, name,
        {{"kind", "rect"},
         {"x", std::to_string(x)},
         {"y", std::to_string(y)},
         {"w", std::to_string(w)},
         {"h", std::to_string(h)},
         {"fill", fill}});
}

// True colour, half-blocks: the colours as RGB.
FtxuiBackend::Options colour() {
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Color;
  o.palette = FtxuiBackend::Options::Palette::Rgb24;
  return o;
}

// A canvas "Plan" of w x h px, a unit a px (no view:), bound to `bind`.
Widget board(float w, float h, const std::string &bind = "plan") {
  Widget c = canvas("Plan", bind);
  c.canvas.w = w;
  c.canvas.h = h;
  return c;
}

// A terminal drawing `root`. Member order: the backend outlives the Runtime.
struct Tty {
  cvc::app app;
  FtxuiBackend be;
  Runtime rt{app, "doc"};
  int width = 40, height = 12;
  explicit Tty(Widget root, FtxuiBackend::Options o = colour()) : be(o) {
    rt.set_backend(&be);
    rt.set_root(group({std::move(root)}));
  }
  std::string draw(bool ansi = false) { return be.render_to_string(rt, width, height, ansi); }
  void mouse(Mouse m, int x, int y, int button = 1) {
    be.feed(rt, TermEvent::mouse_event(m, x, y, button));
  }
  void click(int x, int y) {
    mouse(Mouse::Press, x, y);
    mouse(Mouse::Release, x, y);
  }
};

// The screen's lines, each without its trailing spaces, and without the blank lines at the end.
std::vector<std::string> lines_of(const std::string &screen) {
  std::vector<std::string> out;
  for (std::size_t i = 0; i <= screen.size();) {
    const std::size_t nl = std::min(screen.find('\n', i), screen.size());
    std::string line = screen.substr(i, nl - i);
    while (!line.empty() && line.back() == ' ')
      line.pop_back();
    out.push_back(line);
    i = nl + 1;
  }
  while (!out.empty() && out.back().empty())
    out.pop_back();
  return out;
}

// The cell (column, row) where `needle` first shows on a plain screen.
bool cell_of(const std::string &screen, const std::string &needle, int &x, int &y) {
  const std::vector<std::string> lines = lines_of(screen);
  for (std::size_t r = 0; r < lines.size(); ++r)
    if (const std::size_t at = lines[r].find(needle); at != std::string::npos) {
      int col = 0;
      for (std::size_t i = 0; i < at; ++i)
        col += (static_cast<unsigned char>(lines[r][i]) & 0xC0) != 0x80;
      x = col;
      y = static_cast<int>(r);
      return true;
    }
  return false;
}

int count(const std::string &s, const std::string &needle) {
  int n = 0;
  for (std::size_t i = 0; (i = s.find(needle, i)) != std::string::npos; i += needle.size())
    ++n;
  return n;
}

// A hosted window's row as text.
std::string row_text(const TermRows &rows, std::size_t y) {
  std::string out;
  if (y < rows.size())
    for (const TermCell &c : rows[y])
      out += c.ch.empty() ? std::string() : c.ch;
  return out;
}

TermGraphics kitty(int cell_w = 10, int cell_h = 20) {
  TermGraphics g;
  g.kitty = true;
  g.cell_w = cell_w;
  g.cell_h = cell_h;
  g.answered = true;
  return g;
}

TermGraphics sixel(int cell_h = 16) {
  TermGraphics g;
  g.sixel = true;
  g.cell_w = 8;
  g.cell_h = cell_h;
  g.sixel_colors = 256;
  g.answered = true;
  return g;
}

} // namespace

// Half-blocks two pixels a cell, each in its shape's colour; the text as cells where the core laid
// it out (a column 8 px, a row 16 on a nominal cell), in the terminal's own colour; cells nothing
// was drawn in are left as they are.
TEST(AriadneCanvasTerminal, HalfBlocksAndTextsAsCells) {
  REQUIRE_FTXUI();
  Tty t(board(80, 64));
  box(t.app, "plan", "a", 0, 0, 40, 32, "#ff0000");
  box(t.app, "plan", "b", 40, 32, 16, 16, "#0000ff");
  shape(t.app, "plan", "t", {{"kind", "text"}, {"x", "48"}, {"y", "48"}, {"text", "hi"}});
  const std::vector<std::string> want = {"Plan", kHalf + kHalf + kHalf + kHalf + kHalf,
                                         kHalf + kHalf + kHalf + kHalf + kHalf,
                                         "     " + kHalf + kHalf, "      hi"};
  EXPECT_EQ(lines_of(t.draw()), want);
  const std::string ansi = t.draw(/*ansi=*/true);
  EXPECT_NE(ansi.find("38;2;255;0;0"), std::string::npos) << "a's top halves";
  EXPECT_NE(ansi.find("48;2;255;0;0"), std::string::npos) << "a's bottom halves";
  EXPECT_NE(ansi.find("38;2;0;0;255"), std::string::npos) << "b";
  EXPECT_NE(ansi.find("48;2;0;0;255"), std::string::npos) << "b";
  EXPECT_EQ(ansi.find("38;2;254;254;254"), std::string::npos) << "the text: the terminal's colour";
  EXPECT_EQ(ansi.find("48;2;0;0;0"), std::string::npos) << "nothing black where nothing is drawn";
  EXPECT_EQ(t.be.canvas_rasters(), 1u) << "drawn twice, rasterized once";
}

// A press on a cell picks the shape the cell's middle is in, in canvas units; on a cell with none,
// nothing.
TEST(AriadneCanvasTerminal, APressPicksTheShapeUnderItsCell) {
  REQUIRE_FTXUI();
  Widget w = board(80, 64);
  w.pick = "sel";
  Tty t(std::move(w));
  box(t.app, "plan", "a", 0, 0, 40, 32, "#ff0000");
  int x = 0, y = 0;
  ASSERT_TRUE(cell_of(t.draw(), kHalf, x, y));
  t.click(x + 2, y);
  t.draw();
  EXPECT_EQ(get(t.app, "doc.sel"), "a");
  EXPECT_EQ(get(t.app, "doc.sel.x"), "20") << "column 2's middle: 2.5 x 8 px";
  EXPECT_EQ(get(t.app, "doc.sel.y"), "8");
  t.click(x + 8, y + 2); // inside the box, on no shape
  t.draw();
  EXPECT_EQ(get(t.app, "doc.sel"), "");
}

// Rasterized when what it shows changed, and only in a walk that is drawn: not again for a frame
// that changed nothing, the pointer moving over it, an event's walk, or a link whose value stayed.
TEST(AriadneCanvasTerminal, RasterizedOnlyWhenItChanged) {
  REQUIRE_FTXUI();
  Widget w = board(80, 64);
  w.canvas.pointer = "over";
  Tty t(std::move(w));
  box(t.app, "plan", "a", 0, 0, 40, 32, "#ff0000");
  int x = 0, y = 0;
  ASSERT_TRUE(cell_of(t.draw(), kHalf, x, y));
  t.draw();
  EXPECT_EQ(t.be.canvas_rasters(), 1u);
  for (int i = 0; i < 4; ++i)
    t.mouse(Mouse::Move, x + i, y, 0);
  t.draw();
  EXPECT_EQ(get(t.app, "doc.over"), "a") << "the pointer reached it";
  EXPECT_EQ(t.be.canvas_rasters(), 1u) << "hovering changes nothing drawn";
  put(t.app, "doc.plan.shapes.a.x", "8");
  t.mouse(Mouse::Move, x, y, 0); // an event's walk: not drawn, not rasterized
  EXPECT_EQ(t.be.canvas_rasters(), 1u);
  t.draw();
  EXPECT_EQ(t.be.canvas_rasters(), 2u) << "the drawn frame after the write";
  put(t.app, "data.w", "40");
  cvc::state::instance(t.app)("doc.plan.shapes.a.w")
      .linkTo("data.w", cvc::state::link_mode::transparent);
  t.draw();
  EXPECT_EQ(t.be.canvas_rasters(), 2u) << "linked to the same width";
  t.draw();
  t.draw();
  EXPECT_EQ(t.be.canvas_rasters(), 2u) << "read through the link each frame, the same rect";
  put(t.app, "data.w", "24");
  t.draw();
  EXPECT_EQ(t.be.canvas_rasters(), 3u);
}

// A terminal with no colour, or `terminal: text`, keeps the core's text form.
TEST(AriadneCanvasTerminal, MonoAndTerminalTextKeepTheTextForm) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options mono;
  mono.image_color = ImageColor::Mono;
  Tty m(board(80, 64), mono);
  box(m.app, "plan", "a", 0, 0, 40, 32, "#ff0000");
  EXPECT_NE(m.draw().find("canvas 80x64, 1 shape"), std::string::npos) << m.draw();
  EXPECT_EQ(m.be.canvas_rasters(), 0u);

  Widget w = board(80, 64);
  w.canvas.terminal = CanvasTerminal::Text;
  Tty x(std::move(w));
  box(x.app, "plan", "a", 0, 0, 40, 32, "#ff0000");
  EXPECT_NE(x.draw().find("canvas 80x64, 1 shape"), std::string::npos);

  Tty c(board(80, 64));
  box(c.app, "plan", "a", 0, 0, 40, 32, "#ff0000");
  EXPECT_EQ(c.draw().find("canvas 80x64"), std::string::npos) << "colour: the picture";
}

// A text's runs as cells (CV3, 13.8): bold, italic, code on its grey, a link underlined, a run's
// own colour; a wrapped paragraph a row a line. In a tvision window, whose cells say all of it.
TEST(AriadneCanvasTerminal, RunsAreStyledCellsInATvisionWindow) {
  REQUIRE_FTXUI();
  cvc::app app;
  TvisionBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_root(group({window("W", {board(160, 64)})}));
  shape(app, "plan", "t",
        {{"kind", "text"},
         {"x", "0"},
         {"y", "0"},
         {"runs.0", "ab"},
         {"runs.1.text", "cd"},
         {"runs.1.style", "bold"},
         {"runs.2.text", "ef"},
         {"runs.2.style", "italic"},
         {"runs.3.text", "gh"},
         {"runs.3.style", "code"},
         {"runs.4.text", "ij"},
         {"runs.4.href", "https://example.org"},
         {"runs.5.text", "kl"},
         {"runs.5.color", "#00ff00"}});
  shape(app, "plan", "p",
        {{"kind", "text"}, {"x", "0"}, {"y", "32"}, {"text", "one two"}, {"wrap", "40"}});
  be.render_to_string(rt, 40, 12);
  be.render_window("W", 30, 8);
  be.render_to_string(rt, 40, 12);
  const TermRows rows = be.render_window("W", 30, 8);
  ASSERT_GE(rows.size(), 5u);
  EXPECT_EQ(row_text(rows, 0).substr(0, 4), "Plan");
  ASSERT_EQ(row_text(rows, 1).substr(0, 12), "abcdefghijkl") << row_text(rows, 1);
  const std::vector<TermCell> &r = rows[1];
  EXPECT_FALSE(r[0].bold);
  EXPECT_TRUE(r[2].bold && r[3].bold) << "cd";
  EXPECT_TRUE(r[4].italic && r[5].italic) << "ef";
  EXPECT_FALSE(r[4].bold);
  EXPECT_FALSE(r[6].bg.empty()) << "gh on code's grey";
  EXPECT_TRUE(r[8].underlined && r[9].underlined) << "ij, a link";
  EXPECT_FALSE(r[10].underlined);
  EXPECT_EQ(r[10].fg, "38;2;0;255;0") << "kl's own colour";
  EXPECT_TRUE(r[0].fg.empty()) << "ab: the terminal's own colour, not " << r[0].fg;
  EXPECT_EQ(row_text(rows, 3).substr(0, 3), "one");
  EXPECT_EQ(row_text(rows, 4).substr(0, 3), "two") << "wrapped at 40 px: a row a line";
}

// Each line on the row its middle falls in, so a press on a tall text's third line lands in that
// line's band: size 24 lines are 28.8 px, nearly two rows, and the link on the third is picked.
TEST(AriadneCanvasTerminal, ATallTextsLinesAreWhereTheyAreHit) {
  REQUIRE_FTXUI();
  Widget w = board(80, 96);
  w.pick = "sel";
  Tty t(std::move(w));
  shape(t.app, "plan", "t",
        {{"kind", "text"},
         {"x", "0"},
         {"y", "0"},
         {"size", "24"},
         {"wrap", "16"},
         {"runs.0", "aa bb "},
         {"runs.1.text", "cc"},
         {"runs.1.href", "https://example.org/cc"}});
  const std::string screen = t.draw();
  int x = 0, y = 0, px = 0, py = 0;
  ASSERT_TRUE(cell_of(screen, "aa", px, py)) << screen;
  ASSERT_TRUE(cell_of(screen, "cc", x, y)) << screen;
  EXPECT_EQ(y - py, 4) << "lines at 0, 28.8 and 57.6 px: rows 0, 2 and 4\n" << screen;
  t.click(x, y);
  t.draw();
  EXPECT_EQ(get(t.app, "doc.sel"), "t");
  EXPECT_EQ(get(t.app, "doc.sel.href"), "https://example.org/cc");
}

// Two canvases with one label: when the first is hidden the second takes its place in the walk,
// and draws its own shapes, not the picture the first left there.
TEST(AriadneCanvasTerminal, ACanvasTakingAnothersPlaceDrawsItsOwn) {
  REQUIRE_FTXUI();
  Widget first = board(80, 32, "p1");
  first.visible_when = R"((= (state-get "show") "1"))";
  Tty t(group({first, board(80, 32, "p2")}));
  box(t.app, "p1", "a", 0, 0, 80, 32, "#ff0000");
  box(t.app, "p2", "a", 0, 0, 80, 32, "#0000ff");
  put(t.app, "doc.show", "1");
  t.draw();
  std::string ansi = t.draw(true);
  EXPECT_NE(ansi.find("38;2;255;0;0"), std::string::npos);
  EXPECT_NE(ansi.find("38;2;0;0;255"), std::string::npos);
  put(t.app, "doc.show", "0");
  t.draw();
  ansi = t.draw(true);
  EXPECT_EQ(ansi.find("38;2;255;0;0"), std::string::npos) << "the hidden one's red is gone";
  EXPECT_NE(ansi.find("38;2;0;0;255"), std::string::npos);
}

// A colour is its palette's nearest from when it is made: a picture kept from a plain draw on a
// terminal of 16 colours is made again for a full-colour one, its text's colour with it, and then
// kept while the palette stays.
TEST(AriadneCanvasTerminal, ItIsMadeAgainForAnotherPalette) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options opts;
  opts.image_color = FtxuiBackend::Options::ImageColor::Kitty;
  opts.palette = FtxuiBackend::Options::Palette::Colors16;
  Tty t(board(80, 64), opts);
  shape(t.app, "plan", "t",
        {{"kind", "text"}, {"x", "0"}, {"y", "0"}, {"text", "hi"}, {"fill", "#ff8040"}});
  t.draw();
  t.draw();
  EXPECT_EQ(t.be.canvas_rasters(), 1u);
  const std::string ansi = t.draw(/*ansi=*/true);
  EXPECT_NE(ansi.find("38;2;255;128;64"), std::string::npos) << ansi;
  t.draw(true);
  EXPECT_EQ(t.be.canvas_rasters(), 2u);
}

// The host's popup hands back an entry in a walk of its own, which draws nothing: the picture stays
// the one drawn, whatever the palette of the process is beside the one it was drawn in.
TEST(AriadneCanvasTerminal, AHostedMenusEntryLeavesThePicture) {
  REQUIRE_FTXUI();
  using Palette = FtxuiBackend::Options::Palette;
  for (const Palette palette : {Palette::Colors16, Palette::Colors256, Palette::Rgb24}) {
    SCOPED_TRACE(static_cast<int>(palette));
    FtxuiBackend::Options o = colour();
    o.palette = palette;
    o.hosted = true;
    o.host_draws_context_menu = true;
    Widget card = group({checkbox("Pinned", "pinned"), board(80, 32)});
    card.id = "card";
    card = with_context_menu(card, {menu_action("Mark", R"((state-set "c" "1"))")});
    Widget w = window("W", {card});
    w.id = "w";
    Tty t(std::move(w), o);
    box(t.app, "plan", "a", 0, 0, 80, 32, "#ff8040");
    t.draw();
    ASSERT_TRUE(t.be.feed_window(t.rt, "w", TermEvent::key_event("Tab")));
    ASSERT_TRUE(t.be.feed_window(t.rt, "w", TermEvent::key_event("F10", true)));
    t.draw();
    const FtxuiBackend::HostedContextMenu m = t.be.hosted_context_menu();
    ASSERT_TRUE(m.open);
    ASSERT_FALSE(m.items.empty());
    EXPECT_EQ(t.be.canvas_rasters(), 1u);
    t.be.pick_context_entry(t.rt, m.items.back().id);
    EXPECT_EQ(t.be.canvas_rasters(), 1u) << "its walk";
    t.draw();
    EXPECT_EQ(t.be.canvas_rasters(), 1u) << "the frame after it";
  }
}

// In a tvision window: its cells, and a press there picks the shape.
TEST(AriadneCanvasTerminal, ATvisionWindowDrawsItAndItsPress) {
  REQUIRE_FTXUI();
  cvc::app app;
  TvisionBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  Widget w = board(80, 64);
  w.pick = "sel";
  rt.set_root(group({window("W", {w})}));
  box(app, "plan", "a", 0, 0, 40, 32, "#ff0000");
  be.render_to_string(rt, 40, 12);
  TermRows rows = be.render_window("W", 30, 8);
  ASSERT_GE(rows.size(), 3u);
  EXPECT_EQ(rows[1][0].ch, kHalf);
  EXPECT_EQ(rows[1][0].fg, "38;2;255;0;0");
  EXPECT_EQ(rows[1][0].bg, "48;2;255;0;0");
  EXPECT_NE(rows[1][5].ch, kHalf) << "nothing drawn there";
  be.feed_window(rt, "W", TermEvent::mouse_event(Mouse::Press, 1, 2));
  be.feed_window(rt, "W", TermEvent::mouse_event(Mouse::Release, 1, 2));
  EXPECT_EQ(get(app, "doc.sel"), "a");
}

// Kitty: placeholders where something was drawn, the text's cells and the empty ones not; the
// picture sent once in small tiles, nothing sent for a frame that changed nothing, and only the
// tiles a moved shape touched when it moves.
TEST(AriadneCanvasTerminal, KittySendsOnlyTheTilesThatChanged) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Kitty;
  Tty t(board(320, 64), o);
  t.width = 60;
  t.be.set_terminal_graphics(kitty()); // 10 x 20 px cells: a row is 16 canvas px
  box(t.app, "plan", "a", 0, 0, 40, 32, "#ff0000");
  shape(t.app, "plan", "t", {{"kind", "text"}, {"x", "0"}, {"y", "0"}, {"text", "hi"}});
  const std::string screen = t.draw();
  EXPECT_EQ(count(screen, kPlaceholder), 5 * 2 - 2) << "a's cells but the text's two\n" << screen;
  int x = 0, y = 0;
  EXPECT_TRUE(cell_of(screen, "hi", x, y)) << "the text, over the picture";
  const std::string first = t.be.take_graphics();
  EXPECT_EQ(count(first, "a=T"), 3) << "40 columns: tiles of 16, 16 and 8";
  t.draw();
  EXPECT_EQ(count(t.be.take_graphics(), "a=T"), 0) << "unchanged: nothing sent";
  put(t.app, "doc.plan.shapes.a.x", "200"); // from the first tile to the second
  t.draw();
  const std::string moved = t.be.take_graphics();
  EXPECT_EQ(count(moved, "a=T"), 2) << "the two tiles it left and reached, not the third";
  EXPECT_EQ(t.be.canvas_rasters(), 2u);
}

// Sixel: the half-block underlay where something was drawn, the bitmap over it; the cells nothing
// was drawn in, and the text's, are left out of both.
TEST(AriadneCanvasTerminal, SixelLeavesTheEmptyAndTheTextsCellsOut) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Sixel;
  Tty t(board(80, 64), o);
  t.be.set_terminal_graphics(sixel());
  box(t.app, "plan", "a", 0, 0, 40, 32, "#ff0000");
  shape(t.app, "plan", "t", {{"kind", "text"}, {"x", "0"}, {"y", "0"}, {"text", "hi"}});
  const std::string screen = t.draw();
  EXPECT_EQ(count(screen, kHalf), 5 * 2 - 2) << "a's cells but the text's two\n" << screen;
  int x = 0, y = 0;
  EXPECT_TRUE(cell_of(screen, "hi", x, y));
  const std::string g = t.be.take_graphics();
  EXPECT_GE(count(g, "\x1bP"), 1) << "a bitmap";
  t.draw();
  EXPECT_EQ(t.be.canvas_rasters(), 1u);
}

// On a narrow cell (7 x 17 px) a row is 19.4 canvas px, so a circle takes as many screen px down
// as across, and a press near the box's edge picks the shape drawn there.
TEST(AriadneCanvasTerminal, ACircleStaysRoundOnANarrowCell) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o;
  o.image_color = ImageColor::Kitty;
  Widget w = board(160, 160);
  w.pick = "sel";
  Tty t(std::move(w), o);
  t.height = 16;
  t.be.set_terminal_graphics(kitty(7, 17));
  shape(t.app, "plan", "c",
        {{"kind", "circle"}, {"cx", "80"}, {"cy", "80"}, {"r", "60"}, {"fill", "#ffffff"}});
  box(t.app, "plan", "corner", 140, 140, 20, 20, "#00ff00");
  const std::vector<std::string> lines = lines_of(t.draw());
  int across = 0, down = 0;
  for (const std::string &l : lines)
    if (const int n = count(l, kPlaceholder); n > 0) {
      across = std::max(across, n);
      ++down;
    }
  EXPECT_EQ(lines.size(), 1u + 8u) << "the label, and 160 px in rows of 19.4";
  EXPECT_NEAR(across * 7, down * 17, 17) << across << " x " << down << " cells";
  // The corner's cell: the last row's last column.
  const int last_col = 19, last_row = static_cast<int>(lines.size()) - 1;
  t.click(last_col, last_row);
  t.draw();
  EXPECT_EQ(get(t.app, "doc.sel"), "corner");
}

// A right press on a cell opens the canvas's menu, and its item's event names the shape under that
// cell and the point, in canvas units.
TEST(AriadneCanvasTerminal, ARightPressOpensItsMenuOverTheShape) {
  REQUIRE_FTXUI();
  Widget w = with_context_menu(
      board(80, 64),
      {menu_action("Remove", R"((state-set "removed" (str-concat (get-attr event "on") ":"
                                  (get-attr event "shape") ":" (str (get-attr event "cx")))))")});
  Tty t(std::move(w));
  box(t.app, "plan", "a", 0, 0, 40, 32, "#ff0000");
  int x = 0, y = 0;
  ASSERT_TRUE(cell_of(t.draw(), kHalf, x, y));
  t.mouse(Mouse::Press, x + 1, y + 1, 3);
  t.mouse(Mouse::Release, x + 1, y + 1, 3);
  const std::string menu = t.draw();
  int mx = 0, my = 0;
  ASSERT_TRUE(cell_of(menu, "Remove", mx, my)) << menu;
  t.click(mx + 1, my);
  for (int i = 0; i < 200 && get(t.app, "doc.removed").empty(); ++i)
    t.rt.drain();
  EXPECT_EQ(get(t.app, "doc.removed").substr(0, 9), "canvas:a:");
  EXPECT_DOUBLE_EQ(std::stod(get(t.app, "doc.removed").substr(9)), 12.0) << "column 1's middle";
}

// The leaf's box takes the label above the canvas and the width its container gives it: a press on
// the label, or right of the drawn cells, is not on the canvas, and the pointer there is not over
// it, even with a hidden shape at that point.
TEST(AriadneCanvasTerminal, OnlyItsCellsAreTheCanvas) {
  REQUIRE_FTXUI();
  Widget w = board(80, 64);
  w.canvas.view = CanvasView{0, 0, 80, 64};
  w.canvas.view_given = true;
  w.pick = "sel";
  w.canvas.pointer = "over";
  w.on_click = R"((state-set "clicks" (str-concat (state-get "clicks") "x")))";
  Tty t(std::move(w));
  box(t.app, "plan", "a", 0, 0, 40, 32, "#ff0000");
  box(t.app, "plan", "hidden", 100, 0, 40, 32, "#00ff00"); // past the view: not drawn
  put(t.app, "doc.sel", "a");
  int x = 0, y = 0, lx = 0, ly = 0;
  const std::string screen = t.draw();
  ASSERT_TRUE(cell_of(screen, kHalf, x, y));
  ASSERT_TRUE(cell_of(screen, "Plan", lx, ly));
  t.click(lx, ly); // the label
  t.draw();
  EXPECT_EQ(get(t.app, "doc.sel"), "a") << "a press on the label picks nothing";
  t.click(x + 13, y); // right of the 10 columns, where the hidden shape would be
  t.mouse(Mouse::Move, x + 13, y, 0);
  t.draw();
  EXPECT_EQ(get(t.app, "doc.sel"), "a") << "nor right of its cells";
  EXPECT_EQ(get(t.app, "doc.over"), "") << "nor is the pointer over it there";
  for (int i = 0; i < 20; ++i)
    t.rt.drain();
  EXPECT_EQ(get(t.app, "doc.clicks"), "");
  t.click(x + 1, y);
  t.draw();
  EXPECT_EQ(get(t.app, "doc.sel"), "a");
  EXPECT_EQ(get(t.app, "doc.sel.x"), "12") << "its cells still are";
}

// A text whose line is shorter than a row is drawn on the row its middle falls in, and a press on
// that cell hits its line (the line's middle), not the row's: here 10 px lines at 10 and 22 px,
// whose rows' middles (24 and 40) are outside both.
TEST(AriadneCanvasTerminal, AShortLineIsHitWhereItIsDrawn) {
  REQUIRE_FTXUI();
  Widget w = board(80, 64);
  w.pick = "sel";
  Tty t(std::move(w));
  shape(t.app, "plan", "t",
        {{"kind", "text"},
         {"x", "0"},
         {"y", "10"},
         {"size", "10"},
         {"wrap", "16"},
         {"runs.0", "aa "},
         {"runs.1.text", "bb"},
         {"runs.1.href", "https://example.org/bb"}});
  const std::string screen = t.draw();
  int x = 0, y = 0;
  ASSERT_TRUE(cell_of(screen, "aa", x, y)) << screen;
  t.click(x, y);
  t.draw();
  EXPECT_EQ(get(t.app, "doc.sel"), "t") << "the first line";
  EXPECT_EQ(get(t.app, "doc.sel.href"), "");
  ASSERT_TRUE(cell_of(screen, "bb", x, y)) << screen;
  t.click(x, y);
  t.draw();
  EXPECT_EQ(get(t.app, "doc.sel"), "t") << "the second line, bumped to the next row";
  EXPECT_EQ(get(t.app, "doc.sel.href"), "https://example.org/bb");
}

// A text in the default colour over no picture takes the colour of what it is in (a filled group's
// black, as its label does); over a light shape, black; code is white on its own dark grey.
TEST(AriadneCanvasTerminal, DefaultTextTakesTheColourAround) {
  REQUIRE_FTXUI();
  cvc::app app;
  TvisionBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  Widget g = group({board(80, 64)});
  g.background.color.set = true; // white
  rt.set_root(group({window("W", {g})}));
  box(app, "plan", "light", 0, 32, 80, 32, "#ffffff");
  shape(app, "plan", "a", {{"kind", "text"}, {"x", "0"}, {"y", "0"}, {"text", "on"}});
  shape(app, "plan", "b",
        {{"kind", "text"},
         {"x", "0"},
         {"y", "32"},
         {"runs.0.text", "co"},
         {"runs.0.style", "code"},
         {"runs.1", "pl"}});
  be.render_to_string(rt, 40, 12);
  be.render_window("W", 30, 8);
  be.render_to_string(rt, 40, 12);
  const TermRows rows = be.render_window("W", 30, 8);
  ASSERT_GE(rows.size(), 4u);
  ASSERT_EQ(row_text(rows, 0).substr(0, 4), "Plan");
  const std::string black = rows[0][0].fg; // the label, in the group's black
  ASSERT_FALSE(black.empty());
  ASSERT_EQ(row_text(rows, 1).substr(0, 2), "on");
  EXPECT_EQ(rows[1][0].fg, black) << "the group's colour, not the terminal's";
  ASSERT_EQ(row_text(rows, 3).substr(0, 4), "copl");
  EXPECT_EQ(rows[3][2].fg, black) << "black over the white shape";
  EXPECT_FALSE(rows[3][0].fg.empty());
  EXPECT_NE(rows[3][0].fg, black) << "code: white on its grey, not black";
}

// A huge size: is cut to 1024 cells a side and drawn: a width whose view makes it 10,000,000 px
// tall, its view stretched over the box (fit: fill) so its corner shows on the screen.
TEST(AriadneCanvasTerminal, AHugeSizeIsCut) {
  REQUIRE_FTXUI();
  Widget w = board(1000, 0);
  w.canvas.view = CanvasView{0, 0, 1, 10000};
  w.canvas.view_given = true;
  w.canvas.fit = CanvasFit::Fill;
  Tty t(std::move(w));
  box(t.app, "plan", "a", 0, 0, 1, 10000, "#ff0000");
  const std::string screen = t.draw();
  int x = 0, y = 0;
  EXPECT_TRUE(cell_of(screen, kHalf, x, y)) << "drawn";
  EXPECT_EQ(t.be.canvas_rasters(), 1u);
}

// fill: across, the share of a grid's columns the layout gives it, the same every frame: it asks
// the layout for size:'s width, not the width it filled the frame before.
TEST(AriadneCanvasTerminal, FillInColumnsTakesItsShare) {
  REQUIRE_FTXUI();
  Widget c = canvas("", "plan");
  c.canvas.w = 80; // 10 columns
  c.canvas.h = 32;
  c.canvas.fill = 1.0;
  Widget cols = group({c, text("listitem")});
  cols.layout.kind = LayoutKind::Horizontal;
  cols.layout.col_widths = {Track{Unit::Percent, 50}, Track{Unit::Percent, 50}};
  Widget win = window("W", {cols});
  win.closable = false;
  win.has_pos = true;
  win.size.w = Extent{Unit::Px, 640}; // 78 columns inside
  win.size.h = Extent{Unit::Px, 160};
  Tty t(group({win}));
  t.width = 90;
  t.height = 20;
  box(t.app, "plan", "all", 0, 0, 10000, 10000, "#ff0000");
  const auto widest = [&] {
    int n = 0;
    for (const std::string &l : lines_of(t.draw()))
      n = std::max(n, count(l, kHalf));
    return n;
  };
  for (int i = 0; i < 3; ++i)
    widest();
  const int settled = widest();
  for (int i = 0; i < 6; ++i)
    widest();
  EXPECT_EQ(widest(), settled) << "the same share every frame";
  EXPECT_GT(settled, 10) << "more than size:";
  EXPECT_LT(settled, 60) << "not the whole window, the text's column squeezed";
  int x = 0, y = 0;
  EXPECT_TRUE(cell_of(t.draw(), "listitem", x, y));
}

// fill: in a row sized by its content, cut at the window's edge, then given the room again: the
// width it asks for is size:'s cut at the edge, so it does not stay at the cut width.
TEST(AriadneCanvasTerminal, FillCutAtTheEdgeGrowsBack) {
  REQUIRE_FTXUI();
  Widget c = canvas("", "plan");
  c.canvas.w = 160; // 20 columns
  c.canvas.h = 32;
  c.canvas.fill = 1.0;
  Widget wide = text(std::string(70, 'x'));
  wide.visible_when = R"((= (state-get "wide") "1"))";
  Widget narrow = text(std::string(40, 'x'));
  narrow.visible_when = R"((!= (state-get "wide") "1"))";
  Widget row = group({wide, narrow, c});
  row.layout.kind = LayoutKind::Horizontal;
  Widget win = window("W", {row});
  win.closable = false;
  win.has_pos = true;
  win.size.w = Extent{Unit::Px, 640}; // 78 columns inside
  win.size.h = Extent{Unit::Px, 160};
  Tty t(group({win}));
  t.width = 90;
  t.height = 20;
  box(t.app, "plan", "all", 0, 0, 10000, 10000, "#ff0000");
  const auto widest = [&] {
    int n = 0;
    for (const std::string &l : lines_of(t.draw()))
      n = std::max(n, count(l, kHalf));
    return n;
  };
  put(t.app, "doc.wide", "1");
  for (int i = 0; i < 4; ++i)
    widest();
  const int cut = widest();
  EXPECT_LT(cut, 20) << "cut at the window's edge\n" << t.draw();
  put(t.app, "doc.wide", "0");
  for (int i = 0; i < 4; ++i)
    widest();
  EXPECT_EQ(widest(), 20) << "size:'s width again, with the room";
}

// fill: the room of a window with a height of its own (the share of it), measured on the frame
// before; across, to its edge.
TEST(AriadneCanvasTerminal, FillTakesTheWindowsRoom) {
  REQUIRE_FTXUI();
  for (const double share : {1.0, 0.5}) {
    Widget c = canvas("Plan", "plan");
    c.canvas.fill = share;
    Widget win = window("W", {c});
    win.closable = false;
    win.has_pos = true;
    win.size.w = Extent{Unit::Px, 320}; // 40 x 10 cells
    win.size.h = Extent{Unit::Px, 160};
    Tty t(group({win}));
    t.width = 60;
    t.height = 20;
    box(t.app, "plan", "all", 0, 0, 10000, 10000, "#ff0000");
    for (int i = 0; i < 4; ++i)
      t.draw();
    int rows = 0, widest = 0;
    for (const std::string &l : lines_of(t.draw()))
      if (const int n = count(l, kHalf); n > 0) {
        ++rows;
        widest = std::max(widest, n);
      }
    EXPECT_EQ(rows, share == 1.0 ? 7 : 3) << "8 rows inside, the label's one";
    EXPECT_EQ(widest, 38) << "the window's inside";
  }
}

// Two apps, each its own backend and canvas on its own thread, in both orders: each draws its own
// shape and its press picks it.
TEST(AriadneCanvasTerminal, TwoAppsOnTheirOwnThreads) {
  REQUIRE_FTXUI();
  const auto make = [](const std::string &name) {
    FtxuiBackend::Options o;
    o.image_color = ImageColor::Color; // palette Auto: no process-wide colour switch
    Widget w = board(80, 32);
    w.pick = "sel";
    auto t = std::make_unique<Tty>(std::move(w), o);
    box(t->app, "plan", name, name == "one" ? 0 : 40, 0, 40, 32, "#ff0000");
    return t;
  };
  for (int order = 0; order < 2; ++order) {
    std::unique_ptr<Tty> a = make("one"), b = make("two");
    (order ? b : a)->draw(); // FTXUI's colour support asked once, before the threads
    const auto run = [](Tty &t, int col, const std::string &want, std::string &got) {
      const std::string s = t.draw();
      int x = 0, y = 0;
      if (!cell_of(s, kHalf, x, y))
        return;
      t.click(col, y);
      t.draw();
      got = get(t.app, "doc.sel") + "/" + std::to_string(t.be.canvas_rasters()) +
            (x == (want == "one" ? 0 : 5) ? "" : "/at " + std::to_string(x));
    };
    std::string got_a, got_b;
    std::thread ta([&] { run(*a, 1, "one", got_a); });
    std::thread tb([&] { run(*b, 6, "two", got_b); });
    ta.join();
    tb.join();
    EXPECT_EQ(got_a, "one/1") << "order " << order;
    EXPECT_EQ(got_b, "two/1") << "order " << order;
  }
}

// ---- chart: and plot: as pictures (CV8a) -------------------------------------------------------

namespace {

// A chart "Loss" of two series on step 0..4000 (train, held-out), bound to doc.learn.
Widget loss_chart() {
  Widget c = chart("Loss", "learn");
  c.x_label = "step";
  return c;
}
void seed_loss(cvc::app &app, const std::string &held_out_x = "0,2000,4000") {
  put(app, "doc.learn.s.0.label", "train");
  put(app, "doc.learn.s.0.x", "0,1000,2000,3000,4000");
  put(app, "doc.learn.s.0.y", "2,0.5,0.2,0.1,0.08");
  put(app, "doc.learn.s.1.label", "held-out");
  put(app, "doc.learn.s.1.x", held_out_x);
  put(app, "doc.learn.s.1.y", "2.1,1,0.15");
}

} // namespace

// chart: in a terminal with colour is a picture: its label, then its legend on top (its names as
// cells), then the plot (grid and curves as half-blocks) with its tick labels and x label as
// cells. No sparkline: that is the text form, for a terminal without colour (AriadneFtxui's).
TEST(AriadneCanvasTerminal, AChartIsAPicture) {
  REQUIRE_FTXUI();
  Tty t(loss_chart());
  t.width = 72;
  t.height = 16;
  seed_loss(t.app);
  const std::string s = t.draw();
  const std::vector<std::string> lines = lines_of(s);
  ASSERT_GE(lines.size(), 4u) << s;
  EXPECT_EQ(lines[0], "Loss") << s;
  EXPECT_NE(lines[1].find("train"), std::string::npos) << "the legend on top: " << s;
  EXPECT_NE(lines[1].find("held-out"), std::string::npos) << s;
  EXPECT_NE(s.find("step"), std::string::npos) << "the x label: " << s;
  EXPECT_NE(s.find("2000"), std::string::npos) << "an x tick: " << s;
  EXPECT_NE(s.find(kHalf), std::string::npos) << "the grid and curves: " << s;
  EXPECT_EQ(s.find("[#"), std::string::npos) << "no sparkline: " << s;
  EXPECT_EQ(s.find("(0.08..2)"), std::string::npos) << s;

  FtxuiBackend::Options mono;
  mono.image_color = ImageColor::Mono;
  Tty m(loss_chart(), mono);
  m.width = 72;
  m.height = 16;
  seed_loss(m.app);
  EXPECT_NE(m.draw().find("(0.08..2)"), std::string::npos) << "Mono: the text chart";
  EXPECT_EQ(m.be.canvas_rasters(), 0u);
}

// docs/roadmap/ARIADNE_THEMES.md 5.4: under `terminal: theme` a chart's tick and axis labels are
// the look's `muted`, its series the look's slots, and a canvas's shape and text with no colour of
// their own its `text`, so nothing is a pale grey on a light window; a tf_editor's axis and a
// heatmap's labels alike. A new look draws them again; `own` keeps the terminal's own text and the
// greys.
TEST(AriadneCanvasTerminal, ALooksColoursReachChartsAndCanvases) {
  REQUIRE_FTXUI();
  cvc::app app;
  TvisionBackend be(colour());
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  HeatmapStop low, high;
  low.at = 0.0;
  high.at = 10.0;
  high.rgb[1] = 1.0f;
  rt.set_root(group({window("W", {loss_chart()}), window("V", {board(80, 48)}),
                     window("E", {tf_editor("Transfer", "tf")}),
                     window("H", {heatmap("Load", "load", {low, high})})}));
  seed_loss(app);
  put(app, "doc.tf",
      R"({"color":[[0,0,0,0],[1,1,1,1]],"alpha":[[0,0],[1,1]],"isocontours":[],"domain":"auto"})");
  put(app, "doc.tf.range", "0,255");
  put(app, "doc.load.rows", "1");
  put(app, "doc.load.cols", "2");
  put(app, "doc.load.cells.0.0", "5");
  put(app, "doc.load.row_labels", "alpha");
  shape(app, "plan", "bar", {{"kind", "rect"}, {"x", "0"}, {"y", "0"}, {"w", "80"}, {"h", "16"}});
  shape(app, "plan", "runs",
        {{"kind", "text"},
         {"x", "0"},
         {"y", "32"},
         {"runs.0.text", "co"},
         {"runs.0.style", "code"},
         {"runs.1", "pl"}});
  const auto draw = [&](const char *name, int w, int h) {
    be.render_to_string(rt, 80, 30);
    be.render_window(name, w, h);
    be.render_to_string(rt, 80, 30);
    return be.render_window(name, w, h);
  };
  // The first cell of `text` in `rows`; an empty cell when it is not there.
  const auto cell = [](const TermRows &rows, const std::string &text) {
    for (std::size_t y = 0; y < rows.size(); ++y)
      for (std::size_t x = 0; x + text.size() <= rows[y].size(); ++x) {
        bool all = true;
        for (std::size_t i = 0; all && i < text.size(); ++i)
          all = rows[y][x + i].ch == std::string(1, text[i]);
        if (all)
          return rows[y][x];
      }
    return TermCell{};
  };
  const auto half = [](const TermRows &rows, const std::string &fg) {
    for (const std::vector<TermCell> &r : rows)
      for (const TermCell &c : r)
        if (c.ch == kHalf && c.fg == fg)
          return true;
    return false;
  };
  draw("W", 72, 16); // the first frame applies the runtime's own look
  for (const UiMode mode : {UiMode::light, UiMode::dark}) {
    UiLook look = resolve_ui_look(default_ui_theme(), mode, {}, {});
    look.terminal_theme = true;
    // Not `own`'s greys, which `default`'s are close to.
    look.roles[static_cast<std::size_t>(UiRole::muted)] = UiColor{70, 90, 110, 255};
    be.apply_ui_look(look);
    const auto rgb = [&](const char *sgr, UiRole r) {
      const UiColor c = ui_opaque_roles(look.roles)[static_cast<std::size_t>(r)];
      return std::string(sgr) + ";2;" + std::to_string(c.r) + ";" + std::to_string(c.g) + ";" +
             std::to_string(c.b);
    };
    TermRows rows = draw("W", 72, 16);
    EXPECT_EQ(cell(rows, "step").fg, rgb("38", UiRole::muted)) << "the x label";
    EXPECT_EQ(cell(rows, "2000").fg, rgb("38", UiRole::muted)) << "a tick";
    EXPECT_EQ(cell(rows, "train").ch, "t") << "the legend";
    EXPECT_EQ(cell(rows, "train").fg, "") << "the window's text colour";
    EXPECT_TRUE(half(rows, rgb("38", UiRole::c0))) << "the first series";
    rows = draw("V", 30, 8);
    EXPECT_TRUE(half(rows, rgb("38", UiRole::text))) << "a shape with no colour of its own";
    EXPECT_EQ(cell(rows, "copl").fg, rgb("38", UiRole::text));
    EXPECT_EQ(cell(rows, "copl").bg, rgb("48", UiRole::code));
    EXPECT_EQ(cell(rows, "pl").ch, "p");
    EXPECT_EQ(cell(rows, "pl").fg, "") << "the window's text colour";
    rows = draw("E", 60, 26);
    EXPECT_EQ(cell(rows, "255").fg, rgb("38", UiRole::muted)) << "tf_editor's axis";
    rows = draw("H", 40, 10);
    EXPECT_EQ(cell(rows, "alpha").ch, "a");
    EXPECT_EQ(cell(rows, "alpha").fg, "") << "a heatmap's label: the window's text colour";
  }

  UiLook own = resolve_ui_look(default_ui_theme(), UiMode::light, {}, {});
  own.terminal_theme = false;
  be.apply_ui_look(own);
  TermRows rows = draw("W", 72, 16);
  EXPECT_EQ(cell(rows, "step").fg, "38;2;153;153;153");
  EXPECT_EQ(cell(rows, "train").ch, "t");
  EXPECT_EQ(cell(rows, "train").fg, "") << "the terminal's own";
  rows = draw("V", 30, 8);
  EXPECT_TRUE(half(rows, "38;2;254;254;254"));
  EXPECT_EQ(cell(rows, "copl").bg, "48;5;237");
  EXPECT_EQ(cell(draw("E", 60, 26), "255").fg, "38;2;153;153;153");
}

namespace {

const std::string kRule = "\xE2\x94\x82", kDashedRule = "\xE2\x95\x8E";   // │ ╎
const std::string kDottedRule = "\xE2\x94\x8A", kHandle = "\xE2\x96\xBC"; // ┊ ▼

// loss_chart with a cursor and markers, one on the best's own step and before it in the list, in a
// hosted window "w".
Widget ruled_chart() {
  Widget c = loss_chart();
  c.cursor = "play";
  Widget w = window("W", {c});
  w.id = "w";
  return w;
}
void seed_rules(cvc::app &app, const std::string &at) {
  seed_loss(app);
  put(app, "doc.play", at);
  const char *const x[] = {"3000", "3000", "800", "3500"};
  const char *const kind[] = {"elbow", "best", "elbow", "plateau"};
  for (int i = 0; i < 4; ++i) {
    put(app, "doc.learn.m." + std::to_string(i) + ".x", x[i]);
    put(app, "doc.learn.m." + std::to_string(i) + ".kind", kind[i]);
  }
}

// Where `ch` first is on a window's rows from row `from` down.
bool glyph_at(const TermRows &rows, const std::string &ch, std::size_t from, std::size_t &x,
              std::size_t &y) {
  for (y = from; y < rows.size(); ++y)
    for (x = 0; x < rows[y].size(); ++x)
      if (rows[y][x].ch == ch)
        return true;
  return false;
}

// How many times `glyph` is drawn in a colour or on one, on an ANSI screen.
int painted(const std::string &ansi, const std::string &glyph) {
  int n = 0;
  bool fg = false, bg = false;
  for (std::size_t i = 0; i < ansi.size();) {
    if (ansi.compare(i, 2, "\x1b[") == 0) {
      const std::size_t end = ansi.find_first_not_of("0123456789;?", i + 2);
      if (end == std::string::npos)
        break;
      std::vector<int> codes(1, 0);
      for (std::size_t k = i + 2; k < end; ++k)
        if (ansi[k] == ';')
          codes.push_back(0);
        else if (ansi[k] != '?')
          codes.back() = codes.back() * 10 + (ansi[k] - '0');
      for (std::size_t k = 0; ansi[end] == 'm' && k < codes.size(); ++k) {
        const int c = codes[k];
        if (c == 0 || c == 39)
          fg = false;
        if (c == 0 || c == 49)
          bg = false;
        if (c == 38 || (c >= 30 && c < 38) || (c >= 90 && c < 98))
          fg = true;
        if (c == 48 || (c >= 40 && c < 48) || (c >= 100 && c < 108))
          bg = true;
        if ((c == 38 || c == 48) && k + 1 < codes.size())
          k += codes[k + 1] == 2 ? 4 : 2;
      }
      i = end + 1;
    } else if (ansi.compare(i, glyph.size(), glyph) == 0) {
      n += fg || bg;
      i += glyph.size();
    } else {
      ++i;
    }
  }
  return n;
}
// The rows of the hosted window `id`, drawn at the size it is walked for.
TermRows window_rows(Tty &t, const std::string &id, int w = 72, int h = 16) {
  t.draw();
  t.be.render_window(id, w, h); // the box's size, for the walk after it
  t.draw();
  return t.be.render_window(id, w, h);
}
std::string text_of(const TermRows &rows) {
  std::string out;
  for (std::size_t y = 0; y < rows.size(); ++y)
    out += row_text(rows, y) + "\n";
  return out;
}

} // namespace

// A chart's cursor and markers in a terminal are in its own text colour, which shows on a light
// one too, as its text chart's are: no white of ours, whatever the palette. The cursor has its
// handle; a marker less than the best is dimmed, and under the best in its column.
TEST(AriadneCanvasTerminal, AChartsRulesAreInTheTerminalsColour) {
  REQUIRE_FTXUI();
  // Without colour: the text chart's lines, in no colour.
  FtxuiBackend::Options mono;
  mono.image_color = ImageColor::Mono;
  mono.hosted = true;
  Tty m(ruled_chart(), mono);
  seed_rules(m.app, "2500");
  m.draw();
  const TermRows plain = m.be.render_window("w", 72, 16);
  const std::string text = text_of(plain);
  for (const std::vector<TermCell> &row : plain)
    for (const TermCell &c : row)
      EXPECT_EQ(c.fg + "|" + c.bg, "|") << c.ch;
  EXPECT_NE(text.find("best: x=3000"), std::string::npos) << text;
  EXPECT_NE(text.find("cursor: x=2500"), std::string::npos) << text;

  using Palette = FtxuiBackend::Options::Palette;
  for (const Palette palette : {Palette::Rgb24, Palette::Colors256, Palette::Colors16}) {
    SCOPED_TRACE(static_cast<int>(palette));
    FtxuiBackend::Options o = colour();
    o.palette = palette;
    o.hosted = true;
    Tty t(ruled_chart(), o);
    if (!t.be.unicode_glyphs())
      GTEST_SKIP() << "a TERM of ASCII";
    seed_rules(t.app, "2500");
    const TermRows rows = window_rows(t, "w");
    const std::string screen = text_of(rows);
    std::size_t cx = 0, cy = 0;
    ASSERT_TRUE(glyph_at(rows, kHandle, 0, cx, cy)) << screen;
    EXPECT_EQ(rows[cy][cx].fg + "|" + rows[cy][cx].bg, "|") << "the handle";
    // The rules under the labels, by their glyphs: the best marker's right of the cursor's.
    const std::size_t top = cy + 2;
    ASSERT_LT(top + 4, rows.size()) << screen;
    std::size_t bx = 0, ex = 0, px = 0, y = 0;
    for (std::size_t x = cx + 1; x < rows[top].size() && !bx; ++x)
      bx = rows[top][x].ch == kRule ? x : 0;
    ASSERT_GT(bx, cx) << screen;
    ASSERT_TRUE(glyph_at(rows, kDashedRule, top, ex, y)) << screen;
    ASSERT_TRUE(glyph_at(rows, kDottedRule, top, px, y)) << screen;
    EXPECT_LT(ex, cx);
    EXPECT_GT(px, bx);
    const std::pair<std::size_t, std::string> rules[] = {
        {cx, kRule}, {bx, kRule}, {ex, kDashedRule}, {px, kDottedRule}};
    for (const auto &[x, glyph] : rules)
      for (std::size_t r = top; r < top + 4; ++r) {
        const TermCell &c = rows[r][x];
        EXPECT_EQ(c.ch, glyph) << "column " << x << " row " << r << "\n" << screen;
        EXPECT_EQ(c.fg + "|" + c.bg, "|") << "column " << x << " row " << r;
        EXPECT_EQ(c.dim, x == ex || x == px) << "column " << x << " row " << r;
      }
    for (const std::vector<TermCell> &row : rows)
      for (const TermCell &c : row)
        EXPECT_EQ((c.fg + c.bg).find("254;254;254"), std::string::npos) << c.ch;

    // The cursor on the markers' step: it, not they.
    put(t.app, "doc.play", "3000");
    const TermRows on = window_rows(t, "w");
    std::size_t hx = 0, hy = 0;
    ASSERT_TRUE(glyph_at(on, kHandle, 0, hx, hy)) << text_of(on);
    EXPECT_EQ(hx, bx) << text_of(on);
  }
}

// The same where the picture is pixels: a rule's cells are text, no part of the picture.
TEST(AriadneCanvasTerminal, AChartsRulesAreTextOverAPixelPicture) {
  REQUIRE_FTXUI();
  for (const ImageColor mode : {ImageColor::Kitty, ImageColor::Sixel, ImageColor::Iterm}) {
    SCOPED_TRACE(static_cast<int>(mode));
    FtxuiBackend::Options o = colour();
    o.image_color = mode;
    Widget c = loss_chart();
    c.cursor = "play";
    Tty t(std::move(c), o);
    if (!t.be.unicode_glyphs())
      GTEST_SKIP() << "a TERM of ASCII";
    t.width = 72;
    t.height = 16;
    t.be.set_terminal_graphics(mode == ImageColor::Kitty ? kitty() : sixel());
    seed_rules(t.app, "2500");
    t.draw();
    const std::string s = t.draw();
    int x = 0, y = 0;
    ASSERT_TRUE(cell_of(s, kHandle, x, y)) << s;
    EXPECT_GE(count(s, kRule), 10) << "the cursor's and the best marker's\n" << s;
    const std::string ansi = t.draw(true);
    EXPECT_EQ(ansi.find("254;254;254"), std::string::npos);
    EXPECT_GE(count(ansi, kRule), 10);
    EXPECT_EQ(painted(ansi, kRule) + painted(ansi, kHandle), 0) << "no cell of the picture's";
    EXPECT_GT(painted(ansi, mode == ImageColor::Kitty ? kPlaceholder : kHalf), 0);
  }
}

// The pointer's crosshair is in the terminal's colour too, dimmed, and under the cursor. What the
// pointer marks shows through both, in its series' colour: the points and the readout's swatches.
TEST(AriadneCanvasTerminal, AChartsCrosshairLeavesWhatItMarks) {
  REQUIRE_FTXUI();
  FtxuiBackend::Options o = colour();
  o.hosted = true;
  Tty t(ruled_chart(), o);
  if (!t.be.unicode_glyphs())
    GTEST_SKIP() << "a TERM of ASCII";
  seed_rules(t.app, "2000"); // both series have a point there
  TermRows rows = window_rows(t, "w");
  std::size_t cx = 0, cy = 0;
  ASSERT_TRUE(glyph_at(rows, kHandle, 0, cx, cy)) << text_of(rows);
  const auto hover = [&](std::size_t x, int row) {
    t.be.feed_window(
        t.rt, "w",
        TermEvent::mouse_event(Mouse::Move, static_cast<int>(x), static_cast<int>(cy) + row));
    rows = window_rows(t, "w");
  };
  // How many of column x's plot rows are a rule, dimmed or not, and how many the picture's.
  const auto column = [&](std::size_t x) {
    int faint = 0, full = 0, coloured = 0;
    for (std::size_t y = cy; y < cy + 8 && y < rows.size(); ++y) {
      const TermCell &c = rows[y][x];
      const bool rule = (c.ch == kRule || c.ch == kHandle) && (c.fg + c.bg).empty();
      faint += rule && c.dim;
      full += rule && !c.dim;
      coloured += !rule && c.fg.rfind("38;2;", 0) == 0;
    }
    return std::array<int, 3>{faint, full, coloured};
  };
  hover(cx - 6, 3); // beside the cursor
  EXPECT_GE(column(cx - 6)[0], 6) << text_of(rows);
  EXPECT_EQ(column(cx - 6)[1], 0) << text_of(rows);
  hover(cx, 3); // on it
  EXPECT_EQ(column(cx)[0], 0) << "the cursor, not the crosshair\n" << text_of(rows);
  EXPECT_GE(column(cx)[1], 3) << text_of(rows);
  // held-out's point is on row 4, train's on the edge of rows 6 and 7.
  EXPECT_EQ(column(cx)[2], 3) << text_of(rows);
  for (const std::size_t y : {cy + 4, cy + 6, cy + 7})
    EXPECT_EQ(rows[y][cx].fg.rfind("38;2;", 0), 0u) << "row " << y << "\n" << text_of(rows);
  EXPECT_EQ(rows[cy][cx].ch, kHandle) << text_of(rows);
  // Its readout's swatches lie over the cursor, and leave the cell beside them to it. The readout
  // is a row up, so train's line is on row 5, which no point takes from the cursor.
  const auto train_row = [&] {
    for (std::size_t y = 0; y < rows.size(); ++y)
      if (row_text(rows, y).find("train: ") != std::string::npos)
        return y;
    return std::size_t{0};
  };
  hover(cx - 3, 2);
  ASSERT_EQ(train_row(), cy + 5) << text_of(rows);
  EXPECT_NE(rows[cy + 5][cx].ch, kRule) << text_of(rows);
  EXPECT_FALSE(rows[cy + 5][cx].fg.empty()) << text_of(rows);
  hover(cx - 5, 2);
  ASSERT_EQ(train_row(), cy + 5) << text_of(rows);
  EXPECT_EQ(rows[cy + 5][cx].ch, kRule) << text_of(rows);

  // The cursor in two markers' labels: its handle on the row under them.
  put(t.app, "doc.play", "3120");
  t.be.feed_window(t.rt, "w", TermEvent::mouse_event(Mouse::Move, 0, 0));
  rows = window_rows(t, "w");
  std::size_t hx = 0, hy = 0;
  ASSERT_TRUE(glyph_at(rows, kHandle, 0, hx, hy)) << text_of(rows);
  EXPECT_EQ(hy, cy + 2) << text_of(rows);
  EXPECT_NE(row_text(rows, cy).find("elbow"), std::string::npos) << text_of(rows);
  EXPECT_NE(row_text(rows, cy + 1).find("best"), std::string::npos) << text_of(rows);

  // A plot's crosshair the same.
  Widget w = window("P", {plot("Trace", "trace")});
  w.id = "p";
  Tty p(std::move(w), o);
  put(p.app, "doc.trace", "1,2,3,4,5,6,7,8,9");
  window_rows(p, "p", 60, 8);
  p.be.feed_window(p.rt, "p", TermEvent::mouse_event(Mouse::Move, 12, 2));
  rows = window_rows(p, "p", 60, 8);
  std::size_t x = 0, y = 0;
  ASSERT_TRUE(glyph_at(rows, kRule, 0, x, y)) << text_of(rows);
  int points = 0;
  for (const std::vector<TermCell> &row : rows) {
    if (x < row.size() && row[x].ch == kRule) {
      EXPECT_TRUE(row[x].dim);
      EXPECT_EQ(row[x].fg + "|" + row[x].bg, "|");
    }
    points += x < row.size() && row[x].fg.rfind("38;2;", 0) == 0;
    for (const TermCell &c : row)
      EXPECT_EQ((c.fg + c.bg).find("254;254;254"), std::string::npos) << c.ch;
  }
  EXPECT_GE(points, 1) << "the value nearest it\n" << text_of(rows);
}

// A press on a legend name hides its series; with pick:, a press in the plot picks the nearest x
// of the series shown. held-out reaches x 5000 and train 4000: a press at the plot's right edge
// picks 5000 while held-out shows, and 4000 once it is hidden (the axis then ends at 4000).
TEST(AriadneCanvasTerminal, AChartsLegendAndPickTakeAPress) {
  REQUIRE_FTXUI();
  Widget c = loss_chart();
  c.pick = "seek";
  Tty t(std::move(c));
  t.width = 72;
  t.height = 16;
  seed_loss(t.app, "0,2500,5000");
  std::string s = t.draw();
  // The plot's right edge: the last column of the chart's rows, 14 px (two columns) in.
  const std::vector<std::string> lines = lines_of(s);
  int lx = 0, ly = 0;
  ASSERT_TRUE(cell_of(s, "held-out", lx, ly)) << s;
  const int mid = static_cast<int>(lines.size()) / 2 + 1;
  int right = 0;
  for (const std::string &l : lines) {
    int cells = 0;
    for (char ch : l)
      cells += (static_cast<unsigned char>(ch) & 0xC0) != 0x80;
    right = std::max(right, cells);
  }
  t.click(right - 3, mid);
  t.draw();
  EXPECT_EQ(get(t.app, "doc.seek"), "5000") << s;
  t.click(lx + 1, ly); // held-out's name
  s = t.draw();
  t.click(right - 3, mid);
  t.draw();
  EXPECT_EQ(get(t.app, "doc.seek"), "4000") << "held-out hidden: train's last x\n" << s;
  t.click(lx + 1, ly); // shown again
  t.draw();
  t.click(right - 3, mid);
  t.draw();
  EXPECT_EQ(get(t.app, "doc.seek"), "5000");
}

// plot: in a terminal with colour is a picture under its label, its overlay as cells at the top;
// under the pointer, the value nearest it read out. Without colour, the text form.
TEST(AriadneCanvasTerminal, APlotIsAPicture) {
  REQUIRE_FTXUI();
  const auto make = [] { return plot("Signal", "sig", -1.5, 1.5, "cap", 64.0); };
  Tty t(make());
  t.width = 48;
  t.height = 12;
  put(t.app, "doc.sig", "0,1,0,-1,0,1,0,-1");
  put(t.app, "doc.cap", "sine"); // the overlay: a state path
  std::string s = t.draw();
  const std::vector<std::string> lines = lines_of(s);
  ASSERT_GE(lines.size(), 3u) << s;
  EXPECT_EQ(lines[0], "Signal") << s;
  EXPECT_NE(s.find("sine"), std::string::npos) << "the overlay: " << s;
  EXPECT_NE(s.find(kHalf), std::string::npos) << s;
  EXPECT_EQ(s.find("(-1.5..1.5)"), std::string::npos) << "no text form: " << s;
  // The pointer over the plot's middle: a readout "<i>: <value>".
  int sx = 0, sy = 0;
  ASSERT_TRUE(cell_of(s, "sine", sx, sy));
  t.mouse(Mouse::Move, 4, sy + 2);
  s = t.draw();
  EXPECT_NE(s.find("1: 1"), std::string::npos) << "the readout: " << s;

  FtxuiBackend::Options mono;
  mono.image_color = ImageColor::Mono;
  Tty m(make(), mono);
  m.width = 48;
  put(m.app, "doc.sig", "0,1,0,-1,0,1,0,-1");
  put(m.app, "doc.cap", "sine");
  EXPECT_NE(m.draw().find("sine [=*=_=*=_] -1 (-1.5..1.5)"), std::string::npos) << m.draw();
}

// An x window (x_span:) in a terminal with colour: the picture's axis is the window, so its ticks
// are the last half hour's (14:50 shows; 14:10, before the window, does not), and they move on as
// a new sample comes in.
TEST(AriadneCanvasTerminal, AChartsXWindowIsItsAxis) {
  REQUIRE_FTXUI();
  Widget c = chart("Requests", "", {{"rps", "all", ""}});
  c.x_time = "utc";
  c.x_span = "1800";
  Tty t(std::move(c));
  t.width = 72;
  t.height = 14;
  const auto seed = [&](int last) {
    std::string xs, ys;
    for (int k = 0; k <= last; ++k) {
      xs += (k ? "," : "") + std::to_string(1796738400 + 300 * k); // 14:00, every 5 minutes
      ys += (k ? "," : "") + std::to_string(k % 4);
    }
    put(t.app, "doc.rps.x", xs);
    put(t.app, "doc.rps.y", ys);
  };
  seed(12); // to 15:00
  std::string s = t.draw();
  EXPECT_NE(s.find("14:50"), std::string::npos) << s;
  EXPECT_EQ(s.find("14:10"), std::string::npos) << "before the window: " << s;
  seed(18); // to 15:30
  s = t.draw();
  EXPECT_NE(s.find("15:20"), std::string::npos) << s;
  EXPECT_EQ(s.find("14:50"), std::string::npos) << "scrolled out: " << s;
}

// A title that is an expression (docs/ARIADNE.md §4), in a terminal with colour: the picture's
// label is its text, a chart's and a plot's alike. The canvases keep their ids when it changes
// (CanvasSpec::id), so a press on the chart just after a new title still picks: the press is hit
// tested on the last frame's boxes, and taken in the next walk. With no legend on top the chart's
// own canvas carries the title.
TEST(AriadneCanvasTerminal, AComputedTitleKeepsThePress) {
  REQUIRE_FTXUI();
  Widget c = loss_chart();
  c.label = R"((state-get "h.name"))";
  c.legend = ChartLegend::Off;
  c.pick = "seek";
  Tty t(group({std::move(c), plot(R"((state-get "h.sig"))", "sig", -1.5, 1.5, "", 32.0)}));
  t.width = 72;
  t.height = 24;
  seed_loss(t.app, "0,2500,5000");
  put(t.app, "doc.h.name", "web01");
  put(t.app, "doc.h.sig", "web01 tx");
  put(t.app, "doc.sig", "0,1,0,-1");
  std::string s = t.draw();
  std::vector<std::string> lines = lines_of(s);
  ASSERT_GE(lines.size(), 4u) << s;
  EXPECT_EQ(lines[0], "web01") << s;
  int px = 0, py = 0;
  EXPECT_TRUE(cell_of(s, "web01 tx", px, py)) << "the plot's label: " << s;
  EXPECT_EQ(s.find("state-get"), std::string::npos) << s;
  // The chart's right edge (14 px, two columns, in), four rows under its title.
  int right = 0;
  for (const std::string &l : lines) {
    int cells = 0;
    for (char ch : l)
      cells += (static_cast<unsigned char>(ch) & 0xC0) != 0x80;
    right = std::max(right, cells);
  }
  put(t.app, "doc.h.name", "web02");
  t.click(right - 3, 4);
  s = t.draw();
  EXPECT_EQ(get(t.app, "doc.seek"), "5000") << "the press was the chart's\n" << s;
  lines = lines_of(s);
  EXPECT_EQ(lines[0], "web02") << s;
}

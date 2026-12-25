// Ariadne canvas: (Kind::Canvas, docs/roadmap/ARIADNE_CANVAS.md CV2) through the real Runtime walk,
// with a backend that records the CanvasSpec it is handed and reports the pointer over the box.
// Covers reading the list (again only the shapes a program wrote, the whole list after a shape is
// added or deleted, every frame through a link, nothing while it is not drawn), the pointer in
// canvas units and the shape under it in every handler's `event`, pick: and pointer:'s writes, a
// gesture keeping the shape it began on, a disabled canvas, two instances in a repeat:, the text
// form and its lines' clicks, the tooltip, pictures' status, the loader's keys and warnings, and
// two apps each drawing its own canvas on its own thread.

#include "temp_path.h"

#include <chrono>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/canvas.h>
#include <cvc/ariadne/input.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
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

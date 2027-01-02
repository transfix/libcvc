// Ariadne heatmap: (Kind::Heatmap) through the real Runtime walk, with a backend that records the
// HeatmapSpec it is handed and can report a hovered or clicked cell. Covers the ramp's colours
// (mixed, clamped, no value), the subtree's cells and labels, reading it again only after a write
// to it, a pick's writes and its on:, the handlers' `event`, the tooltip (a cell's tip, or the
// document's with the cell's tokens, or computed), the default text heatmap, the loader's keys and
// warnings; the picture the core draws on the canvas (CV8b: its box, cells, texts, marks, outlines
// and legend, what is kept), and in a terminal its coloured cells (a snapshot), its pointer, its
// keyboard, its picked cell, and without colour the text form.

#include <array>
#include <cmath>
#include <cstdint>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <gtest/gtest.h>
#include <limits>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace cvc::ariadne;

namespace {

// The FTXUI cases with the default options take their colour depth from the environment: a
// terminal without colour prints a heatmap's text form, not its picture (CV8b). FTXUI reads
// NO_COLOR once, on first use, so drop it before any case runs.
[[maybe_unused]] const bool kNoColorDropped = [] {
#ifdef _WIN32
  _putenv_s("NO_COLOR", ""); // "" removes it on Windows
#else
  unsetenv("NO_COLOR");
#endif
  return true;
}();

// The least backend the walk needs, recording each heatmap's spec and the tooltips it is asked to
// show. `use_default` draws it with Backend::heatmap (the text heatmap), so its lines land in
// `lines`. `report` is what the next heatmap call returns.
struct HeatBackend : Backend {
  std::vector<HeatmapSpec> specs;
  std::vector<std::string> lines, tips;
  HeatmapEvent report{};
  bool use_default = false;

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
  bool button(const char *) override { return false; }
  bool menu_item_action(const char *) override { return false; }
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
  bool item_clicked() override { return report.clicked; } // a generic on_click would fire here
  bool item_hovered() override { return report.hovered; }
  HeatmapEvent heatmap(const char *label, const HeatmapSpec &spec) override {
    specs.push_back(spec);
    if (use_default)
      return Backend::heatmap(label, spec);
    return report;
  }
  const HeatmapSpec &last() const { return specs.back(); }
};

void put(cvc::app &app, const std::string &path, const std::string &v) {
  cvc::state::instance(app)(path).value(v);
}
std::string get(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

// A Runtime over a HeatBackend. Member order: the backend outlives the Runtime.
struct Doc {
  cvc::app app;
  HeatBackend be;
  Runtime rt{app, "doc"};
  explicit Doc(Widget w) {
    rt.set_backend(&be);
    rt.set_root(group({window("W", {std::move(w)})}));
  }
  const HeatmapSpec &frame() {
    be.specs.clear();
    be.tips.clear();
    rt.render();
    EXPECT_EQ(be.specs.size(), 1u);
    return be.last();
  }
  // Drain until `path` holds `want` (a program's writes land a pump or two after it is queued).
  void drain_until(const std::string &path, const std::string &want) {
    for (int i = 0; i < 20 && get(app, path) != want; ++i)
      rt.drain();
  }
};

HeatmapStop stop(double at, float r, float g, float b) {
  HeatmapStop s;
  s.at = at;
  s.rgb[0] = r;
  s.rgb[1] = g;
  s.rgb[2] = b;
  return s;
}

// Red at 0, yellow at 10, green at 20.
std::vector<HeatmapStop> traffic() {
  return {stop(0, 1, 0, 0), stop(10, 1, 1, 0), stop(20, 0, 1, 0)};
}

// A 2 x 3 matrix under doc.m: values, a text, a mark, a tip, labels; (1, 2) has no value.
void fill(cvc::app &app) {
  put(app, "doc.m.rows", "2");
  put(app, "doc.m.cols", "3");
  put(app, "doc.m.cells.0.0.v", "0");
  put(app, "doc.m.cells.0.1.v", "5");
  put(app, "doc.m.cells.0.1.text", "5!");
  put(app, "doc.m.cells.0.2.v", "20");
  put(app, "doc.m.cells.0.2.mark", "1");
  put(app, "doc.m.cells.1.0.v", "-4");
  put(app, "doc.m.cells.1.0.tip", "below the ramp");
  put(app, "doc.m.cells.1.1", "15"); // a cell with no children: its own value
  put(app, "doc.m.row_labels.0", "a");
  put(app, "doc.m.row_labels.1", "b");
  put(app, "doc.m.col_labels", "x, y, z");
}

bool has_warning(const std::vector<std::string> &warns, const std::string &needle) {
  for (const std::string &w : warns)
    if (w.find(needle) != std::string::npos)
      return true;
  return false;
}

} // namespace

// Between two stops a value's colour is mixed in proportion; outside the ramp it is the end
// stop's; a value that is not a number has none.
TEST(AriadneHeatmap, TheRampMixesAndClamps) {
  const std::vector<HeatmapStop> ramp = traffic();
  float rgb[3];
  ASSERT_TRUE(heatmap_color(ramp, 5.0, rgb));
  EXPECT_FLOAT_EQ(rgb[0], 1.0f);
  EXPECT_FLOAT_EQ(rgb[1], 0.5f);
  EXPECT_FLOAT_EQ(rgb[2], 0.0f);
  ASSERT_TRUE(heatmap_color(ramp, 15.0, rgb));
  EXPECT_FLOAT_EQ(rgb[0], 0.5f);
  EXPECT_FLOAT_EQ(rgb[1], 1.0f);
  ASSERT_TRUE(heatmap_color(ramp, -100.0, rgb));
  EXPECT_FLOAT_EQ(rgb[0], 1.0f);
  EXPECT_FLOAT_EQ(rgb[1], 0.0f) << "below the first stop: the first stop's colour";
  ASSERT_TRUE(heatmap_color(ramp, 1e9, rgb));
  EXPECT_FLOAT_EQ(rgb[0], 0.0f);
  EXPECT_FLOAT_EQ(rgb[1], 1.0f) << "above the last: the last's";
  ASSERT_TRUE(heatmap_color(ramp, 10.0, rgb));
  EXPECT_FLOAT_EQ(rgb[1], 1.0f) << "on a stop: its colour";
  rgb[0] = 0.25f;
  EXPECT_FALSE(heatmap_color(ramp, std::numeric_limits<double>::quiet_NaN(), rgb));
  EXPECT_FLOAT_EQ(rgb[0], 0.25f) << "untouched";
  ASSERT_TRUE(heatmap_color({}, 3.0, rgb));
  EXPECT_FLOAT_EQ(rgb[0], 0.5f) << "no stops: one grey";
}

// The subtree's cells, row after row: each value coloured from the ramp, its text, mark and tip;
// a cell's own value when it has no children; no value where there is none; both label forms.
TEST(AriadneHeatmap, ReadsTheSubtree) {
  Doc d(heatmap("Q", "m", traffic()));
  fill(d.app);
  const HeatmapSpec &s = d.frame();
  ASSERT_EQ(s.rows, 2);
  ASSERT_EQ(s.cols, 3);
  ASSERT_EQ(s.cells.size(), 6u);
  EXPECT_TRUE(s.cells[0].has_value);
  EXPECT_FLOAT_EQ(s.cells[0].rgb[0], 1.0f);
  EXPECT_FLOAT_EQ(s.cells[0].rgb[1], 0.0f);
  EXPECT_EQ(s.cells[1].text, "5!");
  EXPECT_FLOAT_EQ(s.cells[1].rgb[1], 0.5f);
  EXPECT_TRUE(s.cells[2].mark);
  EXPECT_FLOAT_EQ(s.cells[2].rgb[0], 0.0f);
  EXPECT_DOUBLE_EQ(s.cells[3].v, -4.0);
  EXPECT_FLOAT_EQ(s.cells[3].rgb[0], 1.0f) << "clamped to the first stop";
  EXPECT_TRUE(s.cells[4].has_value) << "the cell's own value";
  EXPECT_DOUBLE_EQ(s.cells[4].v, 15.0);
  EXPECT_FALSE(s.cells[5].has_value);
  EXPECT_EQ(s.row_labels, (std::vector<std::string>{"a", "b"}));
  EXPECT_EQ(s.col_labels, (std::vector<std::string>{"x", "y", "z"}));
  EXPECT_FALSE(s.interactive) << "no pick or on_click";
}

// It reads the subtree again only after a write at or under it: not each frame, and not for a
// write elsewhere. A ramp change recolours the cells.
TEST(AriadneHeatmap, ReadsAgainOnlyAfterAWrite) {
  Doc d(heatmap("Q", "m", traffic()));
  fill(d.app);
  const std::uint64_t r0 = d.frame().revision;
  EXPECT_EQ(d.frame().revision, r0) << "nothing written: not read again";
  put(d.app, "doc.other", "1");
  put(d.app, "doc.m2.cells", "1"); // a sibling whose name starts the same
  EXPECT_EQ(d.frame().revision, r0) << "a write elsewhere";
  put(d.app, "doc.m.cells.0.0.v", "20");
  const HeatmapSpec &s = d.frame();
  EXPECT_EQ(s.revision, r0 + 1);
  EXPECT_FLOAT_EQ(s.cells[0].rgb[0], 0.0f) << "the new value's colour";
  EXPECT_EQ(d.frame().revision, r0 + 1);
  put(d.app, "doc.m.rows", "1");
  EXPECT_EQ(d.frame().cells.size(), 3u);

  Doc e(heatmap("Q", "m", traffic()));
  fill(e.app);
  e.frame();
  e.rt.set_root(group({window("W", {heatmap("Q", "m", {stop(0, 0, 0, 1)})})}));
  const HeatmapSpec &t = e.frame();
  EXPECT_FLOAT_EQ(t.cells[0].rgb[2], 1.0f) << "a new ramp recolours";
}

// A subtree reached through a link is read every frame: a write to the link's target is
// signalled under the target's path.
TEST(AriadneHeatmap, ThroughALinkItIsReadEachFrame) {
  Doc d(heatmap("Q", "m", traffic()));
  put(d.app, "data.rows", "1");
  put(d.app, "data.cols", "1");
  put(d.app, "data.cells.0.0.v", "0");
  cvc::state &root = cvc::state::instance(d.app);
  root("doc.m").linkTo("data", cvc::state::link_mode::transparent);
  const HeatmapSpec &s = d.frame();
  ASSERT_EQ(s.cells.size(), 1u);
  EXPECT_FLOAT_EQ(s.cells[0].rgb[1], 0.0f);
  put(d.app, "data.cells.0.0.v", "20");
  EXPECT_FLOAT_EQ(d.frame().cells[0].rgb[1], 1.0f) << "the target's write is seen";
}

// A click writes the cell to the pick's key (row, col, then "row,col"), the picked cell is
// handed back to be outlined, and on: runs after with the cell in `event`.
TEST(AriadneHeatmap, APickWritesTheCellAndRunsOn) {
  Widget w = heatmap("Q", "m", traffic());
  w.pick = "sel";
  w.on =
      R"((state-set "seen" (string.join (list (str (get-attr event "row")) (str (get-attr event "col")) (str (get-attr event "v"))) " ")))";
  Doc d(std::move(w));
  fill(d.app);
  EXPECT_TRUE(d.frame().interactive);
  EXPECT_EQ(d.be.last().sel_row, -1);
  d.be.report.clicked = true;
  d.be.report.click_row = 0;
  d.be.report.click_col = 2;
  d.frame();
  d.be.report = {};
  EXPECT_EQ(get(d.app, "doc.sel.row"), "0");
  EXPECT_EQ(get(d.app, "doc.sel.col"), "2");
  EXPECT_EQ(get(d.app, "doc.sel"), "0,2");
  const HeatmapSpec &s = d.frame();
  EXPECT_EQ(s.sel_row, 0);
  EXPECT_EQ(s.sel_col, 2);
  d.drain_until("doc.seen", "0 2 20");
  EXPECT_EQ(get(d.app, "doc.seen"), "0 2 20");
}

// on_click and on_hover get the cell as `event`: row and col as numbers, v (nil with no value),
// text, row_label, col_label and mark. The generic pointer handlers do not also fire.
TEST(AriadneHeatmap, HandlersGetTheCell) {
  Widget w = heatmap("Q", "m", traffic());
  w.on_click =
      R"((state-set "clicked" (string.join (list (str (+ (get-attr event "row") 10)) (get-attr event "row_label") (get-attr event "col_label") (get-attr event "text")) " ")))";
  w.on_hover = R"((state-set "hover" (if (get-attr event "v") (str (get-attr event "v")) "none")))";
  Doc d(std::move(w));
  fill(d.app);
  d.be.report.hovered = true;
  d.be.report.row = 1;
  d.be.report.col = 2;
  d.frame();
  d.drain_until("doc.hover", "none");
  EXPECT_EQ(get(d.app, "doc.hover"), "none") << "(1, 2) has no value";
  d.be.report.row = 0;
  d.be.report.col = 1;
  d.be.report.clicked = true;
  d.be.report.click_row = 0;
  d.be.report.click_col = 1;
  d.frame();
  d.be.report = {};
  d.drain_until("doc.clicked", "10 a y 5!");
  EXPECT_EQ(get(d.app, "doc.clicked"), "10 a y 5!");
  EXPECT_EQ(get(d.app, "doc.hover"), "5");
}

// The hovered cell's tooltip: its own tip, else nothing; the document's tooltip: with the cell's
// tokens filled in, or computed after them.
TEST(AriadneHeatmap, TheTooltipIsTheHoveredCells) {
  Doc d(heatmap("Q", "m", traffic()));
  fill(d.app);
  d.be.report.hovered = true;
  d.be.report.row = 1;
  d.be.report.col = 0;
  d.frame();
  EXPECT_EQ(d.be.tips, (std::vector<std::string>{"below the ramp"}));
  d.be.report.col = 1;
  d.frame();
  EXPECT_TRUE(d.be.tips.empty()) << "no tip";

  Widget w = heatmap("Q", "m", traffic());
  w.tooltip = "{row_label} to {col_label}: {v} ({row},{col}) mark={mark} [{text}]";
  Doc t(std::move(w));
  fill(t.app);
  t.be.report.hovered = true;
  t.be.report.row = 0;
  t.be.report.col = 2;
  t.frame();
  EXPECT_EQ(t.be.tips, (std::vector<std::string>{"a to z: 20 (0,2) mark=1 []"}));

  Widget c = heatmap("Q", "m", traffic());
  c.tooltip = R"((string.join (list "pair" (state-get "m.cells.{row}.{col}.v")) " "))";
  Doc e(std::move(c));
  fill(e.app);
  e.be.report.hovered = true;
  e.be.report.row = 0;
  e.be.report.col = 1;
  e.frame();
  EXPECT_EQ(e.be.tips, (std::vector<std::string>{"pair 5"}));
}

// The default heatmap (every backend without one): the label, the column labels, a line for each
// row with each cell's text (else its value), * after a mark and . for no value, then the stops.
TEST(AriadneHeatmap, TheDefaultIsATextGrid) {
  Widget w = heatmap("Quality", "m", traffic());
  w.heatmap.legend = HeatmapLegend::Bottom;
  Doc d(std::move(w));
  d.be.use_default = true;
  fill(d.app);
  d.frame();
  const std::vector<std::string> expected = {
      "Quality",
      "   x  y   z",
      "a  0 5! 20*",
      "b -4 15   .",
      "legend: 0 #ff0000, 10 #ffff00, 20 #00ff00",
  };
  EXPECT_EQ(d.be.lines, expected);
}

// has? sees the built-in type, so a document can fall back where a host predates it.
TEST(AriadneHeatmap, HasHeatmap) {
  cvc::app app;
  Runtime rt(app, "");
  EXPECT_TRUE(rt.has("heatmap"));
  EXPECT_TRUE(is_builtin_widget_type("heatmap"));
}

// The loader's keys reach the widget and the spec: the ramp (sorted; "#rrggbb", "#rgb" and
// [r, g, b]), the layout, the labels, the legend, the mark's colour, the pick, on: and the
// per-cell handlers and tooltip; the short form and `type: heatmap` alike.
TEST(AriadneHeatmap, FromADocument) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  LoadResult r = load_string(app, R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - heatmap: Links
        bind: links
        ramp: [[25, "#27ae60"], [0, "#c0392b"], [12.5, [0.9, 0.6, 0.2]]]
        cell_size: 20
        gap: 1
        labels: {rows: true, cols: false}
        legend: right
        mark_color: "#fff"
        pick: sel
        on: (state-set "picked" "1")
        on_click: (state-set "clicked" "1")
        tooltip: "{row_label}: {v}"
      - type: heatmap
        title: Plain
        bind: plain
)");
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_TRUE(r.warnings.empty()) << (r.warnings.empty() ? "" : r.warnings[0]);
  HeatBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_root(r.root);
  put(app, "doc.links.rows", "1");
  put(app, "doc.links.cols", "1");
  put(app, "doc.links.cells.0.0.v", "12.5");
  put(app, "doc.links.row_labels", "u1");
  put(app, "doc.links.col_labels", "u1");
  rt.render();
  ASSERT_EQ(be.specs.size(), 2u);
  const HeatmapSpec &s = be.specs[0];
  ASSERT_EQ(s.ramp.size(), 3u);
  EXPECT_DOUBLE_EQ(s.ramp[0].at, 0.0);
  EXPECT_DOUBLE_EQ(s.ramp[1].at, 12.5);
  EXPECT_DOUBLE_EQ(s.ramp[2].at, 25.0);
  EXPECT_NEAR(s.ramp[0].rgb[0], 0xc0 / 255.0f, 1e-6);
  EXPECT_NEAR(s.cells[0].rgb[0], 0.9f, 1e-6) << "on the middle stop";
  EXPECT_FLOAT_EQ(s.cell_size, 20.0f);
  EXPECT_FLOAT_EQ(s.gap, 1.0f);
  EXPECT_EQ(s.row_labels, (std::vector<std::string>{"u1"}));
  EXPECT_TRUE(s.col_labels.empty()) << "labels: {cols: false}";
  EXPECT_EQ(s.legend, HeatmapLegend::Right);
  EXPECT_FLOAT_EQ(s.mark_rgb[0], 1.0f);
  EXPECT_TRUE(s.interactive);
  const HeatmapSpec &p = be.specs[1];
  EXPECT_TRUE(p.ramp.empty());
  EXPECT_EQ(p.legend, HeatmapLegend::Off);
  EXPECT_FLOAT_EQ(p.cell_size, 28.0f) << "the defaults";
  EXPECT_FALSE(p.interactive);
}

// What the loader warns about: no bind, a stop it cannot read, a bad size, an unknown legend or
// mark colour, and on: with no pick.
TEST(AriadneHeatmap, TheLoaderWarns) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  LoadResult r = load_string(app, R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - heatmap: A
        ramp: [[0, "#c0392b"], [1, "red"], "x"]
        cell_size: 0
        gap: -1
        legend: top
        mark_color: "#12"
        on: (state-set "x" "1")
)");
  ASSERT_TRUE(r.ok) << r.error;
  const std::vector<std::string> &w = r.warnings;
  EXPECT_TRUE(has_warning(w, "heatmap 'A' has no bind:"));
  EXPECT_TRUE(has_warning(w, "has a ramp stop that is not"));
  EXPECT_TRUE(has_warning(w, "cell_size must be > 0"));
  EXPECT_TRUE(has_warning(w, "gap must be >= 0"));
  EXPECT_TRUE(has_warning(w, "legend: 'top' is not bottom, right or none"));
  EXPECT_TRUE(has_warning(w, "mark_color: is not"));
  EXPECT_TRUE(has_warning(w, "has on: but no pick:"));
}

// ---- FTXUI: coloured cells in a terminal ------------------------------------------------------

namespace {

std::string sgr_bg(int r, int g, int b) {
  return "48;2;" + std::to_string(r) + ";" + std::to_string(g) + ";" + std::to_string(b);
}

struct Term {
  cvc::app app;
  FtxuiBackend be;
  Runtime rt{app, ""};
  explicit Term(Widget w, FtxuiBackend::Options opts = {}) : be(opts) {
    rt.set_backend(&be);
    rt.set_root(group({std::move(w)}));
  }
  std::string draw(bool ansi = false) { return be.render_to_string(rt, 40, 10, ansi); }
};

// The cell (column, row) where `needle` first appears on a plain screen.
bool find_cell(const std::string &screen, const std::string &needle, int &x, int &y) {
  int row = 0;
  for (std::size_t start = 0; start < screen.size(); ++row) {
    const std::size_t nl = screen.find('\n', start);
    const std::string line = screen.substr(start, nl == std::string::npos ? nl : nl - start);
    if (const std::size_t at = line.find(needle); at != std::string::npos) {
      int col = 0;
      for (std::size_t i = 0; i < at; ++i)
        col += (static_cast<unsigned char>(line[i]) & 0xC0) != 0x80;
      x = col;
      y = row;
      return true;
    }
    if (nl == std::string::npos)
      break;
    start = nl + 1;
  }
  return false;
}

// The screen's lines, each without its trailing spaces, and without the blank lines at the end.
std::vector<std::string> screen_lines(const std::string &screen) {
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

void fill_term(cvc::app &app) {
  put(app, "m.rows", "2");
  put(app, "m.cols", "2");
  put(app, "m.cells.0.0.v", "0");
  put(app, "m.cells.0.1.v", "20");
  put(app, "m.cells.0.1.text", "ok");
  put(app, "m.cells.0.1.mark", "1");
  put(app, "m.cells.1.0.v", "10");
  put(app, "m.cells.1.0.tip", "half way");
  put(app, "m.row_labels", "a,b");
  put(app, "m.col_labels", "x,y");
}

} // namespace

// The snapshot: the label, the column labels over their cells, a row label before each row, each
// cell's text centred (a mark's glyph at its end), · for no value, and the legend under it.
TEST(AriadneHeatmap, FtxuiDrawsColouredCells) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  Widget w = heatmap("Links", "m", traffic());
  w.heatmap.legend = HeatmapLegend::Bottom;
  Term t(std::move(w));
  fill_term(t.app);
  const std::vector<std::string> got = screen_lines(t.draw());
  // The legend's bar is spaces on colour, so it is a blank line here.
  const std::vector<std::string> want = {
      "Links", "   x   y", "a     ok\xE2\x97\xA5", "b      \xC2\xB7", "", "  0      10     20",
  };
  EXPECT_EQ(got, want);

  // The colours: each cell's ground is the ramp's at its value (red, green, yellow), the text on
  // the green cell is black, and the bar runs red to green.
  // Printed as for a kitty terminal, which has true colour, so FTXUI keeps the RGB colours rather
  // than the palette's nearest (what it does on a terminal it finds has fewer).
  FtxuiBackend::Options opts;
  opts.image_color = FtxuiBackend::Options::ImageColor::Kitty;
  Widget w2 = heatmap("Links", "m", traffic());
  w2.heatmap.legend = HeatmapLegend::Bottom;
  Term k(std::move(w2), opts);
  fill_term(k.app);
  const std::string ansi = k.draw(/*ansi=*/true);
  EXPECT_NE(ansi.find(sgr_bg(255, 0, 0)), std::string::npos) << "0: red";
  EXPECT_NE(ansi.find(sgr_bg(0, 255, 0)), std::string::npos) << "20: green";
  EXPECT_NE(ansi.find(sgr_bg(255, 255, 0)), std::string::npos) << "10: yellow";
  EXPECT_NE(ansi.find("38;2;0;0;0"), std::string::npos) << "black text on green";
  EXPECT_NE(ansi.find("38;2;255;255;255"), std::string::npos) << "the mark, white";
}

// The pointer's cell is the hovered one (its tip on the tooltip line); a click on it writes the
// pick; the arrows move the keyboard's cell and Enter clicks it.
TEST(AriadneHeatmap, FtxuiPointerAndKeys) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  Widget w = heatmap("Links", "m", traffic());
  w.pick = "sel";
  Term t(std::move(w));
  fill_term(t.app);
  const std::string screen = t.draw();
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(screen, "b ", x, y)) << screen;
  // (1, 0): the first cell after "b ".
  t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Move, x + 2, y));
  t.draw();
  EXPECT_EQ(t.be.tooltip(), "half way");
  t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Press, x + 2, y));
  t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Release, x + 2, y));
  t.draw();
  EXPECT_EQ(get(t.app, "sel"), "1,0");
  // The keyboard: the cursor is where the click left it; Up then Right is (0, 1).
  t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Move, 39, 9)); // off it
  t.be.feed(t.rt, TermEvent::key_event("Up"));
  t.be.feed(t.rt, TermEvent::key_event("Right"));
  t.be.feed(t.rt, TermEvent::key_event("Return"));
  t.draw();
  EXPECT_EQ(get(t.app, "sel"), "0,1");
}

// ---- the picture (CV8b): the heatmap on the canvas's primitives -------------------------------

namespace {

// HeatBackend drawing every heatmap with Backend::heatmap, recording the canvas it is handed: its
// box and fields, and the prims it asks for with `pointer` as the frame's event.
struct PicHeat : HeatBackend {
  struct Drawn {
    std::string label;
    float w = 0, h = 0, bleed = 0;
    bool focusable = false, solid_cells = false, text_form = false;
    std::vector<CanvasPrim> prims;
    std::uint64_t revision = 0;
  };
  std::vector<Drawn> canvases;
  CanvasEvent pointer;
  bool terminal = false; // lay it out on whole cells, as a terminal
  // The roles a look gives (else the base's answer), and a letter's width: another font's may
  // differ where its digits do not.
  std::map<UiRole, CanvasColor> themed;
  float letter_em = 0.6f;

  PicHeat() { use_default = true; }
  Capabilities capabilities() const override {
    Capabilities c;
    c.terminal = terminal;
    return c;
  }
  bool ui_rgba(UiRole role, float rgba[4]) const override {
    const auto it = themed.find(role);
    if (it == themed.end())
      return HeatBackend::ui_rgba(role, rgba);
    rgba[0] = it->second.r, rgba[1] = it->second.g;
    rgba[2] = it->second.b, rgba[3] = it->second.a;
    return true;
  }
  std::array<float, 2> measure_text(const std::string &t, float size_px) const override {
    float w = 0.0f;
    for (const char ch : t)
      w += ((ch >= 'a' && ch <= 'z') ? letter_em : 0.6f) * size_px;
    return {w, 1.2f * size_px};
  }
  CanvasEvent canvas(const char *label, const CanvasSpec &spec) override {
    CanvasEvent ev = pointer;
    ev.box_w = spec.w;
    ev.box_h = spec.h;
    Drawn d;
    d.label = label ? label : "";
    d.w = spec.w;
    d.h = spec.h;
    d.bleed = spec.bleed;
    d.focusable = spec.focusable;
    d.solid_cells = spec.solid_cells;
    d.text_form = static_cast<bool>(spec.text_form);
    if (spec.prims_for)
      if (const std::vector<CanvasPrim> *p = spec.prims_for(ev, d.revision))
        d.prims = *p;
    canvases.push_back(std::move(d));
    return ev;
  }
};

// A Runtime over a PicHeat.
struct PicDoc {
  cvc::app app;
  PicHeat be;
  Runtime rt{app, "doc"};
  explicit PicDoc(Widget w) {
    rt.set_backend(&be);
    rt.set_root(group({window("W", {std::move(w)})}));
  }
  const PicHeat::Drawn &frame() {
    be.specs.clear();
    be.tips.clear();
    be.lines.clear();
    be.canvases.clear();
    rt.render();
    EXPECT_EQ(be.canvases.size(), 1u);
    return be.canvases.back();
  }
};

bool same(const CanvasColor &a, const CanvasColor &b) { return canvas_pack(a) == canvas_pack(b); }

// The rectangles (4-corner contours) of flat fills in colour `c`, each as x0 y0 x1 y1.
std::vector<std::vector<float>> rects_in(const std::vector<CanvasPrim> &prims,
                                         const CanvasColor &c) {
  std::vector<std::vector<float>> out;
  for (const CanvasPrim &p : prims)
    if (const auto *f = std::get_if<CanvasFill>(&p.what); f && !f->gradient && same(f->color, c))
      for (const std::vector<float> &k : f->contours)
        if (k.size() == 8)
          out.push_back({k[0], k[1], k[4], k[5]});
  return out;
}

bool has_rect(const std::vector<std::vector<float>> &rects, float x0, float y0, float x1,
              float y1) {
  for (const std::vector<float> &r : rects)
    if (std::fabs(r[0] - x0) < 1e-3f && std::fabs(r[1] - y0) < 1e-3f &&
        std::fabs(r[2] - x1) < 1e-3f && std::fabs(r[3] - y1) < 1e-3f)
      return true;
  return false;
}

const CanvasText *text_with(const std::vector<CanvasPrim> &prims, const std::string &s) {
  for (const CanvasPrim &p : prims)
    if (const auto *t = std::get_if<CanvasText>(&p.what); t && t->text == s)
      return t;
  return nullptr;
}

int count_of(const std::vector<CanvasPrim> &prims, std::size_t index) {
  int n = 0;
  for (const CanvasPrim &p : prims)
    n += p.what.index() == index;
  return n;
}

constexpr CanvasColor kRed{1, 0, 0, 1}, kGreen{0, 1, 0, 1}, kWhite{1, 1, 1, 1};

// The default backend's text width (canvas_measure_default at 13 px); the layout rounds a label's
// up to whole px.
float tw(const Backend &b, const std::string &s) { return b.measure_text(s, 13.0f)[0]; }

} // namespace

// Where the backend has pixels the heatmap is one canvas its content's size: the row labels and
// ImGui's inner spacing, then the grid (cells a gap apart), the column labels a line and the
// spacing above it. Each cell is its colour, unantialiased as ImGui's AddRectFilled drew it (sharp
// at any scale); one with no value is left out where the backend has no controls' colour; a text on
// a cell is black or white, whichever reads; a mark is a triangle in its top right corner,
// antialiased as AddTriangleFilled drew it.
TEST(AriadneHeatmap, AHeatmapIsACanvasOfItsCells) {
  PicDoc d(heatmap("Quality", "m", traffic()));
  fill(d.app);
  const PicHeat::Drawn &c = d.frame();
  EXPECT_EQ(c.label, "Quality");
  EXPECT_TRUE(c.text_form);
  EXPECT_FALSE(c.focusable) << "no pick and no on_click";
  EXPECT_FALSE(c.solid_cells);
  EXPECT_FLOAT_EQ(c.bleed, 3.0f);
  const float lw = std::ceil(std::max(tw(d.be, "a"), tw(d.be, "b"))) + 4.0f, head = 13.0f + 4.0f;
  EXPECT_FLOAT_EQ(c.w, lw + 3 * 30.0f - 2.0f);
  EXPECT_FLOAT_EQ(c.h, head + 2 * 30.0f - 2.0f);

  const auto red = rects_in(c.prims, kRed);
  EXPECT_EQ(red.size(), 2u) << "0 and -4 (clamped)";
  EXPECT_TRUE(has_rect(red, lw, head, lw + 28.0f, head + 28.0f));
  EXPECT_TRUE(has_rect(red, lw, head + 30.0f, lw + 28.0f, head + 58.0f));
  EXPECT_TRUE(has_rect(rects_in(c.prims, kGreen), lw + 60.0f, head, lw + 88.0f, head + 28.0f));
  for (const CanvasPrim &p : c.prims)
    if (const auto *f = std::get_if<CanvasFill>(&p.what)) {
      const bool mark = !f->contours.empty() && f->contours[0].size() == 6;
      EXPECT_EQ(f->edge, mark ? CanvasEdge::Smooth : CanvasEdge::Hard)
          << "cells unantialiased as AddRectFilled drew them, marks as AddTriangleFilled did";
    }
  int cells = 0;
  for (const CanvasPrim &p : c.prims)
    if (const auto *f = std::get_if<CanvasFill>(&p.what);
        f && f->contours.size() && f->contours[0].size() == 8)
      cells += static_cast<int>(f->contours.size());
  EXPECT_EQ(cells, 5) << "six cells, one with no value";

  const CanvasText *five = text_with(c.prims, "5!");
  ASSERT_NE(five, nullptr);
  EXPECT_EQ(five->rgba, canvas_pack(CanvasColor{0, 0, 0, 1})) << "black on orange";
  for (const char *l : {"x", "y", "z", "a", "b"})
    EXPECT_NE(text_with(c.prims, l), nullptr) << l;

  // The mark: (0, 2)'s top right corner, 0.35 of the cell (9.8 px), in the mark's colour.
  bool mark = false;
  for (const CanvasPrim &p : c.prims)
    if (const auto *f = std::get_if<CanvasFill>(&p.what); f && same(f->color, kWhite))
      for (const std::vector<float> &k : f->contours)
        if (k.size() == 6) {
          const float zx = lw + 88.0f, ay = head;
          mark = std::fabs(k[0] - (zx - 9.8f)) < 1e-3f && std::fabs(k[1] - ay) < 1e-3f &&
                 std::fabs(k[2] - zx) < 1e-3f && std::fabs(k[5] - (ay + 9.8f)) < 1e-3f;
        }
  EXPECT_TRUE(mark);
}

// The pointer's cell is the hovered one (its outline, fainter, one px inside its edge; its
// tooltip); a gap is no cell; a click picks the cell, which is then outlined about its edge,
// reaching past it into the gap (and past the box: the canvas's bleed).
TEST(AriadneHeatmap, ThePointersCellIsHoveredAndAClickPicksIt) {
  Widget w = heatmap("Quality", "m", traffic());
  w.pick = "sel";
  w.tooltip = "{row_label}{col_label}={v}";
  PicDoc d(std::move(w));
  fill(d.app);
  const float lw = std::ceil(std::max(tw(d.be, "a"), tw(d.be, "b"))) + 4.0f, head = 17.0f;
  EXPECT_TRUE(d.frame().focusable) << "a pick";

  d.be.pointer.hovered = true;
  d.be.pointer.x = lw + 30.0f + 14.0f; // (0, 1)
  d.be.pointer.y = head + 14.0f;
  const PicHeat::Drawn &c = d.frame();
  EXPECT_EQ(d.be.tips, (std::vector<std::string>{"ay=5"}));
  CanvasColor faint = kWhite;
  faint.a = 0.6f;
  const auto ring = rects_in(c.prims, faint);
  EXPECT_EQ(ring.size(), 4u);
  EXPECT_TRUE(has_rect(ring, lw + 30.0f, head, lw + 58.0f, head + 1.0f));

  d.be.pointer.x = lw + 29.0f; // the gap between (0, 0) and (0, 1)
  EXPECT_TRUE(rects_in(d.frame().prims, faint).empty());
  EXPECT_TRUE(d.be.tips.empty());

  d.be.pointer.x = lw + 30.0f + 14.0f; // (1, 1)
  d.be.pointer.y = head + 30.0f + 14.0f;
  d.be.pointer.clicked = true;
  d.frame();
  EXPECT_EQ(get(d.app, "doc.sel"), "1,1");
  d.be.pointer = CanvasEvent{};
  const PicHeat::Drawn &picked = d.frame();
  const auto outline = rects_in(picked.prims, kWhite);
  EXPECT_TRUE(has_rect(outline, lw + 28.5f, head + 28.5f, lw + 59.5f, head + 30.5f))
      << "its top edge, 1.5 px out and half a px in";
  EXPECT_TRUE(has_rect(outline, lw + 28.5f, head + 28.5f, lw + 30.5f, head + 59.5f))
      << "its left edge, over the corners";
}

// The legend is a bar of the ramp, a two-colour gradient between each two stops, each stop ticked
// and labelled: under the grid at least 120 px long, or at its right as tall as the grid (at least
// four lines).
TEST(AriadneHeatmap, TheLegendIsABarOfTheRamp) {
  for (const HeatmapLegend where : {HeatmapLegend::Bottom, HeatmapLegend::Right}) {
    Widget w = heatmap("Quality", "m", traffic());
    w.heatmap.legend = where;
    PicDoc d(std::move(w));
    fill(d.app);
    const PicHeat::Drawn &c = d.frame();
    int gradients = 0;
    for (const CanvasPrim &p : c.prims)
      if (const auto *f = std::get_if<CanvasFill>(&p.what); f && f->gradient)
        ++gradients;
    EXPECT_EQ(gradients, 2);
    EXPECT_EQ(count_of(c.prims, 1), 3) << "a tick a stop";
    for (const char *t : {"0", "10", "20"})
      EXPECT_NE(text_with(c.prims, t), nullptr) << t;
    const float lw = std::ceil(std::max(tw(d.be, "a"), tw(d.be, "b"))) + 4.0f;
    if (where == HeatmapLegend::Bottom) {
      EXPECT_FLOAT_EQ(c.w, lw + 120.0f) << "the bar's least length";
      EXPECT_FLOAT_EQ(c.h, 17.0f + 58.0f + 4.0f + 10.0f + 4.0f + 13.0f);
    } else {
      EXPECT_FLOAT_EQ(c.w, lw + 88.0f + 8.0f + 10.0f + 4.0f + std::ceil(tw(d.be, "20")));
      EXPECT_FLOAT_EQ(c.h, 17.0f + 58.0f) << "the grid, taller than four lines";
    }
  }
}

// The drawing is kept: the same revision while nothing it is built from changed, a new one after a
// write to the cells or a change of its picked cell.
TEST(AriadneHeatmap, TheDrawingIsKeptUntilItsCellsChange) {
  Widget w = heatmap("Quality", "m", traffic());
  w.pick = "sel";
  PicDoc d(std::move(w));
  fill(d.app);
  const std::uint64_t first = d.frame().revision;
  EXPECT_EQ(d.frame().revision, first);
  put(d.app, "doc.m.cells.0.0.v", "10");
  const std::uint64_t written = d.frame().revision;
  EXPECT_NE(written, first);
  put(d.app, "doc.sel.row", "0");
  put(d.app, "doc.sel.col", "0");
  EXPECT_NE(d.frame().revision, written);
}

// ... and after a new look: each of the roles it takes (text, muted, control) and the font, even
// one whose digits are as wide as the last one's.
TEST(AriadneHeatmap, ANewLookDrawsItAgain) {
  PicDoc d(heatmap("Quality", "m", traffic()));
  fill(d.app);
  put(d.app, "doc.m.cells.1.2.text", "n/a"); // no value: muted, on the control's colour
  std::uint64_t last = d.frame().revision;
  for (const UiRole role : {UiRole::text, UiRole::muted, UiRole::control}) {
    d.be.themed[role] = kGreen;
    const std::uint64_t now = d.frame().revision;
    EXPECT_NE(now, last) << "role " << static_cast<int>(role);
    EXPECT_EQ(d.frame().revision, now) << "the same look: kept";
    last = now;
  }
  d.be.letter_em = 0.75f;
  EXPECT_NE(d.frame().revision, last) << "another font";
}

// With a pick the terminal's canvas takes the focus: a press on a cell focuses it and moves the
// keyboard's cell there, drawn inverted (its body in its text's colour, black on yellow), and
// the keys move it.
TEST(AriadneHeatmap, FtxuiTheKeyboardsCellIsInverted) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  FtxuiBackend::Options opts;
  opts.image_color = FtxuiBackend::Options::ImageColor::Kitty;
  Widget w = heatmap("Links", "m", traffic());
  w.pick = "sel";
  Term t(std::move(w), opts);
  fill_term(t.app);
  EXPECT_EQ(t.draw(true).find(sgr_bg(0, 0, 0)), std::string::npos) << "no focus yet";
  const std::string screen = t.draw();
  int x = 0, y = 0;
  ASSERT_TRUE(find_cell(screen, "b ", x, y)) << screen;
  t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Press, x + 2, y));
  t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Release, x + 2, y));
  t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Move, 39, 9));
  t.draw();
  EXPECT_EQ(get(t.app, "sel"), "1,0");
  EXPECT_NE(t.draw(true).find(sgr_bg(0, 0, 0)), std::string::npos)
      << "(1, 0), yellow, its body black";
  t.be.feed(t.rt, TermEvent::key_event("Up")); // (0, 0), red: its body white
  t.draw();
  const std::string up = t.draw(true);
  EXPECT_EQ(up.find(sgr_bg(0, 0, 0)), std::string::npos);
  EXPECT_NE(up.find(sgr_bg(255, 255, 255)), std::string::npos);
}

// A colour is its palette's nearest from when it is made, so the cells kept from a plain draw on a
// terminal of few colours are not those of a full-colour draw after it (a kitty terminal's).
TEST(AriadneHeatmap, FtxuiAFullColourDrawAfterAPlainOneKeepsNoPaletteColour) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  using Palette = FtxuiBackend::Options::Palette;
  for (const Palette palette : {Palette::Colors16, Palette::Colors256}) {
    SCOPED_TRACE(palette == Palette::Colors16 ? "16 colours" : "256 colours");
    FtxuiBackend::Options opts;
    opts.image_color = FtxuiBackend::Options::ImageColor::Kitty;
    opts.palette = palette;
    Term t(heatmap("Links", "m", traffic()), opts);
    fill_term(t.app);
    t.draw();
    const std::string ansi = t.draw(true);
    EXPECT_NE(ansi.find(sgr_bg(255, 0, 0)), std::string::npos) << "0: red";
    EXPECT_NE(ansi.find(sgr_bg(255, 255, 0)), std::string::npos) << "10: yellow";
    EXPECT_NE(ansi.find(sgr_bg(0, 255, 0)), std::string::npos) << "20: green";
  }
}

// A terminal of 256 or 16 colours draws each cell in the nearest it has to the ramp's, as it does
// every colour of the UI: the ramp's three stay apart, and the keyboard's cell is black on yellow's
// place there too.
TEST(AriadneHeatmap, FtxuiASmallerPaletteTakesItsNearestColours) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  using Palette = FtxuiBackend::Options::Palette;
  struct Want {
    Palette palette;
    std::string red, yellow, green, black;
  };
  for (const Want &p : {Want{Palette::Colors256, "48;5;196", "48;5;226", "48;5;46", "48;5;16"},
                        Want{Palette::Colors16, "101", "103", "102", "40"}}) {
    SCOPED_TRACE(p.red);
    const auto on = [](const std::string &code) { return "\x1b[" + code + "m"; };
    FtxuiBackend::Options opts;
    opts.image_color = FtxuiBackend::Options::ImageColor::Color;
    opts.palette = p.palette;
    Widget w = heatmap("Links", "m", traffic());
    w.pick = "sel";
    Term t(std::move(w), opts);
    fill_term(t.app);
    const std::string ansi = t.draw(true);
    EXPECT_NE(ansi.find(on(p.red)), std::string::npos) << "0: red";
    EXPECT_NE(ansi.find(on(p.yellow)), std::string::npos) << "10: yellow";
    EXPECT_NE(ansi.find(on(p.green)), std::string::npos) << "20: green";
    EXPECT_EQ(ansi.find("48;2;"), std::string::npos) << "no colour it does not have";
    EXPECT_EQ(ansi.find(on(p.black)), std::string::npos) << "no focus yet";
    int x = 0, y = 0;
    const std::string screen = t.draw();
    ASSERT_TRUE(find_cell(screen, "b ", x, y)) << screen;
    t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Press, x + 2, y));
    t.be.feed(t.rt, TermEvent::mouse_event(TermEvent::Mouse::Release, x + 2, y));
    t.draw();
    EXPECT_NE(t.draw(true).find(on(p.black)), std::string::npos) << "(1, 0): its body black";
  }
}

// A cell with no value has no colour of its own: its text is the terminal's, dimmed, and the
// keyboard's cell swaps the two across its body, so both show on a light terminal and on a ground
// that a grey would round to at 16 colours.
TEST(AriadneHeatmap, FtxuiACellWithNoValueIsInTheTerminalsColours) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  using Palette = FtxuiBackend::Options::Palette;
  for (const Palette palette : {Palette::Rgb24, Palette::Colors16}) {
    SCOPED_TRACE(palette == Palette::Colors16 ? "16 colours" : "full colour");
    FtxuiBackend::Options opts;
    opts.image_color = FtxuiBackend::Options::ImageColor::Color;
    opts.palette = palette;
    opts.hosted = true;
    Widget h = heatmap("Links", "m", traffic());
    h.pick = "sel";
    Widget w = window("W", {h});
    w.id = "w";
    Term t(std::move(w), opts);
    fill_term(t.app);
    int x = -1, y = -1;
    const auto dot = [&] { // the last cell's, the only one with no value
      t.draw();
      const TermRows rows = t.be.render_window("w", 40, 10);
      for (std::size_t r = 0; r < rows.size(); ++r)
        for (std::size_t c = 1; c < rows[r].size(); ++c)
          if (rows[r][c].ch == "\xC2\xB7") {
            x = static_cast<int>(c);
            y = static_cast<int>(r);
            return std::array<TermCell, 2>{rows[r][c - 1], rows[r][c]};
          }
      return std::array<TermCell, 2>{};
    };
    std::array<TermCell, 2> at = dot();
    ASSERT_GE(x, 0);
    EXPECT_EQ(at[1].fg + "|" + at[1].bg, "|") << "no colour of ours";
    EXPECT_TRUE(at[1].dim);
    EXPECT_FALSE(at[1].inverted);
    t.be.feed_window(t.rt, "w", TermEvent::mouse_event(TermEvent::Mouse::Press, x, y));
    t.be.feed_window(t.rt, "w", TermEvent::mouse_event(TermEvent::Mouse::Release, x, y));
    at = dot();
    EXPECT_EQ(get(t.app, "sel"), "1,1");
    for (const TermCell &c : at) { // the space before the dot is its body too
      EXPECT_EQ(c.fg + "|" + c.bg, "|");
      EXPECT_TRUE(c.inverted);
    }
  }
}

// The picked cell's text is bold and underlined across its body, spaces and all; a cell of one
// colour is a space on it, not a half-block.
TEST(AriadneHeatmap, FtxuiThePickedCellIsUnderlined) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  FtxuiBackend::Options opts;
  opts.image_color = FtxuiBackend::Options::ImageColor::Color;
  Widget w = heatmap("Links", "m", traffic());
  w.pick = "sel";
  Term t(std::move(w), opts);
  fill_term(t.app);
  EXPECT_EQ(t.draw().find("\xe2\x96\x80"), std::string::npos) << "no half-block: " << t.draw();
  const std::string plain = t.draw(true);
  put(t.app, "sel.row", "0");
  put(t.app, "sel.col", "0");
  t.draw();
  const std::string picked = t.draw(true);
  EXPECT_EQ(plain.find("\x1b[4m"), std::string::npos) << plain;
  EXPECT_NE(picked.find("\x1b[4m"), std::string::npos) << picked;
  EXPECT_NE(picked.find("\x1b[1m"), std::string::npos) << picked;
}

// A terminal without colour prints the text form, as any backend that draws no picture.
TEST(AriadneHeatmap, FtxuiMonoPrintsTheTextGrid) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  FtxuiBackend::Options opts;
  opts.image_color = FtxuiBackend::Options::ImageColor::Mono;
  Widget w = heatmap("Links", "m", traffic());
  w.heatmap.legend = HeatmapLegend::Bottom;
  Term t(std::move(w), opts);
  fill_term(t.app);
  const std::vector<std::string> got = screen_lines(t.draw());
  ASSERT_GE(got.size(), 4u);
  EXPECT_EQ(got[0], "Links");
  EXPECT_EQ(got[1], "   x   y");
  EXPECT_EQ(got[2], "a  0 ok*");
  EXPECT_EQ(got[3], "b 10   .");
}

// A cell smaller than a line takes a text as tall as the cell, centred in it, so none spills over
// the cells beside it.
TEST(AriadneHeatmap, ATextInASmallCellIsAsTallAsTheCell) {
  Widget w = heatmap("Quality", "m", traffic());
  w.heatmap.cell_size = 10.0f;
  PicDoc d(std::move(w));
  fill(d.app);
  const PicHeat::Drawn &c = d.frame();
  EXPECT_EQ(text_with(c.prims, "5!"), nullptr) << "12 px at 10 px a line: cut to the cell";
  const CanvasText *t = text_with(c.prims, "5");
  ASSERT_NE(t, nullptr);
  EXPECT_FLOAT_EQ(t->size_px, 10.0f);
  const CanvasText *x = text_with(c.prims, "x");
  ASSERT_NE(x, nullptr);
  EXPECT_FLOAT_EQ(x->size_px, 13.0f) << "a label keeps the text size";
}

// In a terminal the canvas is laid out on whole cells (a column the default measure's 0.6 em, a
// row 1.2 em): drawn as cells (solid_cells), no bleed; each fill is a run of one colour
// along one row, so no fill's box is taller than a row (the rasterizer's work is its box), and a
// row label past 32 columns is cut.
TEST(AriadneHeatmap, ATerminalsFillsAreRunsAlongARow) {
  Widget w = heatmap("Quality", "m", traffic());
  w.heatmap.legend = HeatmapLegend::Bottom;
  PicDoc d(std::move(w));
  d.be.terminal = true;
  fill(d.app);
  put(d.app, "doc.m.cells.1.2.v", "0"); // red again, a row below the first
  put(d.app, "doc.m.row_labels.1", std::string(40, 'b'));
  const PicHeat::Drawn &c = d.frame();
  EXPECT_TRUE(c.solid_cells);
  EXPECT_FLOAT_EQ(c.bleed, 0.0f);
  const float row = 1.2f * 13.0f, col = d.be.measure_text("0", 13.0f)[0];
  int reds = 0;
  for (const CanvasPrim &p : c.prims) {
    const auto *f = std::get_if<CanvasFill>(&p.what);
    if (!f)
      continue;
    EXPECT_EQ(f->edge, CanvasEdge::Hard);
    float y0 = 1e9f, y1 = -1e9f;
    for (const std::vector<float> &k : f->contours)
      for (std::size_t i = 1; i < k.size(); i += 2)
        y0 = std::min(y0, k[i]), y1 = std::max(y1, k[i]);
    EXPECT_LE(y1 - y0, row + 1e-3f) << "one row a fill";
    reds += same(f->color, kRed);
  }
  EXPECT_GE(reds, 2) << "the red cells of two rows: two fills";
  const CanvasText *label = nullptr;
  for (const CanvasPrim &p : c.prims)
    if (const auto *t = std::get_if<CanvasText>(&p.what); t && t->text.rfind("bbb", 0) == 0)
      label = t;
  ASSERT_NE(label, nullptr);
  EXPECT_EQ(label->text, std::string(32, 'b'));
  EXPECT_FLOAT_EQ(c.w, (32 + 1 + 16) * col) << "the cut label, a column, the 16-column legend";
}

// A heatmap wider than any other canvas may be (1024 cells) is drawn whole in a terminal, as
// cells whatever the terminal's graphics: 256 columns of 4-column texts. Its last cell shows, and
// none is a kitty picture's placeholder.
TEST(AriadneHeatmap, FtxuiAWideHeatmapIsDrawnWhole) {
  if (!FtxuiBackend::available())
    GTEST_SKIP() << "libcvc built without FTXUI";
  FtxuiBackend::Options opts;
  opts.image_color = FtxuiBackend::Options::ImageColor::Kitty;
  Term t(heatmap("Wide", "w", traffic()), opts);
  put(t.app, "w.rows", "1");
  put(t.app, "w.cols", "256");
  for (int c = 0; c < 256; ++c) {
    put(t.app, "w.cells.0." + std::to_string(c) + ".v", std::to_string(c % 21));
    put(t.app, "w.cells.0." + std::to_string(c) + ".text",
        c == 255 ? "LAST" : "n" + std::to_string(c % 100));
  }
  const std::string plain = t.be.render_to_string(t.rt, 1400, 4, false);
  EXPECT_NE(plain.find("LAST"), std::string::npos) << "column 255, past 1024 cells";
  EXPECT_EQ(plain.find("\xF4\x8E\xBB\xAE"), std::string::npos) << "no kitty placeholder";
  const std::string ansi = t.be.render_to_string(t.rt, 1400, 4, true);
  EXPECT_EQ(t.be.take_graphics().find("\x1b_G"), std::string::npos) << "no kitty graphics";
  EXPECT_NE(ansi.find(sgr_bg(0, 255, 0)), std::string::npos) << "20: green, drawn as cells";
}

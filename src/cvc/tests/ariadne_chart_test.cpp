// Ariadne chart: (Kind::Chart) through the real Runtime walk, with a backend that records the
// ChartSpec it is handed and can report a pick. Covers each series' own x, gaps, the log axis
// dropping what it cannot show, bands, markers, the cursor, a pick's write and its on:, the parse
// cache, `series:` entries over plain comma text, the loader's keys, the default text chart every
// backend without one draws, and a time x axis (x_time:): its ticks, readouts and heading. Then
// chart: and plot: as the canvases the core lays out for a backend that draws pictures (CV8a):
// their boxes, their legend's clicks, the pick, the pointer's readout and what is kept.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/canvas.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <gtest/gtest.h>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace cvc::ariadne;

namespace {

// The least backend the walk needs, recording each chart's spec. `use_default_chart` draws it with
// Backend::chart (the text chart) instead, so its lines land in `lines`.
struct ChartBackend : Backend {
  std::vector<std::pair<std::string, ChartSpec>> charts;
  std::vector<std::string> lines;
  ChartEvent pick_ret{};
  bool use_default_chart = false;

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
  const double *first_y = nullptr; // the first series' y as handed over (the cache test)
  ChartEvent chart(const char *label, const ChartSpec &spec) override {
    charts.emplace_back(label ? label : "", spec);
    first_y = spec.series.empty() ? nullptr : spec.series[0].y.data();
    if (use_default_chart)
      return Backend::chart(label, spec);
    const ChartEvent e = pick_ret;
    pick_ret = {};
    return e;
  }
  const ChartSpec &last() const { return charts.back().second; }
};

void put(cvc::app &app, const std::string &path, const std::string &v) {
  cvc::state::instance(app)(path).value(v);
}
std::string get(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

// A Runtime over a ChartBackend. Member order: the backend outlives the Runtime.
struct Doc {
  cvc::app app;
  ChartBackend be;
  Runtime rt{app, "doc"};
  explicit Doc(Widget w) {
    rt.set_backend(&be);
    rt.set_root(group({window("W", {std::move(w)})}));
  }
  const ChartSpec &frame() {
    be.charts.clear();
    rt.render();
    EXPECT_EQ(be.charts.size(), 1u);
    return be.last();
  }
};

bool has_warning(Runtime &rt, const std::string &needle) {
  for (const std::string &w : rt.take_reactive_warnings())
    if (w.find(needle) != std::string::npos)
      return true;
  return false;
}

} // namespace

// Each series of a plot subtree keeps its own x, so a curve sampled every 10 steps and one every
// 5 share the axis. The box spans both.
TEST(AriadneChart, EachSeriesHasItsOwnX) {
  Doc d(chart("Loss", "plot.loss"));
  put(d.app, "doc.plot.loss.s.0.label", "train");
  put(d.app, "doc.plot.loss.s.0.x", "0,10,20");
  put(d.app, "doc.plot.loss.s.0.y", "3,2,1");
  put(d.app, "doc.plot.loss.s.1.label", "held-out");
  put(d.app, "doc.plot.loss.s.1.x", "5,15");
  put(d.app, "doc.plot.loss.s.1.y", "4,5");
  const ChartSpec &s = d.frame();
  ASSERT_EQ(s.series.size(), 2u);
  EXPECT_EQ(s.series[0].label, "train");
  EXPECT_EQ(s.series[0].x, (std::vector<double>{0, 10, 20}));
  EXPECT_EQ(s.series[0].y, (std::vector<double>{3, 2, 1}));
  EXPECT_EQ(s.series[1].label, "held-out");
  EXPECT_EQ(s.series[1].x, (std::vector<double>{5, 15}));
  const ChartBounds b = chart_bounds(s);
  ASSERT_TRUE(b.ok);
  EXPECT_EQ(b.x0, 0.0);
  EXPECT_EQ(b.x1, 20.0);
  EXPECT_EQ(b.y0, 1.0);
  EXPECT_EQ(b.y1, 5.0);
  // Hiding the second series (a legend click) leaves it out of the box.
  const ChartBounds only_train = chart_bounds(s, {1, 0});
  EXPECT_EQ(only_train.x1, 20.0);
  EXPECT_EQ(only_train.y1, 3.0);
}

// An empty or unreadable item is a gap that keeps its place: the x stay aligned with the y.
TEST(AriadneChart, NaNAndEmptyItemsAreGaps) {
  Doc d(chart("C", "p"));
  put(d.app, "doc.p.s.0.y", "1,,3,nan,5,abc");
  const ChartSpec &s = d.frame();
  ASSERT_EQ(s.series.size(), 1u);
  const ChartSeries &c = s.series[0];
  ASSERT_EQ(c.y.size(), 6u);
  EXPECT_EQ(c.x, (std::vector<double>{0, 1, 2, 3, 4, 5})) << "no x: 0, 1, 2, ...";
  EXPECT_EQ(c.y[0], 1.0);
  EXPECT_TRUE(std::isnan(c.y[1]));
  EXPECT_EQ(c.y[2], 3.0);
  EXPECT_TRUE(std::isnan(c.y[3]));
  EXPECT_EQ(c.y[4], 5.0);
  EXPECT_TRUE(std::isnan(c.y[5]));
  // A point with no x is a gap too.
  put(d.app, "doc.p.s.0.x", "0,1,,3,4,5");
  const ChartSpec &s2 = d.frame();
  EXPECT_TRUE(std::isnan(s2.series[0].y[2]));
}

// On a log axis a y <= 0 is dropped (a gap), and so is a band point whose hi is <= 0; a band lo <=
// 0 stays for the backend to take to the axis' bottom. The box is in decades.
TEST(AriadneChart, LogYDropsValuesAtOrBelowZero) {
  Widget w = chart("L", "p");
  w.log_y = "1";
  Doc d(std::move(w));
  put(d.app, "doc.p.s.0.y", "1,0,-2,100");
  put(d.app, "doc.p.s.0.lo", "0.5,-1,-3,-5");
  put(d.app, "doc.p.s.0.hi", "2,1,-1,200");
  const ChartSpec &s = d.frame();
  EXPECT_TRUE(s.log_y);
  const ChartSeries &c = s.series[0];
  EXPECT_EQ(c.y[0], 1.0);
  EXPECT_TRUE(std::isnan(c.y[1]));
  EXPECT_TRUE(std::isnan(c.y[2]));
  EXPECT_EQ(c.y[3], 100.0);
  EXPECT_EQ(c.lo[1], -1.0) << "a lo <= 0 reaches the axis' bottom";
  EXPECT_TRUE(std::isnan(c.hi[2]) && std::isnan(c.lo[2])) << "a hi <= 0: no band there";
  const ChartBounds b = chart_bounds(s);
  ASSERT_TRUE(b.ok);
  EXPECT_DOUBLE_EQ(b.y0, std::log10(0.5));
  EXPECT_DOUBLE_EQ(b.y1, std::log10(200.0));
}

// log_y may name a state path, read each frame: a checkbox switches the axis, and the values it
// dropped come back.
TEST(AriadneChart, LogYCanFollowAStatePath) {
  Widget w = chart("L", "p");
  w.log_y = "view.log";
  Doc d(std::move(w));
  put(d.app, "doc.p.s.0.y", "0,1,10");
  put(d.app, "doc.view.log", "1");
  EXPECT_TRUE(d.frame().log_y);
  EXPECT_TRUE(std::isnan(d.be.last().series[0].y[0]));
  put(d.app, "doc.view.log", "0");
  const ChartSpec &s = d.frame();
  EXPECT_FALSE(s.log_y);
  EXPECT_EQ(s.series[0].y[0], 0.0);
}

// Markers come from the subtree's m.<j>: x, label and kind. An unknown kind is a note, warned of;
// one with no x is left out.
TEST(AriadneChart, MarkersAndTheirKinds) {
  Doc d(chart("C", "p"));
  put(d.app, "doc.p.s.0.y", "3,2,1");
  put(d.app, "doc.p.m.0.x", "1200");
  put(d.app, "doc.p.m.0.label", "held-out min");
  put(d.app, "doc.p.m.0.kind", "best");
  put(d.app, "doc.p.m.1.x", "300");
  put(d.app, "doc.p.m.1.kind", "elbow");
  put(d.app, "doc.p.m.2.x", "800");
  put(d.app, "doc.p.m.2.kind", "plateau");
  put(d.app, "doc.p.m.3.x", "900");
  put(d.app, "doc.p.m.3.kind", "bogus");
  put(d.app, "doc.p.m.4.label", "no x");
  const ChartSpec &s = d.frame();
  ASSERT_EQ(s.markers.size(), 4u);
  EXPECT_EQ(s.markers[0].x, 1200.0);
  EXPECT_EQ(s.markers[0].label, "held-out min");
  EXPECT_EQ(s.markers[0].kind, ChartMarkerKind::Best);
  EXPECT_EQ(s.markers[1].kind, ChartMarkerKind::Elbow);
  EXPECT_EQ(s.markers[2].kind, ChartMarkerKind::Plateau);
  EXPECT_EQ(s.markers[3].kind, ChartMarkerKind::Note);
  EXPECT_TRUE(has_warning(d.rt, "marker kind 'bogus'"));
  EXPECT_EQ(chart_bounds(s).x1, 1200.0) << "the markers widen the x range";
}

// A pick writes the x the backend reports to the pick path, then runs the chart's on:, which
// reads it.
TEST(AriadneChart, APickWritesTheXAndRunsOn) {
  Widget w = chart("C", "p");
  w.pick = "sel.step";
  w.on = R"((state-set "sel.seen" (state-get "sel.step")))";
  Doc d(std::move(w));
  put(d.app, "doc.p.s.0.x", "0,250,500");
  put(d.app, "doc.p.s.0.y", "1,2,3");
  EXPECT_TRUE(d.frame().pick);
  d.be.pick_ret = {true, 250.0};
  d.frame();
  EXPECT_EQ(get(d.app, "doc.sel.step"), "250");
  d.rt.drain();
  for (int i = 0; i < 20 && get(d.app, "doc.sel.seen") != "250"; ++i)
    d.rt.drain();
  EXPECT_EQ(get(d.app, "doc.sel.seen"), "250");
  d.be.pick_ret = {true, 0.125};
  d.frame();
  EXPECT_EQ(get(d.app, "doc.sel.step"), "0.125") << "the shortest text that reads back";
}

// The cursor is the number at its path, each frame; none while it holds no number.
TEST(AriadneChart, CursorFollowsItsPath) {
  Widget w = chart("C", "p");
  w.cursor = "play.t";
  Doc d(std::move(w));
  put(d.app, "doc.p.s.0.y", "1,2");
  EXPECT_FALSE(d.frame().has_cursor);
  put(d.app, "doc.play.t", "0.5");
  const ChartSpec &s = d.frame();
  EXPECT_TRUE(s.has_cursor);
  EXPECT_EQ(s.cursor, 0.5);
  put(d.app, "doc.play.t", "x");
  EXPECT_FALSE(d.frame().has_cursor);
}

// `series:` entries name a key of comma text (host.set_series') or a series subtree; the
// document's label and style win over the subtree's own. They follow the bound subtree's series.
TEST(AriadneChart, SeriesEntriesAndStyles) {
  Widget w = chart("C", "p", {{"train", "Train", "c2 dashed"}, {"held", "", ""}});
  Doc d(std::move(w));
  put(d.app, "doc.p.s.0.y", "9");
  put(d.app, "doc.p.s.0.style", "#ff8000 points");
  put(d.app, "doc.train", "1,2,3");
  put(d.app, "doc.held.y", "4,5");
  put(d.app, "doc.held.label", "Held out");
  put(d.app, "doc.held.style", "dotted");
  const ChartSpec &s = d.frame();
  ASSERT_EQ(s.series.size(), 3u);
  EXPECT_TRUE(s.series[0].has_rgb);
  EXPECT_FLOAT_EQ(s.series[0].rgb[0], 1.0f);
  EXPECT_NEAR(s.series[0].rgb[1], 128.0f / 255.0f, 1e-6);
  EXPECT_EQ(s.series[0].line, ChartLine::Points);
  EXPECT_EQ(s.series[1].label, "Train");
  EXPECT_EQ(s.series[1].x, (std::vector<double>{0, 1, 2}));
  EXPECT_EQ(s.series[1].line, ChartLine::Dashed);
  EXPECT_EQ(s.series[1].color, 2);
  EXPECT_EQ(s.series[2].label, "Held out");
  EXPECT_EQ(s.series[2].line, ChartLine::Dotted);
  EXPECT_EQ(s.series[2].color, -1) << "no slot: its place in the list";
  put(d.app, "doc.train", "1,2,3,4");
  EXPECT_EQ(d.frame().series[1].y.size(), 4u);
}

// A repeated chart: each instance's series, cursor and log axis take its index, so a row per
// person charts that person's own numbers (audio_buffers.ari).
TEST(AriadneChart, ARepeatedChartTakesItsIndex) {
  Widget w = chart("C{i}", "", {{"rows.{i}.y", "row {i}", ""}});
  w.cursor = "rows.{i}.t";
  w.log_y = "rows.{i}.log";
  w.repeat = "2";
  Doc d(std::move(w));
  put(d.app, "doc.rows.0.y", "1,2");
  put(d.app, "doc.rows.1.y", "3,4,5");
  put(d.app, "doc.rows.1.t", "2");
  put(d.app, "doc.rows.1.log", "1");
  d.be.charts.clear();
  d.rt.render();
  ASSERT_EQ(d.be.charts.size(), 2u);
  const ChartSpec &a = d.be.charts[0].second, &b = d.be.charts[1].second;
  ASSERT_EQ(a.series.size(), 1u);
  ASSERT_EQ(b.series.size(), 1u);
  EXPECT_EQ(a.series[0].y, (std::vector<double>{1, 2}));
  EXPECT_EQ(a.series[0].label, "row 0");
  EXPECT_FALSE(a.has_cursor);
  EXPECT_FALSE(a.log_y);
  EXPECT_EQ(b.series[0].y, (std::vector<double>{3, 4, 5}));
  EXPECT_EQ(b.series[0].label, "row 1");
  EXPECT_TRUE(b.has_cursor);
  EXPECT_EQ(b.cursor, 2.0);
  EXPECT_TRUE(b.log_y);
}

// A title that is an expression is computed each frame on the read lane, as a menu item's label
// is: the backend is handed its text. A plain title stays as written, and so does one that only
// starts with '(' (it does not compute), with no warning. What the title reads is not the chart's
// identity: its change re-parses nothing.
TEST(AriadneChart, ATitleThatIsAnExpressionIsComputed) {
  Doc d(chart(R"((string.join (list (state-get "h.name") "rx") " "))", "p"));
  put(d.app, "doc.h.name", "web01");
  put(d.app, "doc.p.s.0.y", "1,2,3");
  d.frame();
  EXPECT_EQ(d.be.charts[0].first, "web01 rx");
  const double *y0 = d.be.first_y;
  put(d.app, "doc.h.name", "web02");
  d.frame();
  EXPECT_EQ(d.be.charts[0].first, "web02 rx") << "worked out again each frame";
  EXPECT_EQ(y0, d.be.first_y) << "a new title is not a new chart: nothing re-parsed";

  Doc path(chart(R"((state-get "h.name"))", "p"));
  put(path.app, "doc.h.name", "db01");
  path.frame();
  EXPECT_EQ(path.be.charts[0].first, "db01") << "a state path, through state-get";

  Doc plain(chart("Loss", "p"));
  plain.frame();
  EXPECT_EQ(plain.be.charts[0].first, "Loss");
  Doc paren(chart("(beta) Loss", "p"));
  paren.frame();
  EXPECT_EQ(paren.be.charts[0].first, "(beta) Loss") << "it does not compute: as written";
  EXPECT_FALSE(has_warning(paren.rt, "beta"));
}

// The text chart's heading is the computed title, and under repeat: each row's chart computes its
// own ({i} filled in first): a chart per host, titled with its name (KTI's NOC dashboard).
TEST(AriadneChart, ARepeatedChartsTitleIsItsRowsOwn) {
  Widget w = chart(R"((state-get "hosts.{i}.name"))", "hosts.{i}.rx");
  w.repeat = "2";
  Doc d(std::move(w));
  d.be.use_default_chart = true;
  put(d.app, "doc.hosts.0.name", "web01");
  put(d.app, "doc.hosts.0.rx.s.0.y", "1,2,3");
  put(d.app, "doc.hosts.1.name", "web02");
  put(d.app, "doc.hosts.1.rx.s.0.y", "4,5");
  d.be.charts.clear();
  d.rt.render();
  ASSERT_EQ(d.be.charts.size(), 2u);
  EXPECT_EQ(d.be.charts[0].first, "web01");
  EXPECT_EQ(d.be.charts[1].first, "web02");
  const std::vector<std::string> &l = d.be.lines;
  ASSERT_EQ(l.size(), 4u);
  EXPECT_EQ(l[0], "web01 (x 0..2)");
  EXPECT_EQ(l[2], "web02 (x 0..1)");
}

// What the cache saves: a frame that changed nothing hands the backend the same parsed arrays; a
// write to one series re-parses it.
TEST(AriadneChart, SeriesAreParsedOnlyWhenTheirTextChanges) {
  Doc d(chart("C", "p"));
  put(d.app, "doc.p.s.0.y", "1,2,3");
  put(d.app, "doc.p.s.1.y", "4,5,6");
  d.frame();
  const double *y0 = d.be.first_y;
  d.frame();
  EXPECT_EQ(y0, d.be.first_y) << "nothing changed: the spec was not rebuilt";
  put(d.app, "doc.p.s.1.y", "4,5,6,7");
  const ChartSpec &s = d.frame();
  EXPECT_EQ(s.series[1].y.size(), 4u);
  EXPECT_EQ(s.series[0].y, (std::vector<double>{1, 2, 3}));
}

// Mismatched lengths draw the first of each and warn; a band of the wrong length is dropped.
TEST(AriadneChart, MismatchedLengthsWarn) {
  Doc d(chart("C", "p"));
  put(d.app, "doc.p.s.0.label", "a");
  put(d.app, "doc.p.s.0.x", "0,1,2,3");
  put(d.app, "doc.p.s.0.y", "5,6");
  put(d.app, "doc.p.s.0.lo", "1");
  put(d.app, "doc.p.s.0.hi", "9");
  const ChartSpec &s = d.frame();
  EXPECT_EQ(s.series[0].x.size(), 2u);
  EXPECT_TRUE(s.series[0].lo.empty());
  const std::vector<std::string> warns = d.rt.take_reactive_warnings();
  bool xw = false, bw = false;
  for (const std::string &m : warns) {
    xw = xw || m.find("series 'a' has 4 x for 2 y") != std::string::npos;
    bw = bw || m.find("no band drawn") != std::string::npos;
  }
  EXPECT_TRUE(xw && bw);
}

// The default chart (every backend without one: the terminals): a heading with the axis, a
// sparkline for each series binned on the shared x, gaps as spaces, then the markers and the
// cursor.
TEST(AriadneChart, TheDefaultIsATextChart) {
  Widget w = chart("Loss", "p");
  w.log_y = "1";
  w.x_label = "step";
  w.cursor = "t";
  Doc d(std::move(w));
  d.be.use_default_chart = true;
  put(d.app, "doc.p.s.0.label", "train");
  put(d.app, "doc.p.s.0.x", "0,100,200,300");
  put(d.app, "doc.p.s.0.y", "100,10,1,0");
  put(d.app, "doc.p.m.0.x", "200");
  put(d.app, "doc.p.m.0.kind", "best");
  put(d.app, "doc.p.m.0.label", "min");
  put(d.app, "doc.t", "150");
  d.frame();
  const std::vector<std::string> &l = d.be.lines;
  ASSERT_EQ(l.size(), 4u);
  // The 0 at step 300 is dropped on the log axis, so the box ends at 200: 100 is drawn at column
  // 0, 10 at 16 and 1 at 31.
  EXPECT_EQ(l[0], "Loss (log y; step 0..200)");
  EXPECT_EQ(l[1], "train: [#               =              _] 1 (1..100)");
  EXPECT_EQ(l[2], "best: x=200 min");
  EXPECT_EQ(l[3], "cursor: x=150");
}

namespace {

// 2026-12-08 14:00:00 UTC (a Tuesday), and the units.
constexpr double kT = 1796738400.0;
constexpr double kMin = 60.0, kHour = 3600.0, kDay = 86400.0;

std::vector<std::string> tick_texts(const std::vector<ChartTick> &ticks) {
  std::vector<std::string> out;
  for (const ChartTick &t : ticks)
    out.push_back(t.text);
  return out;
}

// TZ set for a scope (POSIX), then put back.
struct ScopedTz {
  std::string old;
  bool had = false;
  explicit ScopedTz(const char *tz) {
    if (const char *o = std::getenv("TZ")) {
      had = true;
      old = o;
    }
    set(tz);
  }
  ~ScopedTz() { set(had ? old.c_str() : nullptr); }
  static void set(const char *tz) {
#ifndef _WIN32
    if (tz)
      setenv("TZ", tz, 1);
    else
      unsetenv("TZ");
    tzset();
#else
    (void)tz;
#endif
  }
};

} // namespace

// A time axis ticks on a nice step for its span: ten minutes over an hour, three hours over a day
// (midnight shows the date), days over a week (weekday and day), Mondays over a month, months over
// a year, decades over decades, seconds under a minute.
TEST(AriadneChart, TimeTicksOnANiceStep) {
  const ChartTime u = ChartTime::Utc;
  std::vector<ChartTick> t = chart_time_ticks(kT, kT + kHour, u, 8);
  EXPECT_EQ(tick_texts(t), (std::vector<std::string>{"14:00", "14:10", "14:20", "14:30", "14:40",
                                                     "14:50", "15:00"}));
  ASSERT_EQ(t.size(), 7u);
  EXPECT_EQ(t[0].at, kT);
  EXPECT_EQ(t[6].at, kT + kHour);
  EXPECT_EQ(tick_texts(chart_time_ticks(kT - 23 * kHour, kT + kHour, u, 8)),
            (std::vector<std::string>{"15:00", "18:00", "21:00", "Dec 08", "03:00", "06:00",
                                      "09:00", "12:00", "15:00"}));
  EXPECT_EQ(tick_texts(chart_time_ticks(kT + kHour - 7 * kDay, kT + kHour, u, 8)),
            (std::vector<std::string>{"Wed 02", "Thu 03", "Fri 04", "Sat 05", "Sun 06", "Mon 07",
                                      "Tue 08"}));
  EXPECT_EQ(tick_texts(chart_time_ticks(kT + kHour - 30 * kDay, kT + kHour, u, 8)),
            (std::vector<std::string>{"Nov 09", "Nov 16", "Nov 23", "Nov 30", "Dec 07"}));
  // 2026-01-01 00:00 UTC to Dec 08: every other month, from the first.
  EXPECT_EQ(tick_texts(chart_time_ticks(1767225600.0, kT, u, 6)),
            (std::vector<std::string>{"Jan 2026", "Mar 2026", "May 2026", "Jul 2026", "Sep 2026",
                                      "Nov 2026"}));
  // 2000-01-01 00:00 UTC to now: decades.
  EXPECT_EQ(tick_texts(chart_time_ticks(946684800.0, kT, u, 5)),
            (std::vector<std::string>{"2000", "2010", "2020"}));
  EXPECT_EQ(tick_texts(chart_time_ticks(kT, kT + kMin, u, 8)),
            (std::vector<std::string>{"14:00:00", "14:00:10", "14:00:20", "14:00:30", "14:00:40",
                                      "14:00:50", "14:01:00"}));
  EXPECT_TRUE(chart_time_ticks(kT, kT, u, 8).empty()) << "no span";
  EXPECT_TRUE(chart_time_ticks(kT, kT + kHour, ChartTime::Off, 8).empty());
  EXPECT_TRUE(chart_time_ticks(0.0, 1e300, u, 8).empty()) << "not a time";
}

// A readout is the date and the time in its zone (seconds on a span under ten minutes); a range
// is times within a day, dates and times over two days or less, dates beyond.
TEST(AriadneChart, TimeTextsAndRanges) {
  const ChartTime u = ChartTime::Utc;
  EXPECT_EQ(chart_time_text(kT + 32 * kMin + 5, u, kHour), "Dec 08 14:32 UTC");
  EXPECT_EQ(chart_time_text(kT + 32 * kMin + 5, u, 5 * kMin), "Dec 08 14:32:05 UTC");
  EXPECT_EQ(chart_time_range(kT, kT + kHour, u), "14:00..15:00 UTC");
  EXPECT_EQ(chart_time_range(kT - 23 * kHour, kT + kHour, u), "Dec 07 15:00..Dec 08 15:00 UTC");
  EXPECT_EQ(chart_time_range(kT + kHour - 30 * kDay, kT + kHour, u), "Nov 08..Dec 08 UTC");
  EXPECT_EQ(chart_time_range(kT + 5, kT + 5 * kMin, u), "14:00:05..14:05:00 UTC");
  EXPECT_EQ(chart_time_range(946684800.0, kT, u), "Jan 01 2000..Dec 08 2026 UTC");
  EXPECT_EQ(chart_time_named(" UTC "), ChartTime::Utc);
  EXPECT_EQ(chart_time_named("Local"), ChartTime::Local);
  EXPECT_EQ(chart_time_named("true"), ChartTime::Utc);
  EXPECT_EQ(chart_time_named("none"), ChartTime::Off);
  EXPECT_EQ(chart_time_named(""), ChartTime::Off);
  EXPECT_EQ(chart_time_named("0"), ChartTime::Off);
}

// Edge times: the epoch, before it, far after it and beyond any time. UTC is plain arithmetic; the
// local zone asks the system, which on Windows answers only from 1970 to 3000 (outside that, UTC).
TEST(AriadneChart, TimeAxisAtEdgeTimes) {
  const ChartTime u = ChartTime::Utc, l = ChartTime::Local;
  EXPECT_EQ(chart_time_text(0.0, u, kHour), "Jan 01 00:00 UTC");
  EXPECT_EQ(chart_time_text(-kDay, u, kHour), "Dec 31 00:00 UTC");
  EXPECT_EQ(chart_time_range(-kHour, kHour, u), "Dec 31 23:00..Jan 01 01:00 UTC");
  EXPECT_EQ(tick_texts(chart_time_ticks(-kHour, kHour, u, 8)),
            (std::vector<std::string>{"23:00", "23:15", "23:30", "23:45", "Jan 01", "00:15",
                                      "00:30", "00:45", "01:00"}));
  EXPECT_EQ(chart_time_text(1e11, u, kHour), "Nov 16 09:46 UTC") << "the year 5138";
  EXPECT_EQ(chart_time_text(1e13, u, kHour), "1e+13") << "not a time: a number";
  EXPECT_TRUE(chart_time_ticks(-1e13, 1e13, u, 8).empty());
  for (const double t : {0.0, -kDay, -1e10, 1e11, 32535215999.0 + kDay, 1e13}) {
    // Whatever the zone, each answers (a time or a number) and none aborts.
    EXPECT_FALSE(chart_time_text(t, l, kHour).empty()) << t;
    EXPECT_FALSE(chart_time_range(t, t + kHour, l).empty()) << t;
    chart_time_ticks(t, t + kHour, l, 8);
  }
}

// The local zone: ticks on its own wall clock, named by its abbreviation (or its offset).
TEST(AriadneChart, TimeAxisInTheLocalZone) {
#ifdef _WIN32
  GTEST_SKIP() << "sets TZ the POSIX way";
#else
  {
    ScopedTz tz("IST-5:30");
    const ChartTime l = ChartTime::Local;
    EXPECT_EQ(chart_time_range(kT, kT + kHour, l), "19:30..20:30 IST");
    const std::vector<ChartTick> t = chart_time_ticks(kT, kT + kHour, l, 8);
    EXPECT_EQ(tick_texts(t), (std::vector<std::string>{"19:30", "19:40", "19:50", "20:00", "20:10",
                                                       "20:20", "20:30"}));
    ASSERT_FALSE(t.empty());
    EXPECT_EQ(t[0].at, kT);
    // Its midnight, not UTC's: 18:30 UTC is 00:00 here.
    EXPECT_EQ(tick_texts(chart_time_ticks(kT + 4 * kHour, kT + 5 * kHour, l, 2)),
              (std::vector<std::string>{"23:30", "Dec 09", "00:30"}));
    EXPECT_EQ(chart_time_text(kT, l, kHour), "Dec 08 19:30 IST");
  }
  {
    ScopedTz tz("<+0530>-5:30");
    EXPECT_EQ(chart_time_text(kT, ChartTime::Local, kHour), "Dec 08 19:30 +0530");
  }
#endif
}

// With x_time: the text chart's heading is the time range (no x label: the times name the axis),
// and the markers and the cursor are times. A path's value says the zone each frame; without x_time
// the numbers stay numbers.
TEST(AriadneChart, TheTextChartOnATimeAxis) {
  Widget w = chart("Requests a second", "p");
  w.x_label = "time (UTC)"; // left out of the heading: the range names the axis
  w.x_time = "view.zone";
  w.cursor = "t";
  Doc d(std::move(w));
  d.be.use_default_chart = true;
  const std::string xs = std::to_string(static_cast<long long>(kT)) + "," +
                         std::to_string(static_cast<long long>(kT + 30 * kMin)) + "," +
                         std::to_string(static_cast<long long>(kT + kHour));
  put(d.app, "doc.p.s.0.label", "all");
  put(d.app, "doc.p.s.0.x", xs);
  put(d.app, "doc.p.s.0.y", "1,2,3");
  put(d.app, "doc.p.m.0.x", std::to_string(static_cast<long long>(kT + 30 * kMin)));
  put(d.app, "doc.p.m.0.label", "deploy");
  put(d.app, "doc.t", std::to_string(static_cast<long long>(kT + 45 * kMin)));
  put(d.app, "doc.view.zone", "utc");
  EXPECT_EQ(d.frame().x_time, ChartTime::Utc);
  const std::vector<std::string> &l = d.be.lines;
  ASSERT_EQ(l.size(), 4u);
  EXPECT_EQ(l[0], "Requests a second (14:00..15:00 UTC)");
  EXPECT_EQ(l[1], "all: [_               =              #] 3 (1..3)");
  EXPECT_EQ(l[2], "note: Dec 08 14:30 UTC deploy");
  EXPECT_EQ(l[3], "cursor: Dec 08 14:45 UTC");
  d.be.lines.clear();
  put(d.app, "doc.view.zone", "none");
  EXPECT_EQ(d.frame().x_time, ChartTime::Off);
  ASSERT_FALSE(d.be.lines.empty());
  EXPECT_EQ(d.be.lines[0], "Requests a second (time (UTC) 1.797e+09..1.797e+09)");
}

// has? sees the built-in type, so a document can fall back to plot: where a host predates it.
TEST(AriadneChart, HasChart) {
  cvc::app app;
  Runtime rt(app, "");
  EXPECT_TRUE(rt.has("chart"));
  EXPECT_TRUE(is_builtin_widget_type("chart"));
}

// End to end from a document: the loader's keys reach the spec.
TEST(AriadneChart, FromADocument) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  LoadResult r = load_string(app, R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - chart: Loss
        bind: learn.loss
        series:
          - {bind: extra, label: Extra, style: c3}
        log_y: true
        legend: right
        x_label: step
        x_time: local
        cursor: play.t
        pick: play.seek
        height: 220
)");
  ASSERT_TRUE(r.ok) << r.error;
  ChartBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_root(r.root);
  put(app, "doc.learn.loss.s.0.y", "1,0.1");
  put(app, "doc.extra", "2,0.2");
  put(app, "doc.play.t", "1");
  rt.render();
  ASSERT_EQ(be.charts.size(), 1u);
  const ChartSpec &s = be.last();
  EXPECT_EQ(be.charts[0].first, "Loss");
  ASSERT_EQ(s.series.size(), 2u);
  EXPECT_EQ(s.series[1].label, "Extra");
  EXPECT_EQ(s.series[1].color, 3);
  EXPECT_TRUE(s.log_y);
  EXPECT_EQ(s.legend, ChartLegend::Right);
  EXPECT_EQ(s.x_label, "step");
  EXPECT_EQ(s.x_time, ChartTime::Local);
  EXPECT_TRUE(s.has_cursor);
  EXPECT_TRUE(s.pick);
  EXPECT_FLOAT_EQ(s.height, 220.0f);
}

// From a document: a chart and a plot per host under repeat:, each titled with its row's name (the
// shape of KTI's NOC dashboard, which drew a text line above each chart for it before).
TEST(AriadneChart, ComputedTitlesFromADocument) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  LoadResult r = load_string(app, R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - chart: '(state-get "hosts.{i}.name")'
        bind: hosts.{i}.rx
        repeat: (int (state-get "hosts.n"))
      - plot: '(string.join (list (state-get "hosts.{i}.name") "tx") " ")'
        bind: hosts.{i}.tx
        repeat: (int (state-get "hosts.n"))
)");
  ASSERT_TRUE(r.ok) << r.error;
  ChartBackend be;
  be.use_default_chart = true;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_root(r.root);
  put(app, "doc.hosts.n", "2");
  put(app, "doc.hosts.0.name", "web01");
  put(app, "doc.hosts.0.rx.s.0.y", "1,2,3");
  put(app, "doc.hosts.0.tx", "1,3");
  put(app, "doc.hosts.1.name", "web02");
  put(app, "doc.hosts.1.rx.s.0.y", "4,5");
  put(app, "doc.hosts.1.tx", "2,4");
  rt.render();
  ASSERT_EQ(be.charts.size(), 2u);
  EXPECT_EQ(be.charts[0].first, "web01");
  EXPECT_EQ(be.charts[1].first, "web02");
  // Each chart's heading and its series' line, then each plot's line.
  const std::vector<std::string> &l = be.lines;
  ASSERT_EQ(l.size(), 6u);
  EXPECT_EQ(l[0], "web01 (x 0..2)");
  EXPECT_EQ(l[2], "web02 (x 0..1)");
  EXPECT_EQ(l[4], "web01 tx: [ #] 3 (1..3)");
  EXPECT_EQ(l[5], "web02 tx: [ #] 4 (2..4)");
}

// ---- an x window (x_span:, x_view:) -----------------------------------------------------------

namespace {

// x 0, 10, ..., 100 with y = x, at doc.p.s.0.
void seed_ramp(cvc::app &app, int last = 100) {
  std::string xs, ys;
  for (int x = 0; x <= last; x += 10) {
    xs += (xs.empty() ? "" : ",") + std::to_string(x);
    ys += (ys.empty() ? "" : ",") + std::to_string(x);
  }
  put(app, "doc.p.s.0.x", xs);
  put(app, "doc.p.s.0.y", ys);
}

std::vector<double> samples(const ChartSeries &s, std::vector<double> ChartSeries::*v) {
  std::vector<double> out;
  for (std::size_t k = 0; k < (s.*v).size(); ++k)
    if (!(k < s.edge.size() && s.edge[k]))
      out.push_back((s.*v)[k]);
  return out;
}

} // namespace

// x_span: shows the last span ending at the newest x, the axis exactly that wide: a new sample
// scrolls the curve left at one scale rather than compressing the whole history. The line enters
// at the window's left edge (a point there, flagged edge), and y fits what shows.
TEST(AriadneChart, AnXSpanShowsTheLastSpanAtOneScale) {
  Widget w = chart("C", "p");
  w.x_span = "35";
  Doc d(std::move(w));
  seed_ramp(d.app);
  const ChartSpec &s = d.frame();
  ASSERT_TRUE(s.has_x_window);
  EXPECT_EQ(s.x_lo, 65.0);
  EXPECT_EQ(s.x_hi, 100.0);
  ASSERT_EQ(s.series.size(), 1u);
  const ChartSeries &c = s.series[0];
  ASSERT_EQ(c.x.size(), 5u) << "the edge at 65, then 70..100";
  EXPECT_EQ(c.x.front(), 65.0);
  EXPECT_EQ(c.y.front(), 65.0) << "interpolated on the line from (60, 60) to (70, 70)";
  EXPECT_EQ(c.edge, (std::vector<char>{1, 0, 0, 0, 0}));
  EXPECT_EQ(samples(c, &ChartSeries::x), (std::vector<double>{70, 80, 90, 100}));
  ChartBounds b = chart_bounds(s);
  ASSERT_TRUE(b.ok);
  EXPECT_EQ(b.x0, 65.0);
  EXPECT_EQ(b.x1, 100.0);
  EXPECT_EQ(b.y0, 65.0) << "y fits what shows";
  EXPECT_EQ(b.y1, 100.0);
  // A new sample: the window moves with it, as wide as before.
  seed_ramp(d.app, 110);
  const ChartSpec &t = d.frame();
  EXPECT_EQ(t.x_lo, 75.0);
  EXPECT_EQ(t.x_hi, 110.0);
  b = chart_bounds(t);
  EXPECT_EQ(b.x1 - b.x0, 35.0);
}

// Data that does not fill the window yet keeps the window's scale: the axis is the span wide, the
// curve at its right. Markers outside it neither show nor widen it.
TEST(AriadneChart, AWindowTheDataDoesNotFillKeepsItsScale) {
  Widget w = chart("C", "p");
  w.x_span = "100";
  Doc d(std::move(w));
  seed_ramp(d.app, 20);
  put(d.app, "doc.p.m.0.x", "-500");
  const ChartSpec &s = d.frame();
  const ChartBounds b = chart_bounds(s);
  ASSERT_TRUE(b.ok);
  EXPECT_EQ(b.x0, -80.0);
  EXPECT_EQ(b.x1, 20.0);
  EXPECT_EQ(samples(s.series[0], &ChartSeries::x), (std::vector<double>{0, 10, 20}));
}

// x_view: a key holding the view: its span over x_span, and its hi a right edge that holds the
// window still (a paused chart) until it is cleared. The span can come from a path or an
// expression too.
TEST(AriadneChart, AnXViewHoldsTheWindowAndSetsItsSpan) {
  Widget w = chart("C", "p");
  w.x_span = "30";
  w.x_view = "view";
  Doc d(std::move(w));
  seed_ramp(d.app);
  EXPECT_EQ(d.frame().x_lo, 70.0) << "x_span until the view has a span";
  put(d.app, "doc.view.span", "50");
  EXPECT_EQ(d.frame().x_lo, 50.0);
  put(d.app, "doc.view.hi", "60");
  const ChartSpec &held = d.frame();
  EXPECT_EQ(held.x_lo, 10.0);
  EXPECT_EQ(held.x_hi, 60.0);
  seed_ramp(d.app, 120);
  EXPECT_EQ(d.frame().x_hi, 60.0) << "held still while new samples come";
  put(d.app, "doc.view.hi", "");
  EXPECT_EQ(d.frame().x_hi, 120.0) << "cleared: it follows the newest x again";

  Widget p = chart("C", "p");
  p.x_span = "span.now";
  Doc dp(std::move(p));
  seed_ramp(dp.app);
  put(dp.app, "doc.span.now", "20");
  EXPECT_EQ(dp.frame().x_lo, 80.0) << "a state path";
  Widget e = chart("C", "p");
  e.x_span = R"((* 2 (int (state-get "span.now"))))";
  Doc de(std::move(e));
  seed_ramp(de.app);
  put(de.app, "doc.span.now", "20");
  EXPECT_EQ(de.frame().x_lo, 60.0) << "an expression";
  put(de.app, "doc.span.now", "0");
  EXPECT_FALSE(de.frame().has_x_window) << "a span not above 0: no window";
}

// The cut: a band is interpolated with its line; on a log axis on the logs; a line that leaves
// the window (a held one) ends at its right edge, with a gap after; a points series gets no edge
// points; a gap inside the window stays a gap.
TEST(AriadneChart, TheCutInterpolatesBandsLogsAndKeepsGaps) {
  Widget w = chart("C", "p");
  w.x_span = "10";
  w.x_view = "view";
  w.log_y = "1";
  Doc d(std::move(w));
  put(d.app, "doc.p.s.0.x", "0,10,20,30");
  put(d.app, "doc.p.s.0.y", "1,100,,1000");
  put(d.app, "doc.p.s.0.lo", "1,10,,100");
  put(d.app, "doc.p.s.0.hi", "10,1000,,10000");
  put(d.app, "doc.view.hi", "15");
  const ChartSpec &s = d.frame();
  ASSERT_EQ(s.x_lo, 5.0);
  const ChartSeries &c = s.series[0];
  ASSERT_GE(c.y.size(), 2u);
  EXPECT_EQ(c.x[0], 5.0);
  EXPECT_NEAR(c.y[0], 10.0, 1e-9) << "halfway between 1 and 100 on the logs";
  EXPECT_NEAR(c.lo[0], std::sqrt(10.0), 1e-9);
  EXPECT_NEAR(c.hi[0], 100.0, 1e-9);
  EXPECT_EQ(c.x[1], 10.0);
  EXPECT_EQ(c.edge[1], 0);
  EXPECT_EQ(samples(c, &ChartSeries::x), (std::vector<double>{10})) << "20's empty y: no edge";

  put(d.app, "doc.p.s.0.y", "1,2,3,4");
  put(d.app, "doc.p.s.0.lo", "");
  put(d.app, "doc.p.s.0.hi", "");
  put(d.app, "doc.view.hi", "12");
  const ChartSeries &l = d.frame().series[0];
  // 2 at x 2 (edge), 10, the right edge at 12, then a gap.
  ASSERT_EQ(l.x.size(), 4u);
  EXPECT_EQ(l.x[2], 12.0);
  EXPECT_EQ(l.edge, (std::vector<char>{1, 0, 1, 1}));
  EXPECT_TRUE(std::isnan(l.y[3])) << "the line left the window: a gap";

  Widget pw = chart("C", "", {{"q", "q", "points"}});
  pw.x_span = "15";
  Doc dp(std::move(pw));
  put(dp.app, "doc.q.x", "0,10,20");
  put(dp.app, "doc.q.y", "1,2,3");
  const ChartSeries &q = dp.frame().series[0];
  EXPECT_EQ(q.x, (std::vector<double>{10, 20})) << "points: only those in the window";
}

// A repeated chart's window takes its row's index; the text chart's heading is the window's
// range, and its sparkline holds only the samples in it.
TEST(AriadneChart, ARepeatedChartsWindowAndItsTextForm) {
  Widget w = chart("C{i}", "", {{"rows.{i}.y", "y", ""}});
  w.x_span = "rows.{i}.span";
  w.repeat = "2";
  Doc d(std::move(w));
  d.be.use_default_chart = true;
  put(d.app, "doc.rows.0.y", "1,2,3,4,5,6,7,8,9,10");
  put(d.app, "doc.rows.0.span", "3");
  put(d.app, "doc.rows.1.y", "5,4,3,2,1");
  put(d.app, "doc.rows.1.span", "8");
  d.be.charts.clear();
  d.rt.render();
  ASSERT_EQ(d.be.charts.size(), 2u);
  EXPECT_EQ(d.be.charts[0].second.x_lo, 6.0);
  EXPECT_EQ(d.be.charts[1].second.x_lo, -4.0);
  const std::vector<std::string> &l = d.be.lines;
  ASSERT_EQ(l.size(), 4u);
  EXPECT_EQ(l[0], "C0 (x 6..9)");
  EXPECT_EQ(l[1], "y: [_         -          +         #] 10 (7..10)") << "7, 8, 9, 10 only";
  EXPECT_EQ(l[2], "C1 (x -4..4)");
}

// From a document: x_span: as a number and as a key, x_view:, and x_span: 0 warns.
TEST(AriadneChart, AnXWindowFromADocument) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  LoadResult r = load_string(app, R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - chart: A
        bind: a
        x_time: utc
        x_span: 1800
        x_view: views.a
      - chart: B
        bind: b
        x_span: spans.b
      - chart: Z
        bind: z
        x_span: 0
)");
  ASSERT_TRUE(r.ok) << r.error;
  bool warned = false;
  for (const std::string &m : r.warnings)
    warned = warned || m.find("chart 'Z' x_span: must be > 0") != std::string::npos;
  EXPECT_TRUE(warned);
  ChartBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_root(r.root);
  put(app, "doc.a.s.0.x", "1796738400,1796740200,1796742000"); // 14:00..15:00 UTC
  put(app, "doc.a.s.0.y", "1,2,3");
  put(app, "doc.b.s.0.y", "1,2,3,4");
  put(app, "doc.spans.b", "2");
  put(app, "doc.z.s.0.y", "1,2");
  rt.render();
  ASSERT_EQ(be.charts.size(), 3u);
  EXPECT_EQ(be.charts[0].second.x_lo, 1796740200.0) << "the last half hour";
  EXPECT_EQ(be.charts[1].second.x_lo, 1.0);
  EXPECT_FALSE(be.charts[2].second.has_x_window);
  put(app, "doc.views.a.hi", "1796740200");
  be.charts.clear();
  rt.render();
  EXPECT_EQ(be.charts[0].second.x_hi, 1796740200.0) << "held at the view's hi";
}

// ---- chart: and plot: as canvases (CV8a) -------------------------------------------------------

namespace {

// A backend that draws canvases as pictures, as ImGui and a terminal with colour do: it lays each
// canvas out the line's width when it asks for that (`line_w` px), asks a fixed widget's prims for
// that box and the pointer the test set on the frame's n-th canvas, and keeps what it was given.
struct PictureBackend : ChartBackend {
  struct Drawn {
    std::string label, id;
    float w = 0, h = 0;
    bool line_width = false, label_beside = false, has_text_form = false, takes_wheel = false;
    std::vector<CanvasPrim> prims;
    std::uint64_t revision = 0;
  };
  std::vector<Drawn> canvases; // this frame's
  float line_w = 400.0f;
  int pointer_on = -1; // the canvas of the frame the pointer is over, -1 none
  CanvasEvent pointer;
  std::string tooltip;
  std::map<UiRole, CanvasColor> themed; // what a theme's look gave some roles
  float letter_em = 0.6f; // a letter's width: another font's differ where its digits do not

  PictureBackend() { use_default_chart = true; }
  bool ui_rgba(UiRole role, float rgba[4]) const override {
    const auto it = themed.find(role);
    if (it == themed.end())
      return Backend::ui_rgba(role, rgba);
    rgba[0] = it->second.r, rgba[1] = it->second.g, rgba[2] = it->second.b, rgba[3] = it->second.a;
    return true;
  }
  CanvasEvent canvas(const char *label, const CanvasSpec &spec) override {
    CanvasEvent ev;
    if (static_cast<int>(canvases.size()) == pointer_on)
      ev = pointer;
    ev.box_w = spec.line_width ? line_w : spec.w;
    ev.box_h = spec.h;
    Drawn d;
    d.label = label ? label : "";
    d.id = spec.id;
    d.w = ev.box_w;
    d.h = ev.box_h;
    d.line_width = spec.line_width;
    d.label_beside = spec.label_beside;
    d.has_text_form = static_cast<bool>(spec.text_form);
    d.takes_wheel = spec.takes_wheel;
    if (spec.prims_for)
      if (const std::vector<CanvasPrim> *p = spec.prims_for(ev, d.revision))
        d.prims = *p;
    canvases.push_back(std::move(d));
    return ev;
  }
  std::array<float, 2> measure_text(const std::string &t, float size_px) const override {
    float w = 0.0f;
    for (const char ch : t)
      w += ((ch >= 'a' && ch <= 'z') ? letter_em : 0.6f) * size_px;
    return {w, 1.2f * size_px};
  }
  void set_tooltip(const char *t) override { tooltip = t ? t : ""; }
};

// A Runtime over a PictureBackend.
struct PicDoc {
  cvc::app app;
  PictureBackend be;
  Runtime rt{app, "doc"};
  explicit PicDoc(Widget w) {
    rt.set_backend(&be);
    rt.set_root(group({window("W", {std::move(w)})}));
  }
  void frame() {
    be.canvases.clear();
    be.charts.clear();
    be.tooltip.clear();
    rt.render();
  }
};

void seed_two(cvc::app &app) {
  put(app, "doc.learn.s.0.label", "train");
  put(app, "doc.learn.s.0.x", "0,1000,2000,3000,4000");
  put(app, "doc.learn.s.0.y", "2,0.5,0.2,0.1,0.08");
  put(app, "doc.learn.s.1.label", "held-out");
  put(app, "doc.learn.s.1.x", "0,2000,5000");
  put(app, "doc.learn.s.1.y", "2.1,1,0.15");
}

// The strokes `width_px` wide among `prims`.
int strokes(const std::vector<CanvasPrim> &prims, float width_px) {
  int n = 0;
  for (const CanvasPrim &p : prims)
    if (const auto *s = std::get_if<CanvasStroke>(&p.what); s && s->width_px == width_px)
      ++n;
  return n;
}

// The first text among `prims` holding `needle`, or null.
const CanvasText *text_with(const std::vector<CanvasPrim> &prims, const std::string &needle) {
  for (const CanvasPrim &p : prims)
    if (const auto *t = std::get_if<CanvasText>(&p.what);
        t && t->text.find(needle) != std::string::npos)
      return t;
  return nullptr;
}

// A press-and-release at the middle of text `t`.
CanvasEvent click_on(const CanvasText &t) {
  CanvasEvent e;
  e.x = t.x + t.box_x + 0.5f * t.box_w;
  e.y = t.y + t.box_y + 0.5f * t.box_h;
  e.hovered = e.clicked = true;
  return e;
}

} // namespace

// A chart of two series with its legend on top is two canvases the line's width: the legend
// (carrying the chart's label) a line of text tall, then the chart `height:` tall. Each series is a
// line 2 px wide; the ticks and the x label are texts. Both canvases have a text form.
TEST(AriadneChart, TheLegendAndTheChartAreCanvases) {
  Widget w = chart("Loss", "learn");
  w.x_label = "step";
  PicDoc d(std::move(w));
  seed_two(d.app);
  d.frame();
  ASSERT_EQ(d.be.canvases.size(), 2u);
  const auto &legend = d.be.canvases[0], &plot = d.be.canvases[1];
  EXPECT_EQ(legend.label, "Loss");
  EXPECT_EQ(plot.label, "");
  EXPECT_TRUE(legend.line_width && plot.line_width);
  EXPECT_FALSE(plot.label_beside);
  EXPECT_TRUE(legend.has_text_form && plot.has_text_form);
  EXPECT_EQ(legend.w, 400.0f);
  EXPECT_NEAR(legend.h, 1.2f * 13.0f, 1e-3f) << "a line of the default text size";
  EXPECT_EQ(plot.h, 160.0f);
  EXPECT_NE(text_with(legend.prims, "train"), nullptr);
  EXPECT_NE(text_with(legend.prims, "held-out"), nullptr);
  EXPECT_EQ(strokes(plot.prims, 2.0f), 2) << "a line a series";
  EXPECT_NE(text_with(plot.prims, "step"), nullptr);
  EXPECT_NE(text_with(plot.prims, "2000"), nullptr) << "an x tick";
  EXPECT_NE(plot.revision, 0u);
}

// A click on a legend entry hides its series in the same frame (the chart drawn after it), and a
// second shows it again; over an entry, a tooltip says what a click does.
TEST(AriadneChart, ALegendClickHidesAndShowsItsSeries) {
  PicDoc d(chart("Loss", "learn"));
  seed_two(d.app);
  d.frame();
  const CanvasText *held = text_with(d.be.canvases[0].prims, "held-out");
  ASSERT_NE(held, nullptr);
  const CanvasEvent press = click_on(*held);
  d.be.pointer_on = 0;
  d.be.pointer = press;
  d.frame();
  EXPECT_EQ(strokes(d.be.canvases[1].prims, 2.0f), 1) << "held-out hidden this frame";
  d.be.pointer.clicked = false; // hovering
  d.frame();
  EXPECT_EQ(d.be.tooltip, "Click to show held-out");
  EXPECT_EQ(strokes(d.be.canvases[1].prims, 2.0f), 1) << "still hidden";
  d.be.pointer = press;
  d.frame();
  EXPECT_EQ(strokes(d.be.canvases[1].prims, 2.0f), 2) << "shown again";
}

// With pick:, a click inside the plot writes the x of the nearest point of a shown series (the
// pick binding, then on:); a click on the chart's margin picks nothing.
TEST(AriadneChart, AClickInThePlotPicksTheNearestX) {
  Widget w = chart("Loss", "learn");
  w.pick = "seek";
  PicDoc d(std::move(w));
  seed_two(d.app);
  d.frame();
  d.be.pointer_on = 1;
  d.be.pointer.hovered = d.be.pointer.clicked = true;
  d.be.pointer.x = 400.0f - 15.0f; // just inside the plot's right edge (14 px in)
  d.be.pointer.y = 80.0f;
  d.frame();
  d.frame(); // the write lands on the walk after the pick
  EXPECT_EQ(get(d.app, "doc.seek"), "5000");
  put(d.app, "doc.seek", "");
  d.be.pointer.x = 2.0f; // the y ticks' margin
  d.frame();
  d.frame();
  EXPECT_EQ(get(d.app, "doc.seek"), "");
}

// The pointer over the plot adds a crosshair, a dot on each shown series' nearest point and a
// readout naming them; the rest is what was drawn without it. The drawing is kept while nothing
// moves (its revision the same), and built again when the data, the box or the pointer moved.
TEST(AriadneChart, ThePointersReadoutAndWhatIsKept) {
  PicDoc d(chart("Loss", "learn"));
  seed_two(d.app);
  d.frame();
  const std::vector<CanvasPrim> still = d.be.canvases[1].prims;
  const std::uint64_t rev = d.be.canvases[1].revision;
  d.frame();
  EXPECT_EQ(d.be.canvases[1].revision, rev) << "nothing moved";

  d.be.pointer_on = 1;
  d.be.pointer.hovered = true;
  d.be.pointer.x = 200.0f;
  d.be.pointer.y = 80.0f;
  d.frame();
  const auto &over = d.be.canvases[1];
  EXPECT_NE(over.revision, rev);
  EXPECT_GT(over.prims.size(), still.size());
  const CanvasText *readout = text_with(over.prims, "held-out: ");
  ASSERT_NE(readout, nullptr) << "the readout names each shown series";
  ASSERT_FALSE(readout->pieces.empty());
  EXPECT_EQ(readout->pieces[0].rgba, canvas_pack({1.0f, 1.0f, 1.0f, 1.0f}))
      << "in the text's colour: a slot's is a line's, too faint to read on a light panel";
  EXPECT_NE(text_with(over.prims, "train: "), nullptr);
  EXPECT_EQ(strokes(over.prims, 2.0f), strokes(still, 2.0f) + 2) << "each beside its swatch";
  const std::uint64_t hovered = over.revision;
  d.frame();
  EXPECT_EQ(d.be.canvases[1].revision, hovered) << "the same pointer: the same drawing";
  d.be.pointer.x = 260.0f;
  d.frame();
  EXPECT_NE(d.be.canvases[1].revision, hovered);

  d.be.pointer_on = -1;
  d.frame();
  EXPECT_EQ(d.be.canvases[1].revision, rev) << "the pointer gone: the drawing kept";
  d.be.line_w = 300.0f;
  d.frame();
  EXPECT_NE(d.be.canvases[1].revision, rev) << "a new box: laid out again";
  d.be.line_w = 400.0f;
  put(d.app, "doc.learn.s.0.y", "2,0.5,0.2,0.1,0.05");
  d.frame();
  EXPECT_NE(d.be.canvases[1].revision, rev) << "new data: built again";
}

// The readout stays inside the chart, and clear of the pointer wherever a side of it has the room;
// where neither has quite, it moves over the pointer no farther than it must.
TEST(AriadneChart, TheReadoutKeepsClearOfThePointer) {
  const CanvasColor panel{0.1f, 0.2f, 0.3f, 1.0f};
  PicDoc d(chart("Loss", "learn"));
  seed_two(d.app);
  d.be.themed = {{UiRole::raised, panel}};
  d.be.pointer_on = 1;
  d.be.pointer.hovered = true;
  d.be.pointer.y = 80.0f;
  int right = 0, left = 0;
  for (float px = 60.0f; px <= 380.0f; px += 5.0f) { // within the axes
    d.be.pointer.x = px;
    d.frame();
    float x0 = 1e9f, x1 = -1e9f;
    for (const CanvasPrim &p : d.be.canvases[1].prims)
      if (const auto *f = std::get_if<CanvasFill>(&p.what);
          f && canvas_pack(f->color) == canvas_pack(panel))
        for (const std::vector<float> &c : f->contours)
          for (std::size_t i = 0; i + 1 < c.size(); i += 2)
            x0 = std::min(x0, c[i]), x1 = std::max(x1, c[i]);
    ASSERT_LT(x0, x1) << "no panel at " << px;
    EXPECT_TRUE(x0 >= 0.0f && x1 <= 400.0f) << px << ": " << x0 << ".." << x1;
    const float over = std::max(0.0f, std::min(px - x0, x1 - px));
    const float need = std::max(0.0f, x1 - x0 - std::max(px, 400.0f - px));
    EXPECT_NEAR(over, need, 0.01f) << px << ": " << x0 << ".." << x1;
    right += x0 >= px;
    left += x1 <= px;
  }
  EXPECT_GT(right, 0);
  EXPECT_GT(left, 0);
}

// The backend's slot colours (ImGui: its look's c0 to c7) are the series' and a plot's; a series'
// own colour stays its own. A new look draws a kept chart again.
TEST(AriadneChart, AThemedLookColoursItsSeries) {
  Widget w = chart("Rates", "", {{"a", "A", "#ff8000"}, {"b", "B", ""}, {"c", "C", "c5"}});
  PicDoc d(std::move(w));
  for (const char *k : {"doc.a", "doc.b", "doc.c"})
    put(d.app, k, "1,2,4,3");
  const CanvasColor own{1.0f, 128.0f / 255.0f, 0.0f, 1.0f};
  const auto slot = [](unsigned c) {
    return CanvasColor{((c >> 16) & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f, (c & 0xff) / 255.0f,
                       1.0f};
  };
  const auto lines_in = [](const PictureBackend::Drawn &c, const CanvasColor &want) {
    int n = 0;
    for (const CanvasPrim &p : c.prims)
      if (const auto *s = std::get_if<CanvasStroke>(&p.what);
          s && s->width_px == 2.0f && s->rgba == canvas_pack(want))
        ++n;
    return n;
  };
  d.frame();
  ASSERT_EQ(d.be.canvases.size(), 2u);
  const std::uint64_t rev = d.be.canvases[1].revision;
  EXPECT_EQ(lines_in(d.be.canvases[1], own), 1);
  EXPECT_EQ(lines_in(d.be.canvases[1], slot(kUiSlotsDark[1])), 1) << "by its place in the list";
  EXPECT_EQ(lines_in(d.be.canvases[1], slot(kUiSlotsDark[5])), 1);

  const CanvasColor c0 = slot(0x12d06e), c1 = slot(0xc04bff), c5 = slot(0x00d5e0);
  d.be.themed = {{UiRole::c0, c0}, {UiRole::c1, c1}, {UiRole::c5, c5}};
  d.frame();
  EXPECT_NE(d.be.canvases[1].revision, rev) << "a new look: drawn again";
  EXPECT_EQ(lines_in(d.be.canvases[1], own), 1) << "its own colour wins";
  EXPECT_EQ(lines_in(d.be.canvases[1], c1), 1);
  EXPECT_EQ(lines_in(d.be.canvases[1], c5), 1);
  EXPECT_EQ(lines_in(d.be.canvases[1], c0), 0) << "the first series has its own";
  EXPECT_EQ(lines_in(d.be.canvases[1], slot(kUiSlotsDark[1])), 0);
  EXPECT_EQ(lines_in(d.be.canvases[0], c1), 1) << "the legend's swatch too";
  const std::uint64_t themed = d.be.canvases[1].revision;
  d.frame();
  EXPECT_EQ(d.be.canvases[1].revision, themed) << "the same look: the drawing kept";

  PicDoc p(plot("Signal", "sig", 0.0, 1.0, "", 50.0));
  put(p.app, "doc.sig", "0,1,0,1");
  p.be.themed = {{UiRole::c0, c0}};
  p.frame();
  ASSERT_EQ(p.be.canvases.size(), 1u);
  int line = 0;
  for (const CanvasPrim &q : p.be.canvases[0].prims)
    if (const auto *s = std::get_if<CanvasStroke>(&q.what))
      line += s->rgba == canvas_pack(c0) ? 1 : 0;
  EXPECT_EQ(line, 1) << "a plot's line is the look's c0";
}

// A readout taller or wider than the box is a tooltip, whole: the canvas would cut it.
TEST(AriadneChart, AReadoutTooBigForTheChartIsATooltip) {
  const CanvasColor panel{0.1f, 0.2f, 0.3f, 1.0f};
  const auto panels = [&](const std::vector<CanvasPrim> &prims) {
    int n = 0;
    for (const CanvasPrim &p : prims)
      if (const auto *f = std::get_if<CanvasFill>(&p.what))
        n += canvas_pack(f->color) == canvas_pack(panel);
    return n;
  };
  std::vector<ChartSeriesBind> many;
  PicDoc few(chart("Few", "", {{"s0", "s0", ""}, {"s1", "s1", ""}}));
  std::vector<std::string> names;
  for (int i = 0; i < 12; ++i) {
    names.push_back("s" + std::to_string(i));
    many.push_back({names.back(), names.back(), ""});
  }
  PicDoc d(chart("Many", "", many));
  for (PicDoc *p : {&few, &d}) {
    for (const std::string &n : names)
      put(p->app, "doc." + n, "1,2,3");
    p->be.themed = {{UiRole::raised, panel}};
    p->be.pointer_on = 1;
    p->be.pointer.hovered = true;
    p->be.pointer.x = 200.0f;
    p->be.pointer.y = 30.0f;
    p->frame();
  }
  EXPECT_EQ(few.be.tooltip, "");
  EXPECT_EQ(panels(few.be.canvases[1].prims), 1);
  EXPECT_EQ(panels(d.be.canvases[1].prims), 0);
  for (const std::string &n : names)
    EXPECT_NE(d.be.tooltip.find("\n" + n + ": "), std::string::npos) << n;

  PicDoc p(plot("Spark", "sig", 0.0, 1.0, "", 16.0)); // a sparkline a line tall
  put(p.app, "doc.sig", "0,1,0,1");
  p.be.pointer_on = 0;
  p.be.pointer.hovered = true;
  p.be.pointer.x = 5.0f;
  p.be.pointer.y = 8.0f;
  p.frame();
  EXPECT_EQ(p.be.tooltip, "0: 0");
  EXPECT_EQ(text_with(p.be.canvases[0].prims, "0: 0"), nullptr);
}

// A new font (a `font:` around the chart, a theme's, another UI size) lays a kept chart out again,
// even one whose digits are as wide as the last one's.
TEST(AriadneChart, ANewFontLaysAKeptChartOutAgain) {
  Widget w = chart("Loss", "learn");
  w.x_label = "step";
  PicDoc d(std::move(w));
  seed_two(d.app);
  d.frame();
  const std::uint64_t rev = d.be.canvases[1].revision;
  const float width = text_with(d.be.canvases[1].prims, "step")->box_w;
  d.be.letter_em = 0.75f;
  d.frame();
  EXPECT_NE(d.be.canvases[1].revision, rev);
  EXPECT_GT(text_with(d.be.canvases[1].prims, "step")->box_w, width);
}

// legend: right puts the legend in a column inside the chart's one canvas, which carries the
// label; a click on an entry there hides its series from the next frame. Each entry's swatch is a
// stroke as wide as its series' line, and stays (dimmed) while its series is hidden.
TEST(AriadneChart, ALegendAtTheRightIsAColumn) {
  Widget w = chart("Loss", "learn");
  w.legend = ChartLegend::Right;
  PicDoc d(std::move(w));
  seed_two(d.app);
  d.frame();
  ASSERT_EQ(d.be.canvases.size(), 1u);
  EXPECT_EQ(d.be.canvases[0].label, "Loss");
  const CanvasText *held = text_with(d.be.canvases[0].prims, "held-out");
  ASSERT_NE(held, nullptr);
  EXPECT_GT(held->x, 300.0f) << "at the right";
  EXPECT_EQ(strokes(d.be.canvases[0].prims, 2.0f), 4) << "two swatches, two lines";
  d.be.pointer_on = 0;
  d.be.pointer = click_on(*held);
  d.frame();
  d.be.pointer_on = -1;
  d.frame();
  EXPECT_EQ(strokes(d.be.canvases[0].prims, 2.0f), 3) << "two swatches and train's line";
}

// No series, or none with a finite point: the chart says so.
TEST(AriadneChart, AnEmptyChartSaysSo) {
  PicDoc d(chart("Loss", "learn"));
  d.frame();
  ASSERT_EQ(d.be.canvases.size(), 1u) << "no legend for no series";
  EXPECT_NE(text_with(d.be.canvases[0].prims, "no series"), nullptr);
  put(d.app, "doc.learn.s.0.x", "0,1");
  put(d.app, "doc.learn.s.0.y", ",");
  d.frame();
  EXPECT_NE(text_with(d.be.canvases[0].prims, "no data"), nullptr);
}

// A log axis drops what it cannot show: a value at or under 0 is a gap, never a point off the
// chart.
TEST(AriadneChart, ALogAxisDrawsNoPointAtOrUnderZero) {
  Widget w = chart("Loss", "learn");
  w.log_y = "1";
  PicDoc d(std::move(w));
  put(d.app, "doc.learn.s.0.x", "0,1,2,3,4");
  put(d.app, "doc.learn.s.0.y", "1,0.1,0,0.01,-1");
  d.frame();
  ASSERT_FALSE(d.be.canvases.empty());
  for (const CanvasPrim &p : d.be.canvases.back().prims)
    if (const auto *s = std::get_if<CanvasStroke>(&p.what))
      for (float v : s->xy)
        EXPECT_TRUE(std::isfinite(v));
  EXPECT_NE(text_with(d.be.canvases.back().prims, "0.1"), nullptr) << "a decade";
}

// plot: is a canvas the line's width less its label, which follows it; `height` tall; its values
// a line (fitted, with no range); the pointer reads out the value nearest it.
TEST(AriadneChart, APlotIsACanvasBesideItsLabel) {
  PicDoc d(plot("Signal", "sig", -1.5, 1.5, "cap", 50.0)); // overlay: the caption at doc.cap
  put(d.app, "doc.sig", "0,1,0,-1,0,1,0,-1");
  put(d.app, "doc.cap", "sine");
  d.frame();
  ASSERT_EQ(d.be.canvases.size(), 1u);
  const auto &c = d.be.canvases[0];
  EXPECT_EQ(c.label, "Signal");
  EXPECT_TRUE(c.line_width && c.label_beside && c.has_text_form);
  EXPECT_EQ(c.h, 50.0f);
  EXPECT_EQ(strokes(c.prims, 1.0f), 1) << "its values, a hairline";
  EXPECT_NE(text_with(c.prims, "sine"), nullptr) << "the overlay";
  d.be.pointer_on = 0;
  d.be.pointer.hovered = true;
  d.be.pointer.x = 4.0f + 3.0f * (400.0f - 8.0f) / 7.0f; // the fourth value's x
  d.be.pointer.y = 25.0f;
  d.frame();
  EXPECT_NE(text_with(d.be.canvases[0].prims, "3: -1"), nullptr);
}

// A backend that draws no picture shows a plot's text form: as before CV8a, a sparkline of the
// last 32 values over the range (with none, fitted to them), the newest value and the range.
TEST(AriadneChart, APlotsTextFormIsASparkline) {
  ChartBackend be;
  cvc::app app;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_root(
      group({window("W", {plot("Signal", "sig", -1.5, 1.5, "cap"), plot("Walk", "walk")})}));
  put(app, "doc.sig", "0,1,0,-1");
  put(app, "doc.cap", "sine");
  put(app, "doc.walk", "2,4");
  rt.render();
  EXPECT_EQ(be.lines, (std::vector<std::string>{"Signal: sine [=*=_] -1 (-1.5..1.5)",
                                                "Walk: [ #] 4 (2..4)"}));
}

// A plot's title computes as a chart's does: its text form's label is the expression's text, a
// row's own under repeat: ({i} filled in first). One that only starts with '(' stays as written.
TEST(AriadneChart, APlotsTitleThatIsAnExpressionIsComputed) {
  ChartBackend be;
  cvc::app app;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  Widget p = plot(R"((string.join (list (state-get "hosts.{i}.name") "tx") " "))", "hosts.{i}.tx");
  p.repeat = "2";
  rt.set_root(group({window("W", {std::move(p), plot("(beta) Walk", "walk")})}));
  put(app, "doc.hosts.0.name", "web01");
  put(app, "doc.hosts.0.tx", "1,3");
  put(app, "doc.hosts.1.name", "web02");
  put(app, "doc.hosts.1.tx", "2,4");
  put(app, "doc.walk", "2,4");
  rt.render();
  EXPECT_EQ(be.lines,
            (std::vector<std::string>{"web01 tx: [ #] 3 (1..3)", "web02 tx: [ #] 4 (2..4)",
                                      "(beta) Walk: [ #] 4 (2..4)"}));
}

// Drawn as pictures, a computed title is the canvases' label while their ids stay put: the
// chart's are "canvas" under the chart's own id, the plot's is its title as written. So a title
// that changes keeps what a backend keys on them (ImGui's press under way, a terminal's layout and
// picture).
TEST(AriadneChart, AComputedTitleKeepsItsCanvasesIds) {
  const std::string title = R"((state-get "h.name"))";
  PicDoc d(group({chart(title, "learn"), plot(title, "sig")}));
  seed_two(d.app);
  put(d.app, "doc.sig", "1,2,3");
  for (const char *name : {"web01", "web02"}) {
    put(d.app, "doc.h.name", name);
    d.frame();
    ASSERT_EQ(d.be.canvases.size(), 3u) << "the legend on top, the chart, the plot";
    const auto &legend = d.be.canvases[0], &body = d.be.canvases[1], &line = d.be.canvases[2];
    EXPECT_EQ(legend.label, name) << "the legend on top carries the title";
    EXPECT_EQ(line.label, name);
    EXPECT_EQ(legend.id, "canvas");
    EXPECT_EQ(body.id, "canvas");
    EXPECT_EQ(line.id, title);
  }
}

// Drawn as a picture, a windowed chart's line reaches the plot's left edge (where the frame and
// grid begin), and a click there picks the first sample in the window, never the point the edge
// added.
TEST(AriadneChart, AWindowedLineReachesTheEdgeAndPicksASample) {
  Widget w = chart("C", "p");
  w.x_span = "35";
  w.pick = "seek";
  PicDoc d(std::move(w));
  seed_ramp(d.app);
  d.frame();
  ASSERT_EQ(d.be.canvases.size(), 1u);
  const auto min_x = [](const std::vector<CanvasPrim> &prims, float width_px) {
    float m = 1e9f;
    for (const CanvasPrim &p : prims)
      if (const auto *s = std::get_if<CanvasStroke>(&p.what); s && s->width_px == width_px)
        for (std::size_t k = 0; k + 1 < s->xy.size(); k += 2)
          m = std::min(m, s->xy[k]);
    return m;
  };
  const float plot_x0 = min_x(d.be.canvases[0].prims, 1.0f);
  EXPECT_NEAR(min_x(d.be.canvases[0].prims, 2.0f), plot_x0, 0.01f)
      << "the line begins at the plot's left edge";
  d.be.pointer_on = 0;
  d.be.pointer = CanvasEvent{};
  d.be.pointer.hovered = d.be.pointer.clicked = true;
  d.be.pointer.x = plot_x0 + 1.0f;
  d.be.pointer.y = 60.0f;
  d.frame();
  EXPECT_EQ(get(d.app, "doc.seek"), "70") << "the first sample, not the edge's 65";
}

// ---- x_zoom: the wheel zooms the window, a drag pans it, a double-click follows -------------

namespace {

// A PicDoc of a chart over the ramp (x 0..100), with x_zoom and its view at doc.view.
struct ZoomDoc : PicDoc {
  float plot_x0 = 0.0f, plot_x1 = 0.0f; // the plot's left and right edges, px
  explicit ZoomDoc(const std::string &span, bool view = true)
      : PicDoc([&] {
          Widget w = chart("C", "p");
          w.x_span = span;
          if (view)
            w.x_view = "view";
          w.x_zoom = true;
          return w;
        }()) {
    seed_ramp(app);
    frame();
    plot_x0 = 1e9f;
    for (const CanvasPrim &p : be.canvases.at(0).prims)
      if (const auto *s = std::get_if<CanvasStroke>(&p.what); s && s->width_px == 1.0f)
        for (std::size_t k = 0; k + 1 < s->xy.size(); k += 2) {
          plot_x0 = std::min(plot_x0, s->xy[k]);
          plot_x1 = std::max(plot_x1, s->xy[k]);
        }
  }
  float mid() const { return 0.5f * (plot_x0 + plot_x1); }
  // One frame with this pointer event over the chart, then none.
  void with(const CanvasEvent &e) {
    be.pointer_on = 0;
    be.pointer = e;
    be.pointer.hovered = true;
    if (be.pointer.y == 0.0f)
      be.pointer.y = 60.0f;
    frame();
    be.pointer_on = -1;
    frame(); // the view applies from the next frame
  }
  CanvasEvent wheel(float notches, float x) const {
    CanvasEvent e;
    e.wheel = notches;
    e.x = x;
    return e;
  }
  const ChartSpec &spec() const { return be.charts.back().second; }
};

} // namespace

// The wheel over the plot zooms the window by 1.25 a notch. While it follows, its right edge stays
// on the newest x; the span is written to the x_view and its hi left empty. Out, it stops at the
// data's extent; in, at a thousandth of it.
TEST(AriadneChart, TheWheelZoomsAFollowingWindow) {
  ZoomDoc d("40");
  EXPECT_TRUE(d.be.canvases[0].takes_wheel) << "x_zoom: the chart's canvas takes the wheel";
  d.with(d.wheel(1.0f, d.mid()));
  EXPECT_EQ(get(d.app, "doc.view.span"), "32");
  EXPECT_EQ(get(d.app, "doc.view.hi"), "");
  EXPECT_EQ(d.spec().x_lo, 68.0);
  EXPECT_EQ(d.spec().x_hi, 100.0);
  for (int k = 0; k < 20; ++k)
    d.with(d.wheel(-1.0f, d.mid()));
  EXPECT_EQ(get(d.app, "doc.view.span"), "100") << "out to the data's extent, no further";
  for (int k = 0; k < 60; ++k)
    d.with(d.wheel(1.0f, d.mid()));
  EXPECT_EQ(get(d.app, "doc.view.span"), "0.1") << "in to a thousandth of it";
}

// Held still (a view's hi), the wheel zooms about the x under the pointer: that x stays where it
// is on the plot.
TEST(AriadneChart, TheWheelZoomsAHeldWindowAboutThePointer) {
  ZoomDoc d("40");
  put(d.app, "doc.view.hi", "60");
  d.frame();
  ASSERT_EQ(d.spec().x_lo, 20.0);
  const float px = d.plot_x0 + 0.25f * (d.plot_x1 - d.plot_x0);
  const double at = 20.0 + 0.25 * 40.0; // the x under it
  d.with(d.wheel(1.0f, px));
  EXPECT_EQ(get(d.app, "doc.view.span"), "32");
  const double hi = std::stod(get(d.app, "doc.view.hi"));
  EXPECT_NEAR(hi, at + (60.0 - at) * 0.8, 0.5);
  EXPECT_NEAR((at - d.spec().x_lo) / 32.0, 0.25, 0.02) << "the x under the pointer stays put";
}

// A drag pans the window and holds it: dragged right, it shows older x, its hi written; dragged
// back to the newest x, it follows again (hi empty). A double-click follows again too, at its span.
TEST(AriadneChart, ADragPansAndADoubleClickFollows) {
  ZoomDoc d("40");
  const float w = d.plot_x1 - d.plot_x0;
  CanvasEvent e;
  e.x = d.mid();
  e.drag_started = true;
  d.be.pointer_on = 0;
  d.be.pointer = e;
  d.be.pointer.hovered = true;
  d.be.pointer.y = 60.0f;
  d.frame();
  e = CanvasEvent{};
  e.x = d.mid() + 0.25f * w;
  e.dx = 0.25f * w; // a quarter of the plot: 10 of x
  e.dragging = true;
  d.be.pointer = e;
  d.be.pointer.hovered = true;
  d.be.pointer.y = 60.0f;
  d.frame();
  EXPECT_NEAR(std::stod(get(d.app, "doc.view.hi")), 90.0, 0.01);
  EXPECT_EQ(get(d.app, "doc.view.span"), "40");
  e.dx = -0.5f * w; // past the newest x
  e.drag_ended = true;
  e.dragging = false;
  d.be.pointer = e;
  d.be.pointer.hovered = true;
  d.frame();
  EXPECT_EQ(get(d.app, "doc.view.hi"), "") << "back at the newest x: it follows";
  d.be.pointer_on = -1;

  put(d.app, "doc.view.hi", "50");
  d.frame();
  CanvasEvent dbl;
  dbl.x = d.mid();
  dbl.drag_started = true;
  dbl.clicks = 2; // the second press of a double-click (CV8c)
  d.with(dbl);
  EXPECT_EQ(get(d.app, "doc.view.hi"), "");
  EXPECT_EQ(d.spec().x_hi, 100.0);
}

// Without an x_view the Runtime keeps the chart's view itself: the window zooms, and nothing is
// written to state. Without x_zoom the chart's canvas does not take the wheel, and a wheel
// changes nothing.
TEST(AriadneChart, AViewKeptWithoutAnXViewAndNoZoomWithoutXZoom) {
  ZoomDoc d("40", /*view=*/false);
  d.with(d.wheel(1.0f, d.mid()));
  EXPECT_EQ(d.spec().x_lo, 68.0) << "zoomed";
  EXPECT_EQ(get(d.app, "doc.view.span"), "");

  Widget w = chart("C", "p");
  w.x_span = "40";
  w.x_view = "view";
  PicDoc n(std::move(w));
  seed_ramp(n.app);
  n.frame();
  EXPECT_FALSE(n.be.canvases[0].takes_wheel);
  n.be.pointer_on = 0;
  n.be.pointer.hovered = true;
  n.be.pointer.wheel = 1.0f;
  n.be.pointer.x = 200.0f;
  n.be.pointer.y = 60.0f;
  n.frame();
  n.frame();
  EXPECT_EQ(get(n.app, "doc.view.span"), "");
  EXPECT_EQ(n.be.charts.back().second.x_lo, 60.0);
}

// From a document: x_zoom: true is the spec's x_zoom, off without it.
TEST(AriadneChart, XZoomFromADocument) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  LoadResult r = load_string(app, R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - chart: A
        bind: a
        x_span: 10
        x_zoom: true
      - chart: B
        bind: b
)");
  ASSERT_TRUE(r.ok) << r.error;
  ChartBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_root(r.root);
  put(app, "doc.a.s.0.y", "1,2");
  put(app, "doc.b.s.0.y", "1,2");
  rt.render();
  ASSERT_EQ(be.charts.size(), 2u);
  EXPECT_TRUE(be.charts[0].second.x_zoom);
  EXPECT_FALSE(be.charts[1].second.x_zoom);
}

// ---- overview: a range selector over the x_view's window ----------------------------------

namespace {

// An overview of the ramp (x 0..100) over doc.view, and a chart on the same view below it.
struct BrushDoc : PicDoc {
  float x0 = 0.0f, x1 = 0.0f; // the overview's plot, px
  BrushDoc()
      : PicDoc([] {
          Widget o = chart("O", "p");
          o.overview = true;
          o.x_span = "40";
          o.x_view = "view";
          o.plot_height = 48.0;
          Widget c = chart("C", "p");
          c.x_span = "40";
          c.x_view = "view";
          return group({o, c});
        }()) {
    seed_ramp(app);
    frame();
    x0 = 1e9f;
    x1 = -1e9f;
    for (const CanvasPrim &p : be.canvases.at(0).prims)
      if (const auto *s = std::get_if<CanvasStroke>(&p.what); s && s->width_px == 1.0f)
        for (std::size_t k = 0; k + 1 < s->xy.size(); k += 2) {
          x0 = std::min(x0, s->xy[k]);
          x1 = std::max(x1, s->xy[k]);
        }
  }
  float px(double x) const { return x0 + static_cast<float>(x / 100.0) * (x1 - x0); }
  float per(double dx) const { return static_cast<float>(dx / 100.0) * (x1 - x0); }
  void event(const CanvasEvent &e) {
    be.pointer_on = 0;
    be.pointer = e;
    be.pointer.hovered = true;
    be.pointer.y = 24.0f;
    frame();
  }
  // A press at x, dragged by dx of x, then released; then a frame for the view to apply.
  void drag(double x, double dx) {
    CanvasEvent e;
    e.x = px(x);
    e.drag_started = true;
    event(e);
    e = CanvasEvent{};
    e.x = px(x + dx);
    e.dx = per(dx);
    e.dragging = true;
    event(e);
    e.dragging = false;
    e.drag_ended = true;
    event(e);
    be.pointer_on = -1;
    frame();
  }
  const ChartSpec &overview() const { return be.charts.at(0).second; }
  const ChartSpec &below() const { return be.charts.at(1).second; }
  std::string view(const char *k) const { return get(const_cast<cvc::app &>(app), k); }
};

} // namespace

// An overview is the whole extent (its series uncut), one canvas with no legend, under a brush
// over the x_view's window; the chart on the same view shows that window.
TEST(AriadneChart, AnOverviewShowsTheWholeExtentUnderItsBrush) {
  BrushDoc d;
  const ChartSpec &o = d.overview();
  EXPECT_TRUE(o.overview);
  EXPECT_FALSE(o.has_x_window);
  EXPECT_EQ(o.series[0].x.size(), 11u) << "uncut";
  EXPECT_EQ(o.x_lo, 60.0);
  EXPECT_EQ(o.x_hi, 100.0);
  const ChartBounds b = chart_bounds(o);
  EXPECT_EQ(b.x0, 0.0);
  EXPECT_EQ(b.x1, 100.0);
  EXPECT_EQ(d.be.canvases.size(), 2u) << "the overview's canvas, then the chart's";
  EXPECT_EQ(d.below().x_lo, 60.0);
}

// Dragging the brush moves it (held: the view's hi set), the chart below with it; dragging its
// left edge widens it, still following; dragging its right edge in holds it; a press outside
// centres it there; a double-click follows the newest x again.
TEST(AriadneChart, AnOverviewsBrushMovesResizesAndFollows) {
  BrushDoc d;
  d.drag(80.0, -20.0);
  EXPECT_EQ(d.view("doc.view.span"), "40");
  EXPECT_NEAR(std::stod(d.view("doc.view.hi")), 80.0, 1e-6);
  EXPECT_NEAR(d.below().x_lo, 40.0, 1e-6) << "the chart on the view follows the brush";
  EXPECT_NEAR(d.overview().x_lo, 40.0, 1e-6);

  put(d.app, "doc.view.hi", "");
  put(d.app, "doc.view.span", "40");
  d.frame();
  d.drag(60.0, -10.0); // the left edge
  EXPECT_NEAR(std::stod(d.view("doc.view.span")), 50.0, 1e-6);
  EXPECT_EQ(d.view("doc.view.hi"), "") << "its right edge still at the newest x: following";

  d.drag(100.0, -10.0); // the right edge
  EXPECT_NEAR(std::stod(d.view("doc.view.hi")), 90.0, 1e-6);
  EXPECT_NEAR(std::stod(d.view("doc.view.span")), 40.0, 1e-6);

  CanvasEvent e;
  e.x = d.px(10.0); // outside the brush: centred there, kept inside the extent
  e.drag_started = true;
  d.event(e);
  d.be.pointer_on = -1;
  d.frame();
  EXPECT_NEAR(std::stod(d.view("doc.view.hi")), 40.0, 1e-6) << "[0, 40]: no further left";

  CanvasEvent dbl;
  dbl.x = d.px(20.0);
  dbl.drag_started = true;
  dbl.clicks = 2; // the second press of a double-click (CV8c)
  d.event(dbl);
  d.be.pointer_on = -1;
  d.frame();
  EXPECT_EQ(d.view("doc.view.hi"), "");
  EXPECT_EQ(d.below().x_hi, 100.0);
}

// The text form is one line, the brush's range of the data's; from a document, overview: true
// is 48 px tall by default and warns without an x_view.
TEST(AriadneChart, AnOverviewsTextFormAndItsLoad) {
  Widget o = chart("Overview", "p");
  o.overview = true;
  o.x_span = "40";
  o.x_view = "view";
  Doc d(std::move(o));
  d.be.use_default_chart = true;
  seed_ramp(d.app);
  d.frame();
  EXPECT_EQ(d.be.lines, (std::vector<std::string>{"Overview: x 60..100 of 0..100"}));

  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  cvc::app app;
  LoadResult r = load_string(app, R"(
meta: { name: T, min_libcvc: 3.4.0 }
windows:
  - window: W
    children:
      - chart: Lone
        bind: p
        overview: true
)");
  ASSERT_TRUE(r.ok) << r.error;
  bool warned = false;
  for (const std::string &m : r.warnings)
    warned = warned || m.find("chart 'Lone' overview: has no x_view:") != std::string::npos;
  EXPECT_TRUE(warned);
  ChartBackend be;
  Runtime rt(app, "doc");
  rt.set_backend(&be);
  rt.set_root(r.root);
  put(app, "doc.p.s.0.y", "1,2");
  rt.render();
  ASSERT_EQ(be.charts.size(), 1u);
  EXPECT_TRUE(be.charts[0].second.overview);
  EXPECT_FLOAT_EQ(be.charts[0].second.height, 48.0f);
}

// The axis' ticks: nice steps; on a log axis whole decades (plain near 1, else 1e<e>), with the
// 2..9 between as unlabelled minor ticks over four decades or less; never "-0".
TEST(AriadneChart, AxisTicks) {
  std::vector<std::string> texts;
  for (const ChartAxisTick &t : chart_axis_ticks(0.0, 10.0, false, 5))
    texts.push_back(t.text);
  EXPECT_EQ(texts, (std::vector<std::string>{"0", "2", "4", "6", "8", "10"}));
  texts.clear();
  int minor = 0;
  for (const ChartAxisTick &t : chart_axis_ticks(-2.0, 0.0, true, 8)) {
    if (t.text.empty())
      ++minor;
    else
      texts.push_back(t.text);
  }
  EXPECT_EQ(texts, (std::vector<std::string>{"0.01", "0.1", "1"}));
  EXPECT_EQ(minor, 16);
  texts.clear();
  for (const ChartAxisTick &t : chart_axis_ticks(-12.0, 12.0, true, 4))
    texts.push_back(t.text);
  EXPECT_EQ(texts, (std::vector<std::string>{"1e-12", "1e-6", "1", "1e6", "1e12"}));
  EXPECT_EQ(chart_tick_text(-0.0), "0");
}

// A curve of more points than columns is thinned to at most four a column (the first, the lowest,
// the highest and the last), drawn the same.
TEST(AriadneChart, ThinningKeepsEachColumnsExtremes) {
  std::vector<double> xy;
  for (int i = 0; i < 100; ++i)
    xy.insert(xy.end(), {i / 10.0, static_cast<double>((i * 37) % 11)});
  const std::vector<double> thin = chart_thin(xy);
  EXPECT_LE(thin.size(), 2u * 4u * 10u);
  EXPECT_EQ(thin[0], xy[0]);
  EXPECT_EQ(thin[thin.size() - 2], xy[xy.size() - 2]);
  EXPECT_EQ(thin.back(), xy.back());
  double lo = 1e9, hi = -1e9;
  for (std::size_t k = 1; k < thin.size(); k += 2)
    lo = std::min(lo, thin[k]), hi = std::max(hi, thin[k]);
  EXPECT_EQ(lo, 0.0);
  EXPECT_EQ(hi, 10.0);
}

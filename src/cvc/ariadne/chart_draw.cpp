/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// chart: and plot: on the canvas's primitives (docs/roadmap/ARIADNE_CANVAS.md 13.2, CV8a), every
// backend's: Backend::chart and Backend::plot_lines lay the widget out in px for the box the
// backend gives it (CanvasSpec::prims_for, asked for once the box and the pointer are known), build
// its shapes with build_canvas, and hand them to Backend::canvas, which draws them natively (ImGui,
// the browser) or as a picture with its texts as cells (a terminal). Where no picture is drawn the
// widget's own text form stands in (CanvasSpec::text_form). The chart is ported from the ImGui
// drawing it replaces (chart_imgui.cpp, retired): top to bottom its label, its legend (on top, a
// canvas of its own above the chart's, or a column at the chart's right), then the chart: y ticks
// (log decades on a log axis), x ticks (times on a time axis) and the x label, the bands, the
// lines (broken at each gap), the markers and the cursor. Under the pointer, a crosshair, each
// shown series' nearest point and a readout; a click on a legend entry hides or shows its series,
// and with pick: a click picks the nearest x. Every length is a document px (a backend scales them
// with its UI).

#include "chart_draw.h"

#include "canvas_emit.h" // canvas_text_probe

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cvc {
namespace ariadne {

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

// The look, in document px.
constexpr float kSwatchW = 18.0f;    // a legend entry's swatch
constexpr float kSwatchGap = 4.0f;   // between its swatch and its name
constexpr float kEntrySpace = 16.0f; // between two entries of the legend on top
constexpr float kRowSpace = 4.0f;    // between two rows of a legend
constexpr float kColumnGap = 8.0f;   // between the chart and the legend at its right
constexpr float kTop = 4.0f, kRightPad = 14.0f, kTickGap = 4.0f, kMinPlotW = 40.0f;
constexpr float kXTickPx = 70.0f; // an x tick about every 70 px
constexpr float kLineW = 2.0f;    // a series' line
constexpr float kPointR = 2.5f;   // a points series' dots
constexpr float kCursorW = 2.0f, kCursorR = 5.0f;
constexpr float kNear = 6.0f; // a marker this near the pointer is read out
constexpr float kGrab = 6.0f; // an overview's brush edge this near a press is resized
constexpr float kHandleW = 4.0f; // an overview's brush handle
// The width a terminal's window that fits its content gives a chart and a plot (60 and 32
// columns of 8 px).
constexpr float kChartW = 480.0f, kPlotW = 256.0f;
// A plot's values inset from its frame, as ImGui's frame padding, and its line through the pixels'
// centres, as ImGui draws one.
constexpr float kPlotPadX = 4.0f, kPlotPadY = 3.0f, kPixelCentre = 0.5f;

// The colours, read from the backend once a call.
struct Look {
  CanvasColor text, muted, border, control, raised;
  bool has_control = false, has_raised = false;
  CanvasColor slots[8];
  CanvasColor plot, plot_hovered; // a plot's line, and its point under the pointer
  float rounding = 0.0f;
  float ts = 13.0f;   // the text size
  float lh = 15.6f;   // a line of text: 1.2 sizes, as a canvas's paragraph sets one
  float probe = 0.0f; // the font (canvas_text_probe), so a new one lays the chart out again
  bool terminal = false, unicode = true;
  float col = 8.0f; // a terminal's column, px (its row is lh)
};

CanvasColor color_of(const float v[4]) { return CanvasColor{v[0], v[1], v[2], v[3]}; }

Look look_of(const Backend &b) {
  Look lk;
  float v[4];
  float t[3];
  b.text_rgb(t);
  lk.text = b.ui_rgba(UiRole::text, v) ? color_of(v) : CanvasColor{t[0], t[1], t[2], 1.0f};
  lk.muted = b.ui_rgba(UiRole::muted, v) ? color_of(v) : CanvasColor{t[0], t[1], t[2], 0.6f};
  lk.border = b.ui_rgba(UiRole::border, v) ? color_of(v) : CanvasColor{t[0], t[1], t[2], 0.35f};
  lk.has_control = b.ui_rgba(UiRole::control, v);
  if (lk.has_control)
    lk.control = color_of(v);
  lk.has_raised = b.ui_rgba(UiRole::raised, v);
  if (lk.has_raised)
    lk.raised = color_of(v);
  for (int i = 0; i < 8; ++i) {
    if (b.ui_rgba(static_cast<UiRole>(static_cast<int>(UiRole::c0) + i), v)) {
      lk.slots[i] = color_of(v);
    } else {
      const unsigned c = kUiSlotsDark[i];
      lk.slots[i] = {((c >> 16) & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f, (c & 0xff) / 255.0f,
                     1.0f};
    }
  }
  lk.rounding = b.control_rounding();
  lk.ts = b.canvas_text_size();
  lk.lh = 1.2f * lk.ts;
  lk.probe = canvas_text_probe(b, lk.ts);
  lk.terminal = b.capabilities().terminal;
  lk.unicode = b.unicode_glyphs();
  lk.col = std::max(1.0f, b.measure_text("0", lk.ts)[0]);
  lk.plot = b.plot_rgba(false, v) ? color_of(v) : lk.slots[0];
  lk.plot_hovered = b.plot_rgba(true, v) ? color_of(v) : lk.plot;
  return lk;
}

// Everything the look adds to a drawing's key.
std::string look_key(const Look &lk) {
  std::string k;
  const auto add = [&](const CanvasColor &c) { k += std::to_string(canvas_pack(c)) + ","; };
  add(lk.text);
  add(lk.muted);
  add(lk.border);
  add(lk.has_control ? lk.control : CanvasColor{0, 0, 0, 0});
  add(lk.has_raised ? lk.raised : CanvasColor{0, 0, 0, 0});
  for (const CanvasColor &c : lk.slots)
    add(c);
  char buf[96];
  std::snprintf(buf, sizeof buf, "%g,%g,%.9g,%d%d", lk.rounding, lk.ts, lk.probe,
                lk.terminal ? 1 : 0, lk.unicode ? 1 : 0);
  return k + buf;
}

CanvasColor alpha(CanvasColor c, float a) {
  c.a = a;
  return c;
}

float text_w(const Backend &b, const Look &lk, const std::string &s) {
  return b.measure_text(s, lk.ts)[0];
}

// The upright rules of a chart, the first over the others in a terminal (rule).
enum class RuleKind { Cursor, Best, Marker, Crosshair };
struct TermRule {
  RuleKind kind;
  CanvasText text;
};

// A box in px: a point where its corners are one.
struct PxBox {
  float x0, y0, x1, y1;
};

// A list of shapes in drawing order (named by their place, so the order is theirs), with each
// hairline's width in px where it is not one.
struct Shapes {
  std::vector<CanvasShape> list;
  std::vector<float> width_px; // one a shape; 1 a hairline's
  std::vector<TermRule> rules; // a terminal's: texts, no shapes
  std::vector<PxBox> labels;   // the markers' labels, which the cursor's handle keeps clear of
  std::vector<PxBox> over;     // what is drawn over the rules: the marked points, the swatches

  CanvasShape &add(CanvasKind kind, float px = 1.0f) {
    CanvasShape s;
    s.name = std::to_string(list.size());
    s.kind = kind;
    s.ok = true;
    list.push_back(std::move(s));
    width_px.push_back(px);
    return list.back();
  }
  static void paint(CanvasShape &s, const CanvasColor *fill, const CanvasColor *stroke) {
    s.fill_given = s.stroke_given = true;
    if (fill) {
      s.fill.kind = CanvasPaint::Kind::Color;
      s.fill.color = *fill;
    }
    if (stroke) {
      s.stroke.kind = CanvasPaint::Kind::Color;
      s.stroke.color = *stroke;
    }
  }
  // A hairline from (ax, ay) to (bx, by), px wide, in a dash pattern (empty: solid).
  void line(double ax, double ay, double bx, double by, const CanvasColor &c, float px = 1.0f,
            std::vector<double> dash = {}) {
    CanvasShape &s = add(CanvasKind::Line, px);
    s.x1 = ax, s.y1 = ay, s.x2 = bx, s.y2 = by;
    s.dash = std::move(dash);
    paint(s, nullptr, &c);
  }
  void rect(double x, double y, double w, double h, const CanvasColor *fill,
            const CanvasColor *stroke, double r = 0.0) {
    if (!fill && !stroke) // a surface the backend has none for: its own background shows
      return;
    CanvasShape &s = add(CanvasKind::Rect);
    s.x = x, s.y = y, s.w = w, s.h = h, s.r = r;
    paint(s, fill, stroke);
  }
  void circle(double cx, double cy, double r, const CanvasColor &c) {
    CanvasShape &s = add(CanvasKind::Circle);
    s.cx = cx, s.cy = cy, s.r = r;
    paint(s, &c, nullptr);
  }
  void polygon(std::vector<double> pts, const CanvasColor &c) {
    CanvasShape &s = add(CanvasKind::Polygon);
    s.points = std::move(pts);
    paint(s, &c, nullptr);
  }
  CanvasShape &text(double x, double y, std::string t, const CanvasColor &c,
                    CanvasAnchor anchor = CanvasAnchor::Start,
                    CanvasBaseline baseline = CanvasBaseline::Top) {
    CanvasShape &s = add(CanvasKind::Text);
    s.x = x, s.y = y;
    s.text = std::move(t);
    s.anchor = anchor;
    s.baseline = baseline;
    paint(s, &c, nullptr);
    return s;
  }
};

// Whether a terminal's cell at (x, y), w x h px, has part of one of the boxes.
bool cell_has(const std::vector<PxBox> &boxes, float x, float y, float w, float h) {
  return std::any_of(boxes.begin(), boxes.end(), [&](const PxBox &b) {
    return b.x1 >= x && b.x0 < x + w && b.y1 >= y && b.y0 < y + h;
  });
}

// A terminal's rules leave their cells to what is drawn over them.
void clear_rules(CanvasText &t, const std::vector<PxBox> &over) {
  if (t.pieces.empty() || !(t.pieces[0].style & text_style::own))
    return;
  t.pieces.erase(std::remove_if(t.pieces.begin(), t.pieces.end(),
                                [&](const CanvasTextPiece &k) {
                                  return cell_has(over, t.x, t.y + k.line_y, t.box_w, k.line_h);
                                }),
                 t.pieces.end());
}

// The shapes built (in px: a canvas whose view is its box), each hairline at its width.
std::vector<CanvasPrim> build(const Backend &b, const Look &lk, Shapes &sh) {
  CanvasBuildOptions opt;
  opt.text_size = lk.ts;
  opt.text_color = lk.text;
  opt.measure = [&b](const std::string &t, float size) { return b.measure_text(t, size); };
  opt.measure_styled = [&b](const std::string &t, float size, unsigned style) {
    return b.measure_styled_text(t, size, style);
  };
  std::vector<std::string> warns;
  CanvasGeometry g = build_canvas(std::move(sh.list), opt, warns);
  for (CanvasPrim &p : g.prims) {
    auto *st = std::get_if<CanvasStroke>(&p.what);
    if (!st || p.shape < 0 || static_cast<std::size_t>(p.shape) >= g.shapes.size())
      continue;
    const std::size_t at = static_cast<std::size_t>(std::stoul(g.shapes[p.shape].name));
    if (at < sh.width_px.size())
      st->width_px = sh.width_px[at];
  }
  // In a cell the first text there wins over a rule (text_style::own): the labels, then the cursor.
  std::stable_sort(sh.rules.begin(), sh.rules.end(),
                   [](const TermRule &a, const TermRule &b) { return a.kind < b.kind; });
  for (TermRule &r : sh.rules) {
    clear_rules(r.text, sh.over);
    CanvasPrim p;
    p.what = std::move(r.text);
    g.prims.push_back(std::move(p));
  }
  return std::move(g.prims);
}

// Two revisions as one: equal only when both are, and never 0.
std::uint64_t mix(std::uint64_t a, std::uint64_t b) {
  return (a ^ (b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2))) | 1ull;
}

// ---- chart ----------------------------------------------------------------------------------

std::string series_key(const ChartSeries &s, std::size_t i) {
  return s.label.empty() ? "#" + std::to_string(i) : s.label;
}
std::string series_name(const ChartSeries &s, std::size_t i) {
  return s.label.empty() ? "series " + std::to_string(i) : s.label;
}

CanvasColor series_color(const ChartSeries &s, std::size_t i, const Look &lk) {
  if (s.has_rgb)
    return {s.rgb[0], s.rgb[1], s.rgb[2], 1.0f};
  const std::size_t slot = s.color >= 0 ? static_cast<std::size_t>(s.color) : i;
  return slot < 8 ? lk.slots[slot] : lk.muted; // never cycled: a slot past them draws muted
}

std::vector<double> dash_of(ChartLine line) {
  if (line == ChartLine::Dashed)
    return {6.0, 4.0};
  if (line == ChartLine::Dotted)
    return {1.5, 3.0};
  return {};
}

ChartLine marker_line(ChartMarkerKind k) {
  switch (k) {
  case ChartMarkerKind::Best:
    return ChartLine::Solid;
  case ChartMarkerKind::Elbow:
    return ChartLine::Dashed;
  case ChartMarkerKind::Plateau:
  case ChartMarkerKind::Note:
    break;
  }
  return ChartLine::Dotted;
}

// Where a marked point (3 px about (x, y)) takes a rule's cells: more than its outermost px.
PxBox dot_box(float x, float y) { return {x - 2.0f, y - 2.0f, x + 2.0f, y + 2.0f}; }

// An upright rule at x from y0 to y1 in the text's colour (c, fainter by its alpha). A terminal's
// own text colour has no RGB, and a fixed light one does not show on a light terminal, so there it
// is a column of text in that colour, a glyph a row (its pattern the glyph's), dimmed where c is
// fainter; the cursor's has its handle on the first row no label takes.
void rule(Shapes &sh, const Look &lk, RuleKind kind, float x, float y0, float y1,
          const CanvasColor &c, float px, ChartLine line = ChartLine::Solid) {
  if (!lk.terminal) {
    sh.line(x, y0, x, y1, c, px, dash_of(line));
    return;
  }
  const float row = lk.lh;
  int first = static_cast<int>(std::ceil(y0 / row - 0.5f)); // the rows whose middle it passes
  int last = static_cast<int>(std::floor(y1 / row - 0.5f));
  if (last < first)
    first = last = static_cast<int>(std::floor(0.5f * (y0 + y1) / row));
  const char *glyph = lk.unicode ? "\xe2\x94\x82" : "|"; // │
  if (line == ChartLine::Dashed)
    glyph = lk.unicode ? "\xe2\x95\x8e" : ":"; // ╎
  else if (line == ChartLine::Dotted)
    glyph = lk.unicode ? "\xe2\x94\x8a" : "."; // ┊
  CanvasText t;
  t.x = std::floor(x / lk.col) * lk.col;
  t.y = static_cast<float>(first) * row;
  t.size_px = lk.ts;
  t.rgba = canvas_pack(lk.text);
  t.box_w = lk.col;
  t.box_h = static_cast<float>(last - first + 1) * row;
  bool handle = kind == RuleKind::Cursor;
  for (int r = first; r <= last; ++r) {
    CanvasTextPiece k;
    k.line_y = static_cast<float>(r - first) * row;
    k.line_h = row;
    k.text = glyph;
    if (handle && !cell_has(sh.labels, t.x, t.y + k.line_y, lk.col, row)) {
      k.text = lk.unicode ? "\xe2\x96\xbc" : "v"; // ▼
      handle = false;
    }
    k.y = k.line_y + 0.5f * (row - lk.ts);
    k.w = lk.col;
    k.size_px = lk.ts;
    k.rgba = t.rgba;
    k.style = text_style::own | (c.a < lk.text.a ? text_style::dim : 0u);
    t.text += k.text;
    t.pieces.push_back(std::move(k));
  }
  sh.rules.push_back({kind, std::move(t)});
}

// A point the chart can place: finite, and above 0 on a log axis.
bool placed(const ChartSpec &spec, double x, double y) {
  return std::isfinite(x) && std::isfinite(y) && (!spec.log_y || y > 0.0);
}

// The index of the placed point of `s` nearest `x`, or -1. A point an x window's edge added is
// none: it is drawn, but is no sample.
long nearest(const ChartSpec &spec, const ChartSeries &s, double x) {
  long best = -1;
  double d = std::numeric_limits<double>::infinity();
  for (std::size_t k = 0; k < s.x.size() && k < s.y.size(); ++k) {
    if (!placed(spec, s.x[k], s.y[k]) || (k < s.edge.size() && s.edge[k]))
      continue;
    const double e = std::fabs(s.x[k] - x);
    if (e < d) {
      d = e;
      best = static_cast<long>(k);
    }
  }
  return best;
}

double on_axis(const ChartSpec &spec, double v) { return spec.log_y ? std::log10(v) : v; }

// A legend's swatch: a short stroke of the series' line in its colour, or a dot for points.
void swatch(Shapes &sh, float x, float y, float h, const CanvasColor &c, ChartLine line) {
  const float my = y + 0.5f * h;
  if (line == ChartLine::Points)
    sh.circle(x + 0.5f * kSwatchW, my, 3.0, c);
  else
    sh.line(x, my, x + kSwatchW, my, c, kLineW, dash_of(line));
}

// A legend entry: its swatch and its name, dimmed while its series is hidden.
void legend_entry(Shapes &sh, const Backend &b, const Look &lk, const ChartSpec &spec,
                  std::size_t i, bool shown, float x, float y, ChartLayout &L) {
  const ChartSeries &s = spec.series[i];
  const std::string name = series_name(s, i);
  const CanvasColor c = series_color(s, i, lk);
  swatch(sh, x, y, lk.lh, shown ? c : alpha(c, 0.3f * c.a), s.line);
  sh.text(x + kSwatchW + kSwatchGap, y, name, shown ? lk.text : lk.muted);
  L.entries.push_back({i, x, y, x + kSwatchW + kSwatchGap + text_w(b, lk, name), y + lk.lh});
}

// The legend on top, laid out in a box `w` px wide: its entries flowing along rows, a new row
// where the next would pass the right edge. Its height for that.
float top_legend(Shapes *sh, const Backend &b, const Look &lk, const ChartSpec &spec,
                 const std::vector<char> &shown, float w, ChartLayout &L) {
  float x = 0.0f, y = 0.0f;
  for (std::size_t i = 0; i < spec.series.size(); ++i) {
    const float ew = kSwatchW + kSwatchGap + text_w(b, lk, series_name(spec.series[i], i));
    if (i > 0) {
      x += kEntrySpace;
      if (x + ew > w) {
        x = 0.0f;
        y += lk.lh + kRowSpace;
      }
    }
    if (sh)
      legend_entry(*sh, b, lk, spec, i, shown[i] != 0, x, y, L);
    x += ew;
  }
  return y + lk.lh;
}

// The legend column at the chart's right: its width.
float right_legend_w(const Backend &b, const Look &lk, const ChartSpec &spec) {
  float w = 0.0f;
  for (std::size_t i = 0; i < spec.series.size(); ++i)
    w = std::max(w, kSwatchW + kSwatchGap + text_w(b, lk, series_name(spec.series[i], i)));
  return w;
}

bool with_legend(const ChartSpec &spec) {
  return !spec.overview && spec.legend != ChartLegend::Off && spec.series.size() >= 2;
}

// The chart in a box of bw x bh px: its layout and its shapes (without the pointer's).
ChartLayout chart_shapes(const Backend &b, const Look &lk, const ChartSpec &spec,
                         const std::vector<char> &shown, float bw, float bh, Shapes &sh) {
  ChartLayout L;
  L.box_w = bw;
  L.box_h = bh;
  L.line_h = lk.lh;
  const std::size_t n = spec.series.size();
  // The chart, and the legend column beside it.
  const bool column = with_legend(spec) && spec.legend == ChartLegend::Right;
  const float col_w = column ? right_legend_w(b, lk, spec) : 0.0f;
  const float cw = std::max(bw - (column ? col_w + kColumnGap : 0.0f), 1.0f);
  sh.rect(0.0, 0.0, cw, bh, lk.has_control ? &lk.control : nullptr, nullptr, lk.rounding);
  if (column)
    for (std::size_t i = 0; i < n; ++i)
      legend_entry(sh, b, lk, spec, i, shown[i] != 0, cw + kColumnGap,
                   static_cast<float>(i) * (lk.lh + kRowSpace), L);

  const ChartBounds bd = chart_bounds(spec, shown);
  if (!bd.ok) {
    sh.text(0.5 * cw, 0.5 * bh, n == 0 ? "no series" : "no data", lk.muted, CanvasAnchor::Middle,
            CanvasBaseline::Middle);
    return L;
  }
  L.ok = true;

  // The axes: data ranges (a flat one widened), y padded by 5%.
  const bool timed = spec.x_time != ChartTime::Off;
  double xlo = bd.x0, xhi = bd.x1, ylo = bd.y0, yhi = bd.y1;
  if (!(xhi > xlo)) { // half an hour either side of one time
    const double half = timed ? 1800.0 : 0.5;
    xlo -= half, xhi += half;
  }
  if (!(yhi - ylo > 1e-12 * std::max(1.0, std::fabs(ylo))))
    ylo -= 0.5, yhi += 0.5;
  const double pad = 0.05 * (yhi - ylo);
  L.xlo = xlo, L.xhi = xhi, L.ylo = ylo - pad, L.yhi = yhi + pad;

  const float lh = lk.lh;
  // An overview is a strip: no y axis, no x label, no markers or cursor; its brush over all.
  const bool strip = spec.overview;
  const float bottom = lh + kTickGap + (spec.x_label.empty() || strip ? 0.0f : lh);
  const float plot_h = std::max(bh - kTop - bottom, strip ? 4.0f : lh);
  // A y tick about every 2.2 text sizes (as the ImGui chart spaced them by its font's).
  const std::vector<ChartAxisTick> yt =
      strip ? std::vector<ChartAxisTick>{}
            : chart_axis_ticks(L.ylo, L.yhi, spec.log_y,
                               std::max(2, static_cast<int>(plot_h / (2.2f * lk.ts))));
  float left = 0.0f;
  for (const ChartAxisTick &t : yt)
    left = std::max(left, text_w(b, lk, t.text));
  left += 2.0f * kTickGap;
  L.x0 = left;
  L.y0 = kTop;
  L.x1 = std::max(left + kMinPlotW, cw - kRightPad);
  L.y1 = kTop + plot_h;
  const int x_ticks = std::max(2, static_cast<int>((L.x1 - L.x0) / kXTickPx));
  std::vector<ChartAxisTick> xt;
  if (timed)
    for (ChartTick &t : chart_time_ticks(L.xlo, L.xhi, spec.x_time, x_ticks))
      xt.push_back({t.at, std::move(t.text)});
  else
    xt = chart_axis_ticks(L.xlo, L.xhi, false, x_ticks);

  // The grid and the tick labels, recessive.
  const CanvasColor grid = alpha(lk.border, 0.45f), minor = alpha(lk.border, 0.2f);
  for (const ChartAxisTick &t : yt) {
    const float y = L.Y(t.at);
    sh.line(L.x0, y, L.x1, y, t.text.empty() ? minor : grid);
    if (!t.text.empty())
      sh.text(L.x0 - kTickGap, y, t.text, lk.muted, CanvasAnchor::End, CanvasBaseline::Middle);
  }
  for (const ChartAxisTick &t : xt) { // a label at either end kept inside the box, not cut
    const float x = L.X(t.at), half = 0.5f * text_w(b, lk, t.text);
    sh.line(x, L.y0, x, L.y1, grid);
    if (x + half > cw)
      sh.text(cw, L.y1 + 2.0f, t.text, lk.muted, CanvasAnchor::End);
    else if (x - half < 0.0f)
      sh.text(0.0, L.y1 + 2.0f, t.text, lk.muted, CanvasAnchor::Start);
    else
      sh.text(x, L.y1 + 2.0f, t.text, lk.muted, CanvasAnchor::Middle);
  }
  sh.rect(L.x0, L.y0, L.x1 - L.x0, L.y1 - L.y0, nullptr, &grid);
  if (!spec.x_label.empty() && !strip)
    sh.text(0.5 * (L.x0 + L.x1), L.y1 + 2.0f + lh, spec.x_label, lk.muted, CanvasAnchor::Middle);

  // Bands under the lines: for each run of points that have one, its hi edge and back along lo.
  for (std::size_t i = 0; i < n; ++i) {
    const ChartSeries &s = spec.series[i];
    if (!shown[i] || s.lo.size() != s.y.size() || s.hi.size() != s.y.size())
      continue;
    const CanvasColor fill = alpha(series_color(s, i, lk), 0.3f);
    const auto edge = [&](std::size_t k, float &ya, float &yb) {
      if (k >= s.x.size() || !placed(spec, s.x[k], s.hi[k]))
        return false;
      const bool floor = spec.log_y && !(s.lo[k] > 0.0);
      if (!floor && !std::isfinite(s.lo[k]))
        return false;
      ya = floor ? L.y1 : L.Y(on_axis(spec, s.lo[k]));
      yb = L.Y(on_axis(spec, s.hi[k]));
      return true;
    };
    std::vector<double> up, down;
    const auto flush = [&] { // each edge thinned as a line is, so a dense band stays in budget
      if (up.size() >= 4) {
        up = chart_thin(up);
        down = chart_thin(down);
        for (std::size_t k = down.size(); k >= 2; k -= 2)
          up.insert(up.end(), {down[k - 2], down[k - 1]});
        sh.polygon(std::move(up), fill);
      }
      up.clear();
      down.clear();
    };
    for (std::size_t k = 0; k < s.y.size(); ++k) {
      float lo = 0, hi = 0;
      if (!edge(k, lo, hi)) {
        flush();
        continue;
      }
      const double x = L.X(s.x[k]);
      up.insert(up.end(), {x, hi});
      down.insert(down.end(), {x, lo});
    }
    flush();
  }

  // The lines: each series one shape, each run of finite points a subpath (a gap breaks it).
  for (std::size_t i = 0; i < n; ++i) {
    const ChartSeries &s = spec.series[i];
    if (!shown[i])
      continue;
    const CanvasColor c = series_color(s, i, lk);
    std::vector<CanvasPathSeg> path;
    std::vector<double> run;
    // The dots kept, one at most a cell 2r on a side: a dot that would overlap one kept is left
    // out (it would draw inside it), so a dense series never sweeps crossing edges.
    std::unordered_map<std::int64_t, std::pair<double, double>> kept;
    const auto overlaps = [&](double cx, double cy, double r) {
      const double cell = 2.0 * r;
      const std::int64_t gx = static_cast<std::int64_t>(std::floor(cx / cell));
      const std::int64_t gy = static_cast<std::int64_t>(std::floor(cy / cell));
      for (std::int64_t dy = -1; dy <= 1; ++dy)
        for (std::int64_t dx = -1; dx <= 1; ++dx) {
          const auto it = kept.find(((gx + dx) << 32) ^ (gy + dy));
          if (it != kept.end() && std::hypot(it->second.first - cx, it->second.second - cy) < cell)
            return true;
        }
      kept[(gx << 32) ^ gy] = {cx, cy};
      return false;
    };
    const auto flush = [&] {
      if (run.size() == 2 || s.line == ChartLine::Points) { // dots: a lone point, or points:
        const double r = s.line == ChartLine::Points ? kPointR : kLineW;
        for (std::size_t k = 0; k + 1 < run.size(); k += 2) {
          const double cx = run[k], cy = run[k + 1];
          if (overlaps(cx, cy, r))
            continue;
          path.push_back({'M', {cx + r, cy}});
          path.push_back({'A', {r, r, 0, 0, 1, cx - r, cy}});
          path.push_back({'A', {r, r, 0, 0, 1, cx + r, cy}});
          path.push_back({'Z', {}});
        }
      } else if (run.size() >= 4) {
        const std::vector<double> pts = chart_thin(run);
        path.push_back({'M', {pts[0], pts[1]}});
        for (std::size_t k = 2; k + 1 < pts.size(); k += 2)
          path.push_back({'L', {pts[k], pts[k + 1]}});
      }
      run.clear();
    };
    for (std::size_t k = 0; k < s.y.size() && k < s.x.size(); ++k) {
      if (!placed(spec, s.x[k], s.y[k])) {
        flush();
        continue;
      }
      run.push_back(L.X(s.x[k]));
      run.push_back(L.Y(on_axis(spec, s.y[k])));
    }
    flush();
    if (path.empty())
      continue;
    // A lone point is a dot in a line series too: its subpaths closed are filled, the others not.
    const bool filled = s.line == ChartLine::Points;
    bool any_dot = false;
    for (const CanvasPathSeg &seg : path)
      any_dot = any_dot || seg.op == 'Z';
    if (filled || !any_dot) {
      CanvasShape &p = sh.add(CanvasKind::Path, kLineW);
      p.path = std::move(path);
      if (filled)
        Shapes::paint(p, &c, nullptr);
      else {
        Shapes::paint(p, nullptr, &c);
        p.dash = dash_of(s.line);
      }
      continue;
    }
    // Lines and lone dots together: the dots a filled shape, the lines a stroked one.
    std::vector<CanvasPathSeg> lines, blobs;
    for (std::size_t k = 0; k < path.size();) {
      std::size_t e = k + 1;
      while (e < path.size() && path[e].op != 'M')
        ++e;
      std::vector<CanvasPathSeg> &to = path[e - 1].op == 'Z' ? blobs : lines;
      to.insert(to.end(), path.begin() + static_cast<std::ptrdiff_t>(k),
                path.begin() + static_cast<std::ptrdiff_t>(e));
      k = e;
    }
    if (!lines.empty()) {
      CanvasShape &p = sh.add(CanvasKind::Path, kLineW);
      p.path = std::move(lines);
      Shapes::paint(p, nullptr, &c);
      p.dash = dash_of(s.line);
    }
    CanvasShape &d = sh.add(CanvasKind::Path);
    d.path = std::move(blobs);
    Shapes::paint(d, &c, nullptr);
  }

  if (strip) { // the brush: what lies outside it dimmed, its frame and a handle at either edge
    const float bx0 = std::clamp(L.X(spec.x_lo), L.x0, L.x1);
    const float bx1 = std::clamp(L.X(spec.x_hi), L.x0, L.x1);
    const CanvasColor shade = alpha(lk.text, 0.2f * lk.text.a);
    if (bx0 > L.x0)
      sh.rect(L.x0, L.y0, bx0 - L.x0, L.y1 - L.y0, &shade, nullptr);
    if (bx1 < L.x1)
      sh.rect(bx1, L.y0, L.x1 - bx1, L.y1 - L.y0, &shade, nullptr);
    sh.rect(bx0, L.y0, std::max(bx1 - bx0, 1.0f), L.y1 - L.y0, nullptr, &lk.text);
    const float my = 0.5f * (L.y0 + L.y1), hh = std::min(6.0f, 0.5f * (L.y1 - L.y0));
    for (const float bx : {bx0, bx1})
      sh.rect(bx - kHandleW * 0.5f, my - hh, kHandleW, 2.0f * hh, &lk.text, nullptr, 1.0f);
    return L;
  }

  // The markers: a rule in the text colour, its pattern saying its kind, its label at the top.
  for (std::size_t j = 0; j < spec.markers.size(); ++j) {
    const ChartMarker &m = spec.markers[j];
    if (m.x < L.xlo || m.x > L.xhi)
      continue;
    const float x = L.X(m.x);
    const bool best = m.kind == ChartMarkerKind::Best;
    rule(sh, lk, best ? RuleKind::Best : RuleKind::Marker, x, L.y0, L.y1,
         best ? lk.text : alpha(lk.text, 0.7f * lk.text.a), best ? 1.5f : 1.0f,
         marker_line(m.kind));
    const std::string tag = m.label.empty() ? chart_marker_kind_name(m.kind) : m.label;
    const float tw = text_w(b, lk, tag);
    const float tx = x + tw + 4.0f > L.x1 ? x - tw - 3.0f : x + 3.0f;
    const float ty = L.y0 + 2.0f + static_cast<float>(j % 2) * lh;
    sh.text(tx, ty, tag, best ? lk.text : lk.muted);
    if (lk.terminal) { // its cells, on the row its middle is in
      const float cx = std::round(tx / lk.col) * lk.col;
      sh.labels.push_back({cx, ty + 0.5f * lh, cx + tw - 1.0f, ty + 0.5f * lh});
    }
  }
  // The play-head: a line with a handle at the top, so it is not taken for a marker.
  if (spec.has_cursor && spec.cursor >= L.xlo && spec.cursor <= L.xhi) {
    const float x = L.X(spec.cursor);
    rule(sh, lk, RuleKind::Cursor, x, L.y0, L.y1, lk.text, kCursorW);
    if (!lk.terminal)
      sh.polygon({x - kCursorR, L.y0, x + kCursorR, L.y0, x, L.y0 + 1.5f * kCursorR}, lk.text);
  }
  return L;
}

// An x read out: a time on a time axis.
std::string x_text(const ChartSpec &spec, const ChartLayout &L, double x) {
  return spec.x_time != ChartTime::Off ? chart_time_text(x, spec.x_time, L.xhi - L.xlo)
                                       : chart_tick_text(x);
}

// A line of a readout: its text, after a series' swatch where it has one. A slot's colour is chosen
// to be seen as a line, not read as text, so a name is never written in it.
struct ReadoutLine {
  std::string text;
  CanvasColor color;
  bool has_swatch = false;
  CanvasColor swatch_color;
  ChartLine line = ChartLine::Solid;
};

// A readout beside the pointer at (px, py), inside the box: a panel in the raised colour where the
// backend has one, framed. One the box has no room for is not drawn but returned as text, for the
// backend's tooltip, which the box does not cut.
std::string readout(Shapes &sh, const Backend &b, const Look &lk, float px, float py, float bw,
                    float bh, const std::vector<ReadoutLine> &lines) {
  if (lines.empty())
    return {};
  const auto indent = [](const ReadoutLine &l) {
    return l.has_swatch ? kSwatchW + kSwatchGap : 0.0f;
  };
  float w = 0.0f;
  for (const ReadoutLine &l : lines)
    w = std::max(w, indent(l) + text_w(b, lk, l.text));
  const float padx = 6.0f, pady = 4.0f, off = 12.0f;
  const float pw = w + 2.0f * padx, ph = static_cast<float>(lines.size()) * lk.lh + 2.0f * pady;
  if (pw > bw || ph > bh) {
    std::string tip;
    for (const ReadoutLine &l : lines)
      tip += (tip.empty() ? "" : "\n") + l.text;
    return tip;
  }
  float x = px + off, y = py + off;
  // Right of the pointer, else left of it; where neither has the room, against the edge that leaves
  // less of it over the pointer.
  if (const float over = x + pw - bw, left = px - off - pw; over > 0.0f)
    x = left > -over ? std::max(0.0f, left) : bw - pw;
  y = std::min(y, bh - ph);
  if (lk.has_raised)
    sh.rect(x, y, pw, ph, &lk.raised, &lk.border, lk.rounding);
  float ly = y + pady;
  for (const ReadoutLine &l : lines) {
    if (l.has_swatch) {
      swatch(sh, x + padx, ly, lk.lh, l.swatch_color, l.line);
      const float my = ly + 0.5f * lk.lh; // its cells, but one it only reaches into
      sh.over.push_back({x + padx + 2.0f, my, x + padx + kSwatchW - 2.0f, my});
    }
    sh.text(x + padx + indent(l), ly, l.text, l.color);
    ly += lk.lh;
  }
  return {};
}

// What the pointer at (px, py) adds over the chart: a crosshair, each shown series' nearest point
// and their readout (returned where the box has no room for it).
std::string chart_pointer(Shapes &sh, const Backend &b, const Look &lk, const ChartSpec &spec,
                          const std::vector<char> &shown, const ChartLayout &L, float px,
                          float py) {
  rule(sh, lk, RuleKind::Crosshair, px, L.y0, L.y1, alpha(lk.text, 0.35f), 1.0f);
  const double xm = L.x_at(px);
  std::vector<ReadoutLine> lines;
  if (spec.x_time != ChartTime::Off)
    lines.push_back({x_text(spec, L, xm), lk.text});
  else
    lines.push_back(
        {(spec.x_label.empty() ? "x" : spec.x_label) + " " + chart_tick_text(xm), lk.text});
  for (std::size_t i = 0; i < spec.series.size(); ++i) {
    if (!shown[i])
      continue;
    const ChartSeries &s = spec.series[i];
    const long k = nearest(spec, s, xm);
    if (k < 0)
      continue;
    const std::size_t u = static_cast<std::size_t>(k);
    const CanvasColor c = series_color(s, i, lk);
    const float x = L.X(s.x[u]), y = L.Y(on_axis(spec, s.y[u]));
    if (lk.has_control)
      sh.circle(x, y, 4.0, lk.control);
    sh.circle(x, y, 3.0, c);
    sh.over.push_back(dot_box(x, y));
    std::string row = series_name(s, i) + ": " + chart_tick_text(s.y[u]);
    if (u < s.lo.size() && u < s.hi.size() && std::isfinite(s.hi[u]))
      row += "  [" + chart_tick_text(s.lo[u]) + ", " + chart_tick_text(s.hi[u]) + "]";
    if (s.x[u] != xm)
      row += "  at " + x_text(spec, L, s.x[u]);
    lines.push_back({std::move(row), lk.text, true, c, s.line});
  }
  for (const ChartMarker &m : spec.markers)
    if (m.x >= L.xlo && m.x <= L.xhi && std::fabs(L.X(m.x) - px) <= kNear)
      lines.push_back({std::string(chart_marker_kind_name(m.kind)) +
                           (m.label.empty() ? "" : " " + m.label) + " at " + x_text(spec, L, m.x),
                       lk.muted});
  return readout(sh, b, lk, px, py, L.box_w, L.box_h, lines);
}

// The x of the nearest point of a shown series to x, or false.
bool pick_x(const ChartSpec &spec, const std::vector<char> &shown, double x, double &out) {
  double best = std::numeric_limits<double>::infinity();
  bool any = false;
  for (std::size_t i = 0; i < spec.series.size(); ++i) {
    if (!shown[i])
      continue;
    const long k = nearest(spec, spec.series[i], x);
    if (k >= 0 && std::fabs(spec.series[i].x[k] - x) < best) {
      best = std::fabs(spec.series[i].x[k] - x);
      out = spec.series[i].x[k];
      any = true;
    }
  }
  return any;
}

// A kept canvas's prims for this frame: its base, built again when `key` or the data moved, and
// what the pointer adds (`pointer` fills shapes; none while it adds nothing).
template <class Base, class Pointer>
const std::vector<CanvasPrim> *kept_prims(ChartCanvasKept &k, std::uint64_t data,
                                          const std::string &key, const Backend &b, const Look &lk,
                                          Base base, Pointer pointer, std::uint64_t &rev) {
  if (!k.built || k.data != data || k.key != key) {
    Shapes sh;
    k.layout = base(sh);
    k.base = build(b, lk, sh);
    k.base_rev = canvas_geometry_hash(k.base);
    k.data = data;
    k.key = key;
    k.built = true;
  }
  Shapes over;
  pointer(over, k.layout);
  if (over.list.empty() && over.rules.empty()) {
    k.drawn.clear();
    rev = k.base_rev;
    return &k.base;
  }
  std::vector<CanvasPrim> extra = build(b, lk, over);
  rev = mix(k.base_rev, canvas_geometry_hash(extra));
  k.drawn = k.base;
  if (!over.over.empty())
    for (CanvasPrim &p : k.drawn)
      if (auto *t = std::get_if<CanvasText>(&p.what))
        clear_rules(*t, over.over);
  for (CanvasPrim &p : extra)
    k.drawn.push_back(std::move(p));
  return &k.drawn;
}

// A number in full, so two that differ never read the same.
std::string exact(double v) {
  char buf[40];
  std::snprintf(buf, sizeof buf, "%.17g", v);
  return buf;
}

std::string box_key(float w, float h) {
  char buf[64];
  std::snprintf(buf, sizeof buf, "%.2fx%.2f", w, h);
  return buf;
}

// x_zoom on the plot (ChartSpec::x_zoom): the window `out` asks for. The wheel zooms its span by
// 1.25 a notch, about the pointer, or keeping its right edge on the newest x while it follows;
// within the data's extent and a thousandth of it. A drag pans it, which holds it still, until its
// right edge comes back to the newest x. A double-click follows the newest x again.
void zoom_and_pan(const ChartSpec &spec, const ChartLayout &L, const CanvasEvent &e, ChartDraw &d,
                  ChartEvent &out) {
  const double first = spec.x_first, last = spec.x_last, extent = last - first;
  const double lo = L.xlo, hi = L.xhi, span = hi - lo;
  const bool follows = !spec.has_x_window || spec.x_follow;
  const auto ask = [&](double new_span, double new_hi) {
    out.view = true;
    out.span = new_span;
    out.follow = !(new_hi < last);
    out.hi = out.follow ? last : new_hi;
  };
  const bool over = e.hovered && L.inside(e.x, e.y);
  if (e.drag_started && over && span > 0.0) { // a pan's start: where it began, px to x
    d.pan = true;
    d.pan_hi = hi;
    d.pan_x_per_px = span / std::max(L.x1 - L.x0, 1.0f);
  }
  if (d.pan && (e.dragging || e.drag_ended)) {
    if (e.dx != 0.0f)
      ask(span,
          std::clamp(d.pan_hi - e.dx * d.pan_x_per_px, std::min(first + 0.1 * span, last), last));
    if (e.drag_ended)
      d.pan = false;
    return;
  }
  if ((e.drag_started && e.clicks >= 2) && over) {
    ask(span, last);
  } else if (e.wheel != 0.0f && over && extent > 0.0 && span > 0.0) {
    const double next =
        std::clamp(span * std::pow(1.25, -static_cast<double>(e.wheel)), 1e-3 * extent, extent);
    if (follows) {
      ask(next, last);
    } else { // about the x under the pointer
      const double at = L.x_at(e.x);
      ask(next, std::min(at + (hi - at) * (next / span), last));
    }
  }
}

// An overview's brush (ChartSpec::overview): the window `out` asks for. A press on the brush moves
// it, on either edge (within kGrab px) resizes it, elsewhere centres it there first; a
// double-click follows the newest x again. It stays within the data's extent, at least a
// thousandth of it wide, and follows the newest x while its right edge is there.
void drag_brush(const ChartSpec &spec, const ChartLayout &L, const CanvasEvent &e, ChartDraw &d,
                ChartEvent &out) {
  const double first = spec.x_first, last = spec.x_last, extent = last - first;
  if (!(extent > 0.0))
    return;
  const double x_per_px = (L.xhi - L.xlo) / std::max(L.x1 - L.x0, 1.0f);
  const double least = 1e-3 * extent;
  const auto ask = [&](double lo, double hi) {
    out.view = true;
    out.span = hi - lo;
    out.follow = !(hi < last);
    out.hi = out.follow ? last : hi;
  };
  const auto moved = [&](double hi0, double span) { // the brush moved to end at hi0, kept wide
    const double hi = std::clamp(hi0, std::min(first + span, last), last);
    return std::make_pair(hi - span, hi);
  };
  const bool over =
      e.hovered && e.x >= L.x0 - kGrab && e.x <= L.x1 + kGrab && e.y >= L.y0 && e.y <= L.y1;
  if (e.drag_started && e.clicks >= 2 && over) {
    ask(last - (spec.x_hi - spec.x_lo), last);
    return;
  }
  if (e.drag_started && over) {
    const float bx0 = L.X(spec.x_lo), bx1 = L.X(spec.x_hi);
    d.brush_lo = spec.x_lo;
    d.brush_hi = spec.x_hi;
    if (std::fabs(e.x - bx1) <= kGrab) { // the right edge first: a brush at the end grows left
      d.brush_drag = 3;
    } else if (std::fabs(e.x - bx0) <= kGrab) {
      d.brush_drag = 2;
    } else {
      d.brush_drag = 1;
      if (e.x < bx0 || e.x > bx1) { // centred at the press, then moved from there
        const double span = d.brush_hi - d.brush_lo;
        std::tie(d.brush_lo, d.brush_hi) = moved(L.x_at(e.x) + 0.5 * span, span);
        ask(d.brush_lo, d.brush_hi);
      }
    }
  }
  if (d.brush_drag == 0 || !(e.dragging || e.drag_ended))
    return;
  const double dx = e.dx * x_per_px;
  if (d.brush_drag == 1) {
    const auto [lo, hi] = moved(d.brush_hi + dx, d.brush_hi - d.brush_lo);
    ask(lo, hi);
  } else if (d.brush_drag == 2) {
    ask(std::clamp(d.brush_lo + dx, first, d.brush_hi - least), d.brush_hi);
  } else {
    ask(d.brush_lo, std::clamp(d.brush_hi + dx, d.brush_lo + least, last));
  }
  if (e.drag_ended)
    d.brush_drag = 0;
}

// ---- plot -----------------------------------------------------------------------------------

// A plot in a box of bw x bh px: its frame, its curve and its overlay; under the pointer the value
// nearest it, marked and read out.
std::string plot_shapes(Shapes &sh, const Backend &b, const Look &lk,
                        const std::vector<float> &values, double lo, double hi,
                        const std::string &overlay, float bw, float bh, const CanvasEvent *ev) {
  sh.rect(0.0, 0.0, bw, bh, lk.has_control ? &lk.control : nullptr, nullptr, lk.rounding);
  const std::size_t n = values.size();
  double a = lo, z = hi;
  if (!(lo < hi) && n > 0) { // fitted to all the numbers
    a = z = values[0];
    for (float v : values)
      a = std::min<double>(a, v), z = std::max<double>(z, v);
  }
  const float x0 = kPlotPadX + kPixelCentre, x1 = std::max(bw - kPlotPadX + kPixelCentre, x0 + 1);
  const float y0 = kPlotPadY + kPixelCentre, y1 = std::max(bh - kPlotPadY + kPixelCentre, y0 + 1);
  const auto X = [&](std::size_t i) {
    return n > 1 ? x0 + (x1 - x0) * static_cast<float>(i) / static_cast<float>(n - 1) : x0;
  };
  const auto Y = [&](double v) {
    double f = z > a ? (v - a) / (z - a) : 0.5;
    f = std::clamp(f, 0.0, 1.0);
    return static_cast<float>(y1 - f * (y1 - y0));
  };
  if (n >= 2) {
    std::vector<double> xy;
    xy.reserve(2 * n);
    for (std::size_t i = 0; i < n; ++i)
      xy.insert(xy.end(), {X(i), Y(values[i])});
    CanvasShape &p = sh.add(CanvasKind::Polyline);
    p.points = chart_thin(xy);
    Shapes::paint(p, nullptr, &lk.plot);
  }
  if (!overlay.empty())
    sh.text(0.5 * bw, kPlotPadY, overlay, lk.text, CanvasAnchor::Middle);
  if (ev && ev->hovered && n > 0 && ev->x >= 0.0f && ev->x <= bw && ev->y >= 0.0f && ev->y <= bh) {
    const float f = n > 1 ? (ev->x - x0) / (x1 - x0) * static_cast<float>(n - 1) : 0.0f;
    const std::size_t i =
        static_cast<std::size_t>(std::clamp(std::lround(f), 0L, static_cast<long>(n) - 1));
    const float x = X(i), y = Y(values[i]);
    rule(sh, lk, RuleKind::Crosshair, x, y0, y1, alpha(lk.text, 0.35f), 1.0f);
    sh.circle(x, y, 3.0, lk.plot_hovered);
    sh.over.push_back(dot_box(x, y));
    char buf[64];
    std::snprintf(buf, sizeof buf, "%zu: %.4g", i, static_cast<double>(values[i]));
    return readout(sh, b, lk, ev->x, ev->y, bw, bh, {{buf, lk.text}});
  }
  return {};
}

} // namespace

float ChartLayout::X(double x) const {
  return static_cast<float>(x0 + (x - xlo) / (xhi - xlo) * (x1 - x0));
}
float ChartLayout::Y(double axis_v) const {
  return static_cast<float>(y1 - (axis_v - ylo) / (yhi - ylo) * (y1 - y0));
}
double ChartLayout::x_at(float px) const {
  return xlo + (px - x0) / static_cast<double>(x1 - x0) * (xhi - xlo);
}
int ChartLayout::entry_at(float px, float py) const {
  for (std::size_t i = 0; i < entries.size(); ++i)
    if (px >= entries[i].x0 && px <= entries[i].x1 && py >= entries[i].y0 && py <= entries[i].y1)
      return static_cast<int>(i);
  return -1;
}

std::string chart_tick_text(double v) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "%.6g", v == 0.0 ? 0.0 : v);
  return buf;
}

namespace {
// A decade's label: 10^e as a plain number near 1, else 1e<e>.
std::string decade_text(int e) {
  if (e >= -3 && e <= 4)
    return chart_tick_text(std::pow(10.0, e));
  return "1e" + std::to_string(e);
}
double nice_step(double range, int ticks) {
  const double raw = range / std::max(1, ticks);
  if (!(raw > 0.0) || !std::isfinite(raw))
    return 1.0;
  const double mag = std::pow(10.0, std::floor(std::log10(raw)));
  const double f = raw / mag;
  return (f <= 1.0 ? 1.0 : f <= 2.0 ? 2.0 : f <= 5.0 ? 5.0 : 10.0) * mag;
}
} // namespace

std::vector<ChartAxisTick> chart_axis_ticks(double lo, double hi, bool log, int max_ticks) {
  std::vector<ChartAxisTick> out;
  if (!(hi > lo))
    return out;
  if (log && hi - lo >= 1.0) {
    const int step = std::max(1, static_cast<int>(std::ceil((hi - lo) / std::max(1, max_ticks))));
    for (int e = static_cast<int>(std::ceil(lo)); e <= static_cast<int>(std::floor(hi)); ++e)
      if (e % step == 0)
        out.push_back({static_cast<double>(e), decade_text(e)});
    // A few decades: the 2..9 between them too, as fainter rules with no label.
    if (step == 1 && hi - lo <= 4.0)
      for (int e = static_cast<int>(std::floor(lo)); e <= static_cast<int>(std::ceil(hi)); ++e)
        for (int m = 2; m <= 9; ++m) {
          const double at = e + std::log10(static_cast<double>(m));
          if (at >= lo && at <= hi)
            out.push_back({at, std::string()});
        }
    return out;
  }
  const double a = log ? std::pow(10.0, lo) : lo, z = log ? std::pow(10.0, hi) : hi;
  const double step = nice_step(z - a, max_ticks);
  for (double v = std::ceil(a / step) * step; v <= z + step * 1e-9; v += step) {
    const double snapped = std::fabs(v) < step * 1e-9 ? 0.0 : v;
    if (log && !(snapped > 0.0))
      continue;
    out.push_back({log ? std::log10(snapped) : snapped, chart_tick_text(snapped)});
    if (out.size() > 64)
      break;
  }
  return out;
}

std::vector<double> chart_thin(const std::vector<double> &xy) {
  const std::size_t n = xy.size() / 2;
  if (n <= 4)
    return xy;
  std::vector<double> out;
  out.reserve(std::min(xy.size(), std::size_t(4096)));
  std::size_t k = 0;
  while (k < n) {
    const double col = std::floor(xy[2 * k]);
    std::size_t e = k + 1, lo = k, hi = k;
    while (e < n && std::floor(xy[2 * e]) == col) {
      if (xy[2 * e + 1] < xy[2 * lo + 1])
        lo = e;
      if (xy[2 * e + 1] > xy[2 * hi + 1])
        hi = e;
      ++e;
    }
    std::size_t keep[4] = {k, std::min(lo, hi), std::max(lo, hi), e - 1};
    for (int j = 0; j < 4; ++j)
      if (j == 0 || keep[j] != keep[j - 1])
        out.insert(out.end(), {xy[2 * keep[j]], xy[2 * keep[j] + 1]});
    k = e;
  }
  return out;
}

void plot_text_form(Backend &b, const char *label, const std::vector<float> &values, double lo,
                    double hi, const std::string &overlay) {
  static const char kLevels[] = " _.-=+*#";
  const std::size_t n = values.size(), first = n > 32 ? n - 32 : 0;
  double a = lo, z = hi;
  if (!(lo < hi) && n > 0) {
    a = z = values[first];
    for (std::size_t i = first; i < n; ++i)
      a = values[i] < a ? values[i] : a, z = values[i] > z ? values[i] : z;
  }
  std::string line = overlay.empty() ? std::string() : overlay + " ";
  line += "[";
  for (std::size_t i = first; i < n; ++i) {
    double f = z > a ? (values[i] - a) / (z - a) : 0.5;
    f = f < 0.0 ? 0.0 : (f > 1.0 ? 1.0 : f);
    line += kLevels[static_cast<int>(f * 7.0 + 0.5)];
  }
  line += "]";
  if (n > 0) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), " %.4g (%.4g..%.4g)", values[n - 1], a, z);
    line += buf;
  }
  b.text_value(label, line);
}

bool Backend::ui_rgba(UiRole role, float rgba[4]) const {
  float t[3];
  text_rgb(t);
  const auto set = [&](float r, float g, float bl, float a) {
    rgba[0] = r, rgba[1] = g, rgba[2] = bl, rgba[3] = a;
    return true;
  };
  switch (role) {
  case UiRole::text:
    return set(t[0], t[1], t[2], 1.0f);
  case UiRole::muted:
    return set(t[0], t[1], t[2], 0.6f);
  case UiRole::border:
    return set(t[0], t[1], t[2], 0.35f);
  default:
    break;
  }
  const int slot = static_cast<int>(role) - static_cast<int>(UiRole::c0);
  if (slot >= 0 && slot < 8) {
    const unsigned c = kUiSlotsDark[slot];
    return set(((c >> 16) & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f, (c & 0xff) / 255.0f, 1.0f);
  }
  return false;
}

ChartEvent Backend::chart(const char *label, const ChartSpec &spec) {
  ChartDraw local;
  ChartDraw &d = spec.draw ? *spec.draw : local;
  std::unordered_set<std::string> &hidden = d.hidden_set();
  const std::size_t n = spec.series.size();
  std::vector<char> shown(n, 1);
  for (std::size_t i = 0; i < n; ++i)
    shown[i] = hidden.count(series_key(spec.series[i], i)) ? 0 : 1;
  const Look lk = look_of(*this);
  // Everything a drawing depends on but the data and the box: the look, the options, the cursor
  // and which series show (a click on the legend on top changes that before the chart is drawn).
  std::string fixed_key = look_key(lk) + "|" + std::to_string(static_cast<int>(spec.legend)) + "|" +
                          std::to_string(static_cast<int>(spec.x_time)) + "|" + spec.x_label;
  if (spec.has_cursor)
    fixed_key += "|c" + exact(spec.cursor);
  if (spec.overview) // its brush
    fixed_key += "|b" + exact(spec.x_lo) + "," + exact(spec.x_hi);
  const auto key_of = [&] {
    std::string k = fixed_key + "|";
    for (char s : shown)
      k += s ? '1' : '0';
    return k;
  };
  const std::uint64_t data = spec.draw ? d.data : ~0ull;
  if (!spec.draw)
    d.chart.built = d.legend.built = false;

  const char *name = label ? label : "";
  const bool top = with_legend(spec) && spec.legend == ChartLegend::Top;
  push_id(d.id.empty() ? "chart" : d.id.c_str());
  // Its canvases' ids under the chart's own (pushed above), whatever its title reads this frame: a
  // computed title that changes keeps the press, the layout and the picture (CanvasSpec::id).
  const std::string canvas_id = d.id.empty() ? std::string() : std::string("canvas");

  // The legend on top: a canvas of its own the line's width, as many rows tall as its entries
  // took at last frame's width.
  if (top) {
    ChartLayout probe;
    const float wrap = d.legend_w > 0.0f ? d.legend_w : std::numeric_limits<float>::infinity();
    CanvasSpec ls;
    ls.w = kChartW;
    ls.h = top_legend(nullptr, *this, lk, spec, shown, wrap, probe);
    ls.line_width = true;
    ls.id = canvas_id;
    ls.prims_for = [&](const CanvasEvent &ev, std::uint64_t &rev) {
      d.legend_w = ev.box_w;
      return kept_prims(
          d.legend, data, key_of() + "|" + box_key(ev.box_w, ev.box_h), *this, lk,
          [&](Shapes &sh) {
            ChartLayout L;
            L.box_w = ev.box_w;
            L.box_h = ev.box_h;
            L.line_h = lk.lh;
            top_legend(&sh, *this, lk, spec, shown, ev.box_w, L);
            return L;
          },
          [](Shapes &, const ChartLayout &) {}, rev);
    };
    ls.text_form = [](Backend &, const char *) { return CanvasEvent{}; };
    push_id("legend"); // its own id, whatever the label: the chart's canvas may share its label
    const CanvasEvent le = canvas(name, ls);
    pop_id();
    name = "";
    if (d.legend.built && (le.clicked || le.hovered)) {
      const int e = d.legend.layout.entry_at(le.x, le.y);
      if (e >= 0) {
        const std::size_t i = d.legend.layout.entries[static_cast<std::size_t>(e)].series;
        const std::string sname = series_name(spec.series[i], i);
        if (le.clicked) { // the chart below shows it as it now is, this frame
          const std::string k = series_key(spec.series[i], i);
          if (shown[i])
            hidden.insert(k);
          else
            hidden.erase(k);
          shown[i] = shown[i] ? 0 : 1;
        } else {
          set_tooltip(((shown[i] ? "Click to hide " : "Click to show ") + sname).c_str());
        }
      }
    }
  }

  // The chart: `height` tall, taller for a legend column at its right.
  CanvasSpec cs;
  cs.w = kChartW;
  cs.h = std::max(spec.height, 4.0f * lk.lh);
  if (with_legend(spec) && spec.legend == ChartLegend::Right)
    cs.h = std::max(cs.h, static_cast<float>(n) * (lk.lh + kRowSpace));
  cs.line_width = true;
  cs.id = canvas_id;
  cs.takes_wheel =
      spec.x_zoom && !spec.overview; // x_zoom: the wheel zooms the window, not the page
  std::string tip; // the readout, where the chart has no room for it
  cs.prims_for = [&](const CanvasEvent &ev, std::uint64_t &rev) {
    return kept_prims(
        d.chart, data, key_of() + "|" + box_key(ev.box_w, ev.box_h), *this, lk,
        [&](Shapes &sh) { return chart_shapes(*this, lk, spec, shown, ev.box_w, ev.box_h, sh); },
        [&](Shapes &sh, const ChartLayout &L) {
          if (ev.hovered && L.ok && L.inside(ev.x, ev.y) && !spec.overview)
            tip = chart_pointer(sh, *this, lk, spec, shown, L, ev.x, ev.y);
        },
        rev);
  };
  // Its text form under the chart's own label, which a legend on top took for its picture.
  cs.text_form = [&spec, label](Backend &b, const char *) {
    chart_text_form(b, label, spec);
    return CanvasEvent{};
  };
  const CanvasEvent e = canvas(name, cs);
  if (!tip.empty())
    set_tooltip(tip.c_str());
  pop_id();

  ChartEvent out;
  if (!d.chart.built)
    return out;
  const ChartLayout &L = d.chart.layout;
  const int entry = L.entry_at(e.x, e.y);
  if (entry >= 0 && (e.clicked || e.hovered)) { // the legend column
    const std::size_t i = L.entries[static_cast<std::size_t>(entry)].series;
    if (e.clicked) {
      const std::string k = series_key(spec.series[i], i);
      if (shown[i])
        hidden.insert(k);
      else
        hidden.erase(k);
    } else {
      set_tooltip(
          ((shown[i] ? "Click to hide " : "Click to show ") + series_name(spec.series[i], i))
              .c_str());
    }
  } else if (spec.pick && e.clicked && L.ok && L.inside(e.x, e.y)) {
    double x = kNaN;
    if (pick_x(spec, shown, L.x_at(e.x), x)) {
      out.picked = true;
      out.x = x;
    }
  }
  if (spec.overview && L.ok)
    drag_brush(spec, L, e, d, out);
  else if (spec.x_zoom && L.ok)
    zoom_and_pan(spec, L, e, d, out);
  return out;
}

void Backend::plot_lines(const char *label, const std::vector<float> &values, double lo, double hi,
                         const std::string &overlay, double height, const char *id) {
  const Look lk = look_of(*this);
  CanvasSpec cs;
  cs.w = kPlotW;
  cs.h = static_cast<float>(std::max(height, 1.0));
  cs.line_width = true;
  cs.label_beside = true;
  if (id) // the title as written, where `label` is the one computed this frame
    cs.id = id;
  std::vector<CanvasPrim> prims;
  std::string tip; // the readout, where the plot has no room for it
  cs.prims_for = [&](const CanvasEvent &ev, std::uint64_t &rev) {
    Shapes sh;
    tip = plot_shapes(sh, *this, lk, values, lo, hi, overlay, ev.box_w, ev.box_h, &ev);
    prims = build(*this, lk, sh);
    rev = canvas_geometry_hash(prims);
    return &prims;
  };
  cs.text_form = [&](Backend &b, const char *l) {
    plot_text_form(b, l, values, lo, hi, overlay);
    return CanvasEvent{};
  };
  canvas(label, cs);
  if (!tip.empty())
    set_tooltip(tip.c_str());
}

} // namespace ariadne
} // namespace cvc

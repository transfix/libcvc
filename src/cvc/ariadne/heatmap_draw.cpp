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

// heatmap: on the canvas's primitives (docs/roadmap/ARIADNE_CANVAS.md 13.2, CV8b), every
// backend's: Backend::heatmap lays the heatmap out, builds its primitives (CanvasSpec::prims_for,
// asked for once the pointer is known) and hands them to Backend::canvas, which draws them
// natively (ImGui, the browser) or as a picture with its texts as cells (a terminal). Where no
// picture is drawn the heatmap's own text form stands in (CanvasSpec::text_form).
//
// Where the backend has pixels the layout is the ImGui drawing it replaces (heatmap_imgui.cpp,
// retired), in document px: the label above; the column labels over their columns and the row
// labels at the grid's left, ImGui's inner spacing from it; the cells, a gap apart, each in its
// colour (a cell with no value in the controls' colour) with its text on it in black or white,
// whichever reads, and a mark in its top right corner; the picked cell outlined, the hovered one
// more faintly; the legend under the grid or at its right, a bar of the ramp with its stops ticked.
// Its cells, bar and hovered outline are unantialiased (CanvasEdge::Hard), sharp at any scale as
// AddRectFilled drew the cells and bar; its marks and picked outline antialiased as ImGui fills a
// convex polygon (CanvasEdge::Smooth), as AddTriangleFilled and AddRect drew them.
// In a terminal it is the grid the terminal drew before (FtxuiBackend::heatmap, retired), on whole
// cells: each cell as many columns as the widest text (2 to 8), a column apart when the heatmap has
// a gap, one row tall; a mark is a glyph; the picked cell's text bold and underlined; the legend
// under the grid, at least 16 columns, each column the ramp's colour at its middle. There the
// canvas is drawn as cells whatever the terminal's graphics (CanvasSpec::solid_cells), and takes
// the keyboard (CanvasSpec::focusable): the arrows move a cell, drawn inverted, which Enter or
// Space clicks.

#include "heatmap_draw.h"

#include "canvas_emit.h" // canvas_text_probe

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cvc/core/text.h>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cvc {
namespace ariadne {

namespace {

// The look, in document px: ImGui's item spacing and inner spacing, as the drawing it replaces
// took them.
constexpr float kInnerX = 4.0f, kInnerY = 4.0f; // a label from the grid; a tick's length
constexpr float kSpaceX = 8.0f, kSpaceY = 4.0f; // the grid from its legend
constexpr float kBar = 10.0f;                   // the legend's bar
constexpr float kMinBar = 120.0f;               // a bottom legend's least length
constexpr float kMark = 5.0f;                   // a mark's least side (else 0.35 of a cell's)
constexpr float kPick = 2.0f;                   // the picked cell's outline, about its edge
constexpr float kBleed = 3.0f;                  // how far past the box that outline may reach
// A terminal's, in columns: a cell's least and most, the legend's least, and a row label's most (a
// longer one is cut), so the widest heatmap stays within a solid canvas's cells.
constexpr int kTermMinCell = 2, kTermMaxCell = 8, kTermMinLegend = 16, kTermMaxLabel = 32;

// The colours and sizes, read from the backend once a call.
struct Look {
  CanvasColor text, muted, control;
  bool has_control = false;
  float ts = 13.0f; // the text size (ImGui's line, the font's size)
  bool terminal = false, unicode = true;
  float col = 8.0f, row = 16.0f; // a terminal's column and row, px
  float probe = 0.0f;            // the font (canvas_text_probe), so a new one lays it out again
};

CanvasColor color_of(const float v[4]) { return CanvasColor{v[0], v[1], v[2], v[3]}; }
CanvasColor rgb_of(const float v[3]) { return CanvasColor{v[0], v[1], v[2], 1.0f}; }

Look look_of(const Backend &b) {
  Look lk;
  float v[4];
  float t[3];
  b.text_rgb(t);
  lk.text = b.ui_rgba(UiRole::text, v) ? color_of(v) : CanvasColor{t[0], t[1], t[2], 1.0f};
  lk.muted = b.ui_rgba(UiRole::muted, v) ? color_of(v) : CanvasColor{t[0], t[1], t[2], 0.6f};
  lk.has_control = b.ui_rgba(UiRole::control, v);
  if (lk.has_control)
    lk.control = color_of(v);
  lk.ts = b.canvas_text_size();
  lk.terminal = b.capabilities().terminal;
  lk.unicode = b.unicode_glyphs();
  lk.col = std::max(1.0f, b.measure_text("0", lk.ts)[0]);
  lk.row = std::max(1.0f, 1.2f * lk.ts);
  lk.probe = canvas_text_probe(b, lk.ts);
  return lk;
}

// Everything the look adds to a drawing's key.
std::string look_key(const Look &lk) {
  char buf[192];
  std::snprintf(buf, sizeof buf, "%u,%u,%u,%d,%.9g,%d,%d,%.9g,%.9g,%.9g", canvas_pack(lk.text),
                canvas_pack(lk.muted), lk.has_control ? canvas_pack(lk.control) : 0u,
                lk.has_control ? 1 : 0, lk.ts, lk.terminal ? 1 : 0, lk.unicode ? 1 : 0, lk.col,
                lk.row, lk.probe);
  return buf;
}

// What a spec adds to it besides its cells (HeatmapSpec::revision moves with those).
std::string spec_key(const HeatmapSpec &s) {
  char buf[192];
  std::snprintf(buf, sizeof buf, "%d,%.9g,%.9g,%.9g,%.9g,%.9g,%d,%d", static_cast<int>(s.legend),
                s.cell_size, s.gap, s.mark_rgb[0], s.mark_rgb[1], s.mark_rgb[2], s.sel_row,
                s.sel_col);
  return buf;
}

// Black or white, whichever reads on `rgb` (its luminance, the sRGB values as they are).
CanvasColor text_on(const float rgb[3]) {
  const float l = 0.2126f * rgb[0] + 0.7152f * rgb[1] + 0.0722f * rgb[2];
  return l > 0.55f ? CanvasColor{0.0f, 0.0f, 0.0f, 1.0f} : CanvasColor{1.0f, 1.0f, 1.0f, 1.0f};
}

// A text's width at `size` px (0: the look's text size).
float width_of(const Backend &b, const Look &lk, const std::string &s, float size = 0.0f) {
  return s.empty() ? 0.0f : b.measure_text(s, size > 0.0f ? size : lk.ts)[0];
}

// A text's columns in a terminal.
int cells_of(const Backend &b, const Look &lk, const std::string &s) {
  return static_cast<int>(std::lround(width_of(b, lk, s) / lk.col));
}

// `s` cut to its first clusters that fit `w` px at `size` (all of it when it fits).
std::string cut_to(const Backend &b, const Look &lk, const std::string &s, float w,
                   float size = 0.0f) {
  if (width_of(b, lk, s, size) <= w + 1e-3f)
    return s;
  std::string out;
  for (std::size_t i = 0; i < s.size();) {
    const std::size_t j = cvc::text::next_grapheme(s, i);
    std::string next = out + s.substr(i, j - i);
    if (width_of(b, lk, next, size) > w + 1e-3f)
      break;
    out = std::move(next);
    i = j;
  }
  return out;
}

bool has_legend(const HeatmapSpec &s) { return s.legend != HeatmapLegend::Off && !s.ramp.empty(); }

HeatmapLayout layout_of(const Backend &b, const Look &lk, const HeatmapSpec &spec) {
  HeatmapLayout L;
  L.rows = std::max(spec.rows, 0);
  L.cols = std::max(spec.cols, 0);
  const bool legend = has_legend(spec);
  if (lk.terminal) {
    L.terminal = true;
    L.col = lk.col;
    L.row = lk.row;
    int cw = kTermMinCell;
    for (const HeatmapCell &c : spec.cells)
      cw = std::max(cw, cells_of(b, lk, c.text) + (c.mark ? 1 : 0));
    cw = std::min(cw, kTermMaxCell);
    L.cell_cols = cw;
    L.pitch_cols = cw + (spec.gap > 0.0f ? 1 : 0);
    int lw = 0;
    for (const std::string &l : spec.row_labels)
      lw = std::max(lw, std::min(cells_of(b, lk, l), kTermMaxLabel));
    L.lead = lw > 0 ? lw + 1 : 0;
    L.head = spec.col_labels.empty() ? 0 : 1;
    const int grid = L.cols > 0 ? L.cols * L.pitch_cols - (L.pitch_cols - cw) : 0;
    L.legend_cols = legend ? std::max(kTermMinLegend, grid) : 0;
    L.grid_x = static_cast<float>(L.lead) * L.col;
    L.grid_y = static_cast<float>(L.head) * L.row;
    L.cell_w = static_cast<float>(cw) * L.col;
    L.cell_h = L.row;
    L.pitch_x = static_cast<float>(L.pitch_cols) * L.col;
    L.pitch_y = L.row;
    const int box_cols = L.lead + std::max(grid, L.legend_cols);
    const int box_rows = L.head + L.rows + (legend ? 2 : 0);
    L.box_w = static_cast<float>(std::max(box_cols, 1)) * L.col;
    L.box_h = static_cast<float>(std::max(box_rows, 1)) * L.row;
    return L;
  }
  // Widths rounded up to whole document px, as ImGui's CalcTextSize gave them to the drawing this
  // replaces (in screen px), so at a whole UI scale the grid starts on a whole px.
  const float lh = lk.ts;
  float label_w = 0.0f;
  for (const std::string &l : spec.row_labels)
    label_w = std::max(label_w, std::ceil(width_of(b, lk, l)));
  if (label_w > 0.0f)
    label_w += kInnerX;
  const float head_h = spec.col_labels.empty() ? 0.0f : lh + kInnerY;
  const float cs = std::max(spec.cell_size, 1.0f), gap = std::max(spec.gap, 0.0f);
  const float pitch = cs + gap;
  const float grid_w = L.cols > 0 ? static_cast<float>(L.cols) * pitch - gap : 0.0f;
  const float grid_h = L.rows > 0 ? static_cast<float>(L.rows) * pitch - gap : 0.0f;
  const bool bottom = legend && spec.legend == HeatmapLegend::Bottom;
  const bool right = legend && spec.legend == HeatmapLegend::Right;
  float legend_w = 0.0f, legend_h = 0.0f;
  if (bottom)
    legend_h = kSpaceY + kBar + kInnerY + lh;
  if (right) {
    float stops_w = 0.0f;
    for (const HeatmapStop &s : spec.ramp)
      stops_w = std::max(stops_w, std::ceil(width_of(b, lk, chart_tick_text(s.at))));
    legend_w = kSpaceX + kBar + kInnerX + stops_w;
  }
  float total_w = label_w + grid_w + legend_w, total_h = head_h + grid_h + legend_h;
  if (bottom)
    total_w = std::max(total_w, label_w + kMinBar);
  if (right)
    total_h = std::max(total_h, head_h + 4.0f * lh);
  L.grid_x = label_w;
  L.grid_y = head_h;
  L.cell_w = L.cell_h = cs;
  L.pitch_x = L.pitch_y = pitch;
  L.box_w = std::max(total_w, 1.0f);
  L.box_h = std::max(total_h, 1.0f);
  return L;
}

// ---- primitives -----------------------------------------------------------------------------

void add_rect(CanvasFill &f, float x0, float y0, float x1, float y1) {
  f.xy.insert(f.xy.end(), {x0, y0, x1, y0, x1, y1, x0, y0, x1, y1, x0, y1});
  f.contours.push_back({x0, y0, x1, y0, x1, y1, x0, y1});
}

// Flat fills, one a colour (its rectangles and triangles together), in the order their colours
// first come, each with the same edge: unantialiased for cells, bars and the hovered outline,
// ImGui's convex fill for marks and the picked outline.
struct Fills {
  CanvasEdge edge;
  std::vector<CanvasFill> list;
  std::unordered_map<std::uint32_t, std::size_t> at;

  explicit Fills(CanvasEdge e) : edge(e) {}

  CanvasFill &of(const CanvasColor &c) {
    const std::uint32_t k = canvas_pack(c);
    const auto it = at.find(k);
    if (it != at.end())
      return list[it->second];
    at.emplace(k, list.size());
    CanvasFill &f = list.emplace_back();
    f.color = c;
    f.edge = edge;
    return f;
  }
  void rect(float x0, float y0, float x1, float y1, const CanvasColor &c) {
    if (x1 > x0 && y1 > y0)
      add_rect(of(c), x0, y0, x1, y1);
  }
  void triangle(float ax, float ay, float bx, float by, float cx, float cy, const CanvasColor &c) {
    CanvasFill &f = of(c);
    f.xy.insert(f.xy.end(), {ax, ay, bx, by, cx, cy});
    f.contours.push_back({ax, ay, bx, by, cx, cy});
  }
  void into(std::vector<CanvasPrim> &out) {
    for (CanvasFill &f : list) {
      CanvasPrim p;
      p.what = std::move(f);
      out.push_back(std::move(p));
    }
    list.clear();
    at.clear();
  }
};

// A rectangle from (x0, y0) to (x1, y1) shaded from `a` to `b` along t = gt[0] x + gt[1] y + gt[2]
// (0 at a, 1 at b): a two-colour gradient.
CanvasPrim gradient_rect(float x0, float y0, float x1, float y1, const CanvasColor &a,
                         const CanvasColor &b, const double gt[3]) {
  CanvasFill f;
  add_rect(f, x0, y0, x1, y1);
  f.gradient = true;
  f.edge = CanvasEdge::Hard;
  f.grad.colors = {a, b};
  f.grad.at = {0.0f, 1.0f};
  std::copy(gt, gt + 3, f.gt);
  f.color = a;
  for (std::size_t v = 0; v + 1 < f.xy.size(); v += 2) {
    const double t = gt[0] * f.xy[v] + gt[1] * f.xy[v + 1] + gt[2];
    f.rgba.push_back(canvas_pack(canvas_gradient_color(f.grad, static_cast<float>(t))));
  }
  CanvasPrim p;
  p.what = std::move(f);
  return p;
}

CanvasPrim line(float ax, float ay, float bx, float by, const CanvasColor &c) {
  CanvasStroke s;
  s.xy = {ax, ay, bx, by};
  s.rgba = canvas_pack(c);
  CanvasPrim p;
  p.what = std::move(s);
  return p;
}

// Texts laid out by the canvas's builder (where the backend has pixels), in the order added: each
// a line one size tall, its em box's top at y, where ImGui put a text's top.
struct Texts {
  std::vector<CanvasShape> list;

  void add(float x, float y, std::string t, const CanvasColor &c,
           CanvasAnchor anchor = CanvasAnchor::Start, float size = 0.0f) {
    if (t.empty())
      return;
    CanvasShape s;
    s.name = std::to_string(list.size());
    s.kind = CanvasKind::Text;
    s.ok = true;
    s.x = x;
    s.y = y;
    s.size = size;
    s.line_height = 1.0f;
    s.text = std::move(t);
    s.anchor = anchor;
    s.baseline = CanvasBaseline::Top;
    s.fill_given = s.stroke_given = true;
    s.fill.kind = CanvasPaint::Kind::Color;
    s.fill.color = c;
    list.push_back(std::move(s));
  }
  void into(std::vector<CanvasPrim> &out, const Backend &b, const Look &lk) {
    if (list.empty())
      return;
    CanvasBuildOptions opt;
    opt.text_size = lk.ts;
    opt.text_color = lk.text;
    opt.measure = [&b](const std::string &t, float size) { return b.measure_text(t, size); };
    opt.measure_styled = [&b](const std::string &t, float size, unsigned style) {
      return b.measure_styled_text(t, size, style);
    };
    std::vector<std::string> warns;
    CanvasGeometry g = build_canvas(std::move(list), opt, warns);
    for (CanvasPrim &p : g.prims)
      out.push_back(std::move(p));
    list.clear();
  }
};

// A text on whole terminal cells, as it is (its spaces kept, so an underline spans them): its
// first column at x, its row's top at y.
CanvasPrim cell_text(const Look &lk, float x, float y, const std::string &t, const CanvasColor &c,
                     unsigned style, float w) {
  CanvasText ct;
  ct.x = x;
  ct.y = y;
  ct.size_px = lk.ts;
  ct.rgba = canvas_pack(c);
  ct.text = t;
  ct.box_w = w;
  ct.box_h = lk.row;
  CanvasTextPiece k;
  k.text = t;
  k.y = 0.5f * (lk.row - lk.ts);
  k.w = w;
  k.size_px = lk.ts;
  k.line_h = lk.row;
  k.rgba = ct.rgba;
  k.style = style;
  ct.pieces.push_back(std::move(k));
  CanvasPrim p;
  p.what = std::move(ct);
  return p;
}

// `t` in exactly `w` columns: centred (the odd column at its right), or cut to its first clusters
// that fit.
std::string fit_cells(const Backend &b, const Look &lk, const std::string &t, int w) {
  const std::string s = cut_to(b, lk, t, static_cast<float>(w) * lk.col);
  const int n = cells_of(b, lk, s);
  const int left = std::max(0, (w - n) / 2);
  return std::string(static_cast<std::size_t>(left), ' ') + s +
         std::string(static_cast<std::size_t>(std::max(0, w - n - left)), ' ');
}

// The drawing in a terminal, on whole cells. `cur_*`: the keyboard's cell while the canvas has the
// focus (-1: none).
std::vector<CanvasPrim> terminal_prims(const Backend &b, const Look &lk, const HeatmapSpec &spec,
                                       const HeatmapLayout &L, int cur_r, int cur_c) {
  std::vector<CanvasPrim> out;
  Fills over{CanvasEdge::Hard};
  const int cw = L.cell_cols;
  const float col = L.col, row = L.row;
  // The cells and the legend's bar, a fill for each run of one colour along a row: the rasterizer's
  // work for a fill is its box's rows by its width, so a colour's cells all over a big grid in one
  // fill would run past its budget.
  CanvasFill run;
  bool open = false;
  const auto close = [&] {
    if (!open)
      return;
    CanvasPrim p;
    p.what = std::move(run);
    out.push_back(std::move(p));
    run = CanvasFill{};
    open = false;
  };
  const auto add = [&](float x0, float y0, float x1, float y1, const CanvasColor &c) {
    if (open && canvas_pack(run.color) != canvas_pack(c))
      close();
    if (!open) {
      run.color = c;
      run.edge = CanvasEdge::Hard;
      open = true;
    }
    add_rect(run, x0, y0, x1, y1);
  };
  for (int r = 0; r < L.rows; ++r) {
    for (int c = 0; c < L.cols; ++c) {
      const HeatmapCell &cell = spec.cells[static_cast<std::size_t>(r) * L.cols + c];
      const float x = L.grid_x + static_cast<float>(c) * L.pitch_x, y = L.grid_y + r * row;
      if (cell.has_value)
        add(x, y, x + L.cell_w, y + row, rgb_of(cell.rgb));
      else
        close();
    }
    close();
  }
  // The legend's bar: each column the ramp's colour at its middle (a run of one colour one rect).
  if (L.legend_cols > 0) {
    const double lo = spec.ramp.front().at, hi = spec.ramp.back().at;
    const float y = static_cast<float>(L.head + L.rows) * row;
    int from = 0;
    CanvasColor at{0.5f, 0.5f, 0.5f, 1.0f};
    for (int i = 0; i <= L.legend_cols; ++i) {
      CanvasColor here = at;
      if (i < L.legend_cols) {
        float rgb[3] = {0.5f, 0.5f, 0.5f};
        heatmap_color(spec.ramp, lo + (i + 0.5) / L.legend_cols * (hi - lo), rgb);
        here = rgb_of(rgb);
      }
      if (i > 0 && (i == L.legend_cols || canvas_pack(here) != canvas_pack(at))) {
        add(static_cast<float>(L.lead + from) * col, y, static_cast<float>(L.lead + i) * col,
            y + row, at);
        from = i;
      }
      at = here;
    }
    close();
  }

  // The keyboard's cell, inverted: its body (all but a mark) in its text's colour. One with no
  // value has no colour of its own: its text swaps the terminal's (text_style::inverse, below).
  const bool cursor = cur_r >= 0 && cur_r < L.rows && cur_c >= 0 && cur_c < L.cols;
  if (cursor && spec.cells[static_cast<std::size_t>(cur_r) * L.cols + cur_c].has_value) {
    const HeatmapCell &cell = spec.cells[static_cast<std::size_t>(cur_r) * L.cols + cur_c];
    const float x = L.grid_x + static_cast<float>(cur_c) * L.pitch_x, y = L.grid_y + cur_r * row;
    const int body = cell.mark ? cw - 1 : cw;
    over.rect(x, y, x + static_cast<float>(body) * col, y + row, text_on(cell.rgb));
    over.into(out);
  }

  // The column labels over their cells, the row labels at the left.
  for (int c = 0; c < L.cols && static_cast<std::size_t>(c) < spec.col_labels.size(); ++c) {
    const std::string t = fit_cells(b, lk, spec.col_labels[static_cast<std::size_t>(c)], cw);
    std::size_t lead = t.find_first_not_of(' ');
    if (lead == std::string::npos)
      continue;
    const std::string s = t.substr(lead, t.find_last_not_of(' ') + 1 - lead);
    out.push_back(cell_text(lk, L.grid_x + c * L.pitch_x + lead * col, 0.0f, s, lk.text, 0u,
                            cells_of(b, lk, s) * col));
  }
  for (int r = 0; r < L.rows && static_cast<std::size_t>(r) < spec.row_labels.size(); ++r) {
    const std::string l = cut_to(b, lk, spec.row_labels[static_cast<std::size_t>(r)],
                                 static_cast<float>(kTermMaxLabel) * col);
    if (!l.empty())
      out.push_back(
          cell_text(lk, 0.0f, L.grid_y + r * row, l, lk.text, 0u, cells_of(b, lk, l) * col));
  }

  // The cells' texts: a cell's own, or a dot for no value and no text, centred in its body; a mark
  // after it. The picked cell's body bold and underlined, spaces and all. With no value the text is
  // in the terminal's own colour, dimmed: a grey of ours may be its ground's nearest at 16 colours.
  const CanvasColor mark = rgb_of(spec.mark_rgb);
  for (int r = 0; r < L.rows; ++r)
    for (int c = 0; c < L.cols; ++c) {
      const HeatmapCell &cell = spec.cells[static_cast<std::size_t>(r) * L.cols + c];
      const float x = L.grid_x + static_cast<float>(c) * L.pitch_x, y = L.grid_y + r * row;
      const int body = cell.mark ? cw - 1 : cw;
      const bool picked = r == spec.sel_row && c == spec.sel_col;
      const bool cur = cursor && r == cur_r && c == cur_c;
      const std::string t =
          cell.text.empty() && !cell.has_value ? (lk.unicode ? "\xC2\xB7" : ".") : cell.text;
      CanvasColor tc = cell.has_value ? text_on(cell.rgb) : lk.text;
      if (cur && cell.has_value)
        tc = rgb_of(cell.rgb);
      unsigned style = picked ? text_style::bold | text_style::underline : 0u;
      if (!cell.has_value)
        style |= text_style::dim | (cur ? text_style::inverse : 0u);
      const std::string fitted = fit_cells(b, lk, t, body);
      if (picked || (style & text_style::inverse)) {
        out.push_back(cell_text(lk, x, y, fitted, tc, style, static_cast<float>(body) * col));
      } else if (const std::size_t lead = fitted.find_first_not_of(' ');
                 lead != std::string::npos) {
        const std::string s = fitted.substr(lead, fitted.find_last_not_of(' ') + 1 - lead);
        out.push_back(cell_text(lk, x + lead * col, y, s, tc, style, cells_of(b, lk, s) * col));
      }
      if (cell.mark)
        out.push_back(cell_text(lk, x + static_cast<float>(cw - 1) * col, y,
                                lk.unicode ? "\xE2\x97\xA5" : "*", mark, 0u, col));
    }

  // The legend's stops under its bar, where they fit: each centred on its place, kept within the
  // bar, left out where it would run into the one before.
  if (L.legend_cols > 0) {
    const double lo = spec.ramp.front().at, hi = spec.ramp.back().at;
    const int width = L.legend_cols;
    const float y = static_cast<float>(L.head + L.rows + 1) * row;
    int have = 0; // the columns the stops so far take
    for (const HeatmapStop &s : spec.ramp) {
      const std::string t = chart_tick_text(s.at);
      const int n = static_cast<int>(t.size());
      int at = hi > lo ? static_cast<int>(std::lround((s.at - lo) / (hi - lo) * (width - 1))) : 0;
      at = std::clamp(at - n / 2, 0, std::max(0, width - n));
      if (at < have + (have > 0 ? 1 : 0))
        continue;
      out.push_back(cell_text(lk, static_cast<float>(L.lead + at) * col, y, t, lk.text, 0u,
                              static_cast<float>(n) * col));
      have = at + n;
    }
  }
  return out;
}

// The drawing where the backend has pixels, in document px.
std::vector<CanvasPrim> pixel_prims(const Backend &b, const Look &lk, const HeatmapSpec &spec,
                                    const HeatmapLayout &L) {
  std::vector<CanvasPrim> out;
  const float cs = L.cell_w, lh = lk.ts;
  const auto cell_x = [&](int c) { return L.grid_x + static_cast<float>(c) * L.pitch_x; };
  const auto cell_y = [&](int r) { return L.grid_y + static_cast<float>(r) * L.pitch_y; };

  // The cells, each in its colour (no value: the controls' colour, where the backend has one).
  Fills cells{CanvasEdge::Hard};
  for (int r = 0; r < L.rows; ++r)
    for (int c = 0; c < L.cols; ++c) {
      const HeatmapCell &cell = spec.cells[static_cast<std::size_t>(r) * L.cols + c];
      if (!cell.has_value && !lk.has_control)
        continue;
      const float x = cell_x(c), y = cell_y(r);
      cells.rect(x, y, x + cs, y + cs, cell.has_value ? rgb_of(cell.rgb) : lk.control);
    }
  cells.into(out);

  Texts texts;
  // A text centred in a box `w` wide at x (cut to it, from its left where it is wider).
  const auto centred = [&](float x, float y, float w, const std::string &t, const CanvasColor &c) {
    const std::string s = cut_to(b, lk, t, w);
    if (s.empty())
      return;
    texts.add(x + std::max(0.0f, 0.5f * (w - width_of(b, lk, s))), y, s, c);
  };
  for (int c = 0; c < L.cols && static_cast<std::size_t>(c) < spec.col_labels.size(); ++c)
    centred(cell_x(c), 0.0f, cs, spec.col_labels[static_cast<std::size_t>(c)], lk.text);
  for (int r = 0; r < L.rows && static_cast<std::size_t>(r) < spec.row_labels.size(); ++r)
    texts.add(L.grid_x - kInnerX, cell_y(r) + 0.5f * (cs - lh),
              spec.row_labels[static_cast<std::size_t>(r)], lk.text, CanvasAnchor::End);
  // The cells' texts, in a cell smaller than a line as tall as the cell, so none spills past it
  // (the drawing this replaces clipped them to their cells).
  const float cts = std::min(lh, cs);
  for (int r = 0; r < L.rows; ++r)
    for (int c = 0; c < L.cols; ++c) {
      const HeatmapCell &cell = spec.cells[static_cast<std::size_t>(r) * L.cols + c];
      if (cell.text.empty())
        continue;
      const std::string t = cut_to(b, lk, cell.text, cs, cts);
      if (t.empty())
        continue;
      texts.add(cell_x(c) + std::max(0.0f, 0.5f * (cs - width_of(b, lk, t, cts))),
                cell_y(r) + 0.5f * (cs - cts), t, cell.has_value ? text_on(cell.rgb) : lk.muted,
                CanvasAnchor::Start, cts);
    }

  // The legend: the ramp as a bar, a gradient between each two stops (one stop: its colour), each
  // stop ticked and labelled, its label kept within the bar's length.
  std::vector<CanvasPrim> legend;
  if (has_legend(spec)) {
    const bool bottom = spec.legend == HeatmapLegend::Bottom;
    const float grid_w = L.cols > 0 ? L.cols * L.pitch_x - (L.pitch_x - cs) : 0.0f;
    const float grid_h = L.rows > 0 ? L.rows * L.pitch_y - (L.pitch_y - cs) : 0.0f;
    const float bx = bottom ? L.grid_x : L.grid_x + grid_w + kSpaceX;
    const float by = bottom ? L.grid_y + grid_h + kSpaceY : L.grid_y;
    const float len = bottom ? std::max(grid_w, kMinBar) : std::max(grid_h, 4.0f * lh);
    const double lo = spec.ramp.front().at, hi = spec.ramp.back().at;
    const auto at = [&](double v) {
      const double f = hi > lo ? (v - lo) / (hi - lo) : 0.0;
      return static_cast<float>(bottom ? bx + f * len : by + (1.0 - f) * len);
    };
    if (spec.ramp.size() == 1) {
      Fills one{CanvasEdge::Hard};
      one.rect(bx, by, bottom ? bx + len : bx + kBar, bottom ? by + kBar : by + len,
               rgb_of(spec.ramp[0].rgb));
      one.into(legend);
    }
    for (std::size_t i = 1; i < spec.ramp.size(); ++i) {
      const float p = at(spec.ramp[i - 1].at), q = at(spec.ramp[i].at);
      const CanvasColor ca = rgb_of(spec.ramp[i - 1].rgb), cb = rgb_of(spec.ramp[i].rgb);
      if (bottom && q > p) {
        const double gt[3] = {1.0 / (q - p), 0.0, -p / (q - p)};
        legend.push_back(gradient_rect(p, by, q, by + kBar, ca, cb, gt));
      } else if (!bottom && p > q) { // high values up
        const double gt[3] = {0.0, -1.0 / (p - q), p / (p - q)};
        legend.push_back(gradient_rect(bx, q, bx + kBar, p, ca, cb, gt));
      }
    }
    // Each stop's tick half a px in, as ImGui's AddLine drew it, so one on a whole px is crisp.
    constexpr float h = 0.5f;
    for (const HeatmapStop &s : spec.ramp) {
      const std::string t = chart_tick_text(s.at);
      const float p = at(s.at), tw = width_of(b, lk, t);
      if (bottom) {
        legend.push_back(line(p + h, by + kBar + h, p + h, by + kBar + kInnerY + h, lk.text));
        texts.add(std::clamp(p - 0.5f * tw, bx, std::max(bx, bx + len - tw)), by + kBar + kInnerY,
                  t, lk.text);
      } else {
        legend.push_back(line(bx + kBar + h, p + h, bx + kBar + kInnerX + h, p + h, lk.text));
        texts.add(bx + kBar + kInnerX, std::clamp(p - 0.5f * lh, by, std::max(by, by + len - lh)),
                  t, lk.text);
      }
    }
  }
  texts.into(out, b, lk);

  // The marks: a triangle in each marked cell's top right corner.
  Fills marks{CanvasEdge::Smooth};
  const float m = std::max(kMark, 0.35f * cs);
  for (int r = 0; r < L.rows; ++r)
    for (int c = 0; c < L.cols; ++c) {
      if (!spec.cells[static_cast<std::size_t>(r) * L.cols + c].mark)
        continue;
      const float zx = cell_x(c) + cs, ay = cell_y(r);
      marks.triangle(zx - m, ay, zx, ay, zx, ay + m, rgb_of(spec.mark_rgb));
    }
  marks.into(out);
  for (CanvasPrim &p : legend)
    out.push_back(std::move(p));

  // The picked cell: outlined about its edge, kPick px, mostly in the gap, as ImGui's AddRect drew
  // it a px out (its line half a px out of that, antialiased: half, whole and half a px). The
  // sides overlap at the corners, so no corner has a seam where two antialiased edges meet.
  if (spec.sel_row >= 0 && spec.sel_row < L.rows && spec.sel_col >= 0 && spec.sel_col < L.cols) {
    const float x0 = cell_x(spec.sel_col), y0 = cell_y(spec.sel_row), x1 = x0 + cs, y1 = y0 + cs;
    const float o = 0.5f * kPick + 0.5f, i = kPick - o; // outside the edge, inside it
    Fills ring{CanvasEdge::Smooth};
    ring.rect(x0 - o, y0 - o, x1 + o, y0 + i, lk.text);
    ring.rect(x0 - o, y1 - i, x1 + o, y1 + o, lk.text);
    ring.rect(x0 - o, y0 - o, x0 + i, y1 + o, lk.text);
    ring.rect(x1 - i, y0 - o, x1 + o, y1 + o, lk.text);
    ring.into(out);
  }
  return out;
}

// The hovered cell's outline: one px inside its edge, in the text's colour, fainter. Unantialiased:
// its four pieces touch, and translucent antialiased pieces would show a notch at each join at a
// scale that puts a join on a part of a px.
std::vector<CanvasPrim> hover_prims(const Look &lk, const HeatmapLayout &L, int r, int c) {
  const float x0 = L.grid_x + c * L.pitch_x, y0 = L.grid_y + r * L.pitch_y;
  const float x1 = x0 + L.cell_w, y1 = y0 + L.cell_h;
  CanvasColor col = lk.text;
  col.a = 0.6f;
  Fills ring{CanvasEdge::Hard};
  ring.rect(x0, y0, x1, y0 + 1.0f, col);
  ring.rect(x0, y1 - 1.0f, x1, y1, col);
  ring.rect(x0, y0 + 1.0f, x0 + 1.0f, y1 - 1.0f, col);
  ring.rect(x1 - 1.0f, y0 + 1.0f, x1, y1 - 1.0f, col);
  std::vector<CanvasPrim> out;
  ring.into(out);
  return out;
}

// The keyboard's cell after `key`: the arrows move it within the grid.
void move_cursor(const std::string &key, int rows, int cols, int &r, int &c) {
  if (key == "Left")
    c = std::max(0, c - 1);
  else if (key == "Right")
    c = std::min(cols - 1, c + 1);
  else if (key == "Up")
    r = std::max(0, r - 1);
  else if (key == "Down")
    r = std::min(rows - 1, r + 1);
}

// Two revisions as one: equal only when both are, and never 0.
std::uint64_t mix(std::uint64_t a, std::uint64_t b) {
  return (a ^ (b + 0x9e3779b97f4a7c15ull + (a << 6) + (a >> 2))) | 1ull;
}

} // namespace

bool HeatmapLayout::cell_at(float x, float y, int &r, int &c) const {
  if (!(pitch_x > 0.0f) || !(pitch_y > 0.0f) || rows <= 0 || cols <= 0)
    return false;
  const float dx = x - grid_x, dy = y - grid_y;
  if (!(dx >= 0.0f) || !(dy >= 0.0f) || dx >= pitch_x * cols || dy >= pitch_y * rows)
    return false;
  const int cc = std::min(static_cast<int>(std::floor(dx / pitch_x)), cols - 1);
  const int rr = std::min(static_cast<int>(std::floor(dy / pitch_y)), rows - 1);
  if (dx - cc * pitch_x >= cell_w || dy - rr * pitch_y >= cell_h)
    return false; // a gap
  r = rr;
  c = cc;
  return true;
}

HeatmapEvent Backend::heatmap(const char *label, const HeatmapSpec &spec) {
  HeatmapDraw local;
  HeatmapDraw &d = spec.draw ? *spec.draw : local;
  const Look lk = look_of(*this);
  const HeatmapLayout L = layout_of(*this, lk, spec);
  const int rows = L.rows, cols = L.cols;
  const bool cells_ok =
      rows > 0 && cols > 0 && spec.cells.size() >= static_cast<std::size_t>(rows) * cols;
  d.cur_row = std::clamp(d.cur_row, 0, std::max(rows - 1, 0));
  d.cur_col = std::clamp(d.cur_col, 0, std::max(cols - 1, 0));
  const std::uint64_t data = spec.draw ? spec.revision : 0;
  if (!spec.draw)
    d.built = false;

  CanvasSpec cs;
  cs.w = L.box_w;
  cs.h = L.box_h;
  cs.focusable = spec.interactive && cells_ok;
  cs.bleed = L.terminal ? 0.0f : kBleed;
  cs.solid_cells = L.terminal;
  cs.prims_for = [&](const CanvasEvent &ev, std::uint64_t &rev) -> const std::vector<CanvasPrim> * {
    if (!cells_ok && (rows > 0 || cols > 0)) { // cells the spec does not hold: nothing to draw
      d.drawn.clear();
      d.base.clear();
      d.built = false;
      rev = 1;
      return &d.base;
    }
    // The keyboard's cell as this frame's key moves it (it is kept below, once the call returns).
    int cr = d.cur_row, cc = d.cur_col;
    move_cursor(ev.key, rows, cols, cr, cc);
    const bool focused = cs.focusable && ev.focused;
    std::string key = look_key(lk) + "|" + spec_key(spec);
    if (focused)
      key += "|f" + std::to_string(cr) + "," + std::to_string(cc);
    if (!d.built || d.data != data || d.key != key) {
      d.base = L.terminal ? terminal_prims(*this, lk, spec, L, focused ? cr : -1, focused ? cc : -1)
                          : pixel_prims(*this, lk, spec, L);
      d.base_rev = canvas_geometry_hash(d.base);
      d.data = data;
      d.key = std::move(key);
      d.built = true;
    }
    // Where the backend has pixels, the hovered cell's outline on top (copied once while the cell
    // and the drawing stay the same).
    int hr = -1, hc = -1;
    if (!L.terminal && ev.hovered && L.cell_at(ev.x, ev.y, hr, hc)) {
      std::vector<CanvasPrim> extra = hover_prims(lk, L, hr, hc);
      rev = mix(d.base_rev, canvas_geometry_hash(extra));
      if (d.drawn.empty() || d.drawn_rev != rev) {
        d.drawn = d.base;
        for (CanvasPrim &p : extra)
          d.drawn.push_back(std::move(p));
        d.drawn_rev = rev;
      }
      return &d.drawn;
    }
    d.drawn.clear();
    rev = d.base_rev;
    return &d.base;
  };
  cs.text_form = [&spec, label](Backend &b, const char *) {
    heatmap_text_form(b, label, spec);
    return CanvasEvent{};
  };
  // Its bind's id, then the label's (canvas pushes it), so a label's "###" keeps the bind's.
  push_id(d.id.empty() ? "heatmap" : d.id.c_str());
  const CanvasEvent e = canvas(label, cs);
  pop_id();

  HeatmapEvent out;
  out.warning = e.warning;
  if (!cells_ok)
    return out;
  // The key, kept; the pointer's cell (none over a gap), a click on it moving the keyboard's cell
  // there; with the focus and the pointer on no cell, the keyboard's cell is the hovered one.
  if (cs.focusable)
    move_cursor(e.key, rows, cols, d.cur_row, d.cur_col);
  int r = -1, c = -1;
  if (e.hovered && L.cell_at(e.x, e.y, r, c)) {
    out.hovered = true;
    out.row = r;
    out.col = c;
    if (e.clicked) {
      out.clicked = true;
      out.click_row = r;
      out.click_col = c;
      d.cur_row = r;
      d.cur_col = c;
    }
  }
  if (cs.focusable && e.focused && !out.hovered) {
    out.hovered = true;
    out.row = d.cur_row;
    out.col = d.cur_col;
  }
  if (cs.focusable && (e.key == "Return" || e.key == "Space")) {
    out.clicked = true;
    out.click_row = d.cur_row;
    out.click_col = d.cur_col;
  }
  return out;
}

} // namespace ariadne
} // namespace cvc

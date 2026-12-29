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

// tf_editor: on the canvas's primitives (docs/roadmap/ARIADNE_CANVAS.md 13.2, CV8c), every
// backend's: Backend::tf_editor lays the transfer-function editor out, builds its primitives
// (CanvasSpec::prims_for, asked for once the pointer and this frame's input are known) and hands
// them to Backend::canvas, which draws them natively (ImGui, the browser) or as a picture (a
// terminal). Where no picture is drawn (canvas's text form) it returns {drawn:false} and the core
// composes the editor from sliders, colour pickers and buttons (tf_editor_emit.cpp), as before.
//
// Where the backend has pixels the drawing is the ImGui editor it replaces (tf_editor_imgui.cpp,
// retired, a port of VolumeRover2's ColorTable2), in document px, top to bottom: the label, the
// 20 px zoom strip (the whole axis's ramp, the part the canvas does not show dimmed, and the two
// range bars), the canvas (the zoom window: the ramp, histogram, hovered bin, meshed interval's
// band, contour tree and spectrum, then the colour bars, isocontour bars, opacity curve and nodes),
// a data-unit axis line, the spectrum legend, the overlay status and the per-isocontour
// information table. Geometry, hit testing, the drag gesture and every edit come from the GL-free
// cvc::tf editor (cvc/tf/editor.h); the right-click menu, the colour and .vinay dialogs and the
// tooltips go through the backend's calls. The canvas stays the backend's last item, so a
// document's tooltip, on_click and on_hover after the editor attach to it.
// In a terminal the same picture, its bars and curves as strokes and its handles as fills; the
// core composes the editor's rows of sliders, pickers and buttons under it (TfEdit::rows).

#include "tf_editor_draw.h"

#include "canvas_emit.h" // canvas_text_probe

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cvc/tf/overlays.h>
#include <cvc/tf/vinay.h>
#include <exception>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace cvc {
namespace ariadne {

namespace {

constexpr float kStripHeight = 20.f;    // ColorTable2's zoom strip
constexpr float kDefaultHeight = 160.f; // the canvas when the document sets no height
constexpr float kWidth = 320.f;         // the canvases' width where the layout gives none
// The strip's place in the layout the pointer is tested on: this far above the canvas, so their
// hit areas (a handle's half, and a terminal's half row, past each) never meet.
constexpr float kGap = 11.f;
// How far the handles may overhang the canvas: half a handle and a px across, and ImGui's item
// spacing up and down, so not onto the zoom strip above or the axis line below.
constexpr float kOverX = tf::kHandleHalf + 1.f, kOverY = 4.f;

// The colours and sizes, read from the backend once a call.
struct Look {
  CanvasColor text, muted, border;
  float ts = 13.0f; // the text size (ImGui's line, the font's size)
  bool terminal = false;
  float col = 8.0f, row = 16.0f; // a terminal's column and row, px
  float probe = 0.0f;            // the font (canvas_text_probe), so a new one lays it out again
};

CanvasColor color_of(const float v[4]) { return CanvasColor{v[0], v[1], v[2], v[3]}; }
CanvasColor rgba(float r, float g, float b, float a = 1.f) { return CanvasColor{r, g, b, a}; }
CanvasColor rgb_of(const float v[3]) { return CanvasColor{v[0], v[1], v[2], 1.f}; }

Look look_of(const Backend &b) {
  Look lk;
  float v[4];
  float t[3];
  b.text_rgb(t);
  lk.text = b.ui_rgba(UiRole::text, v) ? color_of(v) : CanvasColor{t[0], t[1], t[2], 1.0f};
  lk.muted = b.ui_rgba(UiRole::muted, v) ? color_of(v) : CanvasColor{t[0], t[1], t[2], 0.6f};
  lk.border = b.ui_rgba(UiRole::border, v) ? color_of(v) : CanvasColor{t[0], t[1], t[2], 0.35f};
  lk.ts = b.canvas_text_size();
  lk.terminal = b.capabilities().terminal;
  lk.col = std::max(1.0f, b.measure_text("0", lk.ts)[0]);
  lk.row = std::max(1.0f, 1.2f * lk.ts);
  lk.probe = canvas_text_probe(b, lk.ts);
  return lk;
}

// What a drawing was built from, hashed (FNV-1a): built again only when it changes.
struct Hash {
  std::uint64_t h = 1469598103934665603ull;
  void bytes(const void *p, std::size_t n) {
    const unsigned char *c = static_cast<const unsigned char *>(p);
    for (std::size_t i = 0; i < n; ++i) {
      h ^= c[i];
      h *= 1099511628211ull;
    }
  }
  void d(double v) { bytes(&v, sizeof v); }
  void f(float v) { bytes(&v, sizeof v); }
  void i(long long v) { bytes(&v, sizeof v); }
  void s(const std::string &v) {
    i(static_cast<long long>(v.size()));
    bytes(v.data(), v.size());
  }
  void color(const CanvasColor &c) {
    f(c.r);
    f(c.g);
    f(c.b);
    f(c.a);
  }
  void look(const Look &lk) {
    color(lk.text);
    color(lk.muted);
    color(lk.border);
    f(lk.ts);
    i(lk.terminal ? 1 : 0);
    f(lk.col);
    f(lk.row);
    f(lk.probe);
  }
  void ramp(const tf::model &m) {
    i(static_cast<long long>(m.color.size()));
    for (const tf::color_node &c : m.color) {
      d(c.at);
      f(c.r);
      f(c.g);
      f(c.b);
    }
  }
  void model(const tf::model &m) {
    ramp(m);
    i(static_cast<long long>(m.alpha.size()));
    for (const tf::alpha_node &a : m.alpha) {
      d(a.at);
      f(a.a);
    }
    i(static_cast<long long>(m.isocontours.size()));
    for (const tf::isocontour &c : m.isocontours) {
      s(c.id);
      d(c.at);
      i(c.has_rgb ? 1 : 0);
      f(c.r);
      f(c.g);
      f(c.b);
    }
    i(m.opacity_cubed ? 1 : 0);
  }
  void list(const std::vector<double> &v) {
    i(static_cast<long long>(v.size()));
    bytes(v.data(), v.size() * sizeof(double));
  }
  void handle(const tf::handle &k) {
    i(static_cast<int>(k.kind));
    i(k.index);
  }
};

// The editor's id: a hash of its WHOLE key, so two keys that differ only before a "###" (the
// instance id of a "##name" label) keep their own ids, where an id pushed as a label would hash
// from the "###" on.
std::string id_of(const std::string &key) {
  Hash h;
  h.bytes(key.data(), key.size());
  char buf[32];
  std::snprintf(buf, sizeof buf, "tf:%016llx", static_cast<unsigned long long>(h.h));
  return buf;
}

double clamp01(double t) { return t < 0.0 ? 0.0 : (t > 1.0 ? 1.0 : t); }

std::string num(double v) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%.6g", v);
  return buf;
}
std::string num_or_dash(double v) { return std::isfinite(v) ? num(v) : std::string("-"); }
std::string fixed(double v, int places) {
  char buf[48];
  std::snprintf(buf, sizeof(buf), "%.*f", places, v);
  return buf;
}

bool is_node(tf::part k) {
  return k == tf::part::color || k == tf::part::alpha || k == tf::part::isocontour;
}

// Re-anchor a handle on `m`: an isocontour by id (the list re-sorts as one moves), a colour or
// alpha node by index. Invalid once the node is gone (deleted, or replaced from outside).
tf::handle resolve(const tf::model &m, tf::handle h) {
  switch (h.kind) {
  case tf::part::color:
    return (h.index >= 0 && h.index < static_cast<int>(m.color.size())) ? h : tf::handle{};
  case tf::part::alpha:
    return (h.index >= 0 && h.index < static_cast<int>(m.alpha.size())) ? h : tf::handle{};
  case tf::part::isocontour: {
    if (h.id.empty() && h.index >= 0 && h.index < static_cast<int>(m.isocontours.size()))
      h.id = m.isocontours[static_cast<std::size_t>(h.index)].id;
    h.index = m.find_isocontour(h.id);
    return h.index >= 0 ? h : tf::handle{};
  }
  case tf::part::zoom_lo:
  case tf::part::zoom_hi:
    return h;
  default:
    return {};
  }
}

// The index in `to` of the node at `index` in `from`, found by position (unique in a normalized
// list, and at least kMinNodeGap apart where the editor made them), or -1 when it is gone. The
// string form keeps positions to 9 significant digits, so a model that went through it (a peer's
// or a script's read-modify-write) may have moved them by ~1e-9; the nearest within half the gap
// is the same node.
template <typename List> int same_node(const List &from, const List &to, int index) {
  if (index < 0 || index >= static_cast<int>(from.size()))
    return -1;
  const double at = from[static_cast<std::size_t>(index)].at;
  int best = -1;
  double best_d = 0.5 * tf::kMinNodeGap;
  for (std::size_t i = 0; i < to.size(); ++i) {
    const double d = std::fabs(to[i].at - at);
    if (d <= best_d && (best < 0 || d < best_d)) {
      best = static_cast<int>(i);
      best_d = d;
    }
  }
  return best;
}

// Carry a handle taken on `from` over to `to`, which replaced it (an outside write) or inserted or
// removed nodes (an edit): an isocontour by id, a colour or alpha node by position, so a node
// inserted or removed ahead of it does not hand its index to a neighbour. resolve() alone only
// bounds-checks the index. Invalid once the node is gone (deleted, or moved by the other writer).
tf::handle reanchor(const tf::model &from, const tf::model &to, tf::handle h) {
  switch (h.kind) {
  case tf::part::color:
    h.index = same_node(from.color, to.color, h.index);
    return h.index >= 0 ? h : tf::handle{};
  case tf::part::alpha:
    h.index = same_node(from.alpha, to.alpha, h.index);
    return h.index >= 0 ? h : tf::handle{};
  case tf::part::isocontour:
    if (h.id.empty())
      h = resolve(from, h); // pin the id on the model the index was taken on
    return resolve(to, h);
  default:
    return resolve(to, h);
  }
}

// What tf::remove would accept (colour / alpha endpoints are pinned), for greying the menu item.
bool deletable(const tf::model &m, const tf::handle &h) {
  switch (h.kind) {
  case tf::part::color:
    return h.index > 0 && h.index + 1 < static_cast<int>(m.color.size());
  case tf::part::alpha:
    return h.index > 0 && h.index + 1 < static_cast<int>(m.alpha.size());
  case tf::part::isocontour:
    return h.index >= 0;
  default:
    return false;
  }
}

// A preset, Reset or an imported .vinay replaces the look (colour, opacity, isocontours) but keeps
// the domain and resolution, which describe the data and its consumers (the widget offers no
// control for them), and the cubing flag, which ColorTable2 kept outside the table too.
void replace_look(tf::model &m, const tf::model &look) {
  m.color = look.color;
  m.alpha = look.alpha;
  m.isocontours = look.isocontours;
}

// The meshed interval's two bounding isocontours (TfEditorInput's interval_a / interval_b) as
// indices into the model being drawn, the lower bar first; invalid when either is not in it.
struct Interval {
  int lo = -1, hi = -1;
  bool valid() const { return lo >= 0 && hi >= 0; }
  // "lower" / "upper" when isocontour `i` bounds the interval, else nullptr.
  const char *bound(int i) const {
    return !valid() ? nullptr : (i == lo ? "lower" : (i == hi ? "upper" : nullptr));
  }
};

Interval find_interval(const tf::model &m, const std::string &a, const std::string &b) {
  Interval r;
  const int ia = a.empty() ? -1 : m.find_isocontour(a);
  const int ib = b.empty() ? -1 : m.find_isocontour(b);
  if (ia < 0 || ib < 0 || ia == ib)
    return r;
  const bool a_low = m.isocontours[static_cast<std::size_t>(ia)].at <=
                     m.isocontours[static_cast<std::size_t>(ib)].at;
  r.lo = a_low ? ia : ib;
  r.hi = a_low ? ib : ia;
  return r;
}

// The histogram bin holding data value `value` (bins uniform over [rlo, rhi], the last one closed)
// and its share of every counted value; index -1 when the value is outside the bins.
struct Bin {
  int index = -1;
  double from = 0.0, to = 0.0, count = 0.0, share = 0.0;
};
Bin bin_at(const std::vector<double> &bins, double rlo, double rhi, double value) {
  Bin b;
  const std::size_t n = bins.size();
  if (n == 0 || !(rhi > rlo) || !(value >= rlo && value <= rhi))
    return b;
  const double step = (rhi - rlo) / static_cast<double>(n);
  const std::size_t i = std::min(n - 1, static_cast<std::size_t>((value - rlo) / step));
  double total = 0.0;
  for (double c : bins)
    if (std::isfinite(c) && c > 0.0)
      total += c;
  b.index = static_cast<int>(i);
  b.from = rlo + step * static_cast<double>(i);
  b.to = i + 1 == n ? rhi : rlo + step * static_cast<double>(i + 1);
  b.count = std::isfinite(bins[i]) ? bins[i] : 0.0;
  b.share = total > 0.0 ? b.count / total : 0.0;
  return b;
}

bool same(const tf::handle &a, tf::part kind, int index) {
  return a.kind == kind && a.index == index;
}

// ---- primitives -----------------------------------------------------------------------------

// The rectangle a part of the drawing is cut to, box px.
struct Clip {
  float x0 = -1e9f, y0 = -1e9f, x1 = 1e9f, y1 = 1e9f;
};

// The segment from a to b cut to `c` (Liang-Barsky); false when none of it is inside. An end
// inside stays exactly as it was, so the next segment of a line still starts where this one ends.
bool clip_segment(const Clip &c, float &ax, float &ay, float &bx, float &by) {
  if (!std::isfinite(ax) || !std::isfinite(ay) || !std::isfinite(bx) || !std::isfinite(by))
    return false;
  const double dx = static_cast<double>(bx) - ax, dy = static_cast<double>(by) - ay;
  double t0 = 0.0, t1 = 1.0;
  const auto side = [&](double p, double q) { // the part where p t <= q
    if (p == 0.0)
      return q >= 0.0;
    const double r = q / p;
    if (p < 0.0) {
      if (r > t1)
        return false;
      t0 = std::max(t0, r);
    } else {
      if (r < t0)
        return false;
      t1 = std::min(t1, r);
    }
    return true;
  };
  if (!side(-dx, static_cast<double>(ax) - c.x0) || !side(dx, c.x1 - static_cast<double>(ax)) ||
      !side(-dy, static_cast<double>(ay) - c.y0) || !side(dy, c.y1 - static_cast<double>(ay)))
    return false;
  const double ox = ax, oy = ay;
  if (t1 < 1.0) {
    bx = static_cast<float>(ox + t1 * dx);
    by = static_cast<float>(oy + t1 * dy);
  }
  if (t0 > 0.0) {
    ax = static_cast<float>(ox + t0 * dx);
    ay = static_cast<float>(oy + t0 * dy);
  }
  return true;
}

void add_rect(CanvasFill &f, float x0, float y0, float x1, float y1) {
  f.xy.insert(f.xy.end(), {x0, y0, x1, y0, x1, y1, x0, y0, x1, y1, x0, y1});
  f.contours.push_back({x0, y0, x1, y0, x1, y1, x0, y1});
}

// The prims of one canvas in drawing order, each cut to the clip as ImGui's clip rect cut what it
// drew. A flat rectangle joins the fill just before it when that has its colour and edge (one
// fill for a histogram's columns), unless it must stay alone: a backend draws a fill of one
// rectangle as one quad (ImGui's AddRectFilled's four vertices).
struct Ink {
  std::vector<CanvasPrim> &out;
  Clip clip;
  // What is drawn is cut at the canvas's box by the backend too (CanvasPrim::clip_to_box), as
  // ImGui's clip rect cut the old editor's layers: a line's width and antialiasing reach past the
  // edge its centre is cut at.
  bool boxed = false;
  std::size_t join = static_cast<std::size_t>(-1); // the fill the next rectangle may join

  explicit Ink(std::vector<CanvasPrim> &o) : out(o) {}

  void push(CanvasPrim &&p, bool joinable) {
    p.clip_to_box = boxed;
    out.push_back(std::move(p));
    join = joinable ? out.size() - 1 : static_cast<std::size_t>(-1);
  }

  // AddRectFilled: unantialiased (CanvasEdge::Hard), as ImGui fills a rectangle; an outline's
  // sides at fractional px antialiased as ImGui strokes them (CanvasEdge::Smooth).
  void rect(float x0, float y0, float x1, float y1, const CanvasColor &c,
            CanvasEdge edge = CanvasEdge::Hard, bool alone = false) {
    x0 = std::max(x0, clip.x0);
    y0 = std::max(y0, clip.y0);
    x1 = std::min(x1, clip.x1);
    y1 = std::min(y1, clip.y1);
    if (!(x1 > x0) || !(y1 > y0))
      return;
    if (!alone && join < out.size() && out[join].clip_to_box == boxed)
      if (CanvasFill *f = std::get_if<CanvasFill>(&out[join].what))
        if (!f->gradient && f->color == c && f->edge == edge) {
          add_rect(*f, x0, y0, x1, y1);
          return;
        }
    CanvasFill f;
    f.color = c;
    f.edge = edge;
    add_rect(f, x0, y0, x1, y1);
    CanvasPrim p;
    p.what = std::move(f);
    push(std::move(p), !alone);
  }

  // AddRect(a, b, c, 0, t): ImGui strokes the rectangle half a px in from its edges, t wide; here
  // four rectangles that cover that stroke and do not overlap.
  void ring(float x0, float y0, float x1, float y1, float t, const CanvasColor &c,
            CanvasEdge edge) {
    const float h = 0.5f * t;
    const float l0 = x0 + 0.5f - h, l1 = x0 + 0.5f + h, r0 = x1 - 0.5f - h, r1 = x1 - 0.5f + h;
    const float t0 = y0 + 0.5f - h, t1 = y0 + 0.5f + h, b0 = y1 - 0.5f - h, b1 = y1 - 0.5f + h;
    rect(l0, t0, r1, t1, c, edge);
    rect(l0, b0, r1, b1, c, edge);
    rect(l0, t1, l1, b0, c, edge);
    rect(r0, t1, r1, b0, c, edge);
  }

  // AddRectFilledMultiColor with its left corners `a` and its right corners `b`: a rectangle
  // shaded across, unantialiased.
  void shade(float x0, float y0, float x1, float y1, const CanvasColor &a, const CanvasColor &b) {
    const float w = x1 - x0;
    if (!(w > 0.f))
      return;
    const double gt[3] = {1.0 / w, 0.0, -static_cast<double>(x0) / w};
    x0 = std::max(x0, clip.x0);
    y0 = std::max(y0, clip.y0);
    x1 = std::min(x1, clip.x1);
    y1 = std::min(y1, clip.y1);
    if (!(x1 > x0) || !(y1 > y0))
      return;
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
    push(std::move(p), false);
  }

  // AddPolyline: the points (x y pairs) as a line `width` px wide, cut to the clip segment by
  // segment (a piece that leaves it and comes back is a line of its own).
  void line(const std::vector<float> &xy, const CanvasColor &c, float width) {
    std::vector<float> run;
    const auto flush = [&] {
      if (run.size() >= 4) {
        CanvasStroke s;
        s.xy = std::move(run);
        s.width_px = width;
        s.rgba = canvas_pack(c);
        CanvasPrim p;
        p.what = std::move(s);
        push(std::move(p), false);
      }
      run.clear();
    };
    for (std::size_t k = 0; k + 3 < xy.size(); k += 2) {
      float ax = xy[k], ay = xy[k + 1], bx = xy[k + 2], by = xy[k + 3];
      if (!clip_segment(clip, ax, ay, bx, by)) {
        flush();
        continue;
      }
      if (run.size() < 2 || run[run.size() - 2] != ax || run.back() != ay) {
        flush();
        run = {ax, ay};
      }
      run.push_back(bx);
      run.push_back(by);
    }
    flush();
  }
  // AddLine: ImGui strokes it from half a px right of and below its ends.
  void segment(float ax, float ay, float bx, float by, const CanvasColor &c, float width) {
    line({ax + 0.5f, ay + 0.5f, bx + 0.5f, by + 0.5f}, c, width);
  }
};

// Texts laid out by the canvas's builder, in the order added: each a line one size tall, its em
// box's top at y, where ImGui put a text's top.
struct Texts {
  std::vector<CanvasShape> list;

  void add(float x, float y, std::string t, const CanvasColor &c) {
    if (t.empty())
      return;
    CanvasShape s;
    s.name = std::to_string(list.size());
    s.kind = CanvasKind::Text;
    s.ok = true;
    s.x = x;
    s.y = y;
    s.line_height = 1.0f;
    s.text = std::move(t);
    s.anchor = CanvasAnchor::Start;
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

// ---- drawing --------------------------------------------------------------------------------

// The colour ramp over normalized [t0, t1] into [left, right] x [top, bottom]: one two-colour
// gradient quad per colour segment, exactly the piecewise-linear RGB the baked table holds (a hard
// edge — two nodes at one position — stays hard). `x_of_t` maps t into the target's x.
template <typename X>
void draw_ramp(Ink &ink, const tf::model &m, double t0, double t1, float left, float right,
               float top, float bottom, X x_of_t) {
  if (m.color.size() < 2) { // never after normalize(); ColorTable2 drew a grey ramp
    const float g0 = static_cast<float>(t0), g1 = static_cast<float>(t1);
    ink.shade(left, top, right, bottom, rgba(g0, g0, g0), rgba(g1, g1, g1));
    return;
  }
  for (std::size_t i = 0; i + 1 < m.color.size(); ++i) {
    const tf::color_node &p = m.color[i], &q = m.color[i + 1];
    const double a = std::max(p.at, t0), b = std::min(q.at, t1);
    if (b <= a)
      continue;
    const double span = q.at - p.at;
    auto lerp = [&](double t) {
      const float u = span > 0.0 ? static_cast<float>((t - p.at) / span) : 0.f;
      return rgba(p.r + (q.r - p.r) * u, p.g + (q.g - p.g) * u, p.b + (q.b - p.b) * u);
    };
    // Run the window's first and last segments out to the edges, so no sub-pixel seam shows there.
    const float xa = a <= t0 ? left : x_of_t(a);
    const float xb = b >= t1 ? right : x_of_t(b);
    ink.shade(xa, top, xb, bottom, lerp(a), lerp(b));
  }
}

// The histogram under the zoom window. Bins are uniform over the data range [rlo, rhi], which an
// explicit domain need not match, so each bin is placed through the domain mapping. Heights follow
// tf::render_preview: ColorTable2's linear scale over [smallest bin, top], the top clipped to 1.5x
// the second-largest bin (a background spike would flatten everything else) unless that clips a
// lone bin away, or log(1 + count). Bins are folded into pixel columns (max), so a fine histogram
// costs at most one quad per column.
void draw_histogram(Ink &ink, const tf::layout &l, const tf::view &v,
                    const std::vector<double> &bins, double rlo, double rhi, double lo, double hi) {
  const std::size_t n = bins.size();
  if (n == 0 || l.canvas_w < 1.f)
    return;
  double top = 0.0, second = 0.0, low = HUGE_VAL;
  for (double b : bins) {
    if (!std::isfinite(b))
      continue;
    if (b > top) {
      second = top;
      top = b;
    } else if (b > second) {
      second = b;
    }
    low = std::min(low, b);
  }
  if (!std::isfinite(low))
    return;
  std::vector<float> frac(n, 0.f);
  if (v.log_histogram) {
    const double d = std::log1p(std::max(top, 0.0));
    if (d <= 0.0)
      return;
    for (std::size_t i = 0; i < n; ++i)
      if (std::isfinite(bins[i]))
        frac[i] = static_cast<float>(std::log1p(std::max(bins[i], 0.0)) / d);
  } else {
    if (n >= 2 && top > 1.5 * second && 1.5 * second > low)
      top = 1.5 * second;
    if (top <= low)
      return;
    for (std::size_t i = 0; i < n; ++i)
      if (std::isfinite(bins[i]))
        frac[i] = static_cast<float>(clamp01((bins[i] - low) / (top - low)));
  }
  const int w = std::max(1, static_cast<int>(std::ceil(l.canvas_w)));
  std::vector<float> column(static_cast<std::size_t>(w), 0.f);
  const double step = (rhi - rlo) / static_cast<double>(n);
  for (std::size_t i = 0; i < n; ++i) {
    if (frac[i] <= 0.f)
      continue;
    const double t0 = tf::to_normalized(rlo + step * static_cast<double>(i), lo, hi);
    const double t1 = tf::to_normalized(rlo + step * static_cast<double>(i + 1), lo, hi);
    if (std::max(t0, t1) < v.zoom_lo || std::min(t0, t1) > v.zoom_hi)
      continue;
    // Clamped before the int conversion: a bin far outside a narrow explicit domain maps far off.
    const float x0 = std::clamp(tf::x_of(l, v, t0) - l.canvas_x, -1.f, l.canvas_w + 1.f);
    const float x1 = std::clamp(tf::x_of(l, v, t1) - l.canvas_x, -1.f, l.canvas_w + 1.f);
    int c0 = static_cast<int>(std::floor(std::min(x0, x1)));
    int c1 = static_cast<int>(std::ceil(std::max(x0, x1))) - 1;
    c1 = std::max(c1, c0);
    c0 = std::max(c0, 0);
    c1 = std::min(c1, w - 1);
    for (int c = c0; c <= c1; ++c)
      column[static_cast<std::size_t>(c)] = std::max(column[static_cast<std::size_t>(c)], frac[i]);
  }
  // Over the colour ramp ColorTable2 shaded translucently; over the flat grey it drew solid black.
  const CanvasColor dark = v.show_color ? rgba(0.25f, 0.25f, 0.25f, 0.4f) : rgba(0.f, 0.f, 0.f);
  const float bottom = l.canvas_y + l.canvas_h;
  for (int c = 0; c < w;) {
    const float f = column[static_cast<std::size_t>(c)];
    int e = c;
    while (e + 1 < w && column[static_cast<std::size_t>(e + 1)] == f)
      ++e;
    if (f > 0.f)
      ink.rect(l.canvas_x + static_cast<float>(c), tf::y_of(l, f),
               l.canvas_x + static_cast<float>(e + 1), bottom, dark);
    c = e + 1;
  }
}

// The contour tree: each arc from (value, layout x) to (value, layout x), the value along the TF
// axis and the layout down the canvas inside ColorTable2's 10% inset. Black over a light halo so it
// reads over both ends of a ramp; every halo first, so no halo paints over an earlier arc (a
// terminal draws no halo: it would cover the line).
void draw_tree(Ink &ink, const Look &lk, const tf::layout &l, const tf::view &v,
               const tf::tree_overlay &tree, double lo, double hi) {
  const int nv = static_cast<int>(tree.vertices.size());
  auto y_of_layout = [&](float x) {
    return l.canvas_y + (1.f - x) * (l.canvas_h - 1.f) * 0.8f + l.canvas_h * 0.1f;
  };
  std::vector<float> arcs; // x0 y0 x1 y1 an arc
  arcs.reserve(4 * tree.edges.size());
  for (const auto &e : tree.edges) {
    if (e.first < 0 || e.first >= nv || e.second < 0 || e.second >= nv)
      continue;
    const tf::tree_overlay::vertex &a = tree.vertices[static_cast<std::size_t>(e.first)];
    const tf::tree_overlay::vertex &b = tree.vertices[static_cast<std::size_t>(e.second)];
    if (!std::isfinite(a.value) || !std::isfinite(b.value))
      continue;
    const double ta = tf::to_normalized(a.value, lo, hi), tb = tf::to_normalized(b.value, lo, hi);
    if (std::max(ta, tb) < v.zoom_lo || std::min(ta, tb) > v.zoom_hi)
      continue;
    arcs.insert(arcs.end(),
                {tf::x_of(l, v, ta), y_of_layout(a.x), tf::x_of(l, v, tb), y_of_layout(b.x)});
  }
  if (!lk.terminal)
    for (std::size_t k = 0; k + 3 < arcs.size(); k += 4)
      ink.segment(arcs[k], arcs[k + 1], arcs[k + 2], arcs[k + 3], rgba(1.f, 1.f, 1.f, 0.45f), 3.f);
  for (std::size_t k = 0; k + 3 < arcs.size(); k += 4)
    ink.segment(arcs[k], arcs[k + 1], arcs[k + 2], arcs[k + 3], rgba(0.f, 0.f, 0.f), 1.f);
}

// The contour spectrum's four signature functions, each normalized to the canvas height on its own
// (they have unrelated units), sampled uniformly over the data range. A non-finite sample breaks
// the curve rather than dragging it to an edge; a constant function carries nothing and is skipped
// (ColorTable2 divided by zero), as in tf::render_preview.
void draw_spectrum(Ink &ink, const tf::layout &l, const tf::view &v, const tf::spectrum_overlay &sp,
                   double rlo, double rhi, double lo, double hi) {
  struct Curve {
    const std::vector<double> *f;
    float r, g, b;
  };
  const Curve curves[] = {{&sp.area, 1.f, 0.f, 0.f},
                          {&sp.min_volume, 0.f, 1.f, 0.f},
                          {&sp.max_volume, 0.f, 0.f, 1.f},
                          {&sp.gradient, 1.f, 1.f, 0.f}};
  std::vector<float> pts;
  for (const Curve &c : curves) {
    const std::vector<double> &f = *c.f;
    const std::size_t n = f.size();
    if (n < 2)
      continue;
    double fmin = HUGE_VAL, fmax = -HUGE_VAL;
    for (double s : f)
      if (std::isfinite(s)) {
        fmin = std::min(fmin, s);
        fmax = std::max(fmax, s);
      }
    const double span = fmax - fmin;
    if (!(span > 0.0))
      continue;
    const CanvasColor color = rgba(c.r, c.g, c.b);
    pts.clear();
    for (std::size_t i = 0; i < n; ++i) {
      if (!std::isfinite(f[i])) {
        ink.line(pts, color, 1.5f);
        pts.clear();
        continue;
      }
      const double value = rlo + (rhi - rlo) * static_cast<double>(i) / static_cast<double>(n - 1);
      const double t = tf::to_normalized(value, lo, hi);
      pts.push_back(tf::x_of(l, v, t));
      pts.push_back(tf::y_of(l, static_cast<float>((f[i] - fmin) / span)));
    }
    ink.line(pts, color, 1.5f);
  }
}

// A ColorTable2 bar: a 2 px full-height line and a 10x10 handle on the bottom edge, outlined. In a
// terminal the line is a stroke (a 2 px fill would vanish between its raster's px) and the handle
// white while it is hot or selected.
void draw_bar(Ink &ink, const Look &lk, float x, float top, float bottom, const CanvasColor &line,
              const CanvasColor &fill, const CanvasColor &edge, bool hot, bool selected) {
  const CanvasColor white = rgba(1.f, 1.f, 1.f);
  const float h = tf::kHandleHalf;
  const float ax = x - h, ay = bottom - 1.f - 2.f * h, bx = x + h, by = bottom - 1.f;
  if (lk.terminal) {
    ink.line({x, top, x, bottom}, hot ? white : line, 2.f);
    ink.rect(ax, ay, bx, by, hot || selected ? white : fill);
    return;
  }
  ink.rect(x - 1.f, top, x + 1.f, bottom, hot ? white : line);
  ink.rect(ax, ay, bx, by, fill);
  ink.ring(ax, ay, bx, by, 1.f, edge, CanvasEdge::Smooth);
  if (selected)
    ink.ring(ax - 2.f, ay - 2.f, bx + 2.f, by + 2.f, 2.f, white, CanvasEdge::Smooth);
  else if (hot)
    ink.ring(ax - 1.f, ay - 1.f, bx + 1.f, by + 1.f, 1.f, white, CanvasEdge::Smooth);
}

// The opacity curve and its nodes. With opacity_cubed the table holds a^3, which is not
// piecewise-linear in the nodes, so the curve is sampled; the nodes (what a drag moves) still sit
// at their control values, joined by a faint control polygon. A terminal draws the curve alone
// (no halo, no control polygon) and a hot or selected node in its highlight's colour.
void draw_opacity(Ink &ink, const Look &lk, const tf::layout &l, const tf::view &v,
                  const tf::model &m, const tf::handle &hot, const tf::handle &selected) {
  std::vector<float> ctrl;
  ctrl.reserve(2 * m.alpha.size());
  for (const tf::alpha_node &n : m.alpha) {
    ctrl.push_back(tf::x_of(l, v, n.at));
    ctrl.push_back(tf::y_of(l, n.a));
  }
  const CanvasColor halo = rgba(1.f, 1.f, 1.f, 0.45f), dark = rgba(0.f, 0.f, 0.f);
  if (m.opacity_cubed) {
    if (!lk.terminal)
      ink.line(ctrl, rgba(0.f, 0.f, 0.f, 0.35f), 1.f);
    const int n = std::max(2, static_cast<int>(l.canvas_w / 2.f) + 1);
    std::vector<float> curve;
    curve.reserve(2 * static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i) {
      const float x = l.canvas_x + l.canvas_w * static_cast<float>(i) / static_cast<float>(n - 1);
      curve.push_back(x);
      curve.push_back(tf::y_of(l, m.alpha_at(tf::t_of(l, v, x))));
    }
    if (!lk.terminal)
      ink.line(curve, halo, 3.5f);
    ink.line(curve, dark, 1.5f);
  } else {
    if (!lk.terminal)
      ink.line(ctrl, halo, 3.5f);
    ink.line(ctrl, dark, 1.5f);
  }
  const float h = tf::kHandleHalf;
  const CanvasColor white = rgba(1.f, 1.f, 1.f), yellow = rgba(1.f, 1.f, 0.f);
  for (std::size_t i = 0; i + 1 < ctrl.size(); i += 2) {
    const int idx = static_cast<int>(i / 2);
    const float cx = ctrl[i], cy = ctrl[i + 1];
    const bool sel = same(selected, tf::part::alpha, idx), lit = same(hot, tf::part::alpha, idx);
    if (lk.terminal) {
      ink.rect(cx - h, cy - h, cx + h, cy + h, sel ? white : (lit ? yellow : rgba(0.f, 0.f, 1.f)));
      continue;
    }
    ink.rect(cx - h, cy - h, cx + h, cy + h, rgba(0.f, 0.f, 1.f));
    if (sel)
      ink.ring(cx - h - 1.f, cy - h - 1.f, cx + h + 1.f, cy + h + 1.f, 2.f, white,
               CanvasEdge::Smooth);
    else if (lit)
      ink.ring(cx - h, cy - h, cx + h, cy + h, 1.f, yellow, CanvasEdge::Smooth);
  }
}

// The zoom strip, in its own box: the whole axis's ramp, the part the canvas does not show dimmed,
// and the two grey range bars that set the window.
void draw_strip(Ink &ink, const Look &lk, const tf::layout &l, const tf::view &v,
                const tf::model &m, tf::part hot) {
  const float ax = l.strip_x, ay = l.strip_y;
  const float bx = l.strip_x + l.strip_w, by = l.strip_y + l.strip_h;
  ink.clip = Clip{ax, ay, bx, by};
  draw_ramp(ink, m, 0.0, 1.0, ax, bx, ay, by, [&](double t) { return tf::strip_x_of(l, t); });
  const float xl = tf::strip_x_of(l, v.zoom_lo), xr = tf::strip_x_of(l, v.zoom_hi);
  const CanvasColor dim = rgba(0.f, 0.f, 0.f, 0.45f);
  if (xl > ax)
    ink.rect(ax, ay, xl, by, dim);
  if (xr < bx)
    ink.rect(xr, ay, bx, by, dim);
  // The bars may overhang the strip by half a handle at the axis ends.
  ink.clip = Clip{ax - kOverX, ay, bx + kOverX, by};
  const CanvasColor grey = rgba(0.5f, 0.5f, 0.5f), dark = rgba(0.15f, 0.15f, 0.15f);
  draw_bar(ink, lk, xl, ay, by, grey, grey, dark, hot == tf::part::zoom_lo, false);
  draw_bar(ink, lk, xr, ay, by, grey, grey, dark, hot == tf::part::zoom_hi, false);
  ink.clip = Clip{};
  if (!lk.terminal)
    ink.ring(ax, ay, bx, by, 1.f, lk.border, CanvasEdge::Hard);
}

// What the canvas shows besides the model and the view.
struct Shown {
  const tf::overlays *ov = nullptr;
  double lo = 0.0, hi = 1.0, rlo = 0.0, rhi = 1.0;
  tf::handle hot, selected;
  Interval ivl;
  Bin hover_bin;
};

// The canvas, far to near in ColorTable2's depth order (which is also the pick order, nearest
// first: opacity nodes, isocontour bars, colour bars), so what the pointer grabs is what is on top.
void draw_canvas(Ink &ink, const Look &lk, const tf::layout &l, const tf::view &v,
                 const tf::model &m, const Shown &sc) {
  const tf::overlays &ov = *sc.ov;
  const float ax = l.canvas_x, ay = l.canvas_y;
  const float bx = l.canvas_x + l.canvas_w, by = l.canvas_y + l.canvas_h;
  ink.clip = Clip{ax, ay, bx, by};
  ink.boxed = true;
  if (v.show_color)
    draw_ramp(ink, m, v.zoom_lo, v.zoom_hi, ax, bx, ay, by,
              [&](double t) { return tf::x_of(l, v, t); });
  else
    ink.rect(ax, ay, bx, by, rgba(0.5f, 0.5f, 0.5f));
  if (v.show_histogram && !ov.histogram.empty())
    draw_histogram(ink, l, v, ov.histogram, sc.rlo, sc.rhi, sc.lo, sc.hi);
  // The bin under the pointer (the readout's), lit across the canvas height; at least a pixel
  // wide, since a fine histogram's bins can be narrower.
  if (sc.hover_bin.index >= 0) {
    const float x0 = std::clamp(tf::x_of(l, v, tf::to_normalized(sc.hover_bin.from, sc.lo, sc.hi)),
                                ax - 1.f, bx + 1.f);
    const float x1 = std::clamp(tf::x_of(l, v, tf::to_normalized(sc.hover_bin.to, sc.lo, sc.hi)),
                                ax - 1.f, bx + 1.f);
    ink.rect(std::min(x0, x1), ay, std::max(std::max(x0, x1), std::min(x0, x1) + 1.f), by,
             rgba(1.f, 1.f, 1.f, 0.25f), CanvasEdge::Hard, true);
  }
  // The meshed interval: the band between its two bars, a translucent magenta (the bars' colour)
  // over the ramp and histogram, under the curves; through the zoom window, hidden with the bars.
  if (v.show_isocontours && sc.ivl.valid()) {
    // Clamped to just past the canvas: a bar far outside a narrow zoom window maps far off.
    const auto x = [&](int i) {
      return std::clamp(tf::x_of(l, v, m.isocontours[static_cast<std::size_t>(i)].at), ax - 1.f,
                        bx + 1.f);
    };
    const float x0 = x(sc.ivl.lo), x1 = x(sc.ivl.hi);
    if (x1 > x0)
      ink.rect(x0, ay, x1, by, rgba(1.f, 0.f, 1.f, tf::kIntervalAlpha), CanvasEdge::Hard, true);
  }
  if (v.show_contour_tree && !ov.tree.empty())
    draw_tree(ink, lk, l, v, ov.tree, sc.lo, sc.hi);
  if (v.show_contour_spectrum && !ov.spectrum.empty())
    draw_spectrum(ink, l, v, ov.spectrum, sc.rlo, sc.rhi, sc.lo, sc.hi);

  // Handles may overhang the canvas by half their size (the endpoints sit on its edges), but not
  // onto the zoom strip above or the axis line below.
  ink.clip = Clip{ax - kOverX, ay - kOverY, bx + kOverX, by + kOverY};
  ink.boxed = false;
  if (v.show_color) {
    const CanvasColor cyan = rgba(0.f, 1.f, 1.f), red = rgba(1.f, 0.f, 0.f);
    for (std::size_t i = 0; i < m.color.size(); ++i) {
      const int idx = static_cast<int>(i);
      draw_bar(ink, lk, tf::x_of(l, v, m.color[i].at), ay, by, cyan, red, cyan,
               same(sc.hot, tf::part::color, idx), same(sc.selected, tf::part::color, idx));
    }
  }
  if (v.show_isocontours) {
    const CanvasColor magenta = rgba(1.f, 0.f, 1.f), green = rgba(0.f, 1.f, 0.f);
    for (std::size_t i = 0; i < m.isocontours.size(); ++i) {
      const tf::isocontour &iso = m.isocontours[i];
      const int idx = static_cast<int>(i);
      const float x = tf::x_of(l, v, iso.at);
      draw_bar(ink, lk, x, ay, by, magenta, green, magenta, same(sc.hot, tf::part::isocontour, idx),
               same(sc.selected, tf::part::isocontour, idx));
      // The surface's own colour (its override, else the ramp) in a swatch at the top of the bar:
      // ColorTable2's isocontours had none, but the model's can.
      float rgb[3];
      m.isocontour_rgb(iso, rgb);
      ink.rect(x - 4.f, ay + 1.f, x + 4.f, ay + 9.f, rgb_of(rgb));
      if (!lk.terminal)
        ink.ring(x - 4.f, ay + 1.f, x + 4.f, ay + 9.f, 1.f, magenta, CanvasEdge::Smooth);
    }
  }
  if (v.show_opacity)
    draw_opacity(ink, lk, l, v, m, sc.hot, sc.selected);
  ink.clip = Clip{};
  if (!lk.terminal)
    ink.ring(ax, ay, bx, by, 1.f, lk.border, CanvasEdge::Hard);
}

// ---- tooltips -------------------------------------------------------------------------------

// A line of a tooltip: muted (ImGui's disabled text), or after a swatch of its colour.
struct TipLine {
  std::string text;
  bool muted = false;
  bool swatch = false;
  float rgb[3] = {0.f, 0.f, 0.f};
};

void add(std::vector<TipLine> &t, std::string text, bool muted = false) {
  TipLine l;
  l.text = std::move(text);
  l.muted = muted;
  t.push_back(std::move(l));
}
void add_swatched(std::vector<TipLine> &t, std::string text, const float rgb[3]) {
  TipLine l;
  l.text = std::move(text);
  l.swatch = true;
  std::copy(rgb, rgb + 3, l.rgb);
  t.push_back(std::move(l));
}

std::string rgb_text(const float rgb[3]) {
  return "rgb " + fixed(rgb[0], 3) + ", " + fixed(rgb[1], 3) + ", " + fixed(rgb[2], 3);
}

// A tooltip of the backend's own (the lines, a swatch before a colour's), else its plain text.
void show_tip(Backend &b, const Look &lk, const std::vector<TipLine> &lines, bool always) {
  if (lines.empty())
    return;
  if (b.begin_tooltip(always)) {
    const float muted[3] = {lk.muted.r, lk.muted.g, lk.muted.b};
    for (const TipLine &t : lines) {
      if (t.swatch)
        b.swatch(t.rgb);
      if (t.muted)
        b.text_line_colored(t.text.c_str(), muted);
      else
        b.text_line(t.text.c_str());
    }
    b.end_tooltip();
    return;
  }
  // A terminal shows a tooltip on one row: its lines side by side.
  std::string all;
  for (const TipLine &t : lines) {
    if (!all.empty())
      all += lk.terminal ? "  " : "\n";
    all += t.text;
  }
  b.set_tooltip(all.c_str());
}

// The hovered (or dragged) handle's values, positions in data units.
std::vector<TipLine> handle_tip(const tf::model &m, const tf::handle &h, const tf::view &v,
                                const Shown &sc) {
  std::vector<TipLine> t;
  switch (h.kind) {
  case tf::part::alpha: {
    const tf::alpha_node &n = m.alpha[static_cast<std::size_t>(h.index)];
    add(t, "Opacity node " + std::to_string(h.index + 1));
    add(t, "value " + num(tf::to_data(n.at, sc.lo, sc.hi)));
    if (m.opacity_cubed)
      add(t, "opacity " + fixed(n.a, 3) + " (cubed " + fixed(n.a * n.a * n.a, 3) + ")");
    else
      add(t, "opacity " + fixed(n.a, 3));
    break;
  }
  case tf::part::color: {
    const tf::color_node &n = m.color[static_cast<std::size_t>(h.index)];
    const float rgb[3] = {n.r, n.g, n.b};
    add(t, "Colour node " + std::to_string(h.index + 1));
    add(t, "value " + num(tf::to_data(n.at, sc.lo, sc.hi)));
    add_swatched(t, rgb_text(rgb), rgb);
    break;
  }
  case tf::part::isocontour: {
    const tf::isocontour &iso = m.isocontours[static_cast<std::size_t>(h.index)];
    const tf::isocontour_info info = tf::describe(m, iso, sc.lo, sc.hi, sc.ov);
    float rgb[3];
    m.isocontour_rgb(iso, rgb);
    add(t, "Isocontour " + iso.id);
    if (const char *bound = sc.ivl.bound(h.index))
      add(t, std::string(bound) + " bound of the meshed interval");
    add(t, "isovalue " + num(info.isovalue));
    add_swatched(t, rgb_text(rgb) + (iso.has_rgb ? "" : " (ramp)"), rgb);
    add(t, "opacity " + fixed(m.isocontour_opacity(iso), 3));
    if (std::isfinite(info.area)) {
      add(t, "area " + num(info.area));
      add(t, "min volume " + num_or_dash(info.min_volume));
      add(t, "max volume " + num_or_dash(info.max_volume));
      add(t, "gradient " + num_or_dash(info.gradient));
    }
    if (info.components >= 0)
      add(t, "components " + std::to_string(info.components));
    break;
  }
  case tf::part::zoom_lo:
    add(t, "Zoom from " + num(tf::to_data(v.zoom_lo, sc.lo, sc.hi)));
    break;
  case tf::part::zoom_hi:
    add(t, "Zoom to " + num(tf::to_data(v.zoom_hi, sc.lo, sc.hi)));
    break;
  default:
    break;
  }
  return t;
}

// Over empty canvas: what lies under the pointer at normalized `t` -- the histogram bin and its
// count, the contour spectrum's values and the contour tree's components, each while shown and
// published -- and where the rest is.
std::vector<TipLine> readout(const tf::model &m, const tf::view &v, const Shown &sc, double t,
                             const Bin &bin) {
  std::vector<TipLine> r;
  add(r, "value " + num(tf::to_data(t, sc.lo, sc.hi)));
  if (bin.index >= 0) {
    add(r, "histogram bin " + std::to_string(bin.index + 1) + " of " +
               std::to_string(sc.ov->histogram.size()) + ": " + num(bin.from) + " to " +
               num(bin.to));
    add(r, "count " + num(bin.count) + " (" + fixed(100.0 * bin.share, 1) + "%)");
  }
  tf::isocontour probe;
  probe.at = t;
  const tf::isocontour_info info = tf::describe(m, probe, sc.lo, sc.hi, sc.ov);
  if (v.show_contour_spectrum && std::isfinite(info.area)) {
    add(r, "area " + num(info.area));
    add(r, "min volume " + num_or_dash(info.min_volume));
    add(r, "max volume " + num_or_dash(info.max_volume));
    add(r, "gradient " + num_or_dash(info.gradient));
  }
  if (v.show_contour_tree && info.components >= 0)
    add(r, "components " + std::to_string(info.components));
  if (v.show_opacity)
    add(r, "Double-click: add an opacity node here", true);
  add(r, "Right-click: Add, Display (histogram, contour spectrum, contour tree),", true);
  add(r, "Presets", true);
  return r;
}

// ---- the editor -------------------------------------------------------------------------------

// One frame of one editor: its input applied, its canvases drawn, its menu, dialogs and tooltips.
class Editor {
public:
  Editor(Backend &backend, TfEditorDraw &draw, const TfEditorInput &input)
      : b(backend), d(draw), in(input) {}

  TfEdit run(const char *label, const char *key);

private:
  Backend &b;
  TfEditorDraw &d;
  const TfEditorInput &in;
  Look lk;
  tf::model fallback;
  tf::overlays no_overlays;
  Shown sc;
  TfEdit e;
  tf::model m;
  bool edited = false, commit = false;
  std::string id; // pushed around everything it draws (and its slot past 0)

  // This frame: the boxes (px), whether each canvas's input was applied, the pointer over each
  // (the strip's in the main box's px), and what the pointer is over.
  float W = kWidth, H = kDefaultHeight, Hs = kStripHeight;
  bool text_form = false, strip_done = false, main_done = false;
  bool strip_hovered = false, main_hovered = false;
  float sx = 0.f, sy = 0.f, mx = 0.f, my = 0.f;
  bool hot_strip = false, over_empty = false;
  double pointer_t = 0.0;

  // The layout the pointer is tested on, in the main box's px: the canvas at its origin, the strip
  // kGap above it; in a terminal a handle is grabbed half a cell farther.
  tf::layout shared() const {
    tf::layout l;
    l.canvas_w = W;
    l.canvas_h = H;
    l.strip_y = -(kGap + Hs);
    l.strip_w = W;
    l.strip_h = Hs;
    if (lk.terminal) {
      l.grab_x = 0.5f * lk.col;
      l.grab_y = 0.5f * lk.row;
    }
    return l;
  }

  void take_strip(const CanvasEvent &ev);
  void apply(const CanvasEvent &ev, bool on_main);
  void press(const tf::layout &l, float x, float y, bool on_main, int clicks);
  void finish();
  void track(const CanvasEvent &ev);
  void strip_tip();
  const std::vector<CanvasPrim> *kept(TfEditorDraw::Kept &k, std::uint64_t from,
                                      std::uint64_t &rev);
  const std::vector<CanvasPrim> *strip_prims(const CanvasEvent &ev, std::uint64_t &rev);
  const std::vector<CanvasPrim> *main_prims(std::uint64_t &rev);
  void tooltip();
  void menu();
  void popups();
  void axis();
  void legend();
  void info_table();

  std::vector<CanvasPrim> build; // what kept() builds into, swapped in
};

const std::vector<CanvasPrim> *Editor::kept(TfEditorDraw::Kept &k, std::uint64_t from,
                                            std::uint64_t &rev) {
  if (!k.built || k.from != from) {
    k.prims.swap(build);
    k.rev = canvas_geometry_hash(k.prims);
    k.from = from;
    k.built = true;
  }
  build.clear();
  rev = k.rev;
  return &k.prims;
}

void Editor::take_strip(const CanvasEvent &ev) {
  if (ev.box_w > 0.f)
    W = ev.box_w;
  if (ev.box_h > 0.f)
    Hs = ev.box_h;
  strip_hovered = ev.hovered;
  sx = ev.x;
  sy = ev.y - (kGap + Hs);
}

// Press: grab what is under the pointer. A double-click on empty canvas adds an opacity node
// there and grabs it, so the same press can go on to drag it.
void Editor::press(const tf::layout &l, float x, float y, bool on_main, int clicks) {
  tf::view &v = e.view;
  const tf::handle h = d.gesture.press(m, v, l, x, y);
  d.grab_main = on_main;
  if (is_node(h.kind)) {
    d.selected = h;
    d.working = !in.interactive;
  } else if (on_main && !h.valid()) {
    d.selected = {};
    if (v.show_opacity && clicks == 2 &&
        tf::add_alpha(m, clamp01(tf::t_of(l, v, x)), static_cast<float>(clamp01(tf::a_of(l, y))))) {
      edited = commit = true;
      const tf::handle added = d.gesture.press(m, v, l, x, y);
      if (is_node(added.kind)) {
        d.selected = added;
        d.working = !in.interactive;
      }
    }
  }
}

// One canvas's press, drag and release (the strip's pointer moved into the main box's px), and
// on the canvas the Delete key.
void Editor::apply(const CanvasEvent &ev, bool on_main) {
  tf::view &v = e.view;
  const tf::layout l = shared();
  const float x = ev.x, y = on_main ? ev.y : ev.y - (kGap + Hs);
  if (ev.drag_started)
    press(l, x, y, on_main, ev.clicks);
  const bool own = d.gesture.active() && d.grab_main == on_main;
  // Drag, past the backend's drag threshold so a click does not nudge the node it selects.
  if (own && ev.dragging) {
    const tf::view before = v;
    if (d.gesture.drag(m, v, l, x, y)) {
      edited = true;
      if (in.interactive)
        commit = true;
    }
    if (v != before)
      e.view_changed = true;
    if (is_node(d.gesture.grabbed().kind))
      d.selected = d.gesture.grabbed();
  }
  // Release, or a drag lost while the editor was not drawn (as the button came up, or long enough
  // that the backend no longer holds the canvas). A delayed update commits here, once, and only if
  // the drag changed anything.
  if (own && (ev.drag_ended || ev.button == 0 || (ev.input && !ev.held))) {
    if (d.working && m != d.expected)
      edited = commit = true;
    d.gesture.release();
    d.working = false;
  }
  d.selected = resolve(m, d.selected);
  if (on_main && ev.hovered && !d.gesture.active() && d.selected.valid() &&
      (ev.key == "Delete" || ev.key == "Backspace")) {
    if (tf::remove(m, d.selected))
      edited = commit = true;
    d.selected = {};
  }
}

// A commit is what the core will store, so the next frame's bound model compares equal.
void Editor::finish() {
  if (commit) {
    m.normalize();
    d.expected = m;
  }
  if (d.working)
    d.work = m;
  d.selected = resolve(m, d.selected);
}

// What the pointer is over (the canvas's event; the strip's taken before), and since when.
void Editor::track(const CanvasEvent &ev) {
  const tf::view &v = e.view;
  if (ev.box_w > 0.f)
    W = ev.box_w;
  if (ev.box_h > 0.f)
    H = ev.box_h;
  main_hovered = ev.hovered;
  mx = ev.x;
  my = ev.y;
  const tf::layout l = shared();
  tf::handle hot;
  hot_strip = false;
  if (d.gesture.active()) {
    hot = resolve(m, d.gesture.grabbed());
  } else if (main_hovered) {
    hot = resolve(m, tf::hit_test(m, v, l, mx, my));
  } else if (strip_hovered) {
    hot = resolve(m, tf::hit_test(m, v, l, sx, sy));
    hot_strip = hot.valid();
  }
  const double now = b.ui_seconds();
  if (hot.kind != d.hot.kind || hot.index != d.hot.index)
    d.hot_since = now;
  d.hot = hot;
  sc.hot = hot;
  sc.selected = d.selected;
  // Over empty canvas the histogram bin under the pointer lights up at once, and the readout
  // tooltip follows the pointer once it has settled there.
  over_empty = main_hovered && !d.gesture.active() && !hot.valid();
  if (!over_empty)
    d.empty_since = -1.0;
  else if (d.empty_since < 0.0)
    d.empty_since = now;
  pointer_t = clamp01(tf::t_of(l, v, mx));
  const double value = tf::to_data(pointer_t, sc.lo, sc.hi);
  sc.hover_bin =
      over_empty && v.show_histogram ? bin_at(sc.ov->histogram, sc.rlo, sc.rhi, value) : Bin{};
  // The meshed interval on the model as drawn (a bar dragged this frame takes the band with it).
  sc.ivl = find_interval(m, in.interval_a, in.interval_b);
}

const std::vector<CanvasPrim> *Editor::strip_prims(const CanvasEvent &ev, std::uint64_t &rev) {
  const tf::view &v = e.view;
  tf::part hot = tf::part::none;
  if (d.gesture.active())
    hot = d.gesture.grabbed().kind;
  else if (ev.hovered)
    hot = tf::hit_test(m, v, shared(), sx, sy).kind;
  Hash h;
  h.look(lk);
  h.f(W);
  h.f(Hs);
  h.ramp(m);
  h.d(v.zoom_lo);
  h.d(v.zoom_hi);
  h.i(static_cast<int>(hot));
  if (!d.strip.built || d.strip.from != h.h) {
    tf::layout l; // the strip's own box
    l.strip_w = W;
    l.strip_h = Hs;
    Ink ink(build);
    draw_strip(ink, lk, l, v, m, hot);
  }
  return kept(d.strip, h.h, rev);
}

const std::vector<CanvasPrim> *Editor::main_prims(std::uint64_t &rev) {
  const tf::view &v = e.view;
  const tf::overlays &ov = *sc.ov;
  Hash h;
  h.look(lk);
  h.f(W);
  h.f(H);
  h.model(m);
  h.d(v.zoom_lo);
  h.d(v.zoom_hi);
  h.i((v.show_color ? 1 : 0) | (v.show_opacity ? 2 : 0) | (v.show_isocontours ? 4 : 0) |
      (v.show_histogram ? 8 : 0) | (v.show_contour_spectrum ? 16 : 0) |
      (v.show_contour_tree ? 32 : 0) | (v.log_histogram ? 64 : 0));
  h.d(sc.lo);
  h.d(sc.hi);
  h.d(sc.rlo);
  h.d(sc.rhi);
  if (v.show_histogram)
    h.list(ov.histogram);
  if (v.show_contour_spectrum) {
    h.list(ov.spectrum.area);
    h.list(ov.spectrum.min_volume);
    h.list(ov.spectrum.max_volume);
    h.list(ov.spectrum.gradient);
  }
  if (v.show_contour_tree) {
    h.i(static_cast<long long>(ov.tree.vertices.size()));
    for (const tf::tree_overlay::vertex &t : ov.tree.vertices) {
      h.f(t.x);
      h.d(t.value);
    }
    h.i(static_cast<long long>(ov.tree.edges.size()));
    for (const auto &t : ov.tree.edges) {
      h.i(t.first);
      h.i(t.second);
    }
  }
  h.handle(sc.hot);
  h.handle(sc.selected);
  h.i(sc.hover_bin.index);
  h.i(sc.ivl.lo);
  h.i(sc.ivl.hi);
  if (!d.canvas.built || d.canvas.from != h.h) {
    tf::layout l;
    l.canvas_w = W;
    l.canvas_h = H;
    Ink ink(build);
    draw_canvas(ink, lk, l, v, m, sc);
  }
  return kept(d.canvas, h.h, rev);
}

// The strip's bar under the pointer (or dragged): its tip, given right after the strip, while the
// strip is the backend's last item, so a backend that shows a tip only over its last item (a
// terminal's set_tooltip) shows it there. The pointer has rested on the bar since d.hot_since if
// track() saw it there last frame too.
void Editor::strip_tip() {
  const tf::view &v = e.view;
  tf::handle h;
  if (d.gesture.active()) {
    if (d.grab_main)
      return;
    h = resolve(m, d.gesture.grabbed());
  } else if (strip_hovered) {
    h = resolve(m, tf::hit_test(m, v, shared(), sx, sy));
  }
  if (!h.valid())
    return;
  const bool settled = h.kind == d.hot.kind && h.index == d.hot.index &&
                       b.ui_seconds() - d.hot_since >= static_cast<double>(b.hover_delay(true));
  if (d.gesture.active() || settled)
    show_tip(b, lk, handle_tip(m, h, v, sc), true);
}

// While dragging, the tooltip is the live readout; on hover it waits for the pointer to settle.
// The strip's bars had theirs from strip_tip().
void Editor::tooltip() {
  const tf::view &v = e.view;
  const double now = b.ui_seconds();
  const bool on_strip = d.gesture.active() ? !d.grab_main : hot_strip;
  if (on_strip)
    return;
  if (sc.hot.valid() &&
      (d.gesture.active() || now - d.hot_since >= static_cast<double>(b.hover_delay(true))))
    show_tip(b, lk, handle_tip(m, sc.hot, v, sc), d.gesture.active());
  else if (over_empty && now - d.empty_since >= static_cast<double>(b.hover_delay(false)))
    show_tip(b, lk, readout(m, v, sc, pointer_t, sc.hover_bin), false);
}

// The right-click menu. Model edits land in `m` and commit at once, view toggles in the view.
void Editor::menu() {
  tf::view &v = e.view;
  ContextMenuOpen opened;
  if (!b.begin_context_menu("menu", ContextMenuOver::Item, opened))
    return;
  if (opened.now) { // where it opened, and what is there
    const tf::layout l = shared();
    d.menu_t = clamp01(tf::t_of(l, v, mx));
    d.menu_a = static_cast<float>(clamp01(tf::a_of(l, my)));
    d.menu_handle = resolve(m, tf::hit_test(m, v, l, mx, my));
    if (is_node(d.menu_handle.kind))
      d.selected = d.menu_handle;
  }
  const bool dialogs = b.capabilities().popups;
  bool model_edit = false;
  // An item greyed out unless `enabled`; true when it was chosen.
  const auto item = [this](const char *label, bool enabled) {
    if (!enabled)
      b.begin_disabled();
    const bool chosen = b.menu_item_action(label);
    if (!enabled)
      b.end_disabled();
    return chosen && enabled;
  };
  const tf::handle h = resolve(m, d.menu_handle);
  if (b.begin_menu("Add")) {
    // A node inserted ahead of the selected one shifts its index: keep the selection on it.
    const bool want_alpha = b.menu_item_action("Alpha node");
    b.set_tooltip("an opacity node where you right-clicked");
    const bool want_color = b.menu_item_action("Colour node");
    b.set_tooltip("a colour bar where you right-clicked, in the ramp's colour there");
    if (want_alpha || want_color) {
      const tf::model before = m;
      if (want_alpha ? tf::add_alpha(m, d.menu_t, d.menu_a) : tf::add_color(m, d.menu_t)) {
        model_edit = true;
        d.selected = reanchor(before, m, d.selected);
      }
    }
    if (b.menu_item_action("Isocontour")) {
      const std::string iso_id = tf::add_isocontour(m, d.menu_t);
      if (!iso_id.empty()) {
        model_edit = true;
        tf::handle iso;
        iso.kind = tf::part::isocontour;
        iso.id = iso_id;
        d.selected = resolve(m, iso);
      }
    }
    b.set_tooltip("an isocontour (isosurface) bar where you right-clicked");
    b.end_menu();
  }
  const bool colourable = h.kind == tf::part::color || h.kind == tf::part::isocontour;
  if (dialogs && item("Edit colour...", colourable)) {
    float rgb[3] = {1.f, 1.f, 1.f};
    if (h.kind == tf::part::color) {
      const tf::color_node &n = m.color[static_cast<std::size_t>(h.index)];
      rgb[0] = n.r;
      rgb[1] = n.g;
      rgb[2] = n.b;
    } else {
      m.isocontour_rgb(m.isocontours[static_cast<std::size_t>(h.index)], rgb);
    }
    for (int c = 0; c < 3; ++c)
      d.color_rgb[c] = d.color_ref[c] = rgb[c];
    d.color_target = h;
    d.open_color = true; // opened after this menu closes, so it is not the menu's child
  }
  const bool overridden =
      h.kind == tf::part::isocontour && m.isocontours[static_cast<std::size_t>(h.index)].has_rgb;
  if (item("Use ramp colour", overridden) && tf::clear_isocontour_rgb(m, h.id))
    model_edit = true;
  if (item("Delete", deletable(m, h)) && tf::remove(m, h)) {
    model_edit = true;
    d.selected = {};
  }
  b.separator();
  if (b.begin_menu("Display")) {
    bool *const toggles[] = {&v.show_color,        &v.show_opacity,  &v.show_isocontours,
                             &v.show_histogram,    &v.log_histogram, &v.show_contour_spectrum,
                             &v.show_contour_tree, &v.show_info};
    const char *const names[] = {"Transfer function", "Opacity function",    "Isocontours",
                                 "Histogram",         "Log scale histogram", "Contour spectrum",
                                 "Contour tree",      "Contour information"};
    const char *const tips[] = {
        "the colour ramp and its colour bars",
        "the opacity curve and its nodes",
        "the isocontour bars",
        "how many values fall in each bin of the data range; hover the canvas for a bin's count",
        "bin heights as log(1 + count), so sparse bins still show",
        "the level sets' area (red), min volume (green), max volume (blue) and gradient (yellow)\n"
        "across the data range (on a surface: the contours' length and the areas)",
        "how the level sets split and merge across the data range; hover the canvas for the\n"
        "components at a value",
        "a table of each isocontour's isovalue, spectrum values and components"};
    for (std::size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
      const BoolEdit t = b.menu_item_toggle(names[i], *toggles[i]);
      if (t.changed) {
        *toggles[i] = t.value;
        e.view_changed = true;
      }
      b.set_tooltip(tips[i]);
    }
    b.end_menu();
  }
  if (b.begin_menu("Presets")) {
    for (const std::string &name : tf::model::preset_names())
      if (b.menu_item_action(name.c_str())) {
        replace_look(m, tf::model::preset(name));
        model_edit = true;
        d.selected = {};
      }
    b.end_menu();
  }
  const BoolEdit cubed = b.menu_item_toggle("Opacity cubed", m.opacity_cubed);
  if (cubed.changed) {
    m.opacity_cubed = cubed.value;
    model_edit = true;
  }
  if (b.menu_item_action("Reset")) {
    replace_look(m, tf::model::default_model());
    model_edit = true;
    d.selected = {};
  }
  if (item("Reset zoom", v.zoom_lo > 0.0 || v.zoom_hi < 1.0)) {
    v.zoom_lo = 0.0;
    v.zoom_hi = 1.0;
    e.view_changed = true;
  }
  if (dialogs) {
    b.separator();
    if (b.menu_item_action("Import .vinay...")) {
      d.open_file = true;
      d.file_export = false;
      d.file_error.clear();
    }
    if (b.menu_item_action("Export .vinay...")) {
      d.open_file = true;
      d.file_export = true;
      d.file_error.clear();
    }
  }
  b.end_context_menu();
  // Menu edits are discrete: they commit at once.
  if (model_edit)
    edited = commit = true;
}

// Edit colour: a picker showing the current colour beside the original; OK applies, Cancel (or a
// click outside) leaves the node as it was. Import / Export .vinay: a path field (Enter is OK); a
// failure stays in the dialog as text.
void Editor::popups() {
  bool model_edit = false;
  if (b.begin_popup("##colour", std::exchange(d.open_color, false))) {
    const tf::handle h = resolve(m, d.color_target);
    b.text_line(h.kind == tf::part::isocontour ? ("Isocontour " + h.id).c_str() : "Colour node");
    const ColorEdit ce = b.color_picker("##picker", d.color_rgb, d.color_ref);
    if (ce.changed)
      std::copy(ce.rgb, ce.rgb + 3, d.color_rgb);
    if (!h.valid()) // the node went away while the dialog was open
      b.begin_disabled();
    const bool ok = b.button("OK");
    if (!h.valid())
      b.end_disabled();
    if (ok && h.valid()) {
      if (h.kind == tf::part::color && tf::set_color(m, h.index, d.color_rgb))
        model_edit = true;
      else if (h.kind == tf::part::isocontour && tf::set_isocontour_rgb(m, h.id, d.color_rgb))
        model_edit = true;
      b.close_popup();
    }
    b.same_line();
    if (b.button("Cancel"))
      b.close_popup();
    b.end_popup();
  }
  const bool open_file = std::exchange(d.open_file, false);
  if (b.begin_popup("##vinay", open_file)) {
    b.text_line(d.file_export ? "Export .vinay" : "Import .vinay");
    if (open_file) // the field takes the keyboard as the dialog opens
      b.focus_next_widget();
    const std::string field = id + "." + std::to_string(d.slot) + ".path";
    const StringEdit path = b.input_text("##path", field.c_str(), d.file_path, false);
    d.file_path = path.value;
    if (!d.file_error.empty()) {
      const float red[3] = {1.f, 0.45f, 0.45f};
      b.text_line_colored(d.file_error.c_str(), red);
    }
    if (b.button("OK") || path.entered) {
      if (d.file_path.empty()) {
        d.file_error = "enter a file path";
      } else {
        try {
          if (d.file_export) {
            tf::write_vinay_file(d.file_path, m);
          } else {
            replace_look(m, tf::read_vinay_file(d.file_path));
            model_edit = true;
            d.selected = {}; // as Reset and the presets: an index into the old look names nothing
          }
          d.file_error.clear();
          b.close_popup();
        } catch (const std::exception &ex) {
          d.file_error = ex.what();
        }
      }
    }
    b.same_line();
    if (b.button("Cancel"))
      b.close_popup();
    b.end_popup();
  }
  // Picker and file edits are discrete: they commit at once.
  if (model_edit)
    edited = commit = true;
}

// Under the canvas: the data values at the zoom window's ends and, while the pointer is over the
// canvas, the value and opacity under it (where a double-click or Add would put a node).
void Editor::axis() {
  const tf::view &v = e.view;
  const bool hovered = main_hovered && !d.gesture.active();
  CanvasSpec cs;
  cs.w = kWidth;
  cs.h = lk.terminal ? lk.row : lk.ts;
  cs.line_width = true;
  cs.prims_for = [&](const CanvasEvent &ev, std::uint64_t &rev) {
    const float aw = ev.box_w > 0.f ? ev.box_w : W;
    const std::string left = num(tf::to_data(v.zoom_lo, sc.lo, sc.hi));
    const std::string right = num(tf::to_data(v.zoom_hi, sc.lo, sc.hi));
    std::string mid;
    if (hovered) {
      const tf::layout l = shared();
      mid = num(tf::to_data(clamp01(tf::t_of(l, v, mx)), sc.lo, sc.hi)) + "  opacity " +
            fixed(clamp01(tf::a_of(l, my)), 3);
    }
    Hash h;
    h.look(lk);
    h.f(aw);
    h.s(left);
    h.s(right);
    h.s(mid);
    if (!d.axis.built || d.axis.from != h.h) {
      const float lw = b.measure_text(left, lk.ts)[0], rw = b.measure_text(right, lk.ts)[0];
      Texts t;
      t.add(0.f, 0.f, left, lk.muted);
      if (lw + rw + 8.f < aw)
        t.add(aw - rw, 0.f, right, lk.muted);
      if (!mid.empty()) {
        const float mw = b.measure_text(mid, lk.ts)[0];
        const float x = 0.5f * (aw - mw);
        if (x > lw + 8.f && x + mw + 8.f < aw - rw)
          t.add(x, 0.f, mid, lk.text);
      }
      t.into(build, b, lk);
    }
    return kept(d.axis, h.h, rev);
  };
  b.push_id("axis");
  b.canvas("", cs);
  b.pop_id();
}

// The contour spectrum's curves by colour: a square and a name each, on one line.
void Editor::legend() {
  CanvasSpec cs;
  const float lh = lk.terminal ? lk.row : lk.ts;
  cs.w = kWidth;
  cs.h = lh;
  cs.line_width = true;
  cs.prims_for = [&](const CanvasEvent &ev, std::uint64_t &rev) {
    Hash h;
    h.look(lk);
    h.f(ev.box_w);
    if (!d.legend.built || d.legend.from != h.h) {
      struct Entry {
        const char *name;
        float r, g, bl;
      };
      const Entry entries[] = {{"area", 1.f, 0.f, 0.f},
                               {"min volume", 0.f, 1.f, 0.f},
                               {"max volume", 0.f, 0.f, 1.f},
                               {"gradient", 1.f, 1.f, 0.f}};
      // ImGui's: the square, its inner spacing, the name, its item spacing; a column each in a
      // terminal.
      const float sz = std::floor(lh * 0.6f);
      const float inner = lk.terminal ? lk.col : 4.f, gap = lk.terminal ? lk.col : 8.f;
      Ink ink(build);
      Texts t;
      float x = 0.f;
      for (const Entry &en : entries) {
        const float y = 0.5f * (lh - sz);
        ink.rect(x, y, x + sz, y + sz, rgba(en.r, en.g, en.bl));
        x += sz + inner;
        t.add(x, 0.f, en.name, lk.text);
        x += b.measure_text(en.name, lk.ts)[0] + gap;
      }
      t.into(build, b, lk);
    }
    return kept(d.legend, h.h, rev);
  };
  b.push_id("legend");
  b.canvas("", cs);
  b.pop_id();
}

// ColorTable2's InfoDialog as a table: one row per isocontour, isovalues in data units; the meshed
// interval's bounds are marked in the id column.
void Editor::info_table() {
  if (m.isocontours.empty()) {
    const float muted[3] = {lk.muted.r, lk.muted.g, lk.muted.b};
    b.text_line_colored("No isocontours (right-click > Add > Isocontour)", muted);
    return;
  }
  Layout lay;
  lay.kind = LayoutKind::Grid;
  lay.col_widths.assign(7, Track{});
  lay.borders = BorderShow::All;
  lay.header_row = true;
  if (!b.begin_grid(lay, "info"))
    return;
  const char *const heads[] = {"id",      "isovalue", "area",      "min vol",
                               "max vol", "gradient", "components"};
  for (const char *hd : heads) {
    b.grid_next_cell();
    b.table_header(hd, 0, false);
  }
  const auto cell = [this](const std::string &s) {
    b.grid_next_cell();
    b.text_line(s.c_str());
  };
  const Interval ivl = find_interval(m, in.interval_a, in.interval_b);
  for (std::size_t i = 0; i < m.isocontours.size(); ++i) {
    const tf::isocontour &iso = m.isocontours[i];
    const tf::isocontour_info info = tf::describe(m, iso, sc.lo, sc.hi, sc.ov);
    const char *bound = ivl.bound(static_cast<int>(i));
    cell(bound ? iso.id + " (interval " + (bound[0] == 'l' ? "lo)" : "hi)") : iso.id);
    cell(num(info.isovalue));
    cell(num_or_dash(info.area));
    cell(num_or_dash(info.min_volume));
    cell(num_or_dash(info.max_volume));
    cell(num_or_dash(info.gradient));
    cell(info.components >= 0 ? std::to_string(info.components) : std::string("-"));
  }
  b.end_grid();
}

TfEdit Editor::run(const char *label, const char *key) {
  lk = look_of(b);
  if (!in.model)
    fallback = tf::model::default_model();
  const tf::model &bound = in.model ? *in.model : fallback;
  sc.ov = in.overlays ? in.overlays : &no_overlays;
  sc.lo = in.lo;
  sc.hi = in.hi > in.lo ? in.hi : in.lo + 1.0;
  // The overlays are sampled over the data range they were published with, which an explicit
  // domain need not match.
  sc.rlo = sc.lo;
  sc.rhi = sc.hi;
  if (sc.ov->has_range && sc.ov->range_hi > sc.ov->range_lo) {
    sc.rlo = sc.ov->range_lo;
    sc.rhi = sc.ov->range_hi;
  }
  const std::string skey = key ? key : "";
  id = id_of(skey.empty() ? std::string("tf_editor") : skey);
  b.push_id(id.c_str());
  const std::string slot = "#" + std::to_string(d.slot);
  if (d.slot > 0)
    b.push_id(slot.c_str());
  const auto pop_ids = [&] {
    if (d.slot > 0)
      b.pop_id();
    b.pop_id();
  };

  e.drawn = true;
  e.view = in.view;
  tf::clamp_zoom(e.view);

  // A write from outside (a script, another view, a replicated peer) replaced the model since this
  // editor last saw it. The handles it holds index into the old lists, where a node inserted or
  // removed ahead of one hands its index to a neighbour: carry the selection and what the open menu
  // and colour picker were opened on over to the same nodes (dropping any that are gone), so their
  // Delete / OK act on that node or on nothing. A node drag is dropped outright. (During a delayed
  // drag the handles index `work`, which has `expected`'s nodes in the same order.)
  if (bound != d.expected) {
    d.selected = reanchor(d.expected, bound, d.selected);
    d.menu_handle = reanchor(d.expected, bound, d.menu_handle);
    d.color_target = reanchor(d.expected, bound, d.color_target);
    if (d.gesture.active() && is_node(d.gesture.grabbed().kind)) {
      d.gesture.cancel();
      d.working = false;
    }
    d.expected = bound;
  }
  m = d.working ? d.work : bound;
  H = in.height > 0.f ? std::max(in.height, 2.f * kStripHeight) : kDefaultHeight;
  const float bleed = lk.terminal ? 0.f : kOverX;

  // The zoom strip, with the label above it. Its press, drag and release apply before it draws
  // where the backend hands them to prims_for (ImGui), else once it returns.
  CanvasSpec strip;
  strip.w = kWidth;
  strip.h = kStripHeight;
  strip.line_width = true;
  strip.interactive = true;
  strip.bleed = bleed;
  strip.prims_for = [this](const CanvasEvent &ev, std::uint64_t &rev) {
    take_strip(ev);
    if (ev.input && !strip_done) {
      apply(ev, false);
      strip_done = true;
    }
    return strip_prims(ev, rev);
  };
  strip.text_form = [this](Backend &, const char *) {
    text_form = true;
    return CanvasEvent{};
  };
  b.push_id("zoom");
  const CanvasEvent se = b.canvas(label ? label : "", strip);
  b.pop_id();
  if (text_form) { // no picture: the core composes the whole editor
    pop_ids();
    return TfEdit{};
  }
  take_strip(se);
  if (!strip_done) {
    apply(se, false);
    strip_done = true;
  }
  strip_tip();

  // The canvas, inside the right-click menu's area, and the backend's last item when the call
  // returns: the document's tooltip, on_click and on_hover after the editor attach to it.
  CanvasSpec canvas;
  canvas.w = kWidth;
  canvas.h = H;
  canvas.line_width = true;
  canvas.interactive = true;
  // Delete and Backspace over it, only while they would remove the selected node: a terminal takes
  // the key it is given, which then reaches nothing else.
  canvas.hover_keys = !d.gesture.active() && resolve(m, d.selected).valid();
  canvas.bleed = bleed;
  canvas.prims_for = [this](const CanvasEvent &ev, std::uint64_t &rev) {
    if (ev.input && !main_done) {
      apply(ev, true);
      finish();
      main_done = true;
    }
    track(ev);
    return main_prims(rev);
  };
  canvas.text_form = [this](Backend &, const char *) {
    text_form = true;
    return CanvasEvent{};
  };
  b.begin_context_area("menu", ContextMenuOver::Item);
  b.push_id("canvas");
  const CanvasEvent ce = b.canvas("", canvas);
  b.pop_id();
  b.end_context_area();
  if (!main_done) {
    apply(ce, true);
    finish();
    main_done = true;
    track(ce);
  }

  tooltip();
  menu();
  if (b.capabilities().popups)
    popups();
  finish();

  // What follows the canvas leaves it the last item.
  b.begin_trailer();
  axis();
  if (e.view.show_contour_spectrum && !sc.ov->spectrum.empty())
    legend();
  if (!sc.ov->status.empty() && !lk.terminal) { // a terminal's rows show it
    const float muted[3] = {lk.muted.r, lk.muted.g, lk.muted.b};
    b.text_line_colored(sc.ov->status.c_str(), muted);
  }
  if (e.view.show_info)
    info_table();
  b.end_trailer();
  pop_ids();

  e.changed = edited;
  e.committed = commit;
  e.model = std::move(m);
  e.rows = lk.terminal;
  return e;
}

} // namespace

TfEdit Backend::tf_editor(const char *label, const char *key, const TfEditorInput &in) {
  TfEditorDraw local;
  TfEditorDraw &d = in.draw ? *in.draw : local;
  Editor ed(*this, d, in);
  return ed.run(label, key);
}

} // namespace ariadne
} // namespace cvc

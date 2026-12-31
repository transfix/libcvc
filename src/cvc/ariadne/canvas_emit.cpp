/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include "canvas_emit.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cvc/ariadne/bind.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <locale>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace ariadne {

namespace {

// A number for a person to read: six significant digits, and no "-0".
std::string short_number(double d) {
  std::ostringstream os;
  os.imbue(std::locale::classic());
  os.precision(6);
  os << (d == 0.0 ? 0.0 : d);
  return os.str();
}

std::string replace_all(std::string s, const std::string &token, const std::string &rep) {
  for (std::size_t pos = s.find(token); pos != std::string::npos;
       pos = s.find(token, pos + rep.size()))
    s.replace(pos, token.size(), rep);
  return s;
}

bool is_expr(const std::string &s) {
  for (char c : s) {
    if (std::isspace(static_cast<unsigned char>(c)))
      continue;
    return c == '(';
  }
  return false;
}

// The node at `path`, through link holes; `*linked` set when a hop was a link (a write to a link's
// target is signalled under the target's path, so what was read through one is read every frame).
cvc::state *find_through(cvc::app &app, const std::string &path, bool *linked) {
  std::vector<cvc::state::state_ptr> pins;
  try {
    cvc::state::state_ptr n = cvc::state::instance(app).findThroughLinksShared(path, &pins);
    for (const cvc::state::state_ptr &p : pins)
      if (p && p->isLink() && linked)
        *linked = true;
    return n.get(); // the tree owns it; nothing is removed during the walk's read
  } catch (const std::exception &) {
    return nullptr;
  }
}

// What a state path holds, read through link holes; "" when it has nothing.
std::string read_text(cvc::app &app, const std::string &path) {
  cvc::state *n = find_through(app, path, nullptr);
  try {
    return n ? n->value() : std::string();
  } catch (const std::exception &) {
    return std::string();
  }
}

// Read the list again where it was written (section 4.1): its names, then each shape that is new,
// was written since it was read, or follows a link. `everything` reads every shape (past
// kMaxPendingWrites a frame's generations are all stale).
void read_list(CanvasContext &ctx, const std::string &base, CanvasCache &c, bool everything) {
  bool linked = false;
  const std::string at = base + ".shapes";
  cvc::state *shapes = find_through(ctx.app, at, &linked);
  std::vector<std::string> names;
  if (shapes) {
    try {
      names = shapes->childNames();
    } catch (const std::exception &) {
      names.clear();
    }
  }
  if (names.size() > kCanvasMaxShapes) {
    ctx.warn_once("canvas: '" + base + "' has " + std::to_string(names.size()) + " shapes; past " +
                  std::to_string(kCanvasMaxShapes) + " the rest are left out");
    names.resize(kCanvasMaxShapes);
  }
  const std::set<std::string> now(names.begin(), names.end());
  for (auto it = c.shapes.begin(); it != c.shapes.end();)
    it = now.count(it->first) ? std::next(it) : c.shapes.erase(it);
  c.live = linked;
  for (const std::string &name : names) {
    const std::uint64_t gen = ctx.written(at + "." + name);
    auto it = c.shapes.find(name);
    if (it != c.shapes.end() && !everything && !linked && !it->second.live &&
        it->second.gen == gen) {
      continue;
    }
    std::vector<std::string> warns;
    bool live = false;
    CanvasCache::Kept k;
    k.shape = read_canvas_shape(*shapes, name, warns, &live);
    k.gen = gen;
    k.live = live;
    c.live = c.live || live;
    ++c.shapes_read;
    for (const std::string &m : warns)
      ctx.warn_once(m);
    c.shapes[name] = std::move(k);
  }
  c.names = std::move(names);
}

// The distinct pictures the geometry draws.
std::vector<std::string> pictures_of(const CanvasGeometry &g) {
  std::vector<std::string> out;
  std::set<std::string> seen;
  for (const CanvasPrim &p : g.prims) {
    const std::string *name = nullptr;
    if (const auto *im = std::get_if<CanvasImage>(&p.what))
      name = &im->image;
    else if (const auto *sp = std::get_if<CanvasSprites>(&p.what))
      name = &sp->image;
    if (name && !name->empty() && seen.insert(*name).second)
      out.push_back(*name);
  }
  return out;
}

// A shape's picture credential, by its src (the first shape with that src that gives one).
std::string auth_of(const CanvasGeometry &g, const std::string &src) {
  for (const CanvasShape &s : g.shapes)
    if (s.src == src && !s.auth.empty())
      return s.auth;
  return std::string();
}

int shape_named(const CanvasGeometry &g, const std::string &name) {
  for (std::size_t i = 0; i < g.shapes.size(); ++i)
    if (g.shapes[i].name == name && i < g.geo.size() && g.geo[i].drawn)
      return static_cast<int>(i);
  return -1;
}

// The point (cx, cy) on the shape `i` (a drag's, or a text form's line's): its own units and its
// groups, as canvas_hit gives them.
void place_on(const CanvasGeometry &g, int i, double cx, double cy, CanvasHit &h) {
  h.cx = cx;
  h.cy = cy;
  h.lx = cx;
  h.ly = cy;
  if (i < 0 || static_cast<std::size_t>(i) >= g.geo.size())
    return;
  CanvasAffine inv;
  if (g.geo[i].world.invert(inv))
    inv.apply(cx, cy, h.lx, h.ly);
  h.parents.clear();
  for (int p = g.geo[i].parent, n = 0; p >= 0 && n < 64; p = g.geo[p].parent, ++n)
    h.parents.push_back(g.shapes[p].name);
}

// The middle of shape i's box, in canvas units (a text form's line has no point of its own).
void middle_of(const CanvasGeometry &g, int i, double &cx, double &cy) {
  const CanvasShapeGeometry &s = g.geo[i];
  const double x = s.has_box ? (s.bx0 + s.bx1) / 2.0 : 0.0;
  const double y = s.has_box ? (s.by0 + s.by1) / 2.0 : 0.0;
  s.world.apply(x, y, cx, cy);
}

// A shape's tip, else its group's (the nearest that has one).
std::string tip_of(const CanvasGeometry &g, int i) {
  for (int n = 0; i >= 0 && static_cast<std::size_t>(i) < g.shapes.size() && n < 64; ++n) {
    if (!g.shapes[i].tip.empty())
      return g.shapes[i].tip;
    i = g.geo[i].parent;
  }
  return std::string();
}

CanvasPointerEvent pointer_event(const CanvasEvent &e, const CanvasHit &h) {
  CanvasPointerEvent p;
  p.x = e.x;
  p.y = e.y;
  p.dx = e.dx;
  p.dy = e.dy;
  p.button = e.button;
  p.cx = h.cx;
  p.cy = h.cy;
  p.lx = h.lx;
  p.ly = h.ly;
  p.shape = h.name;
  p.parents = h.parents;
  p.index = h.index;
  p.link = h.link;
  p.href = h.href;
  return p;
}

// What a text shows in the text form: its text, else its runs'.
std::string text_of(const CanvasGeometry &g, int i) {
  const CanvasShape &s = g.shapes[i];
  if (!s.text.empty())
    return s.text;
  const int t = g.geo[i].text;
  if (t >= 0 && static_cast<std::size_t>(t) < g.prims.size())
    if (const auto *tx = std::get_if<CanvasText>(&g.prims[t].what))
      return tx->text;
  return std::string();
}

} // namespace

std::string canvas_tooltip_tokens(const std::string &tmpl, const CanvasPointerEvent &e,
                                  const std::string &tip) {
  if (tmpl.find('{') == std::string::npos)
    return tmpl;
  std::string s = tmpl;
  s = replace_all(s, "{shape}", e.shape);
  s = replace_all(s, "{cx}", short_number(e.cx));
  s = replace_all(s, "{cy}", short_number(e.cy));
  s = replace_all(s, "{tip}", tip);
  return s;
}

// The text form (section 3.6), every backend's until it draws a canvas of its own: the label, the
// canvas's size and shapes, then a line for each shape with a tip or a text, at most 32. Where the
// canvas takes the pointer, each line is an item a click (or Enter) fires on its shape. A fixed
// widget's canvas (CV8a) draws the widget's own text form instead.
CanvasEvent Backend::canvas(const char *label, const CanvasSpec &spec) {
  if (spec.text_form)
    return spec.text_form(*this, label);
  CanvasEvent ev;
  if (label && *label)
    text_line(label);
  const CanvasGeometry *g = spec.geo;
  const std::size_t n = g ? g->order.size() : 0;
  const std::string head = "canvas " + std::to_string(std::lround(spec.w)) + "x" +
                           std::to_string(std::lround(spec.h)) + ", " + std::to_string(n) +
                           (n == 1 ? " shape" : " shapes");
  text_line(head.c_str());
  if (!g)
    return ev;
  std::size_t shown = 0, more = 0;
  for (int i : g->order) {
    const CanvasShape &s = g->shapes[i];
    const std::string what = !s.tip.empty() ? s.tip : text_of(*g, i);
    if (what.empty())
      continue;
    if (shown == 32) {
      ++more;
      continue;
    }
    ++shown;
    const std::string line = s.name + ": " + what;
    if (spec.interactive) {
      push_id(s.name.c_str());
      if (button(line.c_str())) {
        ev.clicked = true;
        ev.button = 1;
        ev.shape = i;
      }
      pop_id();
    } else {
      text_line(line.c_str());
    }
  }
  if (more > 0)
    text_line(("... and " + std::to_string(more) + " more").c_str());
  return ev;
}

std::array<float, 2> Backend::measure_text(const std::string &text, float size_px) const {
  return canvas_measure_default(text, size_px);
}

std::array<float, 2> Backend::measure_styled_text(const std::string &text, float size_px,
                                                  unsigned) const {
  return measure_text(text, size_px);
}

// CV8c: a backend without a clock of its own (a terminal) times a fixed widget's hover delays on
// the steady clock.
double Backend::ui_seconds() const {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

CanvasEmitted emit_canvas(CanvasContext &ctx, const Widget &w) {
  const CanvasOptions &o = w.canvas;
  const std::string base =
      w.bind.empty() ? std::string() : cvc::state::normalize_path(ctx.resolve(w.bind));
  CanvasCache &c = ctx.caches[base + "#" + ctx.instance];
  c.used = ctx.frame;

  // The view this frame: written in the document, or its key's or its expression's value.
  CanvasView view;
  bool have_view = false;
  if (!o.view_src.empty()) {
    const std::string v = is_expr(o.view_src) ? ctx.eval_text(o.view_src)
                                              : read_text(ctx.app, ctx.resolve(o.view_src));
    have_view = parse_canvas_view(v, view);
    if (!have_view)
      ctx.warn_once("ari: canvas '" + w.label + "' view: '" + v +
                    "' is not x, y, w, h with w and h above 0 — one unit a px");
  } else if (o.view_given) {
    view = o.view;
    have_view = true;
  }
  // The box: [W, H], or a width whose height follows the view's shape; fill: the room below.
  float bw = o.w > 0.0f ? o.w : 320.0f;
  float bh = o.h > 0.0f ? o.h : 240.0f;
  if (o.w > 0.0f && o.h <= 0.0f)
    bh = have_view ? static_cast<float>(bw * view.h / view.w) : 240.0f;
  // The box it was drawn in last: fill's room, where the backend found it. The backend still gets
  // size:'s box, so a window that loses its room gives the canvas its size back; the last box is
  // the default view (one unit a px) and the map until the backend reports another.
  float vw = bw, vh = bh;
  if (o.fill > 0.0 && c.box_w > 0.0f && c.box_h > 0.0f) {
    vw = c.box_w;
    vh = c.box_h;
  }
  if (ctx.box_w > 0.0f && ctx.box_h > 0.0f) { // the main window's: the display, every frame
    bw = vw = ctx.box_w;
    bh = vh = ctx.box_h;
  }
  if (!have_view)
    view = CanvasView{0.0, 0.0, vw, vh};
  const bool y_up = o.y_up;
  CanvasAffine map = canvas_view_map(vw, vh, view, o.fit, y_up);

  // The geometry: read again only where the list was written (section 4.1), built again for a
  // scale more than 2 from the one it was flattened at (section 4.3).
  const std::uint64_t gen = base.empty() ? 0 : ctx.written(base);
  const double scale = std::max(map.max_scale(), 1e-9);
  float text_rgb[3] = {1.0f, 1.0f, 1.0f};
  ctx.backend.text_rgb(text_rgb);
  const float text_size = ctx.backend.canvas_text_size();
  const float text_probe = canvas_text_probe(ctx.backend, text_size);
  const bool style_changed = text_size != c.text_size || text_probe != c.text_probe ||
                             y_up != c.y_up || !std::equal(text_rgb, text_rgb + 3, c.text_rgb);
  const bool list_moved = !c.built || c.live || gen != c.gen;
  const bool rescale = c.built && (scale > 2.0 * c.px_per_unit || scale < 0.5 * c.px_per_unit);
  if (list_moved || rescale || style_changed) {
    if (list_moved) {
      if (base.empty())
        c.shapes.clear(), c.names.clear();
      else
        read_list(ctx, base, c, !c.built);
      c.gen = gen;
    }
    std::vector<CanvasShape> list;
    list.reserve(c.names.size());
    for (const std::string &name : c.names) {
      auto it = c.shapes.find(name);
      if (it != c.shapes.end())
        list.push_back(it->second.shape);
    }
    CanvasBuildOptions opt;
    opt.px_per_unit = scale;
    opt.y_up = y_up;
    opt.text_size = text_size;
    opt.text_color = CanvasColor{text_rgb[0], text_rgb[1], text_rgb[2], 1.0f};
    Backend &be = ctx.backend;
    opt.measure = [&be](const std::string &t, float px) { return be.measure_text(t, px); };
    opt.measure_styled = [&be](const std::string &t, float px, unsigned style) {
      return be.measure_styled_text(t, px, style);
    };
    if (style_changed)
      c.builder.clear();
    std::vector<std::string> warns;
    c.geo = c.builder.build(std::move(list), opt, warns);
    for (const std::string &m : warns)
      ctx.warn_once("ari: canvas '" + w.label + "': " + m);
    c.pictures = pictures_of(c.geo);
    c.px_per_unit = scale;
    c.text_size = text_size;
    c.text_probe = text_probe;
    std::copy(text_rgb, text_rgb + 3, c.text_rgb);
    c.y_up = y_up;
    c.revision = canvas_geometry_hash(c.geo.prims); // moves only when what is drawn changed
    c.built = true;
  }

  // The spec: the geometry in canvas units, the view, the pictures as published this frame.
  CanvasSpec spec;
  spec.w = bw;
  spec.h = bh;
  spec.fill = o.fill;
  spec.view = view;
  spec.fit = o.fit;
  spec.y_up = y_up;
  spec.geo = &c.geo;
  spec.prims = &c.geo.prims;
  spec.revision = c.revision;
  spec.terminal = o.terminal;
  spec.shapes_read = c.shapes_read;
  spec.build = c.builder.stats();
  spec.has_background = ctx.has_background;
  spec.background = ctx.background;
  const std::string pick = w.pick.empty() ? std::string() : ctx.resolve(w.pick);
  const std::string pointer = o.pointer.empty() ? std::string() : ctx.resolve(o.pointer);
  spec.interactive = !pick.empty() || !pointer.empty() || !w.on_click.empty() ||
                     !w.on_hover.empty() || !w.on_drag.empty() || !w.on_drag_start.empty() ||
                     !w.on_drag_end.empty();
  if (!pick.empty())
    spec.selected = shape_named(c.geo, read_text(ctx.app, pick));
  std::string status = "ready", error;
  for (const std::string &src : c.pictures) {
    const CanvasPicture p = ctx.picture(src, auth_of(c.geo, src));
    spec.pictures[src] = p.name;
    if (p.status == "failed" && status != "failed") {
      status = "failed";
      error = p.error;
    } else if (p.status == "loading" && status == "ready") {
      status = "loading";
    }
  }
  if (!o.status.empty()) {
    const std::string at = ctx.resolve(o.status);
    if (read_text(ctx.app, at) != status)
      write<std::string>(ctx.app, at, status);
    if (read_text(ctx.app, at + ".error") != error)
      write<std::string>(ctx.app, at + ".error", error);
  }

  const CanvasEvent e = ctx.draw ? ctx.draw(spec) : ctx.backend.canvas(w.label.c_str(), spec);
  if (!e.warning.empty())
    ctx.warn_once("ari: canvas '" + w.label + "': " + e.warning);
  // Hit where the backend drew: the spec's view in the box it laid out (map_for), whether the
  // document gave the view or it is the box's own px. fill's default view follows that box on the
  // next frame.
  c.box_w = e.box_w > 0.0f && e.box_h > 0.0f ? e.box_w : 0.0f;
  c.box_h = c.box_w > 0.0f ? e.box_h : 0.0f;
  const float mw = c.box_w > 0.0f ? c.box_w : bw, mh = c.box_w > 0.0f ? c.box_h : bh; // 0: size:'s
  if (mw != vw || mh != vh)
    map = spec.map_for(mw, mh);
  CanvasEmitted out;
  out.status = status;
  out.error = error;
  if (ctx.disabled) {
    c.pressing = false;
    return out;
  }

  // The pointer in canvas units, and what is under it.
  CanvasAffine inv;
  const bool can_map = map.invert(inv);
  CanvasHit hit;
  bool over = false;
  if (e.shape >= 0 && static_cast<std::size_t>(e.shape) < c.geo.shapes.size()) {
    // A text form's line: its shape, at the middle of its box.
    double cx = 0, cy = 0;
    middle_of(c.geo, e.shape, cx, cy);
    hit.shape = e.shape;
    hit.name = c.geo.shapes[e.shape].name;
    place_on(c.geo, e.shape, cx, cy, hit); // a click on the line, not a hover
  } else if (e.hovered || e.clicked || e.dragging || e.drag_started || e.drag_ended) {
    if (can_map) {
      hit = canvas_hit(c.geo, map, e.x, e.y);
      over = e.hovered;
    }
  }
  // The drag in canvas units: the map's linear part, undone.
  const double dcx = can_map ? inv.a * e.dx + inv.c * e.dy : 0.0;
  const double dcy = can_map ? inv.b * e.dx + inv.d * e.dy : 0.0;

  // A gesture names the shape its press landed on, for the whole gesture.
  if (e.drag_started) {
    c.press = hit;
    c.pressing = true;
  }
  const auto gesture = [&]() {
    CanvasHit g = hit;
    if (c.pressing) {
      g = c.press;
      const int i = shape_named(c.geo, c.press.name);
      if (i >= 0)
        place_on(c.geo, i, hit.cx, hit.cy, g);
      else
        g.cx = g.lx = hit.cx, g.cy = g.ly = hit.cy;
    }
    CanvasPointerEvent p = pointer_event(e, g);
    p.dcx = dcx;
    p.dcy = dcy;
    return p;
  };
  if (e.drag_started && !w.on_drag_start.empty())
    ctx.enqueue(w.on_drag_start, gesture());
  if (e.dragging && !w.on_drag.empty())
    ctx.enqueue(w.on_drag, gesture());
  if (e.drag_ended) {
    if (!w.on_drag_end.empty())
      ctx.enqueue(w.on_drag_end, gesture());
    c.pressing = false;
  }

  bool &took = out.took;
  if (e.clicked) {
    const CanvasPointerEvent p = pointer_event(e, hit);
    if (!pick.empty()) {
      write<std::string>(ctx.app, pick + ".x", short_number(hit.cx));
      write<std::string>(ctx.app, pick + ".y", short_number(hit.cy));
      write<std::string>(ctx.app, pick + ".index", std::to_string(hit.index));
      write<std::string>(ctx.app, pick + ".href", hit.href);
      write<std::string>(ctx.app, pick, hit.name);
      if (!w.on.empty()) // after the writes, so its handler reads the pick
        ctx.enqueue(w.on, p);
      took = true;
    }
    if (!w.on_click.empty()) {
      ctx.enqueue(w.on_click, p);
      took = true;
    }
  }

  if (over && !w.on_hover.empty())
    ctx.enqueue(w.on_hover, pointer_event(e, hit));

  // pointer: the shape and point under the pointer, written only when they change; emptied when it
  // leaves.
  if (!pointer.empty()) {
    if (over && e.shape < 0) {
      if (!c.pointer_set || hit.name != c.pointer_shape || hit.cx != c.pointer_x ||
          hit.cy != c.pointer_y || hit.index != c.pointer_index) {
        write<std::string>(ctx.app, pointer + ".x", short_number(hit.cx));
        write<std::string>(ctx.app, pointer + ".y", short_number(hit.cy));
        write<std::string>(ctx.app, pointer + ".index", std::to_string(hit.index));
        write<std::string>(ctx.app, pointer, hit.name);
        c.pointer_set = true;
        c.pointer_shape = hit.name;
        c.pointer_x = hit.cx;
        c.pointer_y = hit.cy;
        c.pointer_index = hit.index;
      }
    } else if (c.pointer_set) {
      write<std::string>(ctx.app, pointer + ".x", "");
      write<std::string>(ctx.app, pointer + ".y", "");
      write<std::string>(ctx.app, pointer + ".index", "");
      write<std::string>(ctx.app, pointer, "");
      c.pointer_set = false;
      c.pointer_shape.clear();
    }
  }

  // The tooltip: the document's, its tokens filled in (then computed, when it is an expression),
  // else the hovered shape's tip, else its group's, else a link's.
  if (over && e.shape < 0) {
    std::string tip = hit.shape >= 0 ? tip_of(c.geo, hit.shape) : std::string();
    if (tip.empty() && hit.link >= 0 && hit.shape >= 0) {
      const int t = c.geo.geo[hit.shape].text;
      if (t >= 0)
        if (const auto *tx = std::get_if<CanvasText>(&c.geo.prims[t].what))
          if (static_cast<std::size_t>(hit.link) < tx->link_tips.size())
            tip = tx->link_tips[hit.link];
    }
    if (!w.tooltip.empty()) {
      tip = canvas_tooltip_tokens(w.tooltip, pointer_event(e, hit), tip);
      if (is_expr(tip))
        tip = ctx.eval_or_literal(tip);
    }
    if (!tip.empty() && ctx.show_tooltip)
      ctx.show_tooltip(tip); // with the widget's options (§10.2)
    else if (!tip.empty())
      ctx.backend.set_tooltip(tip.c_str());
  }
  out.over = over;
  out.shape = over ? hit.name : std::string();
  out.cx = hit.cx;
  out.cy = hit.cy;
  return out;
}

float canvas_text_probe(const Backend &backend, float size_px) {
  constexpr unsigned kStyles[] = {0u, text_style::bold, text_style::italic,
                                  text_style::bold | text_style::italic, text_style::code};
  const std::string sample = "Hamburgefonstiv 0123, ilW";
  float w = 0.0f;
  for (const unsigned st : kStyles)
    w = 1.5f * w + backend.measure_styled_text(sample, size_px, st)[0]; // each counts by its place
  return w;
}

void sweep_canvas_caches(std::unordered_map<std::string, CanvasCache> &caches, std::uint64_t frame,
                         std::uint64_t max_age) {
  for (auto it = caches.begin(); it != caches.end();)
    it = frame - it->second.used > max_age ? caches.erase(it) : std::next(it);
}

} // namespace ariadne
} // namespace cvc

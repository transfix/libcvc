/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// fuzz_canvas_list: a canvas's display list (docs/roadmap/ARIADNE_CANVAS.md section 7, CV1 and
// CV1b), the shapes a sandboxed application writes under its mount and the shell reads on its
// frame thread. The input's first two bytes size the box; the rest is lines
// `<shape>.<leaf>=<value>`, written into an app's state tree under `fz.shapes` (a dotted leaf, a
// list's element as `at.3` or a run's field as `runs.0.text`, as nested nodes) and read back
// through read_canvas, then flattened, filled, laid out, hit tested and rasterized, and built again
// through a CanvasBuilder.
//
// What it holds, beyond not crashing: the reader keeps to its caps (shapes, points, commands,
// text, runs, instances, vertices), the rasterizer's picture is the box's size, the same leaves
// read straight (parse_canvas_shape) or through the state tree give the same shapes, and a
// CanvasBuilder's builds, the first and an unchanged second, give what build_canvas does.

#include "../canvas_cases.h"
#include "fuzz_harness.h"

#include <cstdlib>
#include <cvc/ariadne/canvas.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <exception>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace {

void require(bool ok) {
  if (!ok)
    std::abort();
}

// A name the state tree takes as one child, as it is: letters, digits, '_' and '-'.
bool plain_name(std::string_view n) {
  if (n.empty() || n.size() > 64)
    return false;
  for (char c : n)
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
          c == '-'))
      return false;
  return true;
}

// A leaf name of plain names joined by '.': a list's element or a run's field, as nested nodes.
bool plain_path(std::string_view n) {
  if (n.empty() || n.size() > 64)
    return false;
  for (std::size_t at = 0;;) {
    const std::size_t dot = n.find('.', at);
    if (!plain_name(
            n.substr(at, dot == std::string_view::npos ? std::string_view::npos : dot - at)))
      return false;
    if (dot == std::string_view::npos)
      return true;
    at = dot + 1;
  }
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  using namespace cvc::ariadne;
  if (size < 2)
    return 0;
  const int bw = 8 + data[0] % 120, bh = 8 + data[1] % 120;
  const std::string_view list(reinterpret_cast<const char *>(data + 2), size - 2);

  std::vector<std::string> warns;
  std::vector<CanvasShape> direct;
  cvc::app app;
  cvc::state &root = cvc::state::instance(app);
  for (const auto &[name, leaves] : canvas_cases::leaves_of(list)) {
    if (!plain_name(name))
      continue;
    CanvasLeaves kept;
    for (const auto &[leaf, value] : leaves) {
      if (!plain_path(leaf))
        continue;
      try {
        root("fz.shapes." + name + "." + leaf).value(value);
        kept.emplace_back(leaf, value);
      } catch (const std::exception &) {
      }
    }
    direct.push_back(parse_canvas_shape(name, kept, warns));
  }

  bool live = false;
  std::vector<CanvasShape> shapes = read_canvas(app, "fz", warns, &live);
  require(shapes.size() <= kCanvasMaxShapes);
  for (const CanvasShape &s : shapes) {
    require(s.points.size() <= 2 * kCanvasMaxPoints);
    require(s.path.size() <= kCanvasMaxCommands);
    require(s.text.size() <= kCanvasMaxText);
    require(s.runs.size() <= kCanvasMaxRuns);
    require(s.at.size() <= 2 * kCanvasMaxInstances && s.frames.size() <= kCanvasMaxInstances);
    require(!s.fill_given || s.fill.kind != CanvasPaint::Kind::Gradient ||
            s.fill.gradient.colors.size() <= kCanvasMaxStops);
    // The same leaves read straight give the same shape (a known leaf the state tree kept, or
    // the last of a repeated one, reads the same either way).
    for (const CanvasShape &d : direct)
      if (d.name == s.name && !live) {
        require(d.ok == s.ok);
        require(d.kind == s.kind || !s.ok);
        require(d.points == s.points);
        require(d.path.size() == s.path.size());
        require(d.runs == s.runs);
        require(d.at == s.at && d.frames == s.frames && d.alphas == s.alphas);
      }
  }

  const CanvasView view{0, 0, 64, 64};
  const CanvasAffine map = canvas_view_map(bw, bh, view, CanvasFit::Contain, data[0] & 1);
  CanvasBuildOptions opt;
  opt.px_per_unit = map.max_scale();
  opt.y_up = data[0] & 1;
  CanvasBuilder builder;
  std::vector<std::string> kept_warns;
  const CanvasGeometry first = builder.build(shapes, opt, kept_warns);
  const CanvasGeometry again = builder.build(shapes, opt, kept_warns);
  const CanvasBuildStats stats = builder.stats();
  const CanvasGeometry g = build_canvas(std::move(shapes), opt, warns);
  require(g.vertices <= kCanvasMaxVertices);
  require(g.geo.size() == g.shapes.size());
  // Kept or not, a build is the same build.
  for (const CanvasGeometry *k : {&first, &again}) {
    require(k->vertices == g.vertices && k->order == g.order && k->prims.size() == g.prims.size());
    for (std::size_t i = 0; i < g.prims.size(); ++i)
      require(k->prims[i].shape == g.prims[i].shape &&
              k->prims[i].what.index() == g.prims[i].what.index());
  }
  require(stats.vertices_built + stats.vertices_placed <= again.vertices);
  for (int y = 0; y < bh; y += 9)
    for (int x = 0; x < bw; x += 9) {
      const CanvasHit h = canvas_hit(g, map, x + 0.5, y + 0.5, opt);
      require(h.shape < static_cast<int>(g.shapes.size()));
      require(h.shape < 0 || h.name == g.shapes[h.shape].name);
      require(h.parents.size() <= static_cast<std::size_t>(kCanvasMaxDepth));
    }
  const canvas_cases::Pictures pictures;
  const CanvasImageLookup lookup = std::cref(pictures);
  const std::vector<std::uint8_t> px = rasterize_canvas(canvas_prims_in_box(g.prims, map), bw, bh,
                                                        canvas_cases::background(), lookup, &warns);
  require(px.size() == static_cast<std::size_t>(bw) * bh * 4);
  return 0;
}

std::vector<std::string> cvc_fuzz_seeds() {
  // Every raster golden's list, in its box (as close as two bytes come).
  std::vector<std::string> seeds;
  for (const canvas_cases::Case &c : canvas_cases::kCases) {
    std::string s;
    s += static_cast<char>((c.w - 8) % 120 + (c.y_up ? 1 - (c.w - 8) % 2 : 0));
    s += static_cast<char>((c.h - 8) % 120);
    s += c.list;
    seeds.push_back(std::move(s));
  }
  // CV1b's lists as a program writes them, element by element: a paragraph's runs, a batch's
  // instances.
  seeds.push_back(std::string("\x38\x38") + R"(t.kind=text
t.x=4
t.y=4
t.wrap=40
t.max_lines=2
t.align=middle
t.rotate=30
t.runs.0=plain then 
t.runs.1.text=bold
t.runs.1.style=bold
t.runs.2.text= a link
t.runs.2.href=https://example.org
t.runs.2.color=#2a78d6
t.runs.2.size=16
s.kind=sprites
s.src=sheet
s.sheet=4,2
s.w=8
s.h=8
s.at.0=10,10
s.at.1=30,30
s.frames.0=3
s.angles=0 45
s.hit=box
)");
  return seeds;
}

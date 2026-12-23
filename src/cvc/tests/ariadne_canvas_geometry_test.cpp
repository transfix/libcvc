// The canvas's geometry layer (docs/roadmap/ARIADNE_CANVAS.md, CV1 and CV1b): the path grammar,
// transforms and the view, the fill rules, hit testing, the caps, the raster goldens, bounded
// work, two apps reading their own lists on two threads; and CV1b's text paragraphs, sprite
// sheets and batches, and the builder that keeps each shape's geometry. GL-free.
//
//   CVC_UPDATE_GOLDEN=1   write src/cvc/tests/data/canvas-goldens/<name>.png instead of comparing
#include "canvas_cases.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/canvas.h>
#include <cvc/ariadne/rich_text.h>
#include <cvc/core/app.h>
#include <cvc/image/image.h>
#include <cvc/image/image_decode.h>
#include <cvc/image/image_encode.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <gtest/gtest.h>
#include <iterator>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::ariadne;
namespace fs = std::filesystem;

namespace {

const std::string kGoldens = std::string(CVC_REPO_DIR) + "/src/cvc/tests/data/canvas-goldens/";

// A shape from lines `leaf=value`.
CanvasShape shape(const std::string &name, std::string_view lines,
                  std::vector<std::string> *warns = nullptr) {
  std::vector<std::string> w;
  const auto leaves = canvas_cases::leaves_of([&] {
    std::string s;
    std::string_view rest = lines;
    while (!rest.empty()) {
      const std::size_t nl = rest.find('\n');
      const std::string_view line = rest.substr(0, nl);
      rest = nl == std::string_view::npos ? std::string_view() : rest.substr(nl + 1);
      if (!line.empty())
        s += name + "." + std::string(line) + "\n";
    }
    return s;
  }());
  CanvasShape s = parse_canvas_shape(name, leaves.empty() ? CanvasLeaves() : leaves[0].second,
                                     warns ? *warns : w);
  return s;
}

// The shapes of a list of lines `<shape>.<leaf>=<value>`.
std::vector<CanvasShape> shapes_of(std::string_view list, std::vector<std::string> &warns) {
  std::vector<CanvasShape> out;
  for (const auto &[name, leaves] : canvas_cases::leaves_of(list))
    out.push_back(parse_canvas_shape(name, leaves, warns));
  return out;
}

// Built for a box that shows canvas units as px (64 x 64).
CanvasGeometry build(std::string_view list, std::vector<std::string> *warns = nullptr,
                     const CanvasBuildOptions &opt = {}) {
  std::vector<std::string> w;
  std::vector<std::string> &ws = warns ? *warns : w;
  return build_canvas(shapes_of(list, ws), opt, ws);
}

int index_of(const CanvasGeometry &g, const std::string &name) {
  for (std::size_t i = 0; i < g.shapes.size(); ++i)
    if (g.shapes[i].name == name)
      return static_cast<int>(i);
  return -1;
}

std::string hit_name(const CanvasGeometry &g, double x, double y,
                     const CanvasAffine &view = CanvasAffine(),
                     const CanvasBuildOptions &opt = {}) {
  return canvas_hit(g, view, x, y, opt).name;
}

std::size_t count_with(const std::vector<std::string> &warns, const std::string &needle) {
  return static_cast<std::size_t>(std::count_if(warns.begin(), warns.end(), [&](const auto &w) {
    return w.find(needle) != std::string::npos;
  }));
}

void put(cvc::app &app, const std::string &path, const std::string &v) {
  cvc::state::instance(app)(path).value(v);
}

// Writes a list under `<bind>.shapes` in an app's state.
void put_list(cvc::app &app, const std::string &bind, std::string_view list) {
  for (const auto &[name, leaves] : canvas_cases::leaves_of(list))
    for (const auto &[leaf, value] : leaves)
      put(app, bind + ".shapes." + name + "." + leaf, value);
}

// Draws a case: its shapes as given, or as `shapes` when not null.
std::vector<std::uint8_t> draw(const canvas_cases::Case &c, std::vector<std::string> &warns,
                               const std::vector<CanvasShape> *shapes = nullptr) {
  CanvasView view;
  EXPECT_TRUE(parse_canvas_view(c.view, view)) << c.view;
  const CanvasAffine map = canvas_view_map(c.w, c.h, view, CanvasFit::Contain, c.y_up);
  CanvasBuildOptions opt;
  opt.px_per_unit = map.max_scale();
  opt.y_up = c.y_up;
  const CanvasGeometry g = build_canvas(shapes ? *shapes : shapes_of(c.list, warns), opt, warns);
  const canvas_cases::Pictures pictures;
  const CanvasImageLookup lookup = std::cref(pictures);
  return rasterize_canvas(canvas_prims_in_box(g.prims, map), c.w, c.h, canvas_cases::background(),
                          lookup, &warns);
}

bool in_triangles(const std::vector<float> &xy, double x, double y) {
  for (std::size_t t = 0; t + 5 < xy.size(); t += 6) {
    const double ax = xy[t], ay = xy[t + 1], bx = xy[t + 2], by = xy[t + 3], cx = xy[t + 4],
                 cy = xy[t + 5];
    if ((bx - ax) * (cy - ay) - (by - ay) * (cx - ax) == 0)
      continue; // no area: it covers no point
    const double d1 = (x - bx) * (ay - by) - (ax - bx) * (y - by);
    const double d2 = (x - cx) * (by - cy) - (bx - cx) * (y - cy);
    const double d3 = (x - ax) * (cy - ay) - (cx - ax) * (y - ay);
    const bool neg = d1 < 0 || d2 < 0 || d3 < 0, pos = d1 > 0 || d2 > 0 || d3 > 0;
    if (!(neg && pos))
      return true;
  }
  return false;
}

const CanvasFill *first_fill(const CanvasGeometry &g) {
  for (const CanvasPrim &p : g.prims)
    if (const auto *f = std::get_if<CanvasFill>(&p.what))
      return f;
  return nullptr;
}

const CanvasText *first_text(const CanvasGeometry &g) {
  for (const CanvasPrim &p : g.prims)
    if (const auto *t = std::get_if<CanvasText>(&p.what))
      return t;
  return nullptr;
}

const CanvasShape *named(const std::vector<CanvasShape> &shapes, const std::string &name) {
  for (const CanvasShape &s : shapes)
    if (s.name == name)
      return &s;
  return nullptr;
}

} // namespace

// ── 1. The path grammar ─────────────────────────────────────────────────────────────────────────

TEST(CanvasPath, EachCommandAbsoluteAndRelative) {
  std::vector<CanvasPathSeg> abs, rel;
  std::string why;
  ASSERT_TRUE(parse_canvas_path("M10 10 L20 10 H30 V20 C30 30 40 30 40 20 S50 10 50 20 "
                                "Q60 30 70 20 T80 20 A5 5 0 0 1 90 20 Z",
                                abs, &why));
  EXPECT_EQ(why, "");
  ASSERT_TRUE(parse_canvas_path("m10 10 l10 0 h10 v10 c0 10 10 10 10 0 s10 -10 10 0 "
                                "q10 10 20 0 t10 0 a5 5 0 0 1 10 0 z",
                                rel, &why));
  EXPECT_EQ(why, "");
  std::string ops;
  for (const CanvasPathSeg &s : abs)
    ops += s.op;
  EXPECT_EQ(ops, "MLLLCCQQAZ"); // H and V are lines, S a cubic, T a quadratic
  ASSERT_EQ(abs.size(), rel.size());
  for (std::size_t i = 0; i < abs.size(); ++i) {
    EXPECT_EQ(abs[i].op, rel[i].op) << i;
    for (int k = 0; k < 7; ++k)
      EXPECT_NEAR(abs[i].v[k], rel[i].v[k], 1e-9) << i << " " << k;
  }
  EXPECT_DOUBLE_EQ(abs[2].v[0], 30);
  EXPECT_DOUBLE_EQ(abs[2].v[1], 10);
  EXPECT_DOUBLE_EQ(abs[3].v[0], 30);
  EXPECT_DOUBLE_EQ(abs[3].v[1], 20);
  // S reflects the last cubic's second control point (40,30) about the current point (40,20).
  EXPECT_DOUBLE_EQ(abs[5].v[0], 40);
  EXPECT_DOUBLE_EQ(abs[5].v[1], 10);
  // T reflects the last quadratic's control point (60,30) about (70,20).
  EXPECT_DOUBLE_EQ(abs[7].v[0], 80);
  EXPECT_DOUBLE_EQ(abs[7].v[1], 10);
  const double arc[7] = {5, 5, 0, 0, 1, 90, 20};
  for (int k = 0; k < 7; ++k)
    EXPECT_DOUBLE_EQ(abs[8].v[k], arc[k]) << k;
}

TEST(CanvasPath, ImplicitRepeats) {
  std::vector<CanvasPathSeg> p;
  std::string why;
  ASSERT_TRUE(parse_canvas_path("M 0 0 10 0 10 10", p, &why));
  ASSERT_EQ(p.size(), 3u);
  EXPECT_EQ(p[1].op, 'L');
  EXPECT_EQ(p[2].op, 'L');
  EXPECT_DOUBLE_EQ(p[2].v[1], 10);
  ASSERT_TRUE(parse_canvas_path("m 1 1 2 2 3 3", p, &why)); // after m, relative lines
  ASSERT_EQ(p.size(), 3u);
  EXPECT_DOUBLE_EQ(p[1].v[0], 3);
  EXPECT_DOUBLE_EQ(p[2].v[0], 6);
  ASSERT_TRUE(parse_canvas_path("M0 0 C1 1 2 2 3 3 4 4 5 5 6 6", p, &why));
  ASSERT_EQ(p.size(), 3u);
  EXPECT_EQ(p[2].op, 'C');
  EXPECT_DOUBLE_EQ(p[2].v[5], 6);
}

TEST(CanvasPath, PackedArcFlagsAndNumbers) {
  std::vector<CanvasPathSeg> p;
  std::string why;
  ASSERT_TRUE(parse_canvas_path("M0 0 a1 1 0 00 1 1", p, &why));
  ASSERT_EQ(p.size(), 2u);
  EXPECT_EQ(why, "");
  const double a[7] = {1, 1, 0, 0, 0, 1, 1};
  for (int k = 0; k < 7; ++k)
    EXPECT_DOUBLE_EQ(p[1].v[k], a[k]) << k;
  ASSERT_TRUE(parse_canvas_path("M0 0 a1 1 0 111 1", p, &why));
  ASSERT_EQ(p.size(), 2u);
  EXPECT_DOUBLE_EQ(p[1].v[3], 1);
  EXPECT_DOUBLE_EQ(p[1].v[4], 1);
  EXPECT_DOUBLE_EQ(p[1].v[5], 1);
  EXPECT_DOUBLE_EQ(p[1].v[6], 1);
  ASSERT_TRUE(parse_canvas_path("M10-5L.5.5", p, &why));
  ASSERT_EQ(p.size(), 2u);
  EXPECT_DOUBLE_EQ(p[0].v[1], -5);
  EXPECT_DOUBLE_EQ(p[1].v[0], 0.5);
  EXPECT_DOUBLE_EQ(p[1].v[1], 0.5);
  ASSERT_TRUE(parse_canvas_path("M1e1,2E-1", p, &why));
  EXPECT_DOUBLE_EQ(p[0].v[0], 10);
  EXPECT_DOUBLE_EQ(p[0].v[1], 0.2);
}

TEST(CanvasPath, AMalformedCommandStopsThePathThereWithOneWarning) {
  std::vector<CanvasPathSeg> p;
  std::string why;
  EXPECT_TRUE(parse_canvas_path("M 0 0 L 10 10 L 20 X 30", p, &why));
  EXPECT_EQ(p.size(), 2u);
  EXPECT_NE(why, "");
  EXPECT_TRUE(parse_canvas_path("M 0 0 L 10 10 Y 4", p, &why));
  EXPECT_EQ(p.size(), 2u);
  EXPECT_NE(why.find("unknown command 'Y'"), std::string::npos) << why;
  EXPECT_TRUE(parse_canvas_path("L 1 1", p, &why)); // a path starts with M
  EXPECT_EQ(p.size(), 0u);
  EXPECT_NE(why, "");

  std::vector<std::string> warns;
  const CanvasShape s = shape("p", "kind=path\nd=M 0 0 L 10 10 L 20 X\n", &warns);
  EXPECT_TRUE(s.ok);
  EXPECT_EQ(s.path.size(), 2u);
  EXPECT_EQ(warns.size(), 1u);
}

TEST(CanvasPath, PastItsCommandCapTheShapeIsLeftOut) {
  std::string d = "M0 0";
  for (std::size_t i = 0; i < kCanvasMaxCommands; ++i)
    d += " L1 1";
  std::vector<CanvasPathSeg> p;
  std::string why;
  EXPECT_FALSE(parse_canvas_path(d, p, &why));
  std::vector<std::string> warns;
  EXPECT_FALSE(shape("p", "kind=path\nd=" + d + "\n", &warns).ok);
  EXPECT_EQ(warns.size(), 1u);
}

TEST(CanvasPath, ArcsFlattenOntoTheirCircleWithinAQuarterPx) {
  CanvasBuildOptions opt;
  opt.px_per_unit = 4.0;
  const CanvasGeometry g =
      build("c.kind=path\nc.d=M 10 0 A 10 10 0 1 1 -10 0 A 10 10 0 1 1 10 0 Z\n", nullptr, opt);
  ASSERT_EQ(g.geo.size(), 1u);
  ASSERT_EQ(g.geo[0].fill.size(), 1u);
  const std::vector<double> &pts = g.geo[0].fill[0];
  ASSERT_GE(pts.size(), 40u);
  for (std::size_t i = 0; i + 1 < pts.size(); i += 2) {
    EXPECT_NEAR(std::hypot(pts[i], pts[i + 1]), 10.0, 1e-9);
    const std::size_t j = (i + 2) % pts.size();
    const double mx = (pts[i] + pts[j]) / 2, my = (pts[i + 1] + pts[j + 1]) / 2;
    EXPECT_LE(10.0 - std::hypot(mx, my), 0.25 / 4.0 + 1e-9); // within 0.25 px at 4 px a unit
  }
}

// ── 2. Transforms and the view ──────────────────────────────────────────────────────────────────

TEST(CanvasTransform, MatrixThenScaleAndRotateAboutTheOriginThenTranslate) {
  const CanvasShape s = shape(
      "r", "kind=rect\nmatrix=1,0,0,1,5,0\nscale=2\nrotate=90\norigin=1,0\ntranslate=10,20\n");
  ASSERT_TRUE(s.ok);
  double x = 0, y = 0;
  // (1,0): the matrix moves it to (6,0); about (1,0) it scales to (11,0) and turns a quarter
  // toward y, to (1,10); the translate takes it to (11,30).
  s.transform.apply(1, 0, x, y);
  EXPECT_NEAR(x, 11, 1e-9);
  EXPECT_NEAR(y, 30, 1e-9);
}

TEST(CanvasTransform, AGroupsTransformAppliesAfterItsMembers) {
  const CanvasGeometry g =
      build("g.kind=group\ng.translate=100,0\nm.kind=rect\nm.parent=g\nm.rotate=90\n");
  const int m = index_of(g, "m");
  ASSERT_GE(m, 0);
  double x = 0, y = 0;
  g.geo[m].world.apply(1, 0, x, y);
  EXPECT_NEAR(x, 100, 1e-9);
  EXPECT_NEAR(y, 1, 1e-9);
}

TEST(CanvasTransform, TheInverseRoundTrips) {
  const CanvasAffine ts[] = {
      {2, 0.5, -1, 3, 7, -4}, {0, 1, -1, 0, 10, 10}, {1e-3, 0, 0, 1e3, 0, 0}};
  for (const CanvasAffine &t : ts) {
    CanvasAffine inv;
    ASSERT_TRUE(t.invert(inv));
    const CanvasAffine id = t.then(inv);
    EXPECT_NEAR(id.a, 1, 1e-9);
    EXPECT_NEAR(id.b, 0, 1e-9);
    EXPECT_NEAR(id.c, 0, 1e-9);
    EXPECT_NEAR(id.d, 1, 1e-9);
    EXPECT_NEAR(id.e, 0, 1e-9);
    EXPECT_NEAR(id.f, 0, 1e-9);
    double x = 0, y = 0, bx = 0, by = 0;
    t.apply(3.5, -2.25, x, y);
    inv.apply(x, y, bx, by);
    EXPECT_NEAR(bx, 3.5, 1e-9);
    EXPECT_NEAR(by, -2.25, 1e-9);
  }
  CanvasAffine inv;
  EXPECT_FALSE(CanvasAffine({0, 0, 0, 1, 0, 0}).invert(inv)); // a scale of 0
}

TEST(CanvasView, ContainCoverFillAndYUp) {
  const CanvasView v{0, 0, 10, 10};
  double x = 0, y = 0;
  const CanvasAffine contain = canvas_view_map(200, 100, v, CanvasFit::Contain, false);
  contain.apply(0, 0, x, y);
  EXPECT_DOUBLE_EQ(x, 50);
  EXPECT_DOUBLE_EQ(y, 0);
  contain.apply(10, 10, x, y);
  EXPECT_DOUBLE_EQ(x, 150);
  EXPECT_DOUBLE_EQ(y, 100);
  const CanvasAffine cover = canvas_view_map(200, 100, v, CanvasFit::Cover, false);
  cover.apply(0, 0, x, y);
  EXPECT_DOUBLE_EQ(x, 0);
  EXPECT_DOUBLE_EQ(y, -50);
  cover.apply(10, 10, x, y);
  EXPECT_DOUBLE_EQ(x, 200);
  EXPECT_DOUBLE_EQ(y, 150);
  const CanvasAffine fill = canvas_view_map(200, 100, v, CanvasFit::Fill, false);
  fill.apply(5, 5, x, y);
  EXPECT_DOUBLE_EQ(x, 100);
  EXPECT_DOUBLE_EQ(y, 50);
  fill.apply(10, 10, x, y);
  EXPECT_DOUBLE_EQ(x, 200);
  EXPECT_DOUBLE_EQ(y, 100);
  const CanvasAffine up = canvas_view_map(200, 100, v, CanvasFit::Contain, true);
  up.apply(0, 0, x, y); // the view's origin at the bottom left
  EXPECT_DOUBLE_EQ(x, 50);
  EXPECT_DOUBLE_EQ(y, 100);
  up.apply(10, 10, x, y);
  EXPECT_DOUBLE_EQ(x, 150);
  EXPECT_DOUBLE_EQ(y, 0);

  CanvasView pv;
  EXPECT_TRUE(parse_canvas_view("[0, 0, 16, 10]", pv));
  EXPECT_DOUBLE_EQ(pv.w, 16);
  EXPECT_FALSE(parse_canvas_view("0,0,0,10", pv));
  EXPECT_FALSE(parse_canvas_view("1,2,3", pv));
}

// ── 3. Fill rules ───────────────────────────────────────────────────────────────────────────────

TEST(CanvasFillRule, APentagramsMiddleUnderEachRule) {
  const std::string star = "s.kind=polygon\ns.points=32,4 48.5,55 5,23.5 59,23.5 15.5,55\n";
  for (const char *rule : {"nonzero", "evenodd"}) {
    SCOPED_TRACE(rule);
    const CanvasGeometry g = build(star + "s.rule=" + rule + "\n");
    const bool nonzero = std::string(rule) == "nonzero";
    const CanvasRule r = nonzero ? CanvasRule::NonZero : CanvasRule::EvenOdd;
    EXPECT_EQ(canvas_inside(g.geo[0].fill, r, 32, 34), nonzero); // the middle
    EXPECT_TRUE(canvas_inside(g.geo[0].fill, r, 32, 12));        // a point's tip
    EXPECT_FALSE(canvas_inside(g.geo[0].fill, r, 6, 50));        // outside
    // The triangles cover what the rule fills, at every sampled point.
    const CanvasFill *f = first_fill(g);
    ASSERT_NE(f, nullptr);
    int wrong = 0;
    for (int j = 0; j < 64; ++j)
      for (int i = 0; i < 64; ++i) {
        const double x = i + 0.37, y = j + 0.61;
        wrong += canvas_inside(g.geo[0].fill, r, x, y) != in_triangles(f->xy, x, y);
      }
    EXPECT_EQ(wrong, 0);
  }
}

TEST(CanvasFillRule, ASquareWithASquareHole) {
  // The hole drawn the same way round: evenodd leaves it empty, nonzero fills it.
  const std::string same = "h.kind=path\nh.d=M 0 0 H 10 V 10 H 0 Z M 3 3 H 7 V 7 H 3 Z\n";
  // The other way round: empty under both.
  const std::string other = "h.kind=path\nh.d=M 0 0 H 10 V 10 H 0 Z M 3 3 V 7 H 7 V 3 Z\n";
  const auto filled = [&](const std::string &list, const char *rule, double x, double y) {
    const CanvasGeometry g = build(list + "h.rule=" + rule + "\n");
    const CanvasFill *f = first_fill(g);
    const bool tri = f && in_triangles(f->xy, x, y);
    EXPECT_EQ(tri, canvas_inside(g.geo[0].fill, g.shapes[0].rule, x, y)) << list << rule;
    return tri;
  };
  EXPECT_FALSE(filled(same, "evenodd", 5, 5));
  EXPECT_TRUE(filled(same, "evenodd", 1.5, 5));
  EXPECT_TRUE(filled(same, "nonzero", 5, 5));
  EXPECT_FALSE(filled(other, "evenodd", 5, 5));
  EXPECT_FALSE(filled(other, "nonzero", 5, 5));
  EXPECT_TRUE(filled(other, "nonzero", 8.5, 8.5));
}

// ── 4. Hit testing ──────────────────────────────────────────────────────────────────────────────

TEST(CanvasHit, TheTopmostWins) {
  const std::string two = "a.kind=rect\na.x=0\na.y=0\na.w=40\na.h=40\n"
                          "b.kind=rect\nb.x=20\nb.y=20\nb.w=40\nb.h=40\n";
  EXPECT_EQ(hit_name(build(two), 30, 30), "b"); // the same z: by name, b drawn last
  EXPECT_EQ(hit_name(build(two + "a.z=1\n"), 30, 30), "a");
  EXPECT_EQ(hit_name(build(two), 10, 10), "a");
  EXPECT_EQ(hit_name(build(two), 62, 2), "");
  // Whole-number names in number order: 10 draws after 2.
  EXPECT_EQ(hit_name(build("10.kind=rect\n10.w=10\n10.h=10\n2.kind=rect\n2.w=10\n2.h=10\n"), 5, 5),
            "10");
}

TEST(CanvasHit, HitNonePassesThroughAlsoThroughAGroup) {
  const std::string base = "a.kind=rect\na.w=40\na.h=40\n";
  EXPECT_EQ(hit_name(build(base + "b.kind=rect\nb.w=40\nb.h=40\nb.hit=none\n"), 10, 10), "a");
  EXPECT_EQ(hit_name(build(base + "g.kind=group\ng.hit=none\n"
                                  "b.kind=rect\nb.parent=g\nb.w=40\nb.h=40\n"),
                     10, 10),
            "a");
}

TEST(CanvasHit, HitWholeNamesTheOutermostSuchGroup) {
  const std::string nest = "inner.kind=group\ninner.parent=outer\ninner.hit=whole\n"
                           "m.kind=rect\nm.parent=inner\nm.w=10\nm.h=10\n";
  EXPECT_EQ(hit_name(build("outer.kind=group\nouter.hit=whole\n" + nest), 5, 5), "outer");
  EXPECT_EQ(hit_name(build("outer.kind=group\n" + nest), 5, 5), "inner");
  EXPECT_EQ(
      hit_name(build("outer.kind=group\nm2.kind=rect\nm2.parent=outer\nm2.w=10\nm2.h=10\n"), 5, 5),
      "m2");
}

TEST(CanvasHit, AHiddenShapeIsNeverHit) {
  EXPECT_EQ(hit_name(build("a.kind=rect\na.w=10\na.h=10\na.visible=0\n"), 5, 5), "");
  EXPECT_EQ(hit_name(build("g.kind=group\ng.visible=false\n"
                           "a.kind=rect\na.parent=g\na.w=10\na.h=10\n"),
                     5, 5),
            "");
}

TEST(CanvasHit, AStrokeWithinThreePx) {
  const CanvasGeometry thin = build("l.kind=line\nl.x1=10\nl.y1=10\nl.x2=50\nl.y2=10\n");
  EXPECT_EQ(hit_name(thin, 30, 12.5), "l");
  EXPECT_EQ(hit_name(thin, 30, 13.5), "");
  EXPECT_EQ(hit_name(thin, 52.5, 10), "l"); // past its end, still within 3 px
  const CanvasGeometry wide =
      build("l.kind=line\nl.x1=10\nl.y1=30\nl.x2=50\nl.y2=30\nl.stroke=#fff\nl.width=20\n");
  EXPECT_EQ(hit_name(wide, 30, 39), "l");
  EXPECT_EQ(hit_name(wide, 30, 41), "");
  // At 2 px a unit, 3 px is 1.5 units.
  const CanvasAffine twice{2, 0, 0, 2, 0, 0};
  EXPECT_EQ(hit_name(thin, 60, 22.5, twice), "l");
  EXPECT_EQ(hit_name(thin, 60, 23.5, twice), "");
}

TEST(CanvasHit, ATextByItsParagraphsBox) {
  // 5 characters at 10 px: 30 wide by the default measure, one line 1.2 sizes tall (12).
  const std::string text = "t.kind=text\nt.x=20\nt.y=20\nt.text=Hello\nt.size=10\n";
  const CanvasGeometry g = build(text);
  EXPECT_EQ(hit_name(g, 21, 21), "t");
  EXPECT_EQ(hit_name(g, 49, 31), "t");
  EXPECT_EQ(hit_name(g, 51, 21), "");
  const CanvasGeometry mid = build(text + "t.anchor=middle\nt.baseline=middle\n");
  EXPECT_EQ(hit_name(mid, 6, 15), "t");
  EXPECT_EQ(hit_name(mid, 36, 20), "");
  // The box is the one its build laid out, by the build's measure.
  CanvasBuildOptions opt;
  opt.measure = [](const std::string &, float) { return std::array<float, 2>{100.0f, 10.0f}; };
  const CanvasGeometry wide = build(text, nullptr, opt);
  EXPECT_EQ(hit_name(wide, 110, 25), "t");
  EXPECT_EQ(hit_name(wide, 121, 25), "");
  EXPECT_EQ(hit_name(wide, 110, 31), "t");
  EXPECT_EQ(hit_name(wide, 110, 33), "");
}

TEST(CanvasHit, ARotatedPictureByItsQuad) {
  const CanvasGeometry g = build("p.kind=image\np.x=-10\np.y=-10\np.w=20\np.h=20\np.src=x\n"
                                 "p.rotate=45\np.translate=32,32\n");
  EXPECT_EQ(hit_name(g, 32, 19), "p"); // inside the diamond
  EXPECT_EQ(hit_name(g, 41, 23), "");  // inside the unturned box, outside the diamond
}

TEST(CanvasHit, LxLyInTheNamedShapesOwnUnits) {
  const std::string grp = "g.kind=group\ng.translate=10,10\ng.scale=2\n"
                          "r.kind=rect\nr.parent=g\nr.w=10\nr.h=10\nr.translate=1,1\n";
  CanvasHit h = canvas_hit(build(grp), CanvasAffine(), 20, 20, {});
  EXPECT_EQ(h.name, "r");
  EXPECT_DOUBLE_EQ(h.cx, 20);
  EXPECT_DOUBLE_EQ(h.cy, 20);
  EXPECT_NEAR(h.lx, 4, 1e-9); // (20 - 10) / 2 - 1
  EXPECT_NEAR(h.ly, 4, 1e-9);
  h = canvas_hit(build(grp + "g.hit=whole\n"), CanvasAffine(), 20, 20, {});
  EXPECT_EQ(h.name, "g");
  EXPECT_NEAR(h.lx, 5, 1e-9);
  h = canvas_hit(build(grp), CanvasAffine(), 2, 2, {});
  EXPECT_EQ(h.name, "");
  EXPECT_DOUBLE_EQ(h.lx, 2); // no shape: the canvas point
}

TEST(CanvasHit, ParentsInnermostFirst) {
  const CanvasHit h = canvas_hit(build("g.kind=group\nh.kind=group\nh.parent=g\n"
                                       "m.kind=rect\nm.parent=h\nm.w=10\nm.h=10\n"),
                                 CanvasAffine(), 5, 5, {});
  EXPECT_EQ(h.name, "m");
  EXPECT_EQ(h.parents, (std::vector<std::string>{"h", "g"}));
}

// ── 5. Caps ─────────────────────────────────────────────────────────────────────────────────────

TEST(CanvasCaps, The4097thShapeIsLeftOutWithOneWarning) {
  cvc::app app;
  for (std::size_t i = 0; i <= kCanvasMaxShapes; ++i) {
    char name[16];
    std::snprintf(name, sizeof name, "s%04zu", i);
    put(app, std::string("plan.shapes.") + name + ".kind", "rect");
  }
  std::vector<std::string> warns;
  const std::vector<CanvasShape> shapes = read_canvas(app, "plan", warns);
  ASSERT_EQ(shapes.size(), kCanvasMaxShapes);
  EXPECT_EQ(shapes.back().name, "s4095");
  ASSERT_EQ(warns.size(), 1u);
  EXPECT_NE(warns[0].find("4096"), std::string::npos) << warns[0];
}

TEST(CanvasCaps, AParentLoopAndASeventeenDeepChainAreLeftOut) {
  std::vector<std::string> warns;
  CanvasGeometry g = build("a.kind=group\na.parent=b\nb.kind=group\nb.parent=a\n"
                           "m.kind=rect\nm.parent=a\nm.w=1\nm.h=1\n"
                           "n.kind=rect\nn.parent=m\n",
                           &warns);
  for (const char *n : {"a", "b", "m", "n"})
    EXPECT_FALSE(g.geo[index_of(g, n)].drawn) << n;
  EXPECT_EQ(count_with(warns, "loop"), 2u);           // a and b
  EXPECT_EQ(count_with(warns, "names no group"), 1u); // n's parent is a rect

  std::string chain = "g1.kind=group\n";
  for (int k = 2; k <= 17; ++k)
    chain += "g" + std::to_string(k) + ".kind=group\ng" + std::to_string(k) + ".parent=g" +
             std::to_string(k - 1) + "\n";
  chain += "in16.kind=rect\nin16.parent=g16\nout17.kind=rect\nout17.parent=g17\n";
  warns.clear();
  g = build(chain, &warns);
  EXPECT_TRUE(g.geo[index_of(g, "in16")].drawn);
  EXPECT_EQ(g.geo[index_of(g, "in16")].depth, 16);
  EXPECT_FALSE(g.geo[index_of(g, "out17")].drawn);
  EXPECT_EQ(count_with(warns, "deeper than 16"), 1u);
}

TEST(CanvasCaps, ANumberPast1e9LeavesItsShapeOut) {
  std::vector<std::string> warns;
  EXPECT_FALSE(shape("r", "kind=rect\nx=2e9\n", &warns).ok);
  EXPECT_EQ(warns.size(), 1u);
  EXPECT_TRUE(shape("r", "kind=rect\nx=1e9\n").ok);
  EXPECT_FALSE(shape("r", "kind=rect\nx=inf\n").ok);
  EXPECT_FALSE(shape("r", "kind=rect\ntranslate=1e10,0\n").ok);
  EXPECT_FALSE(shape("p", "kind=polygon\npoints=0,0 1,1 3e9,0\n").ok);
  EXPECT_FALSE(shape("p", "kind=path\nd=M 0 0 L 2e9 0\n").ok);
  // A style leaf past it keeps its default.
  warns.clear();
  const CanvasShape s = shape("r", "kind=rect\nwidth=2e9\n", &warns);
  EXPECT_TRUE(s.ok);
  EXPECT_EQ(s.width, 0.0);
  EXPECT_EQ(warns.size(), 1u);
}

TEST(CanvasCaps, PointsTextAndGradientColours) {
  std::string pts;
  for (std::size_t i = 0; i < kCanvasMaxPoints; ++i)
    pts += std::to_string(i % 100) + "," + std::to_string(i % 7) + " ";
  EXPECT_TRUE(shape("p", "kind=polygon\npoints=" + pts + "\n").ok);
  std::vector<std::string> warns;
  EXPECT_FALSE(shape("p", "kind=polygon\npoints=" + pts + "1,1\n", &warns).ok);
  EXPECT_EQ(warns.size(), 1u);
  EXPECT_FALSE(shape("t", "kind=text\ntext=" + std::string(kCanvasMaxText + 1, 'x') + "\n").ok);
  EXPECT_TRUE(shape("t", "kind=text\ntext=" + std::string(kCanvasMaxText, 'x') + "\n").ok);
  std::string grad = "linear-gradient(90deg";
  for (std::size_t i = 0; i <= kCanvasMaxStops; ++i)
    grad += ", #ffffff";
  grad += ")";
  warns.clear();
  const CanvasShape s = shape("r", "kind=rect\nfill=" + grad + "\n", &warns);
  EXPECT_TRUE(s.ok);
  EXPECT_FALSE(s.fill_given);
  EXPECT_EQ(count_with(warns, "more than 16 colours"), 1u);
}

TEST(CanvasCaps, PastTheVertexCapTheRestIsLeftOut) {
  // Seventeen polygons of 16384 points: the seventeenth passes 262144 vertices.
  std::string pts;
  for (std::size_t i = 0; i < kCanvasMaxPoints; ++i)
    pts += std::to_string(i % 50) + "," + std::to_string((i * 7) % 50) + " ";
  std::string list;
  for (int k = 0; k < 17; ++k) {
    char n[8];
    std::snprintf(n, sizeof n, "p%02d", k);
    list += std::string(n) + ".kind=polygon\n" + n + ".fill=none\n" + n + ".stroke=none\n" + n +
            ".points=" + pts + "\n";
  }
  std::vector<std::string> warns;
  const CanvasGeometry g = build(list, &warns);
  EXPECT_LE(g.vertices, kCanvasMaxVertices);
  EXPECT_TRUE(g.geo[index_of(g, "p15")].drawn);
  EXPECT_FALSE(g.geo[index_of(g, "p16")].drawn);
  EXPECT_EQ(count_with(warns, "262144"), 1u);
}

TEST(CanvasCaps, PastSixtyFourDistinctPicturesTheirShapesAreLeftOut) {
  // A hundred shapes on one sheet are one picture (CV1b); then 63 more pictures fill the cap, and
  // the shapes of a 65th (an image's, a batch's) are left out, with one warning.
  std::string list;
  for (int k = 0; k < 100; ++k) {
    char n[8];
    std::snprintf(n, sizeof n, "a%03d", k);
    list += std::string(n) + ".kind=image\n" + n + ".w=4\n" + n + ".h=4\n" + n + ".src=p0\n";
  }
  for (int k = 0; k <= 64; ++k) {
    char n[8];
    std::snprintf(n, sizeof n, "i%02d", k);
    list += std::string(n) + ".kind=image\n" + n + ".w=4\n" + n + ".h=4\n" + n + ".src=p" +
            std::to_string(k) + "\n";
  }
  list += "z.kind=sprites\nz.w=4\nz.h=4\nz.at=1,1\nz.src=p99\n";
  std::vector<std::string> warns;
  const CanvasGeometry g = build(list, &warns);
  EXPECT_TRUE(g.geo[index_of(g, "a099")].drawn);
  EXPECT_TRUE(g.geo[index_of(g, "i63")].drawn);
  EXPECT_FALSE(g.geo[index_of(g, "i64")].drawn);
  EXPECT_FALSE(g.geo[index_of(g, "z")].drawn);
  EXPECT_EQ(count_with(warns, "pictures"), 1u);
}

// ── 6. Raster goldens ───────────────────────────────────────────────────────────────────────────

class CanvasGolden : public ::testing::TestWithParam<int> {};

TEST_P(CanvasGolden, MatchesWithinOneAChannel) {
  const canvas_cases::Case &c = canvas_cases::kCases[GetParam()];
  std::vector<std::string> warns;
  const std::vector<std::uint8_t> px = draw(c, warns);
  EXPECT_TRUE(warns.empty()) << warns.front();
  ASSERT_EQ(px.size(), static_cast<std::size_t>(c.w) * c.h * 4);
  const std::string path = kGoldens + c.name + ".png";
  const char *update = std::getenv("CVC_UPDATE_GOLDEN");
  if (update && *update && std::string(update) != "0") {
    fs::create_directories(kGoldens);
    const std::string png = cvc::encode_png(
        cvc::image(c.w, c.h, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8, px.data()));
    std::ofstream(path, std::ios::binary)
        .write(png.data(), static_cast<std::streamsize>(png.size()));
    GTEST_SKIP() << "wrote " << path;
  }
  std::ifstream in(path, std::ios::binary);
  ASSERT_TRUE(in) << "no golden " << path << " (CVC_UPDATE_GOLDEN=1 writes it)";
  const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::string why;
  const cvc::image golden =
      cvc::decode_image(bytes.data(), bytes.size(), &why)
          .converted(cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
  ASSERT_EQ(golden.width(), c.w) << why;
  ASSERT_EQ(golden.height(), c.h);
  int off = 0, worst = 0;
  for (std::size_t i = 0; i < px.size(); ++i) {
    const int d = std::abs(static_cast<int>(px[i]) - static_cast<int>(golden.data()[i]));
    worst = std::max(worst, d);
    off += d > 1;
  }
  if (off > 0) {
    const fs::path actual = fs::temp_directory_path() / (std::string(c.name) + ".actual.png");
    const std::string png = cvc::encode_png(
        cvc::image(c.w, c.h, cvc::image::pixel_format::RGBA, cvc::image::data_type::u8, px.data()));
    std::ofstream(actual, std::ios::binary)
        .write(png.data(), static_cast<std::streamsize>(png.size()));
    ADD_FAILURE() << c.name << ": " << off << " channels differ by more than 1 (at most " << worst
                  << "); this run's picture is " << actual.string();
  }
}

INSTANTIATE_TEST_SUITE_P(Lists, CanvasGolden,
                         ::testing::Range(0, static_cast<int>(std::size(canvas_cases::kCases))),
                         [](const ::testing::TestParamInfo<int> &info) {
                           return std::string(canvas_cases::kCases[info.param].name);
                         });

// ── 7. Bounded work ─────────────────────────────────────────────────────────────────────────────

TEST(CanvasRobustness, ALeafNeverTakesMoreThanTheCapsAllow) {
  std::vector<std::string> warns;
  // Dashes a millionth long on a line a million long: the vertex budget stops it.
  CanvasGeometry g = build("l.kind=line\nl.x2=1000000\nl.dash=0.000001\n", &warns);
  EXPECT_LE(g.vertices, kCanvasMaxVertices);
  EXPECT_EQ(count_with(warns, "262144"), 1u);
  // A huge circle at a fine scale: its segments are capped.
  warns.clear();
  CanvasBuildOptions fine;
  fine.px_per_unit = 1e6;
  g = build("c.kind=circle\nc.r=1e9\n", &warns, fine);
  EXPECT_TRUE(warns.empty());
  EXPECT_LE(g.vertices, 1024u);
  // A points leaf of a million numbers stops reading past the cap.
  std::string many;
  many.reserve(4 * 1000000);
  for (int i = 0; i < 1000000; ++i)
    many += "1,2 ";
  warns.clear();
  EXPECT_FALSE(shape("p", "kind=polyline\npoints=" + many + "\n", &warns).ok);
  // A polygon whose every edge crosses most others: filled, or left out with a warning, either way
  // within the work a canvas may spend.
  std::string star;
  const int n = 4001;
  for (int i = 0; i < n; ++i) {
    const double a = 2.0 * 3.14159265358979323846 * ((i * 2000) % n) / n;
    star +=
        std::to_string(32 + 30 * std::cos(a)) + "," + std::to_string(32 + 30 * std::sin(a)) + " ";
  }
  warns.clear();
  g = build("s.kind=polygon\ns.points=" + star + "\n", &warns);
  EXPECT_LE(g.vertices, kCanvasMaxVertices);
  const std::vector<std::uint8_t> px =
      rasterize_canvas(g.prims, 64, 64, canvas_cases::background(), {}, &warns);
  EXPECT_EQ(px.size(), 64u * 64u * 4u);
}

// ── 8. Two apps ─────────────────────────────────────────────────────────────────────────────────

TEST(CanvasTwoApps, EachReadsItsOwnListOnItsOwnThread) {
  const canvas_cases::Case &ca = canvas_cases::kCases[0]; // kind_rect
  const canvas_cases::Case &cb = canvas_cases::kCases[1]; // kind_circle
  std::vector<std::string> warns;
  const std::vector<std::uint8_t> want_a = draw(ca, warns), want_b = draw(cb, warns);
  ASSERT_NE(want_a, want_b);
  for (int order = 0; order < 2; ++order) {
    SCOPED_TRACE(order);
    cvc::app a, b;
    put_list(a, "plan", ca.list);
    put_list(b, "plan", cb.list);
    std::atomic<int> bad{0};
    const auto reader = [&](cvc::app &app, const canvas_cases::Case &c,
                            const std::vector<std::uint8_t> &want) {
      for (int k = 0; k < 20; ++k) {
        std::vector<std::string> w;
        const std::vector<CanvasShape> shapes = read_canvas(app, "plan", w);
        if (draw(c, w, &shapes) != want || !w.empty())
          ++bad;
      }
    };
    std::thread first, second;
    if (order == 0) {
      first = std::thread(reader, std::ref(a), std::cref(ca), std::cref(want_a));
      second = std::thread(reader, std::ref(b), std::cref(cb), std::cref(want_b));
    } else {
      first = std::thread(reader, std::ref(b), std::cref(cb), std::cref(want_b));
      second = std::thread(reader, std::ref(a), std::cref(ca), std::cref(want_a));
    }
    first.join();
    second.join();
    EXPECT_EQ(bad.load(), 0);
  }
}

// ── 9. Text in a shape (CV1b, section 13.3) ─────────────────────────────────────────────────────

TEST(CanvasText, EachParagraphLeafAndItsWarnings) {
  std::vector<std::string> warns;
  const CanvasShape t =
      shape("t",
            "kind=text\nwrap=120\nmax_lines=3\nalign=middle\nline_height=1.5\n"
            "runs.0=plain \nruns.1.text=bold\nruns.1.style=bold italic\nruns.2.text=go\n"
            "runs.2.href=https://example.org\nruns.2.tooltip=Go there\n"
            "runs.2.color=#2a78d6\nruns.2.size=18\n",
            &warns);
  ASSERT_TRUE(t.ok);
  EXPECT_TRUE(warns.empty()) << warns.front();
  EXPECT_EQ(t.wrap, 120.0);
  EXPECT_EQ(t.max_lines, 3);
  EXPECT_EQ(t.align, CanvasAnchor::Middle);
  EXPECT_FLOAT_EQ(t.line_height, 1.5f);
  ASSERT_EQ(t.runs.size(), 3u);
  EXPECT_EQ(t.runs[0].text, "plain ");
  EXPECT_EQ(t.runs[0].style, 0u);
  EXPECT_EQ(t.runs[1].text, "bold");
  EXPECT_EQ(t.runs[1].style, parse_text_style("bold italic"));
  EXPECT_EQ(t.runs[2].href, "https://example.org");
  EXPECT_EQ(t.runs[2].tooltip, "Go there");
  EXPECT_TRUE(t.runs[2].color_given);
  EXPECT_EQ(canvas_pack(t.runs[2].color),
            canvas_pack({0x2a / 255.0f, 0x78 / 255.0f, 0xd6 / 255.0f}));
  EXPECT_FLOAT_EQ(t.runs[2].size, 18.0f);

  // Each one that does not read warns once and keeps its default; the shape stays.
  warns.clear();
  const CanvasShape bad =
      shape("b",
            "kind=text\ntext=x\nwrap=wide\nmax_lines=-1\nalign=left\nline_height=0\n"
            "runs.0.text=a\nruns.0.color=blue-ish\nruns.0.size=-4\n",
            &warns);
  EXPECT_TRUE(bad.ok);
  for (const char *leaf :
       {"wrap", "max_lines", "align", "line_height", "runs.0.color", "runs.0.size"})
    EXPECT_EQ(count_with(warns, leaf), 1u) << leaf;
  EXPECT_EQ(warns.size(), 6u);
  EXPECT_EQ(bad.wrap, 0.0);
  EXPECT_EQ(bad.max_lines, 0);
  EXPECT_EQ(bad.align, CanvasAnchor::Start);
  EXPECT_FLOAT_EQ(bad.line_height, 1.2f);
  ASSERT_EQ(bad.runs.size(), 1u);
  EXPECT_FALSE(bad.runs[0].color_given);
  EXPECT_EQ(bad.runs[0].size, 0.0f);

  // Past 4096 runs, or 64 KiB of their text, the shape is left out.
  std::string many = "kind=text\n";
  for (int k = 0; k <= 4096; ++k)
    many += "runs." + std::to_string(k) + "=x\n";
  warns.clear();
  EXPECT_FALSE(shape("m", many, &warns).ok);
  EXPECT_EQ(count_with(warns, "more than 4096 runs"), 1u);
  warns.clear();
  EXPECT_FALSE(shape("l",
                     "kind=text\nruns.0=" + std::string(40000, 'a') +
                         "\nruns.1=" + std::string(40000, 'b') + "\n",
                     &warns)
                   .ok);
  EXPECT_EQ(count_with(warns, "65536 bytes"), 1u);
}

TEST(CanvasText, AParagraphWrapsWhereATextWould) {
  // The runs of a `text:`, laid out by rich_text.h at three widths, give a shape the same lines:
  // the same pieces at the same places, lines 1.2 sizes apart. Bold measures wider, so the
  // style each run hands the measure counts.
  const std::vector<std::pair<std::string, const char *>> runs = {
      {"The quick ", ""}, {"brown", "bold"}, {"fox jumps over ", ""}, {"the lazy dog", "code"}};
  std::string list = "t.kind=text\nt.size=10\n";
  std::vector<TextRun> trs;
  for (std::size_t k = 0; k < runs.size(); ++k) {
    const std::string at = "t.runs." + std::to_string(k);
    list += at + ".text=" + runs[k].first + "\n" + at + ".style=" + runs[k].second + "\n";
    TextRun r;
    r.text = runs[k].first;
    r.style = parse_text_style(runs[k].second);
    trs.push_back(r);
  }
  CanvasBuildOptions opt;
  opt.measure_styled = [](const std::string &t, float size, unsigned style) {
    const std::array<float, 2> plain = canvas_measure_default(t, size);
    return std::array<float, 2>{(style & 1u) ? plain[0] * 7.0f / 6.0f : plain[0], plain[1]};
  };
  const RichMeasure measure = [&](const std::string &t, unsigned style) {
    return opt.measure_styled(t, 10.0f, style)[0];
  };
  std::size_t lines_at_narrowest = 0;
  for (const float width : {60.0f, 95.0f, 400.0f}) {
    SCOPED_TRACE(width);
    const CanvasGeometry g =
        build(list + "t.wrap=" + std::to_string(static_cast<int>(width)) + "\n", nullptr, opt);
    const CanvasText *t = first_text(g);
    ASSERT_NE(t, nullptr);
    const RichLayout want = layout_rich_text(trs, width, 0, measure, RichImageWidth());
    std::size_t k = 0;
    for (std::size_t l = 0; l < want.lines.size(); ++l)
      for (const RichPiece &p : want.lines[l].pieces) {
        ASSERT_LT(k, t->pieces.size());
        EXPECT_EQ(t->pieces[k].text, p.text);
        EXPECT_FLOAT_EQ(t->pieces[k].x, p.x);
        EXPECT_FLOAT_EQ(t->pieces[k].w, p.w);
        EXPECT_FLOAT_EQ(t->pieces[k].line_y, 12.0f * static_cast<float>(l));
        EXPECT_EQ(t->pieces[k].style, trs[p.run].style);
        ++k;
      }
    EXPECT_EQ(k, t->pieces.size());
    EXPECT_FLOAT_EQ(t->box_w, want.width);
    EXPECT_FLOAT_EQ(t->box_h, 12.0f * static_cast<float>(want.lines.size()));
    if (width == 60.0f)
      lines_at_narrowest = want.lines.size();
    else
      EXPECT_LT(want.lines.size(), lines_at_narrowest);
  }
}

TEST(CanvasText, AlignMaxLinesAndARunsOwnSizeAndColour) {
  // Five words of 4 characters at 10 px (24 px each), wrapped at 60: two a line, cut to two lines,
  // the second ending in an ellipsis; each line at the end of the paragraph's box.
  const CanvasGeometry g = build("t.kind=text\nt.size=10\nt.wrap=60\nt.max_lines=2\nt.align=end\n"
                                 "t.text=aaaa bbbb cccc dddd eeee\n");
  const CanvasText *t = first_text(g);
  ASSERT_NE(t, nullptr);
  ASSERT_FALSE(t->pieces.empty());
  EXPECT_EQ(t->pieces.back().text, "\xE2\x80\xA6");
  EXPECT_FLOAT_EQ(t->box_h, 24.0f);
  for (const CanvasTextPiece &p : t->pieces)
    EXPECT_LE(p.x + p.w, t->box_w + 1e-4f);
  // Each line's last piece ends at the box's end.
  float line = -1.0f;
  for (std::size_t k = 0; k < t->pieces.size(); ++k) {
    const bool last = k + 1 == t->pieces.size() || t->pieces[k + 1].line_y != t->pieces[k].line_y;
    if (last)
      EXPECT_FLOAT_EQ(t->pieces[k].x + t->pieces[k].w, t->box_w) << k;
    line = t->pieces[k].line_y;
  }
  EXPECT_FLOAT_EQ(line, 12.0f);

  // A run's own size makes its line taller; its colour is its own; the pieces share a baseline.
  const CanvasGeometry big =
      build("t.kind=text\nt.size=10\nt.fill=#ffffff\nt.runs.0=small \nt.runs.1.text=BIG\n"
            "t.runs.1.size=20\nt.runs.1.color=#ff0000\n");
  t = first_text(big);
  ASSERT_NE(t, nullptr);
  ASSERT_EQ(t->pieces.size(), 2u);
  EXPECT_FLOAT_EQ(t->pieces[1].size_px, 20.0f);
  EXPECT_FLOAT_EQ(t->pieces[1].w, 0.6f * 20.0f * 3.0f);
  EXPECT_FLOAT_EQ(t->box_h, 24.0f);
  EXPECT_EQ(t->pieces[1].rgba, canvas_pack({1.0f, 0.0f, 0.0f, 1.0f}));
  EXPECT_EQ(t->pieces[0].rgba, canvas_pack({1.0f, 1.0f, 1.0f, 1.0f}));
  EXPECT_FLOAT_EQ(t->pieces[0].y + 0.8f * 10.0f, t->pieces[1].y + 0.8f * 20.0f);
}

TEST(CanvasText, ATextTurnsWithItsRotateAndItsGroups) {
  const CanvasGeometry g = build("g.kind=group\ng.rotate=30\n"
                                 "t.kind=text\nt.parent=g\nt.text=Hi\nt.x=10\nt.rotate=60\n");
  const CanvasText *t = first_text(g);
  ASSERT_NE(t, nullptr);
  constexpr double kPi = 3.14159265358979323846;
  EXPECT_NEAR(t->angle, kPi / 2.0, 1e-6);
  EXPECT_NEAR(t->x, 0.0, 1e-5); // (10, 0) turned by 90 degrees
  EXPECT_NEAR(t->y, 10.0, 1e-5);
  // In a y-up box a quarter turn reads upward: its angle in px is the other way.
  const CanvasAffine up = canvas_view_map(64, 64, {0, 0, 64, 64}, CanvasFit::Contain, true);
  const std::vector<CanvasPrim> px = canvas_prims_in_box(g.prims, up);
  EXPECT_NEAR(std::get<CanvasText>(px[0].what).angle, -kPi / 2.0, 1e-6);
  // Its size stays px whatever scales it.
  const CanvasGeometry scaled = build("t.kind=text\nt.text=Hi\nt.size=10\nt.scale=4\n");
  EXPECT_FLOAT_EQ(first_text(scaled)->size_px, 10.0f);

  // A turned paragraph is hit by its turned box: "Hello" at 10 px (30 x 12) from (20, 20), a
  // quarter turn down the page, its lines' tops toward x = 20 and their bottoms toward x = 8.
  const CanvasGeometry turned =
      build("t.kind=text\nt.x=20\nt.y=20\nt.text=Hello\nt.size=10\nt.rotate=90\nt.origin=20,20\n");
  EXPECT_EQ(hit_name(turned, 14, 35), "t");
  EXPECT_EQ(hit_name(turned, 14, 49), "t");
  EXPECT_EQ(hit_name(turned, 26, 35), "");
  EXPECT_EQ(hit_name(turned, 14, 52), "");
  EXPECT_EQ(hit_name(turned, 40, 25), "");
}

TEST(CanvasHit, ALinkByItsRun) {
  // "read " 0..30, "the docs" 30..78, " now" 78..102, at 10 px.
  const std::string list = "t.kind=text\nt.size=10\nt.runs.0=read \nt.runs.1.text=the docs\n"
                           "t.runs.1.href=https://example.org/docs\nt.runs.2= now\n";
  const CanvasGeometry g = build(list);
  CanvasHit h = canvas_hit(g, CanvasAffine(), 50, 6);
  EXPECT_EQ(h.name, "t");
  EXPECT_EQ(h.link, 0);
  EXPECT_EQ(h.href, "https://example.org/docs");
  h = canvas_hit(g, CanvasAffine(), 10, 6);
  EXPECT_EQ(h.name, "t");
  EXPECT_EQ(h.link, -1);
  EXPECT_EQ(h.href, "");
  h = canvas_hit(g, CanvasAffine(), 90, 6);
  EXPECT_EQ(h.link, -1);
  const CanvasText *t = first_text(g);
  ASSERT_NE(t, nullptr);
  ASSERT_EQ(t->links.size(), 1u);
  EXPECT_EQ(t->link_tips[0], "https://example.org/docs"); // no tooltip: its href
  EXPECT_EQ(t->text, "read the docs now");
}

// ── 10. Sprites (CV1b, section 13.5) ────────────────────────────────────────────────────────────

TEST(CanvasSprites, EachLeafAndItsWarnings) {
  std::vector<std::string> warns;
  const CanvasShape s =
      shape("s",
            "kind=sprites\nsrc=sheet\nw=8\nh=8\nsheet=4,2\nclip=0,0,16,8\nframe=2\n"
            "sampling=nearest\nat=1,2 3,4 5,6\nframes=0 1\nangles=90\nscales=2\nalphas=0.5\n",
            &warns);
  ASSERT_TRUE(s.ok);
  EXPECT_TRUE(warns.empty()) << warns.front();
  EXPECT_EQ(s.at, (std::vector<double>{1, 2, 3, 4, 5, 6}));
  EXPECT_EQ(s.frames, (std::vector<double>{0, 1}));
  EXPECT_EQ(s.angles, std::vector<double>{90});
  EXPECT_EQ(s.cols, 4);
  EXPECT_EQ(s.rows, 2);
  EXPECT_TRUE(s.clip_given);
  EXPECT_EQ(s.frame, 2);
  EXPECT_TRUE(s.nearest);

  // On an image too; each that does not read warns once and keeps its default.
  warns.clear();
  const CanvasShape b = shape(
      "b", "kind=image\nsrc=sheet\nw=8\nh=8\nclip=0,0,0,8\nsheet=0,2\nframe=1.5\nsampling=smooth\n",
      &warns);
  EXPECT_TRUE(b.ok);
  for (const char *leaf : {"clip", "sheet", "frame", "sampling"})
    EXPECT_EQ(count_with(warns, std::string("': ") + leaf + " '"), 1u) << leaf;
  EXPECT_EQ(warns.size(), 4u);
  EXPECT_FALSE(b.clip_given);
  EXPECT_EQ(b.cols, 0);
  EXPECT_EQ(b.frame, 0);
  EXPECT_FALSE(b.nearest);

  // A list that is not numbers, or past 16384 instances, leaves the batch out.
  warns.clear();
  EXPECT_FALSE(shape("x", "kind=sprites\nat=1,2 three,4\n", &warns).ok);
  EXPECT_EQ(count_with(warns, "is not a list of numbers"), 1u);
  std::string over = "kind=sprites\nat=";
  for (int k = 0; k <= 16384; ++k)
    over += "1,2 ";
  warns.clear();
  EXPECT_FALSE(shape("o", over + "\n", &warns).ok);
  EXPECT_EQ(count_with(warns, "more than 16384 instances"), 1u);
  // No `at`: a batch of none, drawn as nothing, no warning (a program empties a batch so).
  warns.clear();
  const CanvasShape none = shape("n", "kind=sprites\nsrc=sheet\nw=8\nh=8\n", &warns);
  EXPECT_TRUE(none.ok);
  EXPECT_TRUE(warns.empty());
  EXPECT_TRUE(none.at.empty());
}

TEST(CanvasSprites, ASheetsCellAndAClipPickTheirPart) {
  // The 16 x 8 sheet's 4 x 2 cells are 4 x 4: frame 5 is the second of the second row.
  CanvasImage im;
  const float quad[8] = {0, 0, 10, 0, 10, 10, 0, 10};
  std::copy(quad, quad + 8, im.quad);
  im.fit = CanvasFit::Fill;
  im.cols = 4;
  im.rows = 2;
  for (const int frame : {5, 13, -3}) { // past the cells, and below 0, wraps
    im.frame = frame;
    const CanvasImage q = canvas_image_placed(im, 16, 8);
    EXPECT_FLOAT_EQ(q.uv[0], 0.25f) << frame;
    EXPECT_FLOAT_EQ(q.uv[1], 0.5f);
    EXPECT_FLOAT_EQ(q.uv[2], 0.5f);
    EXPECT_FLOAT_EQ(q.uv[7], 1.0f);
  }
  // A sheet within a clip: the right half's 2 x 2 cells, frame 3 its bottom right.
  im.clip_given = true;
  const float clip[4] = {8, 0, 8, 8};
  std::copy(clip, clip + 4, im.clip);
  im.cols = im.rows = 2;
  im.frame = 3;
  CanvasImage q = canvas_image_placed(im, 16, 8);
  EXPECT_FLOAT_EQ(q.uv[0], 0.75f);
  EXPECT_FLOAT_EQ(q.uv[1], 0.5f);
  EXPECT_FLOAT_EQ(q.uv[2], 1.0f);
  // Contain keeps the part's aspect, not the picture's: a 4 x 4 cell in a 20 x 10 quad is 10 x 10.
  im.fit = CanvasFit::Contain;
  const float wide[8] = {0, 0, 20, 0, 20, 10, 0, 10};
  std::copy(wide, wide + 8, im.quad);
  q = canvas_image_placed(im, 16, 8);
  EXPECT_FLOAT_EQ(q.quad[0], 5.0f);
  EXPECT_FLOAT_EQ(q.quad[2], 15.0f);
  // A clip off the picture draws nothing.
  im.clip[0] = 40;
  q = canvas_image_placed(im, 16, 8);
  EXPECT_FLOAT_EQ(q.quad[2], q.quad[0]);
  EXPECT_FLOAT_EQ(q.quad[5], q.quad[1]);

  // A batch's instance: its own frame's cell.
  CanvasSprites sp;
  sp.cols = 4;
  sp.rows = 2;
  sp.frames = {0, 7};
  float uv[8];
  ASSERT_TRUE(canvas_sprite_uv(sp, 1, 16, 8, uv));
  EXPECT_FLOAT_EQ(uv[0], 0.75f);
  EXPECT_FLOAT_EQ(uv[1], 0.5f);
  EXPECT_FALSE(canvas_sprite_uv(sp, 1, 0, 8, uv));
}

TEST(CanvasSprites, InstancesFromListsThatRepeatTheirLastEntry) {
  const CanvasGeometry g = build("s.kind=sprites\ns.src=sheet\ns.w=10\ns.h=4\ns.frame=6\n"
                                 "s.at=10,10 30,10 50,10\ns.scales=1 2\ns.alphas=0.5\n"
                                 "s.angles=0 90\ns.opacity=0.5\n");
  ASSERT_EQ(g.prims.size(), 1u);
  const auto &sp = std::get<CanvasSprites>(g.prims[0].what);
  ASSERT_EQ(sp.quads.size(), 24u);
  EXPECT_EQ(sp.frames, (std::vector<std::int32_t>{6, 6, 6})); // no frames: its frame
  EXPECT_EQ(sp.alphas, (std::vector<float>{0.25f, 0.25f, 0.25f}));
  // The first 10 x 4 about (10, 10); the second twice that, turned a quarter (8 x 20).
  EXPECT_FLOAT_EQ(sp.quads[0], 5.0f);
  EXPECT_FLOAT_EQ(sp.quads[1], 8.0f);
  const float *q1 = &sp.quads[8];
  EXPECT_NEAR(std::abs(q1[0] - q1[4]), 8.0, 1e-4);
  EXPECT_NEAR(std::abs(q1[1] - q1[5]), 20.0, 1e-4);
  EXPECT_EQ(g.vertices, 12u);
}

TEST(CanvasHit, ASpriteByItsIndexTheLastDrawnFirst) {
  const CanvasGeometry g = build("s.kind=sprites\ns.src=sheet\ns.w=10\ns.h=10\n"
                                 "s.at=10,10 30,10 34,10 10,30\ns.angles=0 0 0 45\n"
                                 "b.kind=sprites\nb.w=10\nb.h=10\nb.at=10,50 30,50\nb.hit=box\n");
  CanvasHit h = canvas_hit(g, CanvasAffine(), 10, 10);
  EXPECT_EQ(h.name, "s");
  EXPECT_EQ(h.index, 0);
  EXPECT_EQ(canvas_hit(g, CanvasAffine(), 31, 10).index, 2); // under 1 and 2: 2 drawn last
  EXPECT_EQ(canvas_hit(g, CanvasAffine(), 26, 10).index, 1);
  EXPECT_EQ(canvas_hit(g, CanvasAffine(), 50, 10).name, "");
  // A turned instance by its turned quad: a diamond misses its box's corner.
  EXPECT_EQ(canvas_hit(g, CanvasAffine(), 10, 30).index, 3);
  EXPECT_EQ(canvas_hit(g, CanvasAffine(), 6, 26).name, "");
  // `hit: box`: the batch's box, between its instances too, where no instance is named.
  h = canvas_hit(g, CanvasAffine(), 20, 50);
  EXPECT_EQ(h.name, "b");
  EXPECT_EQ(h.index, -1);
  EXPECT_EQ(canvas_hit(g, CanvasAffine(), 10, 50).index, 0);
}

// ── 11. Lists in the state tree (CV1b) ──────────────────────────────────────────────────────────

TEST(CanvasState, ListsReadAsAProgramWritesThem) {
  // A text's runs and a batch's instances written element by element, as state-set-tree writes
  // a list (the node's value its count), read as the same leaves written straight.
  const std::string list = "t.kind=text\nt.runs.0=plain \nt.runs.1.text=bold\nt.runs.1.style=bold\n"
                           "t.runs.2.text=go\nt.runs.2.href=https://example.org\n"
                           "s.kind=sprites\ns.at.0=1,2\ns.at.1=3\ns.at.2=4\ns.frames=5 6\n";
  cvc::app app;
  put_list(app, "c", list);
  put(app, "c.shapes.t.runs", "3");
  put(app, "c.shapes.s.at", "3");
  std::vector<std::string> warns;
  const std::vector<CanvasShape> got = read_canvas(app, "c", warns);
  EXPECT_TRUE(warns.empty()) << warns.front();
  const std::vector<CanvasShape> straight = shapes_of(list, warns);
  const CanvasShape *t = named(got, "t"), *s = named(got, "s");
  ASSERT_TRUE(t && s);
  ASSERT_EQ(t->runs.size(), 3u);
  EXPECT_EQ(t->runs[1].style, parse_text_style("bold"));
  EXPECT_EQ(t->runs[2].href, "https://example.org");
  EXPECT_EQ(t->runs, named(straight, "t")->runs);
  EXPECT_EQ(s->at, (std::vector<double>{1, 2, 3, 4}));
  EXPECT_EQ(s->at, named(straight, "s")->at);
  EXPECT_EQ(s->frames, (std::vector<double>{5, 6}));
  // A list ends at its first missing element, as one written straight does.
  put(app, "c.shapes.s.at.4", "9,9");
  EXPECT_EQ(named(read_canvas(app, "c", warns), "s")->at, (std::vector<double>{1, 2, 3, 4}));
}

// ── 12. The builder that keeps each shape's geometry (CV1b, section 13.4) ───────────────────────

TEST(CanvasBuilder, AShapeMovedByItsTransformAloneIsPlacedNotBuilt) {
  const std::string list = "a.kind=circle\na.r=10\na.cx=20\na.cy=20\na.stroke=#ffffff\na.width=2\n"
                           "b.kind=path\nb.d=M0 0 C10 20 30 20 40 0 Z\n"
                           "b.fill=linear-gradient(90deg, #000000, #ffffff)\n"
                           "t.kind=text\nt.text=label\n"
                           "s.kind=sprites\ns.src=sheet\ns.w=4\ns.h=4\ns.at=1,1 5,5\n";
  CanvasBuilder builder;
  std::vector<std::string> warns;
  const CanvasBuildOptions opt;
  const CanvasGeometry first = builder.build(shapes_of(list, warns), opt, warns);
  EXPECT_EQ(builder.stats().shapes_built, 4u);
  EXPECT_EQ(builder.stats().shapes_placed, 0u);
  EXPECT_EQ(builder.stats().vertices_built, first.vertices);
  EXPECT_GT(first.vertices, 0u);

  // The same list again: nothing built.
  builder.build(shapes_of(list, warns), opt, warns);
  EXPECT_EQ(builder.stats().shapes_built, 0u);
  EXPECT_EQ(builder.stats().vertices_built, 0u);
  EXPECT_EQ(builder.stats().shapes_placed, 4u);
  EXPECT_EQ(builder.stats().vertices_placed, first.vertices);

  // Moved and turned: placed, no vertex built, and what a full build of the moved list gives.
  const std::string moved =
      list + "a.translate=5,5\na.rotate=30\nb.translate=-3,7\nt.rotate=90\ns.rotate=45\n";
  const CanvasGeometry placed = builder.build(shapes_of(moved, warns), opt, warns);
  EXPECT_EQ(builder.stats().shapes_built, 0u);
  EXPECT_EQ(builder.stats().vertices_built, 0u);
  EXPECT_EQ(builder.stats().shapes_placed, 4u);
  const CanvasGeometry full = build_canvas(shapes_of(moved, warns), opt, warns);
  ASSERT_EQ(placed.prims.size(), full.prims.size());
  EXPECT_EQ(placed.vertices, full.vertices);
  for (std::size_t p = 0; p < full.prims.size(); ++p) {
    SCOPED_TRACE(p);
    ASSERT_EQ(placed.prims[p].what.index(), full.prims[p].what.index());
    if (const auto *f = std::get_if<CanvasFill>(&full.prims[p].what)) {
      const auto &k = std::get<CanvasFill>(placed.prims[p].what);
      ASSERT_EQ(k.xy.size(), f->xy.size());
      for (std::size_t v = 0; v < f->xy.size(); ++v)
        EXPECT_NEAR(k.xy[v], f->xy[v], 1e-4);
      EXPECT_EQ(k.rgba, f->rgba);
      for (int c = 0; c < 3; ++c)
        EXPECT_NEAR(k.gt[c], f->gt[c], 1e-9);
    } else if (const auto *t = std::get_if<CanvasText>(&full.prims[p].what)) {
      EXPECT_FLOAT_EQ(std::get<CanvasText>(placed.prims[p].what).angle, t->angle);
    } else if (const auto *sp = std::get_if<CanvasSprites>(&full.prims[p].what)) {
      EXPECT_EQ(std::get<CanvasSprites>(placed.prims[p].what).quads, sp->quads);
    }
  }
  // Hit tests follow the placed geometry.
  EXPECT_EQ(hit_name(placed, 18, 49), hit_name(full, 18, 49));

  // Scaled by up to 2: still placed. Past 2, flattened again; a leaf of its drawing changed, or
  // its opacity: built again. The rest placed.
  builder.build(shapes_of(list + "a.scale=1.9\n", warns), opt, warns);
  EXPECT_EQ(builder.stats().shapes_built, 0u);
  builder.build(shapes_of(list + "a.scale=4.5\nb.fill=#ff0000\nt.opacity=0.5\n", warns), opt,
                warns);
  EXPECT_EQ(builder.stats().shapes_built, 3u);
  EXPECT_EQ(builder.stats().shapes_placed, 1u);
  // A sprites batch moved by one write to `at`: its quads made again, nothing else.
  builder.build(shapes_of(list, warns), opt, warns);
  builder.build(shapes_of(list + "s.at=2,2 6,6\n", warns), opt, warns);
  EXPECT_EQ(builder.stats().shapes_built, 1u);
  EXPECT_EQ(builder.stats().vertices_built, 8u);
  // What every drawing was made with changed (the text size): all built again.
  CanvasBuildOptions bigger = opt;
  bigger.text_size = 20.0f;
  builder.build(shapes_of(list, warns), bigger, warns);
  EXPECT_EQ(builder.stats().shapes_built, 4u);
  EXPECT_TRUE(warns.empty()) << warns.front();
}

TEST(CanvasBuilder, ItKeepsWhatTheListHasNow) {
  // A shape gone from the list is not kept; one that comes back is built again.
  CanvasBuilder builder;
  std::vector<std::string> warns;
  const CanvasBuildOptions opt;
  const std::string a = "a.kind=rect\na.w=4\na.h=4\n", b = "b.kind=circle\nb.r=3\n";
  builder.build(shapes_of(a + b, warns), opt, warns);
  builder.build(shapes_of(a, warns), opt, warns);
  EXPECT_EQ(builder.stats().shapes_placed, 1u);
  builder.build(shapes_of(a + b, warns), opt, warns);
  EXPECT_EQ(builder.stats().shapes_built, 1u);
  EXPECT_EQ(builder.stats().shapes_placed, 1u);
  builder.clear();
  builder.build(shapes_of(a + b, warns), opt, warns);
  EXPECT_EQ(builder.stats().shapes_built, 2u);
}

TEST(CanvasTwoApps, EachBuildsItsOwnListWithItsOwnBuilder) {
  // Two apps, each moving its own batch a frame at a time and building it with its own builder on
  // its own thread: each builder keeps its own shapes, and each frame is what a full build gives.
  std::atomic<int> bad{0};
  const auto run = [&](const std::string &src) {
    cvc::app app;
    put_list(app, "game",
             "s.kind=sprites\ns.w=4\ns.h=4\ns.src=" + src +
                 "\ns.at=1,1 9,9\nh.kind=rect\nh.w=60\nh.h=4\nh.r=2\n");
    CanvasBuilder builder;
    for (int frame = 0; frame < 40; ++frame) {
      put(app, "game.shapes.s.at", std::to_string(frame) + ",1 9,9");
      std::vector<std::string> w;
      const CanvasGeometry g = builder.build(read_canvas(app, "game", w), CanvasBuildOptions(), w);
      const CanvasGeometry full =
          build_canvas(read_canvas(app, "game", w), CanvasBuildOptions(), w);
      if (frame > 0 && (builder.stats().shapes_built != 1 || builder.stats().shapes_placed != 1))
        ++bad;
      if (g.vertices != full.vertices || g.prims.size() != full.prims.size() || !w.empty())
        ++bad;
      for (const CanvasPrim &p : g.prims)
        if (const auto *sp = std::get_if<CanvasSprites>(&p.what))
          if (sp->image != src || sp->quads[0] != static_cast<float>(frame) - 2.0f)
            ++bad;
    }
  };
  std::thread first(run, "red"), second(run, "blue");
  first.join();
  second.join();
  EXPECT_EQ(bad.load(), 0);
}

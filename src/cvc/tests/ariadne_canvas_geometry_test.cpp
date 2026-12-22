// The canvas's geometry layer (docs/roadmap/ARIADNE_CANVAS.md, CV1): the path grammar,
// transforms and the view, the fill rules, hit testing, the caps, the raster goldens, bounded
// work, and two apps reading their own lists on two threads. GL-free.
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
#include <cvc/core/app.h>
#include <cvc/image/image.h>
#include <cvc/image/image_decode.h>
#include <cvc/image/image_encode.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <fstream>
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
  const std::vector<std::uint8_t> checker = canvas_cases::canvas_checker();
  const CanvasImageLookup lookup = [&](const std::string &name, int &w, int &h,
                                       const std::uint8_t *&px) {
    if (name != "checker")
      return false;
    w = h = 8;
    px = checker.data();
    return true;
  };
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

TEST(CanvasHit, ATextByItsMeasuredBox) {
  // 5 characters at 10 px: 30 x 12 by the default measure.
  const std::string text = "t.kind=text\nt.x=20\nt.y=20\nt.text=Hello\nt.size=10\n";
  const CanvasGeometry g = build(text);
  EXPECT_EQ(hit_name(g, 21, 21), "t");
  EXPECT_EQ(hit_name(g, 49, 31), "t");
  EXPECT_EQ(hit_name(g, 51, 21), "");
  const CanvasGeometry mid = build(text + "t.anchor=middle\nt.baseline=middle\n");
  EXPECT_EQ(hit_name(mid, 6, 15), "t");
  EXPECT_EQ(hit_name(mid, 36, 20), "");
  CanvasBuildOptions opt;
  opt.measure = [](const std::string &, float) { return std::array<float, 2>{100.0f, 10.0f}; };
  EXPECT_EQ(hit_name(g, 110, 25, CanvasAffine(), opt), "t");
  EXPECT_EQ(hit_name(g, 110, 31, CanvasAffine(), opt), "");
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

TEST(CanvasCaps, PastSixtyFourPicturesTheRestIsLeftOut) {
  std::string list;
  for (int k = 0; k <= 64; ++k) {
    char n[8];
    std::snprintf(n, sizeof n, "i%02d", k);
    list += std::string(n) + ".kind=image\n" + n + ".w=4\n" + n + ".h=4\n" + n + ".src=checker\n";
  }
  std::vector<std::string> warns;
  const CanvasGeometry g = build(list, &warns);
  EXPECT_TRUE(g.geo[index_of(g, "i63")].drawn);
  EXPECT_FALSE(g.geo[index_of(g, "i64")].drawn);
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

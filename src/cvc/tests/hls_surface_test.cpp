/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::hls_surface (cvc/volume/hls_surface.h, docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §2.4
// V4): T1 the legacy HLevelSet's own volumes (tools/volrover-goldens for the points method,
// tools/texmol-goldens for the atoms method), T3 known shapes, T5 bad input, T6 independent calls
// and apps, T7 resumable, T8 the parameter table.

#include "resumable_harness.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry.h>
#include <cvc/mol/molecule.h>
#include <cvc/state/state.h>
#include <cvc/volume/hls_surface.h>
#include <cvc/volume/hls_surface_params.h>
#include <fstream>
#include <gtest/gtest.h>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace mol = cvc::mol;

namespace {

const std::string kRepo = CVC_REPO_DIR;
const std::string kInputs = kRepo + "/tools/volrover-goldens/inputs/";
const std::string kPointsGoldens = kRepo + "/src/cvc/tests/data/volrover-goldens/hls/";
const std::string kTexMolGoldens = kRepo + "/src/cvc/tests/data/texmol-goldens/";
const std::string k1grl = kRepo + "/examples/data/molecules/1grl.pdb";

using points_t = std::vector<std::array<double, 3>>;

points_t read_points(const std::string &path) {
  points_t out;
  std::ifstream in(path);
  for (double x, y, z; in >> x >> y >> z;)
    out.push_back({x, y, z});
  return out;
}

std::string read_text(const std::string &path) {
  std::ifstream in(path);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// The value after "key": in a small JSON text (a number, a string, or a list of numbers).
std::string json_raw(const std::string &text, const char *key) {
  const std::size_t at = text.find(std::string("\"") + key + "\"");
  if (at == std::string::npos)
    return {};
  std::size_t a = text.find(':', at) + 1;
  while (a < text.size() && (text[a] == ' ' || text[a] == '\n' || text[a] == '\r'))
    ++a;
  if (text[a] == '"')
    return text.substr(a + 1, text.find('"', a + 1) - a - 1);
  if (text[a] == '[')
    return text.substr(a + 1, text.find(']', a) - a - 1);
  return text.substr(a, text.find_first_of(",}\n", a) - a);
}

std::vector<double> numbers(const std::string &list) {
  std::vector<double> out;
  std::string s = list;
  std::replace(s.begin(), s.end(), ',', ' ');
  std::istringstream in(s);
  for (double v; in >> v;)
    out.push_back(v);
  return out;
}

// A case of tools/volrover-goldens/inputs/hls/<case>.json, as the legacy ran it.
struct points_case {
  points_t points;
  cvc::hls_surface_params params;
};

points_case read_points_case(const std::string &name) {
  const std::string text = read_text(kInputs + "hls/" + name + ".json");
  points_case c;
  c.points = read_points(kInputs + json_raw(text, "input"));
  cvc::hls_surface_params &p = c.params;
  p.scheme = json_raw(text, "scheme") == "multi_domain" ? cvc::hls_scheme::multi_domain
                                                        : cvc::hls_scheme::dialog;
  p.iterations = std::stoi(json_raw(text, "iterations"));
  p.edge_length = std::stod(json_raw(text, "edge_length"));
  if (p.scheme == cvc::hls_scheme::dialog) {
    p.max_dim = std::stoi(json_raw(text, "max_dim"));
  } else {
    p.box = numbers(json_raw(text, "box"));
    for (double d : numbers(json_raw(text, "dims")))
      p.dims.push_back(int(d));
  }
  p.volrover_quirks = true; // the legacy's prefilter bounds: it has no others
  return c;
}

// A hls_driver.cpp .grid.txt: dims, the box's min and max, and (multi_domain) the isovalue.
struct legacy_grid {
  int dims[3] = {0, 0, 0};
  float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
  bool has_isovalue = false;
  float isovalue = 0;
};

legacy_grid read_grid(const std::string &path) {
  legacy_grid g;
  std::ifstream in(path);
  in >> g.dims[0] >> g.dims[1] >> g.dims[2] >> g.lo[0] >> g.lo[1] >> g.lo[2] >> g.hi[0] >>
      g.hi[1] >> g.hi[2];
  EXPECT_TRUE(in) << path;
  g.has_isovalue = bool(in >> g.isovalue);
  return g;
}

std::vector<float> read_f32(const std::string &path, std::size_t n) {
  std::vector<float> v(n);
  std::ifstream in(path, std::ios::binary);
  in.read(reinterpret_cast<char *>(v.data()), std::streamsize(n * sizeof(float)));
  EXPECT_TRUE(in) << path;
  return v;
}

const float *values(const cvc::volume &v) { return reinterpret_cast<const float *>(*v); }
std::size_t voxels_of(const cvc::volume &v) { return v.XDim() * v.YDim() * v.ZDim(); }

bool same_result(const cvc::hls_surface_result &a, const cvc::hls_surface_result &b) {
  const std::size_t n = voxels_of(a.field);
  return a.field.voxel_dimensions() == b.field.voxel_dimensions() &&
         a.field.boundingBox() == b.field.boundingBox() && n == voxels_of(b.field) &&
         std::memcmp(values(a.field), values(b.field), n * sizeof(float)) == 0 &&
         a.isovalue == b.isovalue && a.source == b.source && a.inputs == b.inputs &&
         a.iterations == b.iterations && a.offset == b.offset && a.min_value == b.min_value &&
         a.max_value == b.max_value && a.band == b.band && a.time == b.time;
}

// Whether a golden's .json says it was made where this test was built (make_goldens.py's
// "platform": the OS first): MSVC on Windows, GCC on Linux. There the atoms method's libm is
// TexMol's, so its field is TexMol's bit for bit. Elsewhere (another libm, wasm's musl) exp, log
// and pow may round a last bit differently, which the flow carries on.
bool golden_made_here(const std::string &json) {
  const std::string platform = json_raw(read_text(json), "platform");
#if defined(_MSC_VER)
  return platform.rfind("Windows", 0) == 0;
#elif defined(__linux__) && defined(__GNUC__) && !defined(__clang__) && !defined(__EMSCRIPTEN__)
  return platform.rfind("Linux", 0) == 0;
#else
  (void)platform;
  return false;
#endif
}

// The A/B's tolerance across libms, for the atoms method's exp, log and pow. The points method
// calls none that rounds: a powf in its prefilter (the legacy's pow(d, 2), which MSVC and GCC at
// -O0 call and which put the sphere 1.8e-5 off) is the square, as optimizing GCC and Clang compile
// it, so its field is the legacy's bit for bit on every platform.
constexpr double kAcrossLibms = 1e-4;

// How a result's volume differs from a legacy golden: points not bit for bit, and points off by
// more than `tolerance`.
struct field_parity {
  std::size_t inexact = 0, off = 0;
  double worst = 0;
};

field_parity compare_field(const cvc::volume &got, const legacy_grid &g, const std::string &f32,
                           double tolerance) {
  field_parity q;
  EXPECT_EQ(got.XDim(), std::uint64_t(g.dims[0]));
  EXPECT_EQ(got.YDim(), std::uint64_t(g.dims[1]));
  EXPECT_EQ(got.ZDim(), std::uint64_t(g.dims[2]));
  const auto &b = got.boundingBox();
  EXPECT_EQ(float(b.minx), g.lo[0]);
  EXPECT_EQ(float(b.miny), g.lo[1]);
  EXPECT_EQ(float(b.minz), g.lo[2]);
  EXPECT_EQ(float(b.maxx), g.hi[0]);
  EXPECT_EQ(float(b.maxy), g.hi[1]);
  EXPECT_EQ(float(b.maxz), g.hi[2]);
  const std::size_t n = std::size_t(g.dims[0]) * std::size_t(g.dims[1]) * std::size_t(g.dims[2]);
  if (voxels_of(got) != n)
    return q;
  const std::vector<float> want = read_f32(f32, n);
  const float *have = values(got);
  for (std::size_t i = 0; i < n; ++i) {
    if (have[i] == want[i])
      continue;
    ++q.inexact;
    const double d = std::fabs(double(have[i]) - double(want[i]));
    q.worst = std::max(q.worst, d);
    q.off += d > tolerance;
  }
  return q;
}

// 1GRL as TexMol's parser read it (blur_test.cpp's texmol_1grl): TexMol's radius for an atom its
// table lacks is the atom's occupancy, 1.00 for every atom in 1GRL.
mol::molecule texmol_1grl(cvc::app &app) {
  mol::molecule_read_params p;
  p.unknown_radius = 1.0;
  return mol::read_molecule(app, k1grl, p);
}

// A jittered Fibonacci sample of a sphere.
points_t sphere(std::array<double, 3> c, double r, int n, unsigned seed) {
  points_t out;
  unsigned s = seed;
  auto rnd = [&s] {
    s = 1664525u * s + 1013904223u;
    return double(s) / 4294967296.0;
  };
  const double golden = 3.14159265358979323846 * (3.0 - std::sqrt(5.0));
  for (int i = 0; i < n; ++i) {
    const double z = 1.0 - 2.0 * (i + 0.5) / n, w = std::sqrt(std::max(0.0, 1.0 - z * z));
    const double ph = i * golden, j = 0.01 * (2 * rnd() - 1);
    out.push_back(
        {c[0] + r * (w * std::cos(ph) + j), c[1] + r * (w * std::sin(ph) - j), c[2] + r * (z + j)});
  }
  return out;
}

// Where the field crosses `level` going out along +x from the grid point nearest `c` (linear
// between the two grid points around it), or NaN.
double crossing_along_x(const cvc::volume &v, std::array<double, 3> c, double level) {
  const double dx = v.XSpan();
  const auto &b = v.boundingBox();
  const std::uint64_t j = std::uint64_t(std::lround((c[1] - b.miny) / v.YSpan()));
  const std::uint64_t k = std::uint64_t(std::lround((c[2] - b.minz) / v.ZSpan()));
  std::uint64_t i = std::uint64_t(std::lround((c[0] - b.minx) / dx));
  double prev = v(i, j, k);
  for (++i; i < v.XDim(); ++i) {
    const double cur = v(i, j, k);
    if ((prev - level) * (cur - level) <= 0 && prev != cur)
      return b.minx + dx * (double(i) - 1.0 + (level - prev) / (cur - prev)) - c[0];
    prev = cur;
  }
  return std::nan("");
}

std::vector<cvc::hls_atom> cluster(int n, unsigned seed) {
  std::vector<cvc::hls_atom> out;
  unsigned s = seed;
  auto rnd = [&s] {
    s = 1664525u * s + 1013904223u;
    return double(s) / 4294967296.0;
  };
  for (int i = 0; i < n; ++i)
    out.push_back({6 * rnd() - 3, 6 * rnd() - 3, 6 * rnd() - 3, 1.2 + 0.6 * rnd()});
  return out;
}

} // namespace

// ---- T1: the legacy HLevelSet's own volumes ---------------------------------------------------

TEST(HlsSurfaceLegacy, ThePointsMethodIsVolumeRovers) {
  // volrover's HLevelSet_Recon2.cpp (tools/volrover-goldens, hls_driver.cpp), with the legacy's
  // prefilter bounds (volrover_quirks). The arithmetic is the legacy's, in float, as CI's GCC
  // builds it (the goldens' platform): bit for bit everywhere (kAcrossLibms says why).
  if (!std::ifstream(kPointsGoldens + "sphere.f32"))
    GTEST_SKIP() << "goldens not found in " << kPointsGoldens;
  for (const char *name : {"sphere", "ellipsoid", "1grl", "torus_md"}) {
    SCOPED_TRACE(name);
    cvc::app app;
    const points_case c = read_points_case(name);
    ASSERT_FALSE(c.points.empty());
    const cvc::hls_surface_result r = cvc::hls_surface(app, c.points, c.params);
    const std::string base = kPointsGoldens + name;
    const legacy_grid g = read_grid(base + ".grid.txt");
    const field_parity q = compare_field(r.field, g, base + ".f32", kAcrossLibms);
    std::printf("  %s: %zu of %zu points not bit for bit the legacy's (worst %g)\n", name,
                q.inexact, voxels_of(r.field), q.worst);
    EXPECT_EQ(q.off, 0u);
    EXPECT_EQ(q.inexact, 0u);
    if (g.has_isovalue) // multi_domain returns its isovalue
      EXPECT_NEAR(r.isovalue, g.isovalue, kAcrossLibms);
    EXPECT_EQ(r.source, cvc::hls_source::points);
    EXPECT_EQ(r.inputs, c.points.size());
    EXPECT_EQ(r.iterations, c.params.iterations);
  }
}

TEST(HlsSurfaceLegacy, TheAtomsAreTexMols) {
  // HLevelSet reads a molecule's atoms as GOABlur does: FlattenGOA's order, van der Waals radii
  // (blur/1grl.atoms.txt; texmol-goldens' make_goldens.py checks the two are the same).
  cvc::app app;
  const std::vector<cvc::hls_atom> atoms = cvc::hls_atoms(texmol_1grl(app));
  std::ifstream in(kTexMolGoldens + "blur/1grl.atoms.txt");
  if (!in)
    GTEST_SKIP() << "goldens not found in " << kTexMolGoldens;
  std::size_t i = 0;
  for (float x, y, z, r; in >> x >> y >> z >> r; ++i) {
    ASSERT_LT(i, atoms.size());
    EXPECT_EQ(float(atoms[i].x), x) << i;
    EXPECT_EQ(float(atoms[i].y), y) << i;
    EXPECT_EQ(float(atoms[i].z), z) << i;
    EXPECT_EQ(float(atoms[i].radius), r) << i;
  }
  EXPECT_EQ(i, atoms.size());
}

TEST(HlsSurfaceLegacy, TheAtomsMethodIsTexMols) {
  // TexMol's HLevelSet_SES.cpp on 1GRL (tools/texmol-goldens, hls_driver.cpp), with TexMol's
  // iterations and weight (MainWindow.cpp:1969). Bit for bit where the golden was made
  // (golden_made_here); another libm's expf may round a last bit differently (wasm's does not).
  const std::string base = kTexMolGoldens + "hls/1grl_hls48";
  if (!std::ifstream(base + ".f32"))
    GTEST_SKIP() << "goldens not found in " << kTexMolGoldens;
  cvc::app app;
  cvc::hls_surface_params p;
  p.dim = 48;
  p.iterations = 2;
  p.weight = 1e-5;
  const mol::molecule m = texmol_1grl(app);
  const cvc::hls_surface_result r = cvc::hls_surface(app, m, p);
  const field_parity q =
      compare_field(r.field, read_grid(base + ".grid.txt"), base + ".f32", kAcrossLibms);
  std::printf("  1grl_hls48: %zu of %zu points not bit for bit TexMol's (worst %g)\n", q.inexact,
              voxels_of(r.field), q.worst);
  EXPECT_EQ(q.off, 0u);
  if (golden_made_here(base + ".json"))
    EXPECT_EQ(q.inexact, 0u);
  EXPECT_EQ(r.source, cvc::hls_source::atoms);
  EXPECT_EQ(r.inputs, m.atoms.size());
  EXPECT_DOUBLE_EQ(r.isovalue, -1.4);
}

// ---- T3: known shapes -------------------------------------------------------------------------

TEST(HlsSurface, ASphereOfPoints) {
  // The surface through points on a sphere of radius 6 is near that sphere, and the function is
  // smaller inside it than outside.
  cvc::app app;
  const std::array<double, 3> c{1.0, 2.0, 3.0};
  cvc::hls_surface_params p;
  p.max_dim = 40;
  p.edge_length = 0.75;
  p.iterations = 1;
  const cvc::hls_surface_result r = cvc::hls_surface(app, sphere(c, 6.0, 800, 3), p);
  const cvc::volume &v = r.field;
  ASSERT_EQ(v.XDim(), 40u);
  EXPECT_GT(r.isovalue, 0.0);
  EXPECT_LT(r.isovalue, 1.0);
  const double at = crossing_along_x(v, c, r.isovalue);
  std::printf("  sphere of points: radius 6, the surface crosses +x at %.3f (dx %.3f)\n", at,
              v.XSpan());
  EXPECT_NEAR(at, 6.0, 1.5 * v.XSpan());
  EXPECT_LT(v(0, 0, 0), 1.0 + 1e-6);
  EXPECT_GE(v(0, 0, 0), r.isovalue);
}

TEST(HlsSurface, OneAtom) {
  // One atom's surface is its sphere: TexMol's function is near the signed distance to the
  // probe-grown sphere (radius + 1.4), so the -1.4 level is near the atom's radius.
  cvc::app app;
  cvc::hls_surface_params p;
  p.dim = 40;
  p.iterations = 2;
  const cvc::hls_surface_result r =
      cvc::hls_surface(app, std::vector<cvc::hls_atom>{{0, 0, 0, 1.7}}, p);
  const double at = crossing_along_x(r.field, {0, 0, 0}, r.isovalue);
  std::printf("  one atom: radius 1.7, the surface crosses +x at %.3f (dx %.3f)\n", at,
              r.field.XSpan());
  EXPECT_NEAR(at, 1.7, 2.0 * r.field.XSpan());
  EXPECT_DOUBLE_EQ(r.offset, 1.4);
}

TEST(HlsSurface, AGeometryAndAMoleculeAreTheirPointsAndAtoms) {
  cvc::app app;
  const points_t pts = sphere({0, 0, 0}, 5.0, 500, 9);
  cvc::geometry g(app);
  for (const auto &q : pts)
    g.points().push_back({q[0], q[1], q[2]});
  cvc::hls_surface_params p;
  p.max_dim = 24;
  p.edge_length = 0.8;
  EXPECT_TRUE(same_result(cvc::hls_surface(app, g, p), cvc::hls_surface(app, pts, p)));

  const mol::molecule m = texmol_1grl(app);
  cvc::hls_surface_params a;
  a.dim = 16;
  a.iterations = 1;
  EXPECT_TRUE(
      same_result(cvc::hls_surface(app, m, a), cvc::hls_surface(app, cvc::hls_atoms(m), a)));
}

// ---- T5: bad input ----------------------------------------------------------------------------

namespace {
template <class F> std::string error_of(F &&f) {
  try {
    f();
  } catch (const cvc::hls_surface_error &e) {
    return e.what();
  }
  return "(no hls_surface_error)";
}
} // namespace

TEST(HlsSurface, BadInputThrowsWithAUsefulMessage) {
  cvc::app app;
  const auto has = [](const std::string &msg, const char *what) {
    return msg.find(what) != std::string::npos;
  };
  EXPECT_TRUE(has(error_of([&] { cvc::hls_surface(app, points_t{}); }), "no points"));
  EXPECT_TRUE(has(error_of([&] {
                    cvc::hls_surface(app, points_t{{0, 0, 0}, {1, 1, std::nan("")}, {2, 0, 1}});
                  }),
                  "not a finite float"));
  EXPECT_TRUE(
      has(error_of([&] { cvc::hls_surface(app, points_t(5, {1, 2, 3})); }), "all at one place"));
  // The skeleton's torus is too flat for the dialog's padding: the legacy's box was negative.
  const points_t torus = read_points(kInputs + "skeleton/torus.pts");
  if (!torus.empty()) {
    cvc::hls_surface_params p;
    p.edge_length = 0.5;
    p.max_dim = 48;
    const std::string msg = error_of([&] { cvc::hls_surface(app, torus, p); });
    EXPECT_TRUE(has(msg, "too little for the grid's padding")) << msg;
  }
  cvc::hls_surface_params md;
  md.scheme = cvc::hls_scheme::multi_domain;
  EXPECT_TRUE(
      has(error_of([&] { cvc::hls_surface(app, sphere({0, 0, 0}, 3, 100, 1), md); }), "box"));
  cvc::hls_surface_params neg;
  neg.iterations = -1;
  EXPECT_TRUE(has(error_of([&] { cvc::hls_surface(app, sphere({0, 0, 0}, 3, 100, 1), neg); }),
                  "iterations"));
  EXPECT_TRUE(
      has(error_of([&] { cvc::hls_surface(app, std::vector<cvc::hls_atom>{}); }), "no atoms"));
  EXPECT_TRUE(has(error_of([&] {
                    cvc::hls_surface(app, std::vector<cvc::hls_atom>{{0, 0, 0, 1}, {1, 0, 0, -1}});
                  }),
                  "negative"));
  EXPECT_TRUE(has(error_of([&] {
                    cvc::hls_surface(app, std::vector<cvc::hls_atom>{{0, 0, 0, 0}, {1, 0, 0, 0}});
                  }),
                  "radius is 0"));
}

// ---- T6: independent calls and apps -----------------------------------------------------------

TEST(HlsSurface, CallsAndAppsAreIndependent) {
  // No state outside the stepper (the legacy's file-scope statics are its members): two apps'
  // steppers, interleaved a unit at a time and on two threads at once, give what each gives alone.
  const points_t pts = sphere({0, 0, 0}, 4.0, 300, 5);
  const std::vector<cvc::hls_atom> atoms = cluster(12, 7);
  cvc::hls_surface_params pp;
  pp.max_dim = 24;
  pp.edge_length = 0.8;
  cvc::hls_surface_params pa;
  pa.dim = 20;
  pa.iterations = 2;
  cvc::app a, b;
  const cvc::hls_surface_result ra = cvc::hls_surface(a, pts, pp);
  const cvc::hls_surface_result rb = cvc::hls_surface(b, atoms, pa);

  cvc::hls_surface_stepper sa(a, pts, pp), sb(b, atoms, pa);
  bool da = false, db = false;
  while (!da || !db) {
    if (!da)
      da = sa.step(1);
    if (!db)
      db = sb.step(1);
  }
  EXPECT_TRUE(same_result(sa.take(), ra));
  EXPECT_TRUE(same_result(sb.take(), rb));

  cvc::hls_surface_result ta = ra, tb = rb;
  std::thread t1([&] { ta = cvc::hls_surface(a, pts, pp); });
  std::thread t2([&] { tb = cvc::hls_surface(b, atoms, pa); });
  t1.join();
  t2.join();
  EXPECT_TRUE(same_result(ta, ra));
  EXPECT_TRUE(same_result(tb, rb));
}

// ---- T7: resumable ----------------------------------------------------------------------------

TEST(HlsSurface, ThePointsStepperIsResumable) {
  cvc::app app;
  const points_t pts = sphere({0.5, 0, -0.5}, 4.0, 300, 11);
  cvc::hls_surface_params p;
  p.max_dim = 24;
  p.edge_length = 0.8;
  p.iterations = 2;
  cvc::test::t7_subject<cvc::hls_surface_stepper, cvc::hls_surface_result> s;
  s.name = "hls_surface points 24";
  s.make = [&] { return std::make_unique<cvc::hls_surface_stepper>(app, pts, p); };
  s.take = [](cvc::hls_surface_stepper &st) { return st.take(); };
  s.equal = same_result;
  s.blocking = [&] { return cvc::hls_surface(app, pts, p); };
  const cvc::test::t7_report r = cvc::test::run_t7(s);
  for (const char *phase : {"checking", "distance", "sweeping", "sign", "shell distance",
                            "prefilter", "flow", "reinitialising", "output"})
    EXPECT_NE(std::find(r.phases.begin(), r.phases.end(), phase), r.phases.end()) << phase;
  EXPECT_LT(r.slowest_step_ms, 1000.0);
}

TEST(HlsSurface, TheAtomsStepperIsResumable) {
  cvc::app app;
  const std::vector<cvc::hls_atom> atoms = cluster(15, 13);
  cvc::hls_surface_params p;
  p.dim = 24;
  p.iterations = 2;
  cvc::test::t7_subject<cvc::hls_surface_stepper, cvc::hls_surface_result> s;
  s.name = "hls_surface atoms 24";
  s.make = [&] { return std::make_unique<cvc::hls_surface_stepper>(app, atoms, p); };
  s.take = [](cvc::hls_surface_stepper &st) { return st.take(); };
  s.equal = same_result;
  s.blocking = [&] { return cvc::hls_surface(app, atoms, p); };
  const cvc::test::t7_report r = cvc::test::run_t7(s);
  for (const char *phase :
       {"checking", "gaussians", "initial", "coefficients", "reinitialising", "flow", "output"})
    EXPECT_NE(std::find(r.phases.begin(), r.phases.end(), phase), r.phases.end()) << phase;
  EXPECT_LT(r.slowest_step_ms, 1000.0);
}

TEST(HlsSurface, ACancelledJobGivesNothing) {
  cvc::app app;
  cvc::hls_surface_params p;
  p.max_dim = 32;
  auto job = cvc::hls_surface_job(app, sphere({0, 0, 0}, 4.0, 300, 2), p);
  job->step(100);
  EXPECT_FALSE(job->done());
  job->cancel();
  EXPECT_TRUE(job->step(100));
  EXPECT_TRUE(job->cancelled());
  EXPECT_FALSE(job->has_result());
  auto failed = cvc::hls_surface_job(app, points_t{});
  EXPECT_TRUE(failed->step(0));
  EXPECT_TRUE(failed->failed());
  EXPECT_THROW((void)failed->result(), cvc::hls_surface_error);
}

// ---- T8: the parameter table ------------------------------------------------------------------

TEST(HlsSurface, ParameterTable) {
  cvc::app a;
  const cvc::hls_surface_params d; // VolumeRover2's dialog, TexMol's weight
  EXPECT_EQ(d.iterations, 1);
  EXPECT_EQ(d.edge_length, 1.0);
  EXPECT_EQ(d.max_dim, 100);
  EXPECT_EQ(d.scheme, cvc::hls_scheme::dialog);
  EXPECT_FALSE(d.volrover_quirks);
  EXPECT_EQ(d.dim, 64);
  EXPECT_EQ(d.weight, 1e-5);
  EXPECT_TRUE(cvc::params_validate(d).empty());

  cvc::hls_surface_params p;
  p.iterations = 3;
  p.scheme = cvc::hls_scheme::multi_domain;
  p.box = {-1, -2, -3, 1, 2, 3};
  p.dims = {20, 30, 40};
  p.volrover_quirks = true;
  EXPECT_TRUE(cvc::params_validate(p).empty());
  cvc::state &node = a.root()("doc.hls");
  cvc::params_to_state(p, node);
  EXPECT_EQ(node("scheme").value(), "multi_domain");
  EXPECT_EQ(node("scheme").property("choices"), "dialog,multi_domain");
  const auto back = cvc::params_from_state<cvc::hls_surface_params>(node);
  ASSERT_TRUE(back.ok()) << back.message();
  EXPECT_EQ(back.value.iterations, 3);
  EXPECT_EQ(back.value.scheme, cvc::hls_scheme::multi_domain);
  EXPECT_EQ(back.value.box, p.box);
  EXPECT_EQ(back.value.dims, p.dims);
  EXPECT_TRUE(back.value.volrover_quirks);

  p.box = {1, 0, 0, 0, 1, 1}; // a minimum above its maximum
  EXPECT_FALSE(cvc::params_validate(p).empty());
  p.box = {0, 0, 0, 1, 1, 1};
  p.dims = {4, 30, 40}; // under 8
  EXPECT_FALSE(cvc::params_validate(p).empty());
  p.dims.clear();
  EXPECT_FALSE(cvc::params_validate(p).empty());
}

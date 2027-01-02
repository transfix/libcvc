/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol::pockets, a molecule's pockets by morphological closing (cvc/mol/pockets.h; TexMol
// roadmap T2):
//   - the closing of a ball is that ball: one atom has no pockets, so the mesh is empty and the
//     volume 0 -- the check the legacy chain fails;
//   - a cleft between two atoms is a pocket: its volume is positive, and grows with the closing's
//     radius until the cleft is bridged;
//   - TexMol's own chain (texmol_quirks) finds nothing on that ball either, for its own reason:
//     its field asks for clearance from the molecule AND distance + 1.5 Å of depth inside the
//     dilation's edge, which no point outside a convex surface has (cvc/mol/pockets.h);
//   - that field holds whole Ångströms: TexMol's minimum of the two took ints;
//   - the shell is the dilation's edge, and `clipped` says when it reached the grid's faces;
//   - T7: budgets 97, 4096 and 0 give the same pockets; progress is monotone; cancel; the job;
//   - bad parameters, a surface with no triangles, a distance no point of the grid reaches;
//   - T6: two apps' pockets at once on two threads;
//   - a build with no distance fields or no isosurfacer (the port tests' wasm lanes) says so.

#include <array>
#include <chrono>
#include <cmath>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/data.h>
#include <cvc/ariadne/loader.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <cvc/geometry/geometry_file_io.h>
#include <cvc/mol/molecule.h>
#include <cvc/mol/molecule_intrinsics.h>
#include <cvc/mol/pockets.h>
#include <cvc/mol/ses.h>
#include <cvc/mol/surface.h>
#include <cvc/state/state.h>
#include <cvc/utility/algorithm.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace mol = cvc::mol;

namespace {

mol::molecule atoms(std::initializer_list<std::array<double, 4>> xyzr) {
  mol::molecule m;
  for (const auto &a : xyzr) {
    mol::atom at;
    at.x = a[0];
    at.y = a[1];
    at.z = a[2];
    at.radius = a[3];
    m.atoms.push_back(at);
  }
  return m;
}

// A molecule's SES surface on a grid wide enough for the closings below: the mesh the pockets grow
// from (cvc::mol::surface's, facing out).
cvc::geometry surface_of(cvc::app &app, const mol::molecule &m, double half = 12.0) {
  double c[3] = {0, 0, 0};
  for (const mol::atom &a : m.atoms) {
    c[0] += a.x / double(m.atoms.size());
    c[1] += a.y / double(m.atoms.size());
    c[2] += a.z / double(m.atoms.size());
  }
  mol::ses_params sp;
  sp.dims = {65, 65, 65};
  sp.box = {c[0] - half, c[1] - half, c[2] - half, c[0] + half, c[1] + half, c[2] + half};
  mol::surface_params up;
  up.mesh = true;
  return mol::surface(mol::ses(app, m, sp), up).mesh;
}

bool same(const mol::pocket_result &a, const mol::pocket_result &b) {
  if (a.area != b.area || a.volume != b.volume || a.isovalue != b.isovalue ||
      a.clipped != b.clipped || a.box != b.box)
    return false;
  if (a.mesh.num_points() != b.mesh.num_points() || a.mesh.num_tris() != b.mesh.num_tris() ||
      a.shell.num_tris() != b.shell.num_tris())
    return false;
  for (std::size_t i = 0; i < a.mesh.num_points(); ++i)
    if (a.mesh.const_points()[i] != b.mesh.const_points()[i])
      return false;
  for (std::size_t i = 0; i < a.mesh.num_tris(); ++i)
    if (a.mesh.const_tris()[i] != b.mesh.const_tris()[i])
      return false;
  return true;
}

// The furthest any of a mesh's points is from a centre.
double radius_of(const cvc::geometry &g, const double c[3]) {
  double r = 0;
  for (const auto &q : g.const_points())
    r = std::max(r, std::sqrt((q[0] - c[0]) * (q[0] - c[0]) + (q[1] - c[1]) * (q[1] - c[1]) +
                              (q[2] - c[2]) * (q[2] - c[2])));
  return r;
}

} // namespace

// A build with neither distance fields nor isosurfacer (the port tests' wasm lanes): every run
// says which it needs, rather than returning nothing and calling it "no pockets".
TEST(MolPockets, WithoutTheFieldsOrTheMesherItSaysSo) {
  if (mol::pockets_available())
    GTEST_SKIP() << "this build has both";
  cvc::app app;
  cvc::geometry g;
  g.points().push_back({{0, 0, 0}});
  g.points().push_back({{1, 0, 0}});
  g.points().push_back({{0, 1, 0}});
  g.tris().push_back({{0, 1, 2}});
  try {
    mol::pockets(app, g, {});
    ADD_FAILURE() << "found pockets without the libraries to find them with";
  } catch (const std::runtime_error &e) {
    EXPECT_NE(std::string(e.what()).find("CVC_ENABLE_SDF"), std::string::npos) << e.what();
    EXPECT_NE(std::string(e.what()).find("CVC_ENABLE_MESHER"), std::string::npos) << e.what();
  }
}

// THE CHECK THAT MATTERS: a ball has no cleft, so its closing is itself and it has no pockets.
TEST(MolPockets, OneAtomHasNoPockets) {
  if (!mol::pockets_available())
    GTEST_SKIP() << "no distance fields or no isosurfacer in this build";
  cvc::app app;
  const cvc::geometry s = surface_of(app, atoms({{0.0, 0.0, 0.0, 3.0}}));
  ASSERT_GT(s.num_tris(), 100u);
  mol::pocket_params p;
  p.distance = 4.0;
  const mol::pocket_result r = mol::pockets(app, s, p);
  EXPECT_EQ(r.isovalue, 0.0);
  EXPECT_FALSE(r.clipped) << "the grid grew to hold the closing, so nothing is cut off";
  // The grid grew: `scale` 2 would have put the dilation's edge past the faces, so the box is
  // 1 + 2.2 * 1.1 * 4 / extent times the surface's extent instead.
  ASSERT_EQ(r.box.size(), 6u);
  EXPECT_GT(r.box[3] - r.box[0], 2.0 * (3.0 + p.distance))
      << "the box has to hold a shell " << p.distance << " Å out";
  // The closing adds nothing: no pocket volume worth the name (a voxel of this grid is ~0.4 Å, so
  // a tenth of a voxel's worth of slack on a 48 Å box).
  EXPECT_LT(r.volume, 1.0) << "the closing of a ball should be that ball";
  EXPECT_LT(r.mesh.num_tris(), 50u) << r.mesh.num_tris() << " triangles of pocket around one atom";
  // The shell is the dilation's edge: a sphere of r + distance about the atom.
  ASSERT_GT(r.shell.num_tris(), 100u);
  const double c[3] = {0, 0, 0};
  EXPECT_NEAR(radius_of(r.shell, c), 3.0 + p.distance, 1.0);
}

// TexMol's own chain on that same ball: min(V1, V2 - distance) at 1.5 wants a point clear of the
// molecule and distance + 1.5 Å deep inside the dilation's edge, which outside a convex surface is
// nowhere at all -- its field's maximum comes out at 0, below the 1.5 it is contoured at, so the
// mesh is empty. The legacy agrees with the closing here, by a different road (the A/B at the foot
// of this file has TexMol's own numbers for it). The field is also in whole Ångströms, TexMol's
// integer minimum and all, which is checked here rather than only against the goldens.
TEST(MolPockets, TexMolsChainFindsNothingOnABallEither) {
  if (!mol::pockets_available())
    GTEST_SKIP() << "no distance fields or no isosurfacer in this build";
  cvc::app app;
  const cvc::geometry s = surface_of(app, atoms({{0.0, 0.0, 0.0, 3.0}}));
  mol::pocket_params p;
  p.distance = 4.0;
  p.texmol_quirks = true;
  const mol::pocket_result r = mol::pockets(app, s, p);
  EXPECT_FALSE(r.clipped) << "the grid grows for the distance, as DistanceTransform's own rule has";
  EXPECT_EQ(r.isovalue, 1.5) << "TexMol contoured its field at 1.5";
  EXPECT_EQ(r.mesh.num_tris(), 0u) << "nothing is 2 Å clear and distance + 1.5 Å deep";
  // Its field tops out below the level it is contoured at, which is why, and holds whole numbers
  // only, because `f1 = minimum(f1, f2);` in Pocket.cpp is int minimum(int, int).
  double top = -1e30;
  std::size_t fractional = 0;
  const cvc::uint64 n = r.field.XDim() * r.field.YDim() * r.field.ZDim();
  for (cvc::uint64 i = 0; i < n; ++i) {
    const double v = r.field(i);
    top = std::max(top, v);
    if (v != std::trunc(v))
      ++fractional;
  }
  EXPECT_LT(top, 1.5) << "the legacy field's maximum on a ball";
  EXPECT_EQ(fractional, 0u) << "TexMol's field is whole Ångströms";
  // Nothing is above the level, so nothing is held: the measure takes the side its field puts the
  // pockets on, which is the one above the isovalue here and the one below it for the closing. The
  // spectrum interpolates between levels in floats, so "nothing" is a rounding away from 0 rather
  // than 0 itself -- a ten-millionth of an Å³ against a box of a couple of million.
  const double box = (r.box[3] - r.box[0]) * (r.box[4] - r.box[1]) * (r.box[5] - r.box[2]);
  EXPECT_GE(r.volume, 0.0);
  EXPECT_LT(r.volume, 1e-6 * box) << "nothing above the level, so nothing held";
  EXPECT_GE(r.area, 0.0);
  EXPECT_LT(r.area, 1e-6 * box) << "and no surface to measure";
}

// A cleft between two atoms is a pocket, and a wider closing finds more of it until it is bridged.
TEST(MolPockets, ACleftBetweenTwoAtomsIsAPocket) {
  if (!mol::pockets_available())
    GTEST_SKIP() << "no distance fields or no isosurfacer in this build";
  cvc::app app;
  // Two 3.4 Å atoms 5.4 Å apart: they overlap, and the neck between them is a crevice a ball of a
  // few Å cannot back out of.
  const cvc::geometry s = surface_of(app, atoms({{-2.7, 0.0, 0.0, 3.4}, {2.7, 0.0, 0.0, 3.4}}));
  ASSERT_GT(s.num_tris(), 100u);
  mol::pocket_params p;
  const double narrow_distance = 2.0;
  p.distance = narrow_distance;
  const mol::pocket_result narrow = mol::pockets(app, s, p);
  p.distance = 5.0;
  const mol::pocket_result wide = mol::pockets(app, s, p);
  EXPECT_GT(narrow.volume, 0.0) << "the neck between two atoms is a pocket";
  EXPECT_GT(wide.volume, narrow.volume) << "a wider closing bridges more of the cleft";
  EXPECT_GT(narrow.area, 0.0);
  EXPECT_GT(narrow.mesh.num_tris(), 0u);
  // The pocket sits around the neck, not out at the ends: every vertex within the atoms' own reach.
  for (const auto &q : narrow.mesh.const_points())
    EXPECT_LT(std::fabs(q[0]), 2.7 + 3.4 + narrow_distance) << q[0];
}

// A `box` is used exactly as given -- it is the one parameter the grid's growth does not touch --
// so a closing wider than it is cut off at its faces, and `clipped` says so. (Without a box there
// is no such case to test: `scale` is a floor, and the factor grows until the closing fits.)
TEST(MolPockets, AShellPastTheGridsFacesIsReported) {
  if (!mol::pockets_available())
    GTEST_SKIP() << "no distance fields or no isosurfacer in this build";
  cvc::app app;
  const cvc::geometry s = surface_of(app, atoms({{0.0, 0.0, 0.0, 3.0}}));
  mol::pocket_params p;
  p.box = {-4.5, -4.5, -4.5, 4.5, 4.5, 4.5}; // half again the atom's own extent, and no more
  p.distance = 3.0;                          // a shell of about 6 Å radius, past those faces
  p.mesh = false;
  const mol::pocket_result r = mol::pockets(app, s, p);
  EXPECT_TRUE(r.clipped);
  ASSERT_EQ(r.box.size(), 6u);
  EXPECT_NEAR(r.box[3] - r.box[0], 9.0, 1e-9) << "the box given is the box used";
  // The grid grows for the same distance where no box is given, and then nothing is cut off.
  mol::pocket_params grown = p;
  grown.box.clear();
  const mol::pocket_result g = mol::pockets(app, s, grown);
  EXPECT_FALSE(g.clipped) << "1 + 2.2 * 1.1 * 3 / 6 times the extent holds a 3 Å closing";
  EXPECT_GT(g.box[3] - g.box[0], 12.0);
}

// T7: the same pockets however the work is sliced, progress monotone, cancel, and the job.
TEST(MolPockets, BudgetsGiveTheSamePocketsAndProgressIsMonotone) {
  if (!mol::pockets_available())
    GTEST_SKIP() << "no distance fields or no isosurfacer in this build";
  cvc::app app;
  const cvc::geometry s = surface_of(app, atoms({{-2.7, 0.0, 0.0, 3.4}, {2.7, 0.0, 0.0, 3.4}}));
  const auto ptr = std::make_shared<const cvc::geometry>(s);
  mol::pocket_params p;
  p.distance = 3.0;
  p.dims = {33, 33, 33};

  mol::pocket_stepper a(app, ptr, p);
  double last = -1;
  std::size_t steps = 0;
  while (!a.step(97)) {
    const double now = a.progress();
    EXPECT_GE(now, last) << "progress went backwards at " << a.phase();
    EXPECT_LE(now, 1.0);
    last = now;
    ASSERT_LT(++steps, 2000000u) << "too many steps";
  }
  EXPECT_EQ(a.progress(), 1.0);
  EXPECT_STREQ(a.phase(), "done");
  const mol::pocket_result fine = a.take();

  mol::pocket_stepper b(app, ptr, p);
  while (!b.step(4096)) {
  }
  const mol::pocket_result coarse = b.take();
  const mol::pocket_result whole = mol::pockets(app, s, p);
  EXPECT_TRUE(same(fine, coarse)) << "budget 97 and 4096 gave different pockets";
  EXPECT_TRUE(same(fine, whole)) << "stepping and running to the end gave different pockets";
  EXPECT_THROW((void)a.take(), std::logic_error); // taken once

  // Cancel: it stops, and take() refuses.
  mol::pocket_stepper c(app, ptr, p);
  c.step(97);
  c.cancel();
  EXPECT_TRUE(c.step(97));
  EXPECT_FALSE(c.done());
  EXPECT_STREQ(c.phase(), "cancelled");
  EXPECT_THROW((void)c.take(), std::logic_error);

  // The job form.
  auto job = mol::pockets_job(app, ptr, p);
  ASSERT_TRUE(job);
  while (!job->step(4096)) {
  }
  EXPECT_TRUE(same(job->take_result(), fine));
}

TEST(MolPockets, BadParametersAndSurfaces) {
  if (!mol::pockets_available())
    GTEST_SKIP() << "no distance fields or no isosurfacer in this build";
  cvc::app app;
  const cvc::geometry s = surface_of(app, atoms({{0.0, 0.0, 0.0, 3.0}}));
  const auto bad = [&](mol::pocket_params p, const char *says) {
    try {
      mol::pockets(app, s, p);
      ADD_FAILURE() << "took " << says;
    } catch (const std::invalid_argument &e) {
      EXPECT_NE(std::string(e.what()).find(says), std::string::npos) << e.what();
    }
  };
  mol::pocket_params p;
  p.dims = {33, 33};
  bad(p, "dims");
  p = {};
  p.dims = {1, 33, 33};
  bad(p, "dims");
  p = {};
  p.distance = -1;
  bad(p, "distance");
  p = {};
  p.distance = 0;
  bad(p, "distance");
  p = {};
  p.scale = 0.5;
  bad(p, "scale");
  p = {};
  p.box = {0, 0, 0, 1, 1};
  bad(p, "box");
  p = {};
  p.box = {0, 0, 0, 0, 1, 1};
  bad(p, "box");
  p = {};
  p.isovalue = std::nan("");
  bad(p, "isovalue");

  // A surface with no triangles is not a surface.
  try {
    mol::pockets(app, cvc::geometry(), {});
    ADD_FAILURE() << "took a surface with no triangles";
  } catch (const std::invalid_argument &e) {
    EXPECT_NE(std::string(e.what()).find("no triangles"), std::string::npos) << e.what();
  }

  // A distance no point of the grid reaches: the shell would be empty, and the message says what
  // the field does reach and what to do about it. It takes a `box`, since the grid grows to hold
  // whatever distance it is given when there is none.
  mol::pocket_params out_of_reach; // not `far`: MSVC's headers keep that name for themselves
  out_of_reach.box = {-5, -5, -5, 5, 5, 5};
  out_of_reach.distance = 500.0;
  try {
    mol::pockets(app, s, out_of_reach);
    ADD_FAILURE() << "found a shell 500 A out";
  } catch (const std::invalid_argument &e) {
    EXPECT_NE(std::string(e.what()).find("larger box"), std::string::npos) << e.what();
  }
}

// T6 (no singletons): two apps find pockets at once, on two threads, and get the same answers as
// one app alone.
TEST(MolPockets, TwoAppsAtOnce) {
  if (!mol::pockets_available())
    GTEST_SKIP() << "no distance fields or no isosurfacer in this build";
  cvc::app alone;
  const mol::molecule m = atoms({{-2.7, 0.0, 0.0, 3.4}, {2.7, 0.0, 0.0, 3.4}});
  mol::pocket_params p;
  p.distance = 3.0;
  p.dims = {33, 33, 33};
  const mol::pocket_result want = mol::pockets(alone, surface_of(alone, m), p);

  std::vector<mol::pocket_result> got;
  got.reserve(2);
  std::mutex lock;
  std::vector<std::thread> ts;
  for (int i = 0; i < 2; ++i)
    ts.emplace_back([&] {
      cvc::app own;
      mol::pocket_result r = mol::pockets(own, surface_of(own, m), p);
      const std::lock_guard<std::mutex> held(lock);
      got.push_back(std::move(r));
    });
  for (std::thread &t : ts)
    t.join();
  ASSERT_EQ(got.size(), 2u);
  EXPECT_TRUE(same(got[0], want));
  EXPECT_TRUE(same(got[1], want));
}

// ── The component (cvc://components/mol/pockets.ari) ─────────────────────────────────────────────

namespace {

namespace fs = std::filesystem;
using steady = std::chrono::steady_clock;

fs::path ariadne_dir() { return fs::path(CVC_REPO_DIR) / "src" / "cvc" / "ariadne"; }

bool have_yaml() {
  cvc::app probe;
  return cvc::ariadne::load_string(probe, "meta: { min_libcvc: \"0.0.0\" }\n").ok;
}

// A backend that draws nothing and clicks the button named `click` once.
struct ClickBackend : cvc::ariadne::Backend {
  std::string click;
  cvc::ariadne::Capabilities capabilities() const override {
    cvc::ariadne::Capabilities c;
    c.windows = true;
    return c;
  }
  bool begin_main_menu_bar() override { return false; }
  void end_main_menu_bar() override {}
  bool begin_menu(const char *) override { return false; }
  void end_menu() override {}
  bool begin_window(const char *, const char *, const cvc::ariadne::Size &, float,
                    bool *) override {
    return true;
  }
  void end_window() override {}
  void push_id(const char *) override {}
  void pop_id() override {}
  bool begin_grid(const cvc::ariadne::Layout &, const char *) override { return true; }
  void grid_next_cell() override {}
  void end_grid() override {}
  void text_line(const char *) override {}
  void text_value(const char *, const std::string &) override {}
  void separator() override {}
  bool button(const char *l) override {
    if (click == l) {
      click.clear();
      return true;
    }
    return false;
  }
  bool menu_item_action(const char *) override { return false; }
  cvc::ariadne::BoolEdit menu_item_toggle(const char *, bool) override { return {}; }
  cvc::ariadne::BoolEdit checkbox(const char *, bool) override { return {}; }
  cvc::ariadne::IntEdit slider_int(const char *, const char *, int, int, int) override {
    return {};
  }
  cvc::ariadne::DoubleEdit slider_double(const char *, const char *, double, double, double,
                                         const char *) override {
    return {};
  }
  cvc::ariadne::IndexEdit combo(const char *, int, const std::vector<std::string> &) override {
    return {};
  }
  cvc::ariadne::StringEdit input_text(const char *, const char *, const std::string &,
                                      bool) override {
    return {};
  }
};

template <class T> std::shared_ptr<const T> payload(const boost::any &a) {
  if (const auto *p = boost::any_cast<std::shared_ptr<const T>>(&a))
    return *p;
  if (const auto *p = boost::any_cast<std::shared_ptr<T>>(&a))
    return *p;
  if (const T *p = boost::any_cast<T>(&a))
    return std::make_shared<const T>(*p);
  return nullptr;
}

// One app running the component headless over a surface the app made, as component_run.ari has it:
// its job under ui.pk.pk, the surface in the dataset ui.pk.data.mol.
struct ComponentRun {
  cvc::app app;
  ClickBackend be;
  std::unique_ptr<cvc::ariadne::AppRuntime> art;
  std::vector<std::string> problems;

  explicit ComponentRun(std::shared_ptr<const cvc::geometry> s) {
    cvc::install_molecule_intrinsics(app);
    cvc::ariadne::register_data_generator(app, "mol_pockets_test_surface",
                                          [s](cvc::ariadne::DataDecode &d) {
                                            d.out("surface").value(std::to_string(s->num_tris()));
                                            d.out("surface").data(boost::any(s));
                                            return std::vector<cvc::archive::file>();
                                          });
    art = std::make_unique<cvc::ariadne::AppRuntime>(app, "ui.pk");
    art->set_backend(be);
    art->add_component_path(ariadne_dir().string());
    const fs::path doc = fs::path(CVC_REPO_DIR) / "src" / "cvc" / "tests" / "data" / "mol_pockets" /
                         "component_run.ari";
    for (const std::string &w : art->load(doc.string()))
      problems.push_back("load: " + w);
  }
  ~ComponentRun() {
    art.reset();
    cvc::ariadne::clear_action_intrinsics(app);
  }
  std::string at(const std::string &k) { return app.root()("ui.pk.pk." + k).value(); }
  void set(const std::string &k, const std::string &v) { app.root()("ui.pk.pk." + k).value(v); }
  cvc::state *output(const std::string &k) {
    const std::string store = art->data_store()->resolve("ui.pk.data.mol");
    return store.empty() ? nullptr : app.root().findDescendant(store + cvc::state::SEPARATOR + k);
  }
  std::string dataset(const std::string &k) {
    cvc::state *s = output(k);
    return s ? s->value() : std::string();
  }
  void frame() {
    art->runtime().render();
    art->drain();
  }
  void take_warnings() {
    for (const std::string &w : art->take_warnings())
      problems.push_back("runtime: " + w);
  }
};

// Frames until done(run) or SECONDS pass.
template <class F> bool until(ComponentRun &run, F done, double seconds) {
  const auto t0 = steady::now();
  while (std::chrono::duration<double>(steady::now() - t0).count() < seconds) {
    run.frame();
    if (done(run))
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

} // namespace

// Its own check beside ShippedComponentsLoadClean: the unit is a window and loads with no warning,
// bare and with every arg given.
TEST(MolPocketsComponent, LoadsClean) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path file = ariadne_dir() / "components" / "mol" / "pockets.ari";
  if (!fs::is_regular_file(file))
    GTEST_SKIP() << "component sources not found at " << file.string();
  cvc::app app;
  cvc::ariadne::register_cvc_uri_handler(app, {ariadne_dir().string()});
  const cvc::ariadne::UriResult src =
      cvc::ariadne::resolve(app, "cvc://components/mol/pockets.ari");
  std::error_code ec;
  ASSERT_TRUE(src.ok) << src.error;
  EXPECT_TRUE(fs::equivalent(fs::path(src.canonical), file, ec)) << src.canonical;
  for (const char *args : {"", "\n    args: { source: d0, item: surface, result: pk_out, job: "
                               "app.pockets, title: Pockets, id: pockets }"}) {
    const cvc::ariadne::LoadResult r =
        cvc::ariadne::load_string(app, std::string("meta: { min_libcvc: \"0.0.0\" }\n"
                                                   "import: cvc://components/mol/pockets.ari\n"
                                                   "windows:\n  - include: pockets") +
                                           args + "\n");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.schema_issues.empty()) << r.schema_issues.front().text();
    for (const std::string &w : r.warnings)
      ADD_FAILURE() << w;
    ASSERT_FALSE(r.root.children.empty());
    EXPECT_EQ(r.root.children.front().kind, cvc::ariadne::Kind::Window);
  }
}

// The component headless (an AppRuntime and a backend that clicks), over a surface the app made:
// Run closes it, and mol-pockets-step puts the pockets, the shell and the field beside it with the
// numbers under info.*, which are the core's.
TEST(MolPocketsComponent, RunsOnTheAppsSurfaceAndPutsThePocketsBeside) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  if (!mol::pockets_available())
    GTEST_SKIP() << "no distance fields or no isosurfacer in this build";
  if (!fs::is_regular_file(ariadne_dir() / "components" / "mol" / "pockets.ari"))
    GTEST_SKIP() << "component sources not found";
  cvc::app maker;
  const auto s = std::make_shared<const cvc::geometry>(
      surface_of(maker, atoms({{-2.7, 0.0, 0.0, 3.4}, {2.7, 0.0, 0.0, 3.4}})));
  ASSERT_GT(s->num_tris(), 100u);
  ComponentRun run(s);
  ASSERT_TRUE(until(
      run, [](ComponentRun &r) { return r.dataset("status") == "ready"; }, 60.0))
      << "the surface never got ready: '" << run.dataset("status") << "'";
  // The window's keys hold the table's defaults (PP1's panel's def: values are the table's).
  EXPECT_EQ(run.at("params.dims"), "[65, 65, 65]");
  EXPECT_EQ(run.at("params.distance"), "4");
  EXPECT_EQ(run.at("params.mesh"), "1");
  EXPECT_EQ(run.at("params.texmol_quirks"), "0");
  const auto got = cvc::params_from_state<mol::pocket_params>(run.app.root()("ui.pk.pk.params"));
  ASSERT_TRUE(got.ok()) << got.message();
  EXPECT_EQ(got.value.distance, mol::pocket_params().distance);
  EXPECT_EQ(got.value.dims, mol::pocket_params().dims);
  // A smaller grid and a closing wide enough to bridge the neck.
  run.set("params.dims", "[33, 33, 33]");
  run.set("params.distance", "3");
  run.be.click = "Run";
  ASSERT_TRUE(until(
      run, [](ComponentRun &r) { return !r.at("info.volume").empty() && r.at("busy") == "0"; },
      300.0))
      << "status '" << run.at("status") << "', phase '" << run.at("phase") << "'";

  mol::pocket_params p;
  p.dims = {33, 33, 33};
  p.distance = 3.0;
  const mol::pocket_result want = mol::pockets(run.app, *s, p);
  EXPECT_EQ(run.at("info.triangles"), std::to_string(want.mesh.num_tris()));
  EXPECT_NEAR(std::stod(run.at("info.volume")), want.volume, 0.051); // rounded to tenths
  EXPECT_NEAR(std::stod(run.at("info.area")), want.area, 0.051);
  EXPECT_GT(want.volume, 0.0) << "the neck between the two atoms is a pocket";
  EXPECT_EQ(run.at("info.clipped"), "") << "this box holds the shell";
  // Beside the surface: the pockets, the shell and the field.
  cvc::state *out = run.output("pockets");
  ASSERT_NE(out, nullptr);
  const auto mesh = payload<cvc::geometry>(out->data());
  ASSERT_TRUE(mesh);
  EXPECT_EQ(mesh->num_tris(), want.mesh.num_tris());
  EXPECT_EQ(mesh->const_points(), want.mesh.const_points());
  cvc::state *shell = run.output("pocket_shell");
  ASSERT_NE(shell, nullptr);
  const auto shell_mesh = payload<cvc::geometry>(shell->data());
  ASSERT_TRUE(shell_mesh);
  EXPECT_EQ(shell_mesh->num_tris(), want.shell.num_tris());
  cvc::state *f = run.output("pocket_field");
  ASSERT_NE(f, nullptr);
  const auto put = payload<cvc::volume>(f->data());
  ASSERT_TRUE(put);
  EXPECT_EQ(put->XDim(), 33u);
  cvc::state *in = run.output("surface");
  ASSERT_NE(in, nullptr);
  EXPECT_FALSE(in->data().empty()) << "the surface is still there beside them";
  run.take_warnings();
  for (const std::string &p2 : run.problems)
    ADD_FAILURE() << p2;
}

// ── T2's A/B: TexMol's own Pocket (tools/texmol-goldens, pocket_legacy) ──────────────────────────
//
// The goldens are the legacy chain's own numbers on a surface both sides read from one file
// (pockets/<surface>.surface.raw): V1, the pocket field it contoured, the grid they are on and the
// vertex and triangle counts of the shell and the pockets. `texmol_quirks` is what is compared --
// the arithmetic, the raw V2, the 1.5 level, the 256-level copies and TexMol's own contourer -- so
// a match says this port can still produce what TexMol produced, point for point in the fields and
// triangle for triangle in the meshes. The default chain is deliberately not that
// (cvc/mol/pockets.h says why); TexMolsChainFindsNothingOnABallEither is the same finding without
// the data files.

namespace {

const std::string kPocketGoldens =
    std::string(CVC_REPO_DIR) + "/src/cvc/tests/data/texmol-goldens/pockets/";

struct golden_grid {
  int dims[3] = {0, 0, 0};
  float lo[3] = {0, 0, 0};
  float hi[3] = {0, 0, 0};
};

bool have_pocket_goldens(const std::string &surface, const std::string &case_name) {
  return fs::is_regular_file(kPocketGoldens + surface + ".surface.raw") &&
         fs::is_regular_file(kPocketGoldens + case_name + ".f32") &&
         fs::is_regular_file(kPocketGoldens + case_name + ".grid.txt") &&
         fs::is_regular_file(kPocketGoldens + case_name + ".counts.txt");
}

golden_grid read_golden_grid(const std::string &case_name) {
  std::ifstream in(kPocketGoldens + case_name + ".grid.txt");
  golden_grid g;
  in >> g.dims[0] >> g.dims[1] >> g.dims[2] >> g.lo[0] >> g.lo[1] >> g.lo[2] >> g.hi[0] >>
      g.hi[1] >> g.hi[2];
  EXPECT_TRUE(in) << case_name << ".grid.txt";
  return g;
}

std::vector<float> read_golden_f32(const std::string &name, std::size_t n) {
  std::vector<float> v(n);
  std::ifstream in(kPocketGoldens + name, std::ios::binary);
  in.read(reinterpret_cast<char *>(v.data()), static_cast<std::streamsize>(n * sizeof(float)));
  EXPECT_TRUE(in) << name;
  return v;
}

// The shell's and the pockets' counts out of <case>.counts.txt ("pockets <verts> <tris>").
std::pair<int, int> read_golden_counts(const std::string &case_name, const std::string &what) {
  std::ifstream in(kPocketGoldens + case_name + ".counts.txt");
  std::string word;
  int verts = -2, tris = -2;
  while (in >> word >> verts >> tris)
    if (word == what)
      return {verts, tris};
  ADD_FAILURE() << case_name << ".counts.txt has no '" << what << "' line";
  return {-2, -2};
}

// The largest difference a field may have from the golden's, in Å: another compiler's sqrt in the
// distance transform's minimum over triangles (make_goldens.py's POCKET_TOLERANCE).
constexpr double kPocketTolerance = 1e-4;

// A triangle count against the golden's: make_goldens.py's POCKET_COUNT_TOLERANCE and
// POCKET_COUNT_SLACK, and empty exactly where the golden is empty.
void expect_count(int got, int want, const char *what) {
  EXPECT_EQ(got == 0, want == 0) << what << ": " << got << ", not " << want;
  const int allowed = std::max(2, want / 100);
  EXPECT_LE(std::abs(got - want), allowed) << what << ": " << got << ", not " << want;
}

void expect_texmols_pockets(const std::string &surface, const std::string &case_name, int dim,
                            double distance) {
  SCOPED_TRACE(case_name);
  cvc::app app;
  const cvc::geometry s = cvc::read_geometry(app, kPocketGoldens + surface + ".surface.raw");
  ASSERT_GT(s.num_tris(), 0u) << "the A/B's own surface file";
  mol::pocket_params p;
  p.dims = {dim, dim, dim};
  p.distance = distance;
  p.texmol_quirks = true; // TexMol's arithmetic, its 1.5, its quantisation and its grid
  const mol::pocket_result r = mol::pockets(app, s, p);

  // The grid is the one DistanceTransform made: TexMol's centre, and its scale factor 2 grown for
  // the distance by its own rule (which the 40 Å case is here to pin).
  const golden_grid g = read_golden_grid(case_name);
  ASSERT_EQ(r.box.size(), 6u);
  EXPECT_EQ(dim, g.dims[0]);
  for (int i = 0; i < 3; ++i) {
    EXPECT_NEAR(r.box[i], g.lo[i], 1e-3) << "box min " << i;
    EXPECT_NEAR(r.box[i + 3], g.hi[i], 1e-3) << "box max " << i;
  }

  // The field it contoured, point for point.
  const std::size_t n = static_cast<std::size_t>(dim) * dim * dim;
  const std::vector<float> want = read_golden_f32(case_name + ".f32", n);
  ASSERT_EQ(r.field.XDim() * r.field.YDim() * r.field.ZDim(), n);
  double worst = 0.0;
  std::size_t worst_at = 0;
  for (std::size_t i = 0; i < n; ++i) {
    const double d = std::fabs(r.field(i) - static_cast<double>(want[i]));
    if (d > worst) {
      worst = d;
      worst_at = i;
    }
  }
  EXPECT_LE(worst, kPocketTolerance)
      << "point " << worst_at << ": " << r.field(worst_at) << " Å, not " << want[worst_at];

  // And the mesh it made of it. The contourer is libcvc's own copy of TexMol's, over the same
  // 256-level field, so the counts are the legacy's -- to a triangle or two, since which cells a
  // contourer crosses is its own floating point's to decide, and exactly where one side is empty.
  const std::pair<int, int> pockets = read_golden_counts(case_name, "pockets");
  const std::pair<int, int> shell = read_golden_counts(case_name, "shell");
  expect_count(static_cast<int>(r.mesh.num_tris()), pockets.second, "the pockets' triangles");
  expect_count(static_cast<int>(r.shell.num_tris()), shell.second, "the shell's triangles");

  // What it measures is the side of its field the pockets are on: TexMol's is the other way up
  // from the closing's, so a volume of the whole box would mean the measure took the wrong side.
  // The field is at most 2 Å anywhere here, so whatever it holds is a corner of the grid.
  double box_volume = 1.0;
  for (int i = 0; i < 3; ++i)
    box_volume *= r.box[i + 3] - r.box[i];
  EXPECT_GE(r.volume, 0.0) << "the pockets' volume";
  EXPECT_LT(r.volume, 0.01 * box_volume) << "the pockets' volume is a corner of the grid, not most "
                                            "of it (the field's own side is the one measured)";
  // The spectrum interpolates between levels in floats, so an empty side measures a rounding
  // rather than 0: where the legacy found no triangles the volume is a millionth of the box or
  // less, and where it found some the volume is positive. (How much is not the legacy's to say --
  // it measured nothing, which is why the port's own volume is only held to its own field here.)
  if (pockets.second == 0)
    EXPECT_LT(r.volume, 1e-6 * box_volume) << "no triangles, so no volume but a rounding";
  else
    EXPECT_GT(r.volume, 0.0) << "triangles, so a volume";
}

} // namespace

// TexMol's GUI distance, 40 Å: the one case whose box its distance transform's growth rule moves
// (2.936 x 50 Å, not 2 x 50), and the one whose V1 is kept, so this is where the distance field the
// whole chain starts from is held to the legacy's as well. Its pockets are empty, as the 4 Å case's
// are, and for the same reason -- nothing outside a ball is both 1.5 Å clear of it and 41.5 Å deep
// inside its dilation.
TEST(MolPocketsGoldens, TexMolsOwnDistanceFindsNothing) {
  if (!mol::pockets_available())
    GTEST_SKIP() << "no distance fields or no isosurfacer in this build";
  if (!have_pocket_goldens("ico25", "ico25_d40_65"))
    GTEST_SKIP() << "no pocket goldens in " << kPocketGoldens
                 << " (make them with tools/texmol-goldens/make_goldens.py)";
  expect_texmols_pockets("ico25", "ico25_d40_65", 65, 40.0);
  EXPECT_EQ(read_golden_counts("ico25_d40_65", "pockets").second, 0)
      << "TexMol's own 40 Å closing of a 25 Å ball left no triangles";

  // V1, the surface's own distance field, which the chain starts from: libcvc's copy of
  // DistanceTransform against TexMol's, on the grid the rule above chose. The port keeps only the
  // field it ends with, so this asks cvc::sdf for V1 the way the port's first step does -- SDF_V2,
  // normals as they come -- over the box the goldens record.
  const golden_grid g = read_golden_grid("ico25_d40_65");
  cvc::app app;
  const cvc::geometry s = cvc::read_geometry(app, kPocketGoldens + "ico25.surface.raw");
  const cvc::volume v1 = cvc::sdf(
      app, s, cvc::dimension(65, 65, 65),
      cvc::bounding_box(g.lo[0], g.lo[1], g.lo[2], g.hi[0], g.hi[1], g.hi[2]), cvc::SDF_V2, false);
  const std::size_t n = 65u * 65u * 65u;
  const std::vector<float> want = read_golden_f32("ico25_d40_65.v1.f32", n);
  ASSERT_EQ(v1.XDim() * v1.YDim() * v1.ZDim(), n);
  double worst = 0.0;
  std::size_t worst_at = 0;
  for (std::size_t i = 0; i < n; ++i) {
    const double d = std::fabs(v1(i) - static_cast<double>(want[i]));
    if (d > worst) {
      worst = d;
      worst_at = i;
    }
  }
  EXPECT_LE(worst, kPocketTolerance)
      << "V1 at point " << worst_at << ": " << v1(worst_at) << " Å, not " << want[worst_at];
}

// The same chain at this port's own distance: on a convex ball the legacy finds nothing there
// either, and this is the case that shows it is the arithmetic and not the box -- at 4 Å the
// grid's growth does not fire and the box is the plain 2 x extent.
TEST(MolPocketsGoldens, TexMolsChainAtFourAngstroms) {
  if (!mol::pockets_available())
    GTEST_SKIP() << "no distance fields or no isosurfacer in this build";
  if (!have_pocket_goldens("ico25", "ico25_d4_65"))
    GTEST_SKIP() << "no pocket goldens in " << kPocketGoldens;
  expect_texmols_pockets("ico25", "ico25_d4_65", 65, 4.0);
  EXPECT_EQ(read_golden_counts("ico25_d4_65", "pockets").second, 0)
      << "a ball has no pocket, and the legacy says so too";
}

// Two balls with a 4 Å gap: a cleft, which is what pockets are for, and where the legacy does find
// something. Its numbers, triangle for triangle.
TEST(MolPocketsGoldens, TexMolsChainOnACleft) {
  if (!mol::pockets_available())
    GTEST_SKIP() << "no distance fields or no isosurfacer in this build";
  if (!have_pocket_goldens("pair", "pair_d4_33"))
    GTEST_SKIP() << "no pocket goldens in " << kPocketGoldens;
  expect_texmols_pockets("pair", "pair_d4_33", 33, 4.0);
  EXPECT_GT(read_golden_counts("pair_d4_33", "pockets").second, 0)
      << "the bridged gap is 1.5 Å clear of both balls and deep inside the shell";
}

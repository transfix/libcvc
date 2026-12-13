/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::mol::surface, a molecule's surface from one of its fields (cvc/mol/surface.h; TexMol
// roadmap T1 part 2):
//   - one atom's SES surface is its own sphere: the area and the enclosed volume are the sphere's,
//     the mesh's vertices lie on it and its triangles and normals face out;
//   - a one-atom blur at isovalue 1 is the atom's sphere too;
//   - the area and volume are the field's: the same with and without a mesh, and measured in a
//     build with no mesher (the port tests' wasm lanes), where meshing fails with a message;
//   - 1GRL: the mesh's own area and enclosed volume agree with the field's;
//   - T7: budgets 97, 4096 and 0 give the same surface; progress is monotone; cancel; the job;
//   - bad parameters and fields;
//   - T6: two apps' fields at once on two threads;
//   - the component (cvc://components/mol/surface.ari): it loads clean, and headless, over a
//     molecule the app holds, Run makes the field and then its surface (SES, then a blur) and puts
//     them beside the molecule with the core's numbers; the same in two apps at once.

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
#include <cvc/mol/blur.h>
#include <cvc/mol/molecule.h>
#include <cvc/mol/molecule_intrinsics.h>
#include <cvc/mol/ses.h>
#include <cvc/mol/surface.h>
#include <cvc/state/state.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace mol = cvc::mol;

namespace {

const std::string kRepo = CVC_REPO_DIR;
const std::string k1grl = kRepo + "/examples/data/molecules/1grl.pdb";
constexpr double kPi = 3.14159265358979323846;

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

// The mesh's own area and six times the volume it encloses.
std::array<double, 2> mesh_measures(const cvc::geometry &g) {
  const auto &p = g.const_points();
  double area = 0.0, vol6 = 0.0;
  for (const auto &t : g.const_tris()) {
    const auto &a = p[t[0]], &b = p[t[1]], &c = p[t[2]];
    const double u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const double n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
                         u[0] * v[1] - u[1] * v[0]};
    area += 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    vol6 += a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) +
            a[2] * (b[0] * c[1] - b[1] * c[0]);
  }
  return {area, vol6 / 6.0};
}

bool same(const mol::molecular_surface &a, const mol::molecular_surface &b) {
  if (a.area != b.area || a.volume != b.volume || a.isovalue != b.isovalue)
    return false;
  if (a.mesh.num_points() != b.mesh.num_points() || a.mesh.num_tris() != b.mesh.num_tris())
    return false;
  for (std::size_t i = 0; i < a.mesh.num_points(); ++i)
    if (a.mesh.const_points()[i] != b.mesh.const_points()[i])
      return false;
  for (std::size_t i = 0; i < a.mesh.num_tris(); ++i)
    if (a.mesh.const_tris()[i] != b.mesh.const_tris()[i])
      return false;
  return true;
}

// One atom of radius 1.8 Å off the origin, its SES field on a 33^3 grid 9 Å a side (0.28 Å
// apart). TexMol's padded box would put the atom's radius three points across, where the field's
// piecewise-linear contour cuts in about 0.05 Å, 6% of the sphere's area.
cvc::volume one_atom_field(cvc::app &app) {
  mol::ses_params sp;
  sp.dims = {33, 33, 33};
  sp.box = {1.0 - 4.5, -2.0 - 4.5, 0.5 - 4.5, 1.0 + 4.5, -2.0 + 4.5, 0.5 + 4.5};
  return mol::ses(app, atoms({{1.0, -2.0, 0.5, 1.8}}), sp);
}

} // namespace

TEST(MolSurface, OneAtomsSesSurfaceIsItsSphere) {
  cvc::app app;
  const cvc::volume field = one_atom_field(app);
  mol::surface_params p;
  p.mesh = mol::surface_meshing_available();
  const mol::molecular_surface s = mol::surface(field, p);
  const double r = 1.8;
  EXPECT_EQ(s.isovalue, 1.4);
  EXPECT_NEAR(s.area, 4 * kPi * r * r, 0.025 * 4 * kPi * r * r);
  EXPECT_NEAR(s.volume, 4.0 / 3.0 * kPi * r * r * r, 0.025 * 4.0 / 3.0 * kPi * r * r * r);
  if (!p.mesh)
    GTEST_SKIP() << "no mesher in this build: the area and volume are checked, not the mesh";
  ASSERT_GT(s.mesh.num_tris(), 100u);
  const auto &b = field.boundingBox();
  const double voxel = (b.maxx - b.minx) / (field.XDim() - 1);
  const double c[3] = {1.0, -2.0, 0.5};
  for (const auto &q : s.mesh.const_points()) {
    const double d = std::sqrt((q[0] - c[0]) * (q[0] - c[0]) + (q[1] - c[1]) * (q[1] - c[1]) +
                               (q[2] - c[2]) * (q[2] - c[2]));
    EXPECT_NEAR(d, r, voxel) << q[0] << " " << q[1] << " " << q[2];
  }
  // Every triangle faces out of the sphere, and so does every vertex normal.
  const auto &pts = s.mesh.const_points();
  std::size_t inward = 0;
  for (const auto &t : s.mesh.const_tris()) {
    const auto &a = pts[t[0]], &bb = pts[t[1]], &cc = pts[t[2]];
    const double u[3] = {bb[0] - a[0], bb[1] - a[1], bb[2] - a[2]};
    const double v[3] = {cc[0] - a[0], cc[1] - a[1], cc[2] - a[2]};
    const double n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
                         u[0] * v[1] - u[1] * v[0]};
    const double out[3] = {a[0] - c[0], a[1] - c[1], a[2] - c[2]};
    if (n[0] * out[0] + n[1] * out[1] + n[2] * out[2] <= 0)
      ++inward;
  }
  EXPECT_EQ(inward, 0u);
  if (s.mesh.const_normals().size() == pts.size()) {
    std::size_t in_normals = 0;
    for (std::size_t i = 0; i < pts.size(); ++i) {
      const auto &n = s.mesh.const_normals()[i];
      const double out[3] = {pts[i][0] - c[0], pts[i][1] - c[1], pts[i][2] - c[2]};
      if (n[0] * out[0] + n[1] * out[1] + n[2] * out[2] <= 0)
        ++in_normals;
    }
    EXPECT_EQ(in_normals, 0u);
  }
  const std::array<double, 2> own = mesh_measures(s.mesh);
  EXPECT_NEAR(own[0], s.area, 0.03 * s.area);
  EXPECT_NEAR(own[1], s.volume, 0.03 * s.volume);
}

TEST(MolSurface, AOneAtomBlurAtIsovalue1IsItsSphere) {
  cvc::app app;
  mol::blur_params bp;
  bp.dims = {65, 65, 65};
  bp.snap_centres = false;
  const double r = 1.7;
  const cvc::volume field = mol::blur(app, atoms({{0.0, 0.0, 0.0, r}}), bp);
  mol::surface_params p;
  p.isovalue = 1.0;
  p.mesh = false;
  const mol::molecular_surface s = mol::surface(field, p);
  EXPECT_NEAR(s.area, 4 * kPi * r * r, 0.03 * 4 * kPi * r * r);
  EXPECT_NEAR(s.volume, 4.0 / 3.0 * kPi * r * r * r, 0.03 * 4.0 / 3.0 * kPi * r * r * r);
  EXPECT_EQ(s.mesh.num_tris(), 0u);
}

TEST(MolSurface, TheMeasuresAreTheFieldsWithOrWithoutAMesh) {
  cvc::app app;
  const cvc::volume field = one_atom_field(app);
  mol::surface_params p;
  p.mesh = false;
  const mol::molecular_surface bare = mol::surface(field, p);
  EXPECT_EQ(bare.mesh.num_tris(), 0u);
  EXPECT_GT(bare.area, 0.0);
  p.mesh = true;
  if (!mol::surface_meshing_available()) {
    // The lean build and the port tests' wasm lanes: meshing fails, and says how to measure only.
    try {
      mol::surface(field, p);
      ADD_FAILURE() << "meshed without a mesher";
    } catch (const std::runtime_error &e) {
      EXPECT_NE(std::string(e.what()).find("CVC_ENABLE_MESHER"), std::string::npos) << e.what();
      EXPECT_NE(std::string(e.what()).find("mesh false"), std::string::npos) << e.what();
    }
    return;
  }
  const mol::molecular_surface meshed = mol::surface(field, p);
  EXPECT_GT(meshed.mesh.num_tris(), 0u);
  EXPECT_EQ(meshed.area, bare.area);
  EXPECT_EQ(meshed.volume, bare.volume);
}

TEST(MolSurface, OneGrlsMeshAgreesWithItsField) {
  if (!mol::surface_meshing_available())
    GTEST_SKIP() << "no mesher in this build";
  cvc::app app;
  const mol::molecule m = mol::read_molecule(app, k1grl);
  mol::ses_params sp;
  sp.dims = {65, 65, 65};
  const cvc::volume field = mol::ses(app, m, sp);
  const mol::molecular_surface s = mol::surface(field, {});
  ASSERT_GT(s.mesh.num_tris(), 1000u);
  const std::array<double, 2> own = mesh_measures(s.mesh);
  // GroEL's apical-to-equatorial subunit: tens of thousands of Å² and Å³.
  EXPECT_GT(s.area, 1.0e4);
  EXPECT_GT(s.volume, 3.0e4);
  EXPECT_NEAR(own[0], s.area, 0.08 * s.area);
  EXPECT_NEAR(own[1], s.volume, 0.05 * s.volume);
}

TEST(MolSurface, BudgetsGiveTheSameSurface) {
  cvc::app app;
  const cvc::volume field = one_atom_field(app);
  mol::surface_params p;
  p.mesh = mol::surface_meshing_available();
  const mol::molecular_surface whole = mol::surface(field, p);
  for (std::size_t budget : {std::size_t(97), std::size_t(4096)}) {
    SCOPED_TRACE(budget);
    mol::surface_stepper s(field, p);
    double last = 0.0;
    int steps = 0;
    while (!s.step(budget)) {
      EXPECT_GE(s.progress(), last);
      last = s.progress();
      EXPECT_LE(last, 1.0);
      ++steps;
    }
    EXPECT_GT(steps, 1);
    EXPECT_EQ(s.progress(), 1.0);
    EXPECT_STREQ(s.phase(), "done");
    EXPECT_NE(s.status().find("area"), std::string::npos) << s.status();
    EXPECT_TRUE(same(s.take(), whole));
  }
  // The job gives the same surface.
  auto job = mol::surface_job(field, p);
  while (!job->step(512)) {
  }
  EXPECT_TRUE(same(job->take_result(), whole));
}

TEST(MolSurface, Cancel) {
  cvc::app app;
  const cvc::volume field = one_atom_field(app);
  mol::surface_params p;
  p.mesh = mol::surface_meshing_available();
  mol::surface_stepper s(field, p);
  EXPECT_FALSE(s.step(50));
  s.cancel();
  EXPECT_TRUE(s.step(50));
  EXPECT_FALSE(s.done());
  EXPECT_STREQ(s.phase(), "cancelled");
  EXPECT_THROW(s.take(), std::logic_error);
}

TEST(MolSurface, BadParametersAndFields) {
  cvc::app app;
  const cvc::volume field = one_atom_field(app);
  mol::surface_params p;
  p.mesh = false;
  p.isovalue = std::nan("");
  EXPECT_THROW(mol::surface(field, p), std::invalid_argument);
  p.isovalue = 1.4;
  const cvc::volume flat(app, cvc::dimension(8, 8, 1), cvc::Float);
  EXPECT_THROW(mol::surface(flat, p), std::invalid_argument);
  // A failed stepper rethrows on every later step.
  mol::surface_stepper s(flat, p);
  EXPECT_THROW(s.step(0), std::invalid_argument);
  EXPECT_THROW(s.step(0), std::invalid_argument);
  EXPECT_THROW(s.take(), std::invalid_argument);
  // An isovalue the field never reaches: no surface, nothing enclosed.
  p.isovalue = 100.0;
  const mol::molecular_surface none = mol::surface(field, p);
  EXPECT_EQ(none.area, 0.0);
  EXPECT_EQ(none.volume, 0.0);
}

TEST(MolSurface, TwoAppsAtOnce) {
  cvc::app a, b;
  const cvc::volume fa = one_atom_field(a), fb = one_atom_field(b);
  mol::surface_params p;
  p.mesh = mol::surface_meshing_available();
  mol::molecular_surface sa, sb;
  std::thread ta([&] { sa = mol::surface(fa, p); });
  std::thread tb([&] { sb = mol::surface(fb, p); });
  ta.join();
  tb.join();
  EXPECT_TRUE(same(sa, sb));
  EXPECT_GT(sa.area, 0.0);
}

// ---- the component --------------------------------------------------------------------------

namespace {

namespace fs = std::filesystem;
using steady = std::chrono::steady_clock;

fs::path ariadne_dir() { return fs::path(kRepo) / "src" / "cvc" / "ariadne"; }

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

// One app running the component headless over 1GRL, as component_run.ari has it: its jobs under
// ui.ms.ms, the molecule in the dataset ui.ms.data.mol.
struct ComponentRun {
  cvc::app app;
  ClickBackend be;
  std::unique_ptr<cvc::ariadne::AppRuntime> art;
  std::vector<std::string> problems;

  explicit ComponentRun(std::shared_ptr<const mol::molecule> m) {
    cvc::install_molecule_intrinsics(app);
    cvc::ariadne::register_data_generator(
        app, "mol_surface_test_molecule", [m](cvc::ariadne::DataDecode &d) {
          d.out("molecule").value(std::to_string(m->atoms.size()));
          d.out("molecule").data(boost::any(m));
          return std::vector<cvc::archive::file>();
        });
    art = std::make_unique<cvc::ariadne::AppRuntime>(app, "ui.ms");
    art->set_backend(be);
    art->add_component_path(ariadne_dir().string());
    const fs::path doc =
        fs::path(kRepo) / "src" / "cvc" / "tests" / "data" / "mol_surface" / "component_run.ari";
    for (const std::string &w : art->load(doc.string()))
      problems.push_back("load: " + w);
  }
  ~ComponentRun() {
    art.reset();
    cvc::ariadne::clear_action_intrinsics(app);
  }
  std::string at(const std::string &k) { return app.root()("ui.ms.ms." + k).value(); }
  void set(const std::string &k, const std::string &v) { app.root()("ui.ms.ms." + k).value(v); }
  // The dataset's own node for output K (data.mol links to it).
  cvc::state *output(const std::string &k) {
    const std::string store = art->data_store()->resolve("ui.ms.data.mol");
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

// The surface the component should make: FIELD's, at LEVEL, as mol::surface makes it.
void expect_like(ComponentRun &run, const cvc::volume &field, double level, const char *kind) {
  SCOPED_TRACE(kind);
  mol::surface_params sp;
  sp.isovalue = level;
  sp.mesh = mol::surface_meshing_available();
  const mol::molecular_surface want = mol::surface(field, sp);
  EXPECT_EQ(run.at("info.field"), kind);
  EXPECT_EQ(run.at("info.triangles"), std::to_string(want.mesh.num_tris()));
  EXPECT_NEAR(std::stod(run.at("info.isovalue")), level, 1e-12);
  // Rounded to tenths.
  EXPECT_NEAR(std::stod(run.at("info.area")), want.area, 0.051);
  EXPECT_NEAR(std::stod(run.at("info.volume")), want.volume, 0.051);
  EXPECT_GT(want.volume, 1.0e4) << "1GRL encloses tens of thousands of Å³";
  // Beside the molecule: the mesh as `surface`, the field as `field`.
  cvc::state *out = run.output("surface");
  ASSERT_NE(out, nullptr);
  const auto mesh = payload<cvc::geometry>(out->data());
  ASSERT_TRUE(mesh);
  EXPECT_EQ(mesh->num_tris(), want.mesh.num_tris());
  EXPECT_EQ(mesh->const_points(), want.mesh.const_points());
  cvc::state *f = run.output("field");
  ASSERT_NE(f, nullptr);
  const auto put = payload<cvc::volume>(f->data());
  ASSERT_TRUE(put);
  EXPECT_EQ(put->XDim(), field.XDim());
  EXPECT_EQ(put->YDim(), field.YDim());
  EXPECT_EQ(put->ZDim(), field.ZDim());
  cvc::state *in = run.output("molecule");
  ASSERT_NE(in, nullptr);
  EXPECT_FALSE(in->data().empty()) << "the molecule is still there beside them";
}

// Frames for every run in RUNS until each is done(run) or SECONDS pass; true when all were.
template <class F> bool until_all(const std::vector<ComponentRun *> &runs, F done, double seconds) {
  const auto t0 = steady::now();
  while (std::chrono::duration<double>(steady::now() - t0).count() < seconds) {
    bool all = true;
    for (ComponentRun *r : runs) {
      r->frame();
      all = done(*r) && all;
    }
    if (all)
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return false;
}

// Run the component in each of RUNS on 1GRL, their frames interleaved on this thread: SES at 33^3
// first, then a blur at 2 Å, each compared with the core's.
void run_both(const std::vector<ComponentRun *> &runs, const mol::molecule &m) {
  ASSERT_TRUE(until_all(
      runs,
      [](ComponentRun &r) { return r.dataset("status") == "ready" && !r.at("field").empty(); },
      60.0))
      << "the molecule never got ready: '" << runs.front()->dataset("status") << "' "
      << runs.front()->dataset("error");
  for (ComponentRun *run : runs) {
    // The window's keys hold the tables' defaults (PP1's panels' def: values are the tables').
    EXPECT_EQ(run->at("field"), "ses");
    EXPECT_EQ(run->at("ses.dims"), "[64, 64, 64]");
    EXPECT_EQ(run->at("params.isovalue"), "1");
    EXPECT_EQ(run->at("params.mesh"), "1");
    const auto ses = cvc::params_from_state<mol::ses_params>(run->app.root()("ui.ms.ms.ses"));
    ASSERT_TRUE(ses.ok()) << ses.message();
    EXPECT_EQ(ses.value.probe_radius, mol::ses_params().probe_radius);
    EXPECT_EQ(ses.value.dims, mol::ses_params().dims);
    EXPECT_EQ(ses.value.depth, mol::ses_params().depth);
    const auto blur = cvc::params_from_state<mol::blur_params>(run->app.root()("ui.ms.ms.blur"));
    ASSERT_TRUE(blur.ok()) << blur.message();
    EXPECT_EQ(blur.value.function, mol::blur_params().function);
    EXPECT_EQ(blur.value.blobbiness, mol::blur_params().blobbiness);
    EXPECT_EQ(blur.value.resolution, mol::blur_params().resolution);
    if (!mol::surface_meshing_available())
      run->set("params.mesh", "0");
    // SES, at a smaller grid: the field, then its surface at the probe radius.
    run->set("ses.dims", "[33, 33, 33]");
    run->be.click = "Run";
  }
  // The stage is "" again only once the outputs and info.* are all written (a resident runs in
  // slices: info.field alone could be there before the rest).
  ASSERT_TRUE(until_all(
      runs, [](ComponentRun &r) { return !r.at("info.field").empty() && r.at("stage").empty(); },
      300.0))
      << "status '" << runs.front()->at("status") << "', stage '" << runs.front()->at("stage")
      << "'";
  mol::ses_params sp;
  sp.dims = {33, 33, 33};
  const cvc::volume ses_field = mol::ses(runs.front()->app, m, sp);
  for (ComponentRun *run : runs) {
    EXPECT_EQ(run->at("stage"), "");
    EXPECT_EQ(run->at("busy"), "0");
    expect_like(*run, ses_field, sp.probe_radius, "ses");
    // A blur at 2 Å: its surface at the isovalue, 1 (the atoms' spheres).
    run->set("field", "blur");
    run->set("blur.resolution", "2");
    run->set("info.field", "");
    run->be.click = "Run";
  }
  ASSERT_TRUE(until_all(
      runs, [](ComponentRun &r) { return r.at("info.field") == "blur" && r.at("stage").empty(); },
      300.0))
      << "status '" << runs.front()->at("status") << "', stage '" << runs.front()->at("stage")
      << "'";
  mol::blur_params bp;
  bp.resolution = 2.0;
  const cvc::volume blur_field = mol::blur(runs.front()->app, m, bp);
  for (ComponentRun *run : runs) {
    expect_like(*run, blur_field, 1.0, "blur");
    run->take_warnings();
  }
}

} // namespace

// Its own check beside ShippedComponentsLoadClean: the unit is a window and loads with no warning,
// from this tree's copy, bare and with every arg given.
TEST(MolSurfaceComponent, LoadsClean) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  const fs::path file = ariadne_dir() / "components" / "mol" / "surface.ari";
  if (!fs::is_regular_file(file))
    GTEST_SKIP() << "component sources not found at " << file.string();
  cvc::app app;
  cvc::ariadne::register_cvc_uri_handler(app, {ariadne_dir().string()});
  const cvc::ariadne::UriResult src =
      cvc::ariadne::resolve(app, "cvc://components/mol/surface.ari");
  std::error_code ec;
  ASSERT_TRUE(src.ok) << src.error;
  EXPECT_TRUE(fs::equivalent(fs::path(src.canonical), file, ec)) << src.canonical;
  for (const char *args : {"", "\n    args: { source: d0, item: molecule, result: su_out, job: "
                               "app.surface, title: Surfaces, id: surfaces }"}) {
    const cvc::ariadne::LoadResult r =
        cvc::ariadne::load_string(app, std::string("meta: { min_libcvc: \"0.0.0\" }\n"
                                                   "import: cvc://components/mol/surface.ari\n"
                                                   "windows:\n  - include: surface") +
                                           args + "\n");
    ASSERT_TRUE(r.ok) << r.error;
    EXPECT_TRUE(r.schema_issues.empty()) << r.schema_issues.front().text();
    for (const std::string &w : r.warnings)
      ADD_FAILURE() << w;
    ASSERT_FALSE(r.root.children.empty());
    EXPECT_EQ(r.root.children.front().kind, cvc::ariadne::Kind::Window);
  }
}

// The component headless (an AppRuntime and a backend that clicks), over a molecule the app made:
// the atoms come from the state tree, Run starts the field and on_tick's mol-surface-step its
// surface, then puts the mesh and the field beside the molecule and the numbers under info.*.
TEST(MolSurfaceComponent, RunsOnTheAppsMoleculeAndPutsTheSurfaceBeside) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  if (!fs::is_regular_file(ariadne_dir() / "components" / "mol" / "surface.ari"))
    GTEST_SKIP() << "component sources not found";
  cvc::app reader;
  const auto m = std::make_shared<const mol::molecule>(mol::read_molecule(reader, k1grl));
  ASSERT_FALSE(m->atoms.empty());
  ComponentRun run(m);
  run_both({&run}, *m);
  for (const std::string &p : run.problems)
    ADD_FAILURE() << p;
}

// Two apps, each with the component, run at once, their frames interleaved: each gets its own
// surface, the same as the other's (nothing is shared between the apps).
TEST(MolSurfaceComponent, TwoAppsAtOnce) {
  if (!have_yaml())
    GTEST_SKIP() << "libcvc built without yaml-cpp";
  if (!fs::is_regular_file(ariadne_dir() / "components" / "mol" / "surface.ari"))
    GTEST_SKIP() << "component sources not found";
  cvc::app reader;
  const auto m = std::make_shared<const mol::molecule>(mol::read_molecule(reader, k1grl));
  ComponentRun a(m), b(m);
  run_both({&a, &b}, *m);
  for (const std::string &p : a.problems)
    ADD_FAILURE() << "a: " << p;
  for (const std::string &p : b.problems)
    ADD_FAILURE() << "b: " << p;
  EXPECT_EQ(a.at("info.triangles"), b.at("info.triangles"));
  EXPECT_EQ(a.at("info.area"), b.at("info.area"));
  EXPECT_NE(a.output("surface"), nullptr);
  EXPECT_NE(a.output("surface"), b.output("surface")) << "each app's own tree";
}

/*
  Copyright 2026 The University of Texas at Austin
  This file is part of libcvc.
  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/
// cvc::mol in the DSL (cvc/mol/molecule_intrinsics.h), the T10 rows: mol.info at once (its chains
// by whole name, 120 of them longer than one character);
// mol.torsions, mol.blur and mol.view in their three forms on the app's scheduler, cooperative and
// threaded, each giving what the C++ call gives; the docking intrinsics (T4) over a run's table on
// the tree; a bad parameter raising at the call;
// params.defaults; a -start job's keys and result; job.cancel part-way through; and the provider on
// an app, which another app does not see. Runs natively and under node (the ports lane).
#include <chrono>
#include <cmath>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/core/job_intrinsics.h>
#include <cvc/mol/blur.h>
#include <cvc/mol/dock_io.h>
#include <cvc/mol/f2d.h>
#include <cvc/mol/molecule.h>
#include <cvc/mol/molecule_intrinsics.h>
#include <cvc/mol/ses.h>
#include <cvc/mol/skin.h>
#include <cvc/mol/surface.h>
#include <cvc/mol/torsions.h>
#include <cvc/mol/view.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/volume/volume.h>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <string>
#include <thread>

namespace {
namespace se = cvc::state_exec;
namespace mol = cvc::mol;
using steady = std::chrono::steady_clock;

const std::string kRepo = CVC_REPO_DIR;

// A backend that clicks one button, to run an action in a document.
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

// Click Go in a one-button document on `app`, running `action`, and run frames until it has run.
void click_once(cvc::app &app, const std::string &action) {
  cvc::ariadne::Runtime rt(app, "");
  ClickBackend be;
  rt.set_backend(&be);
  rt.set_root(cvc::ariadne::group({cvc::ariadne::button("Go", action)}));
  be.click = "Go";
  for (int i = 0; i < 20; ++i) {
    rt.render();
    rt.drain();
  }
}

class MoleculeIntrinsics : public ::testing::TestWithParam<cvc::sliced_threading> {
protected:
  void SetUp() override {
    se::async_scheduler &sched = app.exec_scheduler();
    ictx.sched = &sched;
    ictx.root = &cvc::state::instance(app);
    ictx.tracker = &tracker;
    ictx.host = &app.exec_async_host();
    ictx.proc = se::make_process();
    ictx.proc->status = se::process_status::ready;
    env = se::builtins::make_default_environment();
    se::register_intrinsics(env, &ictx);
    cvc::register_molecule_intrinsics(env, ictx, app);
    // The ops at this test's threading, over the defaults register_molecule_intrinsics gave.
    cvc::register_job_op(env, ictx, app, cvc::molecule_torsions_op(GetParam()));
    cvc::register_job_op(env, ictx, app, cvc::molecule_blur_op(GetParam()));
    cvc::register_job_op(env, ictx, app, cvc::molecule_colored_blur_op(GetParam()));
    cvc::register_job_op(env, ictx, app, cvc::molecule_ses_op(GetParam()));
    cvc::register_job_op(env, ictx, app, cvc::molecule_surface_op(GetParam()));
    cvc::register_job_op(env, ictx, app, cvc::molecule_skin_op(GetParam()));
    cvc::register_job_op(env, ictx, app, cvc::molecule_populate_op(GetParam()));
    cvc::register_job_op(env, ictx, app, cvc::molecule_view_op(GetParam()));
    const std::string f = kRepo + "/examples/data/molecules/1grl.pdb";
    std::ifstream in(f, std::ios::binary);
    m = std::make_shared<const mol::molecule>(mol::read_pdb(in, {}, f));
    app.root()("doc.mol").data(boost::any(m));
  }
  int run(const std::string &program) {
    se::execute_options eo;
    eo.env = env;
    return app.exec_scheduler().execute(program, eo);
  }
  template <class Pred> bool pump_until(Pred pred, double seconds = 120.0) {
    const auto t0 = steady::now();
    se::async_scheduler &sched = app.exec_scheduler();
    while (!pred()) {
      if (std::chrono::duration<double>(steady::now() - t0).count() > seconds)
        return false;
      sched.drain_ingress();
      sched.wake_awaiting();
      sched.sync_step();
      sched.sync_run(200000, 0.1);
      std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return true;
  }
  bool finished(int pid) {
    const auto info = app.exec_scheduler().get_process_info(pid);
    return !info || se::is_finished(info->status);
  }
  std::string exit_error(int pid) {
    const auto info = app.exec_scheduler().get_process_info(pid);
    return info ? info->exit_error.value_or(std::string()) : std::string("(reaped)");
  }
  std::string key(const std::string &k) { return app.root()(k).value(); }
  // What a program stored at `k` with state-data-set (a DSL value holding a data object), or a
  // job wrote as its result: the T inside, held either way.
  template <class T> std::shared_ptr<const T> data(const std::string &k) {
    boost::any a = app.root()(k).data();
    if (const se::value_t *v = boost::any_cast<se::value_t>(&a))
      if (const se::data_object_ptr *obj = std::get_if<se::data_object_ptr>(&v->v))
        a = (*obj)->payload;
    if (const auto *p = boost::any_cast<std::shared_ptr<const T>>(&a))
      return *p;
    if (const auto *t = boost::any_cast<T>(&a))
      return std::make_shared<const T>(*t);
    return nullptr;
  }

  cvc::app app;
  se::memory_tracker tracker;
  se::intrinsics_context ictx;
  se::environment_ptr env;
  std::shared_ptr<const mol::molecule> m;
};

} // namespace

TEST_P(MoleculeIntrinsics, InfoAtOnce) {
  const int pid = run("(let ((i (mol.info \"doc.mol\")))"
                      "  (state-set \"r.atoms\" (get-attr i \"atoms\"))"
                      "  (state-set \"r.chains\" (length (get-attr i \"chains\")))"
                      "  (state-set \"r.helices\" (get-attr i \"helices\"))"
                      "  (state-set \"r.id\" (get-attr i \"id\"))"
                      "  (state-set \"r.bounds\" (length (get-attr i \"bounds\"))))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.atoms"), "4186");
  EXPECT_EQ(key("r.chains"), "1"); // a list: the 1995 file's one chain, blank
  EXPECT_EQ(key("r.helices"), "19");
  EXPECT_EQ(key("r.id"), "1GRL");
  EXPECT_EQ(key("r.bounds"), "6");
  // Not a molecule: a TypeError-like failure naming the call.
  const int bad = run("(mol.info \"doc.nothing\")");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("mol.info"), std::string::npos) << exit_error(bad);
}

// A molecule read from mmCIF is, to the DSL, the one read from the same entry's PDB file:
// mol.info's every field and mol.torsions' residues (3PTB: insertion codes, hetero groups, both
// kinds of sheet and helix; src/cvc/tests/data/mmcif).
TEST_P(MoleculeIntrinsics, MmcifIsThePdbToTheDsl) {
  const std::string base = kRepo + "/src/cvc/tests/data/mmcif/3ptb";
  std::ifstream pdb_in(base + ".pdb", std::ios::binary), cif_in(base + ".cif", std::ios::binary);
  app.root()("doc.pdb").data(
      boost::any(std::make_shared<const mol::molecule>(mol::read_pdb(pdb_in, {}, base + ".pdb"))));
  app.root()("doc.cif").data(boost::any(
      std::make_shared<const mol::molecule>(mol::read_mmcif(cif_in, {}, base + ".cif"))));
  // The first residue with an insertion code, and the one after it.
  std::ifstream again(base + ".cif", std::ios::binary);
  const std::vector<mol::residue_torsions> ts = mol::torsions(mol::read_mmcif(again));
  std::size_t inserted = 0;
  while (inserted < ts.size() && ts[inserted].insertion == ' ')
    ++inserted;
  ASSERT_LT(inserted + 1, ts.size());
  const std::vector<std::string> fields = {"id",     "title",    "atoms",   "models",
                                           "chains", "residues", "helices", "sheets",
                                           "turns",  "hetero",   "bounds"};
  // Each field is stored as unparse writes it (a string quoted), so a residue with no insertion
  // code stores "" and every key below holds text.
  std::string program = "(begin";
  for (const char *which : {"pdb", "cif"}) {
    const std::string w = which;
    program += " (let ((i (mol.info \"doc." + w + "\")) (ts (mol.torsions \"doc." + w + "\")))";
    for (const std::string &f : fields)
      program += " (state-set \"r." + w + "." + f + "\" (unparse (get-attr i \"" + f + "\")))";
    program += " (state-set \"r." + w + ".torsions\" (length ts))";
    for (const std::size_t k : {std::size_t(0), inserted, inserted + 1})
      for (const char *f : {"seq", "insertion", "residue", "phi", "psi"})
        program += " (state-set \"r." + w + "." + std::to_string(k) + "." + f +
                   "\" (unparse (get-attr" + " (nth ts " + std::to_string(k) + ") \"" + f + "\")))";
    program += ")";
  }
  program += ")";
  const int pid = run(program);
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  ASSERT_EQ(exit_error(pid), "");
  std::vector<std::string> keys(fields);
  keys.push_back("torsions");
  for (const std::size_t k : {std::size_t(0), inserted, inserted + 1})
    for (const char *f : {"seq", "insertion", "residue", "phi", "psi"})
      keys.push_back(std::to_string(k) + "." + f);
  for (const std::string &k : keys) {
    SCOPED_TRACE(k);
    EXPECT_FALSE(key("r.cif." + k).empty());
    EXPECT_EQ(key("r.pdb." + k), key("r.cif." + k));
  }
  EXPECT_EQ(key("r.cif.atoms"), "1701");
  EXPECT_EQ(key("r.cif.hetero"), "72");
  EXPECT_EQ(key("r.cif.helices"), "3");
  EXPECT_EQ(key("r.cif.sheets"), "14");
  EXPECT_EQ(key("r.cif.torsions"), std::to_string(ts.size()));
  EXPECT_NE(key("r.cif." + std::to_string(inserted) + ".insertion").find('A'), std::string::npos);
}

// 120 chains C0 .. C119 (data/mmcif/long_chains.cif), past the 90 a PDB file's one-character
// column keeps apart: mol.info lists every whole name in file order, counts a residue each, and
// mol.torsions names each residue's chain whole.
TEST_P(MoleculeIntrinsics, InfoListsEveryLongChainWhole) {
  const std::string f = kRepo + "/src/cvc/tests/data/mmcif/long_chains.cif";
  std::ifstream in(f, std::ios::binary);
  ASSERT_TRUE(in) << f;
  app.root()("doc.long")
      .data(boost::any(std::make_shared<const mol::molecule>(mol::read_mmcif(in, {}, f))));
  const int pid = run("(let ((i (mol.info \"doc.long\")) (ts (mol.torsions \"doc.long\")))"
                      "  (state-set \"r.n\" (length (get-attr i \"chains\")))"
                      "  (state-set \"r.c0\" (nth (get-attr i \"chains\") 0))"
                      "  (state-set \"r.c95\" (nth (get-attr i \"chains\") 95))"
                      "  (state-set \"r.c119\" (nth (get-attr i \"chains\") 119))"
                      "  (state-set \"r.residues\" (get-attr i \"residues\"))"
                      "  (state-set \"r.torsions\" (length ts))"
                      "  (state-set \"r.t95\" (get-attr (nth ts 95) \"chain\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  ASSERT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.n"), "120");
  EXPECT_EQ(key("r.c0"), "C0");
  EXPECT_EQ(key("r.c95"), "C95");
  EXPECT_EQ(key("r.c119"), "C119");
  EXPECT_EQ(key("r.residues"), "120");
  EXPECT_EQ(key("r.torsions"), "120");
  EXPECT_EQ(key("r.t95"), "C95");
}

TEST_P(MoleculeIntrinsics, TorsionsWaitAndStart) {
  const std::vector<mol::residue_torsions> want = mol::torsions(*m);
  const int pid = run("(let ((ts (mol.torsions \"doc.mol\")))"
                      "  (state-set \"r.n\" (length ts))"
                      "  (state-set \"r.kind\" (get-attr (nth ts 1) \"kind\"))"
                      "  (state-set \"r.seq\" (get-attr (nth ts 1) \"seq\"))"
                      "  (state-set \"r.phi0\" (if (get-attr (nth ts 0) \"phi\") \"set\" \"nil\"))"
                      "  (state-set \"r.phi1\" (get-attr (nth ts 1) \"phi\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.n"), std::to_string(want.size()));
  EXPECT_EQ(key("r.kind"), "amino_acid");
  EXPECT_EQ(key("r.seq"), std::to_string(want[1].residue_seq));
  EXPECT_EQ(key("r.phi0"), "nil"); // the chain's first residue has no phi
  EXPECT_NEAR(std::stod(key("r.phi1")), want[1].phi, 1e-9);
  // -start: the keys under the target, and the result there once done.
  const int caller = run("(state-set \"r.pid\" (mol.torsions-start \"doc.mol\" \"job\"))");
  ASSERT_TRUE(pump_until([&] { return finished(caller); }));
  EXPECT_FALSE(key("r.pid").empty());
  ASSERT_TRUE(pump_until([&] { return key("job.busy") == "0" && key("job.status") == "done"; }))
      << key("job.status");
  EXPECT_EQ(key("job.progress"), "100");
  const int reader = run("(state-set \"r.started\" (length (state-data-get \"job.result\")))");
  ASSERT_TRUE(pump_until([&] { return finished(reader); }));
  EXPECT_EQ(key("r.started"), std::to_string(want.size()));
}

TEST_P(MoleculeIntrinsics, BlurIsTheBlur) {
  mol::blur_params p;
  p.resolution = 2.0;
  p.blobbiness = -0.5;
  const cvc::volume want = mol::blur(app, *m, p);
  const int pid = run("(state-data-set \"r.vol\" (mol.blur \"doc.mol\" "
                      "(dict \"resolution\" 2.0 \"blobbiness\" -0.5)))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  const auto v = data<cvc::volume>("r.vol");
  ASSERT_TRUE(v);
  EXPECT_EQ(v->XDim(), want.XDim());
  EXPECT_EQ(v->YDim(), want.YDim());
  EXPECT_EQ(v->ZDim(), want.ZDim());
  EXPECT_EQ((*v)(5, 7, 9), want(5, 7, 9));
  // A bad parameter raises at the call.
  const int bad = run("(mol.blur \"doc.mol\" (dict \"blobbiness\" 2.0))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("blobbiness"), std::string::npos) << exit_error(bad);
  // The table's defaults.
  const int defs =
      run("(state-set \"r.b\" (get-attr (params.defaults \"mol.blur\") \"blobbiness\"))");
  ASSERT_TRUE(pump_until([&] { return finished(defs); }));
  EXPECT_NEAR(std::stod(key("r.b")), -2.3442, 1e-12);
}

// T1 part 2: a function and a box through mol.blur, and mol.colored-blur's four volumes.
TEST_P(MoleculeIntrinsics, ColoredBlurIsTheBlurWithColours) {
  mol::blur_params p;
  p.resolution = 3.0;
  p.function = mol::blur_function::charge;
  p.color_by = "chain";
  const mol::colored_density want = mol::blur_with_colors(app, *m, p);
  const int pid = run("(let ((d (mol.colored-blur \"doc.mol\" (dict \"resolution\" 3.0 "
                      "\"function\" \"charge\" \"color_by\" \"chain\"))))"
                      "  (state-data-set \"r.density\" (get-attr d \"density\"))"
                      "  (state-data-set \"r.green\" (get-attr d \"green\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  const auto d = data<cvc::volume>("r.density");
  const auto g = data<cvc::volume>("r.green");
  ASSERT_TRUE(d && g);
  EXPECT_EQ(d->XDim(), want.density.XDim());
  EXPECT_EQ((*d)(4, 5, 6), want.density(4, 5, 6));
  EXPECT_EQ((*g)(4, 5, 6), want.colors.green(4, 5, 6));
  // A box through mol.blur.
  const int boxed = run("(state-data-set \"r.boxed\" (mol.blur \"doc.mol\" "
                        "(dict \"resolution\" 2.0 \"box\" (list -10 -10 -10 10 10 10))))");
  ASSERT_TRUE(pump_until([&] { return finished(boxed); }));
  EXPECT_EQ(exit_error(boxed), "");
  const auto b = data<cvc::volume>("r.boxed");
  ASSERT_TRUE(b);
  EXPECT_EQ(b->XDim(), 13u); // 20 / 2 + 3
  // mol.colored-blur without color_by raises at the call.
  const int bad = run("(mol.colored-blur \"doc.mol\" (dict \"resolution\" 3.0))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("color"), std::string::npos) << exit_error(bad);
}

// T1 part 2: mol.ses is ses().
TEST_P(MoleculeIntrinsics, SesIsTheSes) {
  mol::ses_params p;
  p.dims = {20, 20, 20};
  const cvc::volume want = mol::ses(app, *m, p);
  const int pid =
      run("(state-data-set \"r.ses\" (mol.ses \"doc.mol\" (dict \"dims\" (list 20 20 20))))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  const auto v = data<cvc::volume>("r.ses");
  ASSERT_TRUE(v);
  EXPECT_EQ(v->XDim(), 20u);
  EXPECT_EQ((*v)(9, 10, 11), want(9, 10, 11));
  const int bad = run("(mol.ses \"doc.mol\" (dict \"probe_radius\" -1.0))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("probe_radius"), std::string::npos) << exit_error(bad);
}

// T1 part 2: mol.surface is surface() of a field: mol.ses's passed on, and one at a state path.
TEST_P(MoleculeIntrinsics, SurfaceIsTheSurface) {
  mol::ses_params sp;
  sp.dims = {20, 20, 20};
  const cvc::volume field = mol::ses(app, *m, sp);
  mol::surface_params p;
  p.mesh = mol::surface_meshing_available();
  const mol::molecular_surface want = mol::surface(field, p);
  const int pid = run(std::string("(let ((s (mol.surface (mol.ses \"doc.mol\" (dict \"dims\" ") +
                      "(list 20 20 20))) (dict \"mesh\" " + (p.mesh ? "1" : "0") + "))))" +
                      "  (state-set \"r.area\" (get-attr s \"area\"))"
                      "  (state-set \"r.volume\" (get-attr s \"volume\"))"
                      "  (state-set \"r.triangles\" (get-attr s \"triangles\"))"
                      "  (state-data-set \"r.mesh\" (get-attr s \"mesh\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_NEAR(std::stod(key("r.area")), want.area, 1e-5 * want.area);
  EXPECT_NEAR(std::stod(key("r.volume")), want.volume, 1e-5 * want.volume);
  EXPECT_EQ(key("r.triangles"), std::to_string(want.mesh.num_tris()));
  const auto g = data<cvc::geometry>("r.mesh");
  ASSERT_TRUE(g);
  EXPECT_EQ(g->tris().size(), want.mesh.tris().size());

  app.root()("doc.field").data(boost::any(std::make_shared<const cvc::volume>(field)));
  const int path = run("(state-set \"r.area2\" (get-attr (mol.surface \"doc.field\" "
                       "(dict \"mesh\" 0)) \"area\"))");
  ASSERT_TRUE(pump_until([&] { return finished(path); }));
  EXPECT_EQ(exit_error(path), "");
  EXPECT_NEAR(std::stod(key("r.area2")), want.area, 1e-5 * want.area);
  const int bad = run("(mol.surface \"doc.field\" (dict \"isovalue\" \"high\"))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("isovalue"), std::string::npos) << exit_error(bad);
}

// T1 part 2: mol.skin is skin_points and mol.populate populate_skin; their points are a data
// object mol.f2d takes.
TEST_P(MoleculeIntrinsics, SkinIsTheSkin) {
  // An octahedron around the molecule, its faces wound outwards: normals made from them.
  const std::array<double, 6> b = m->bounds();
  const double c[3] = {(b[0] + b[3]) / 2, (b[1] + b[4]) / 2, (b[2] + b[5]) / 2};
  const double s = (b[3] - b[0]) + (b[4] - b[1]) + (b[5] - b[2]);
  cvc::geometry oct;
  const double v[6][3] = {{s, 0, 0}, {-s, 0, 0}, {0, s, 0}, {0, -s, 0}, {0, 0, s}, {0, 0, -s}};
  for (const auto &p : v)
    oct.points().push_back({{c[0] + p[0], c[1] + p[1], c[2] + p[2]}});
  const int t[8][3] = {{0, 2, 4}, {2, 1, 4}, {1, 3, 4}, {3, 0, 4},
                       {2, 0, 5}, {1, 2, 5}, {3, 1, 5}, {0, 3, 5}};
  for (const auto &f : t)
    oct.tris().push_back(
        {{static_cast<cvc::geometry::index_t>(f[0]), static_cast<cvc::geometry::index_t>(f[1]),
          static_cast<cvc::geometry::index_t>(f[2])}});
  app.root()("doc.surface").data(boost::any(std::make_shared<const cvc::geometry>(oct)));
  const mol::f2d_points want = mol::skin_points(*m, oct, {});
  const int pid =
      run("(let ((k (mol.skin \"doc.mol\" \"doc.surface\" (dict \"clash_distance\" 1.1))))"
          "  (state-data-set \"r.points\" (get-attr k \"points\"))"
          "  (state-set \"r.counts\" (str-concat (str (get-attr k \"interior\")) \" \""
          "    (str (get-attr k \"skin\"))))"
          "  (state-set \"r.f2d\" (get-attr (mol.f2d \"doc.mol\" (get-attr k \"points\"))"
          "    \"skin\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  const auto pts = data<mol::f2d_points>("r.points");
  ASSERT_TRUE(pts);
  ASSERT_EQ(pts->points.size(), want.points.size());
  EXPECT_EQ(pts->points.back().x, want.points.back().x);
  EXPECT_EQ(key("r.counts"), std::to_string(m->atoms.size()) + " 6");
  EXPECT_EQ(key("r.f2d"), "6");

  mol::populate_params pp;
  pp.dims = {24, 24, 24};
  pp.seed = 5;
  const mol::populated_skin grid = mol::populate_skin(*m, pp);
  const int pop =
      run("(let ((g (mol.populate \"doc.mol\" (dict \"dims\" (list 24 24 24) \"seed\" 5))))"
          "  (state-data-set \"r.grid\" (get-attr g \"points\"))"
          "  (state-set \"r.cells\" (str-concat (str (get-attr g \"skin\")) \" \""
          "    (str (get-attr g \"boundary\")))))");
  ASSERT_TRUE(pump_until([&] { return finished(pop); }));
  EXPECT_EQ(exit_error(pop), "");
  const auto g = data<mol::f2d_points>("r.grid");
  ASSERT_TRUE(g);
  ASSERT_EQ(g->points.size(), grid.points.points.size());
  for (std::size_t i = 0; i < g->points.size(); ++i)
    ASSERT_EQ(g->points[i].x, grid.points.points[i].x) << i;
  EXPECT_EQ(key("r.cells"),
            std::to_string(grid.skin.size()) + " " + std::to_string(grid.boundary.size()));

  const int bad = run("(mol.populate \"doc.mol\" (dict \"dims\" (list 24 24)))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("dims"), std::string::npos) << exit_error(bad);
}

// T1 part 2: mol.f2d is make_f2d, in memory: the records and their molecule as data objects, the
// counts as numbers; the points a list, or a data object at a state path.
TEST_P(MoleculeIntrinsics, F2dIsMakeF2d) {
  const mol::atom &a0 = m->atoms[0];
  const mol::f2d_points pts{{{true, a0.x, a0.y, a0.z}, {false, 1, 2, 3}}};
  const mol::f2d_molecule want = mol::make_f2d(*m, pts, {});
  std::ostringstream xyz;
  xyz.precision(17);
  xyz << "(list (list \"I\" " << a0.x << " " << a0.y << " " << a0.z << ") (list \"E\" 1 2 3))";
  const int pid = run("(let ((f (mol.f2d \"doc.mol\" " + xyz.str() +
                      " (dict \"role\" \"receptor\"))))"
                      "  (state-data-set \"r.f2d\" (get-attr f \"f2d\"))"
                      "  (state-data-set \"r.atoms\" (get-attr f \"molecule\"))"
                      "  (state-set \"r.counts\" (str-concat (str (get-attr f \"records\")) \" \""
                      "    (str (get-attr f \"interior\")) \" \" (str (get-attr f \"skin\")))))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  const auto f = data<mol::f2d_molecule>("r.f2d");
  ASSERT_TRUE(f);
  EXPECT_EQ(f->kinds, want.kinds);
  ASSERT_EQ(f->size(), 2u); // atom 0, then the skin atom
  EXPECT_EQ(f->atoms.atoms[1].name, "O");
  const auto atoms = data<mol::molecule>("r.atoms");
  ASSERT_TRUE(atoms);
  EXPECT_EQ(atoms->atoms.size(), 2u);
  EXPECT_EQ(key("r.counts"), "2 1 1");

  // Points a program put on the tree, as a data: entry's f2d_points would be.
  app.root()("doc.pts").data(boost::any(std::make_shared<const mol::f2d_points>(pts)));
  const int path = run("(state-data-set \"r.f2d2\" (get-attr (mol.f2d \"doc.mol\" \"doc.pts\") "
                       "\"f2d\"))");
  ASSERT_TRUE(pump_until([&] { return finished(path); }));
  EXPECT_EQ(exit_error(path), "");
  const auto f2 = data<mol::f2d_molecule>("r.f2d2");
  ASSERT_TRUE(f2);
  EXPECT_EQ(f2->kinds, want.kinds);

  const int bad = run("(mol.f2d \"doc.mol\" (list (list \"X\" 0 0 0)))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("kind"), std::string::npos) << exit_error(bad);
  const int wrong = run("(mol.f2d \"doc.mol\" \"doc.mol\")"); // a molecule, not points
  ASSERT_TRUE(pump_until([&] { return finished(wrong); }));
  EXPECT_NE(exit_error(wrong).find("argument 2"), std::string::npos) << exit_error(wrong);
}

TEST_P(MoleculeIntrinsics, ViewAsyncGivesTheMeshes) {
  mol::view_params p;
  p.style = mol::view_style::cartoon;
  const mol::molecule_view want = mol::build_view(app, m, p);
  const int pid = run("(let ((f (mol.view-async \"doc.mol\" (dict \"style\" \"cartoon\"))))"
                      "  (state-set \"r.between\" \"ran\")"
                      "  (let ((v (await f)))"
                      "    (state-set \"r.residues\" (get-attr v \"residues\"))"
                      "    (state-data-set \"r.cartoon\" (get-attr v \"cartoon\"))))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.between"), "ran");
  EXPECT_EQ(key("r.residues"), std::to_string(want.residues));
  const auto g = data<cvc::geometry>("r.cartoon");
  ASSERT_TRUE(g);
  EXPECT_EQ(g->tris().size(), want.cartoon.tris().size());
}

TEST_P(MoleculeIntrinsics, CancelPartWay) {
  // A big molecule: 1GRL eight times over, so the view's build spans many slices.
  mol::molecule big = *m;
  for (int k = 1; k < 8; ++k)
    for (mol::atom a : m->atoms) {
      a.x += 80.0 * k;
      a.model = 0;
      big.atoms.push_back(a);
    }
  app.root()("doc.big").data(boost::any(std::make_shared<const mol::molecule>(std::move(big))));
  const int caller = run("(state-set \"r.pid\" (mol.view-start \"doc.big\" "
                         "(dict \"sphere_mesh\" true \"sphere_detail\" 3) \"big\"))");
  ASSERT_TRUE(pump_until([&] { return finished(caller); }));
  ASSERT_TRUE(pump_until([&] { return key("big.busy") == "1"; }));
  const int canceller = run("(state-set \"r.cancelled\" (job.cancel (int (state-get \"r.pid\"))))");
  ASSERT_TRUE(pump_until([&] { return finished(canceller); }));
  ASSERT_TRUE(pump_until([&] { return key("big.busy") == "0"; }));
  EXPECT_EQ(key("big.status"), "cancelled");
  EXPECT_FALSE(data<cvc::geometry>("big.result"));
}

// An Ariadne action reads a molecule on the tree through the app's own provider; another app's
// documents never got it.
TEST(MoleculeAriadne, AnActionReadsAMoleculeThroughTheAppsOwnProvider) {
  const std::string action =
      "(state-set \"doc.atoms\" (get-attr (mol.info \"doc.mol\") \"atoms\"))";
  mol::molecule three;
  three.atoms.resize(3);
  cvc::app with, without;
  for (cvc::app *a : {&with, &without})
    a->root()("doc.mol").data(boost::any(std::make_shared<const mol::molecule>(three)));
  cvc::install_molecule_intrinsics(with);
  cvc::install_molecule_intrinsics(with); // keyed: a second install replaces the first
  click_once(with, action);
  EXPECT_EQ(with.root()("doc.atoms").value(), "3");
  click_once(without, action);
  EXPECT_TRUE(without.root()("doc.atoms").value().empty());
  cvc::ariadne::clear_action_intrinsics(with);
}

// ---- docking (cvc/mol/dock.h, dock_io.h; T4) ----

// mol.dock-params gives the complex type's preset, and mol.dock-input the .inp a service writes.
TEST_P(MoleculeIntrinsics, DockParamsAndInput) {
  const int pid = run("(let ((p (mol.dock-params (dict \"complex\" \"enzyme\"))))"
                      "  (state-set \"r.cc\" (str (get-attr p \"core_core_weight\")))"
                      "  (state-set \"r.ss\" (str (get-attr p \"skin_skin_weight\")))"
                      "  (state-set \"r.peaks\" (str (get-attr p \"peaks_per_rotation\")))"
                      "  (state-set \"r.complex\" (get-attr p \"complex\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_DOUBLE_EQ(std::stod(key("r.cc")), 5.0);
  EXPECT_DOUBLE_EQ(std::stod(key("r.ss")), 0.78);
  EXPECT_EQ(key("r.peaks"), "2");
  EXPECT_EQ(key("r.complex"), "enzyme");

  const int inp =
      run("(let ((i (mol.dock-input (dict \"complex\" \"enzyme\" \"threads\" 8)"
          "                         (dict \"receptor_f2d\" \"r.f2d\" \"ligand_f2d\" \"l.f2d\""
          "                               \"output\" \"r_out.txt\""
          "                               \"extra\" (dict \"numFreq\" \"64\")))))"
          "  (state-set \"r.text\" (get-attr i \"text\"))"
          "  (state-set \"r.receptor\" (get-attr (get-attr i \"files\") \"receptor_f2d\"))"
          "  (state-data-set \"r.input\" (get-attr i \"input\")))");
  ASSERT_TRUE(pump_until([&] { return finished(inp); }));
  EXPECT_EQ(exit_error(inp), "");
  EXPECT_EQ(key("r.receptor"), "r.f2d");
  const std::string text = key("r.text");
  EXPECT_NE(text.find("complexType E"), std::string::npos) << text;
  EXPECT_NE(text.find("numThreads 8"), std::string::npos) << text;
  EXPECT_NE(text.find("staticMolecule r.f2d"), std::string::npos) << text;
  EXPECT_NE(text.find("numFreq 64"), std::string::npos) << text;
  const std::shared_ptr<const mol::dock_input> in = data<mol::dock_input>("r.input");
  ASSERT_TRUE(in);
  EXPECT_EQ(in->params.threads, 8);
  EXPECT_EQ(in->inputs.output, "r_out.txt");
  // A file the struct does not name, and a parameter it does not have, each say so.
  const int bad = run("(mol.dock-input (dict \"complex\" \"enzyme\") (dict \"nope\" \"x\"))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("unknown file"), std::string::npos) << exit_error(bad);
  const int worse = run("(mol.dock-params (dict \"nope\" 1))");
  ASSERT_TRUE(pump_until([&] { return finished(worse); }));
  EXPECT_NE(exit_error(worse).find("mol.dock-params"), std::string::npos) << exit_error(worse);
}

// mol.dock-read parses a table a document holds, and mol.dock-read-input a .inp's text.
TEST_P(MoleculeIntrinsics, DockReadFromText) {
  const int pid =
      run("(let ((r (mol.dock-read (string.join (list"
          "   \"# OUTPUT FORMAT: 3\" \"#\\t COLNAME rank int \" \"#\\t COLNAME score float \""
          "   \"#\\t COLNAME rmsd float \" \"# START PEAKS\" \"2 10.5 8.25 \" \"1 20.5 1.5 \""
          "   \"# END PEAKS\" \"\") \"\\n\"))))"
          "  (state-set \"r.count\" (str (get-attr r \"count\")))"
          "  (state-set \"r.reranked\" (str (get-attr r \"reranked\")))"
          "  (state-data-set \"r.poses\" (get-attr r \"poses\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.count"), "2");
  const std::shared_ptr<const mol::dock_results> r = data<mol::dock_results>("r.poses");
  ASSERT_TRUE(r);
  ASSERT_EQ(r->poses.size(), 2u);
  EXPECT_EQ(r->poses[0].rank, 1); // best first, where the file writes them worst first
  EXPECT_DOUBLE_EQ(r->poses[0].score, 20.5);

  const int inp = run("(let ((i (mol.dock-read-input \"complexType G\\nnumRot 7\\n\")))"
                      "  (state-set \"r.rot\" (str (get-attr (get-attr i \"params\") "
                      "\"rotations\")))"
                      "  (state-set \"r.kind\" (get-attr (get-attr i \"params\") "
                      "\"complex\")))");
  ASSERT_TRUE(pump_until([&] { return finished(inp); }));
  EXPECT_EQ(exit_error(inp), "");
  EXPECT_EQ(key("r.rot"), "7");
  EXPECT_EQ(key("r.kind"), "generic");
  // A table with no peaks says what is wrong, at the call.
  const int bad = run("(mol.dock-read \"# nothing\\n\")");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("mol.dock-read"), std::string::npos) << exit_error(bad);
}

// A run's table on the tree, as a document's data: entry puts it there (as: dock_results), read
// through the intrinsics the dock_results component is built on.
TEST_P(MoleculeIntrinsics, DockResultsOnTheTree) {
  std::ifstream golden(kRepo + "/src/cvc/tests/data/f2dock-goldens/1ACB_smoke_out.txt",
                       std::ios::binary);
  ASSERT_TRUE(golden.good());
  app.root()("doc.run.poses")
      .data(boost::any(std::make_shared<const mol::dock_results>(
          mol::read_dock_results(golden, "1ACB_smoke_out.txt"))));

  const int pid = run("(let ((r (mol.dock-results \"doc.run.poses\")))"
                      "  (state-set \"r.count\" (str (get-attr r \"count\")))"
                      "  (state-set \"r.reranked\" (str (get-attr r \"reranked\")))"
                      "  (state-set \"r.columns\" (str (get-attr (get-attr r \"statistics\")"
                      "                                          \"columns\")))"
                      "  (state-set \"r.best\" (str (get-attr (get-attr r \"statistics\")"
                      "                                       \"best_rank\")))"
                      "  (state-set \"r.threads\" (get-attr (get-attr (get-attr r \"statistics\")"
                      "                                               \"parameters\")"
                      "                                    \"numThreads\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.count"), "54");
  EXPECT_EQ(key("r.columns"), "32");
  EXPECT_EQ(key("r.best"), "18");
  EXPECT_EQ(key("r.threads"), "1");

  // The page the component's table shows, and one pose by its rank.
  const int page = run("(let ((rows (mol.dock-poses \"doc.run.poses\" 0 3)))"
                       "  (state-set \"r.rows\" (str (length rows)))"
                       "  (state-set \"r.first\" (str (get-attr (nth rows 0) \"rank\")))"
                       "  (state-set \"r.third\" (str (get-attr (nth rows 2) \"rank\")))"
                       "  (state-set \"r.score\" (str (get-attr (nth rows 0) \"score\")))"
                       "  (state-set \"r.mat\" (str (length (get-attr (nth rows 0) "
                       "\"transform\")))))");
  ASSERT_TRUE(pump_until([&] { return finished(page); }));
  EXPECT_EQ(exit_error(page), "");
  EXPECT_EQ(key("r.rows"), "3");
  EXPECT_EQ(key("r.first"), "1");
  EXPECT_EQ(key("r.third"), "3");
  EXPECT_EQ(key("r.mat"), "12");
  EXPECT_NEAR(std::stod(key("r.score")), 85.06497, 1e-5);
  // Past the end: no rows, and no error.
  const int past = run("(state-set \"r.none\" (str (length (mol.dock-poses \"doc.run.poses\" "
                       "1000 10))))");
  ASSERT_TRUE(pump_until([&] { return finished(past); }));
  EXPECT_EQ(exit_error(past), "");
  EXPECT_EQ(key("r.none"), "0");

  // The pose of a rank, applied to the ligand: what Show does in the component.
  const int show = run("(let ((p (mol.dock-pose \"doc.run.poses\" 18)))"
                       "  (state-set \"r.rmsd\" (str (get-attr p \"rmsd\")))"
                       "  (let ((posed (mol.apply-pose \"doc.mol\" p)))"
                       "    (state-set \"r.atoms\" (str (get-attr posed \"atoms\")))"
                       "    (state-data-set \"r.posed\" (get-attr posed \"molecule\"))))");
  ASSERT_TRUE(pump_until([&] { return finished(show); }));
  EXPECT_EQ(exit_error(show), "");
  EXPECT_NEAR(std::stod(key("r.rmsd")), 16.1, 1e-6);
  EXPECT_EQ(key("r.atoms"), "4186");
  const std::shared_ptr<const mol::molecule> posed = data<mol::molecule>("r.posed");
  ASSERT_TRUE(posed);
  ASSERT_EQ(posed->atoms.size(), m->atoms.size());
  EXPECT_NE(posed->atoms[0].x, m->atoms[0].x); // it moved
  EXPECT_EQ(posed->atoms[0].name, m->atoms[0].name);
  // The same pose as a bare list of twelve, and the RMSD between two molecules.
  const int bare = run("(let ((posed (mol.apply-pose \"doc.mol\""
                       "              (list 1 0 0 3 0 1 0 0 0 0 1 4))))"
                       "  (state-data-set \"r.shifted\" (get-attr posed \"molecule\"))"
                       "  (state-set \"r.moved\" (str (mol.pose-rmsd \"doc.mol\" "
                       "(get-attr posed \"molecule\")))))");
  ASSERT_TRUE(pump_until([&] { return finished(bare); }));
  EXPECT_EQ(exit_error(bare), "");
  EXPECT_NEAR(std::stod(key("r.moved")), 5.0, 1e-9);
  EXPECT_DOUBLE_EQ(mol::pose_rmsd(*m, *m), 0.0);

  // A rank the run has not got is nil, not an error; a pose that is not twelve numbers says so.
  const int none = run("(state-set \"r.missing\" (if (is-null (mol.dock-pose "
                       "\"doc.run.poses\" 99)) \"nil\" \"something\"))");
  ASSERT_TRUE(pump_until([&] { return finished(none); }));
  EXPECT_EQ(exit_error(none), "");
  EXPECT_EQ(key("r.missing"), "nil");
  const int bad = run("(mol.apply-pose \"doc.mol\" (list 1 2 3))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("twelve"), std::string::npos) << exit_error(bad);
  const int worse = run("(mol.dock-results \"doc.mol\")"); // a molecule is not a run's results
  ASSERT_TRUE(pump_until([&] { return finished(worse); }));
  EXPECT_NE(exit_error(worse).find("mol.dock-results"), std::string::npos) << exit_error(worse);
}

INSTANTIATE_TEST_SUITE_P(Threading, MoleculeIntrinsics,
                         ::testing::Values(cvc::sliced_threading::cooperative,
                                           cvc::sliced_threading::threaded));

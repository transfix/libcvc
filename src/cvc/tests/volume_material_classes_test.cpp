/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::material_classes (cvc/volume/material_classes.h) and volume.materials in the DSL
// (cvc/volume/material_classes_intrinsics.h): the EM finds known materials in synthetic volumes
// (a CT-like one in HU with roles, an integer one with one bin per value, an MR-like one without
// roles), from either initialisation and with either mixing; small budgets give the same result as
// one step; a constant volume is one class; bad inputs throw; the DSL's three forms on the app's
// scheduler; install_material_classes_intrinsics is one app's alone, and two apps classify
// independently.

#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cvc/ariadne/ariadne.h>
#include <cvc/core/app.h>
#include <cvc/core/job_intrinsics.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/volume/material_classes.h>
#include <cvc/volume/material_classes_intrinsics.h>
#include <cvc/volume/volume.h>
#include <gtest/gtest.h>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace se = cvc::state_exec;

namespace {

// A volume of slabs along x, slab s holding means[s] plus Gaussian noise; `truth` gets each voxel's
// slab. Float unless `as` says otherwise (values rounded and clamped for an integer type).
cvc::volume slabs(cvc::app &app, const std::vector<double> &means, double noise, std::uint64_t n,
                  std::vector<int> *truth, cvc::data_type as = cvc::Float, std::uint32_t seed = 7) {
  const std::uint64_t nx = n * means.size(), ny = n, nz = n;
  cvc::volume v(app, cvc::dimension(nx, ny, nz), as, cvc::bounding_box(0, 0, 0, 1, 1, 1));
  std::mt19937 rng(seed);
  std::normal_distribution<double> g(0.0, noise);
  if (truth)
    truth->assign(nx * ny * nz, 0);
  for (std::uint64_t z = 0; z < nz; ++z)
    for (std::uint64_t y = 0; y < ny; ++y)
      for (std::uint64_t x = 0; x < nx; ++x) {
        const std::size_t s = std::size_t(x / n);
        double val = means[s] + g(rng);
        if (as != cvc::Float)
          val = std::max(0.0, std::min(255.0, std::round(val)));
        v(x, y, z, val);
        if (truth)
          (*truth)[x + nx * (y + ny * z)] = int(s);
      }
  return v;
}

double agreement(const cvc::volume &labels, const std::vector<int> &truth) {
  std::size_t same = 0;
  const unsigned char *l = *labels;
  for (std::size_t i = 0; i < truth.size(); ++i)
    same += l[i] == truth[i];
  return double(same) / double(truth.size());
}

// The classes as text, for failure messages.
std::string describe(const cvc::material_classes &m) {
  std::string s = "init " + m.init + ", " + std::to_string(m.iterations) + " steps; initial";
  for (double x : m.initial_means)
    s += " " + std::to_string(x);
  s += "; classes";
  for (const auto &c : m.classes)
    s += " [" + std::to_string(c.mean) + " s" + std::to_string(c.sigma) + " w" +
         std::to_string(c.weight) + " " + c.role + "]";
  return s;
}

} // namespace

TEST(MaterialClasses, FindsCtMaterialsWithRoles) {
  cvc::app app;
  std::vector<int> truth;
  const cvc::volume v = slabs(app, {-1000, -800, 40, 300}, 20, 16, &truth);
  const char *roles[] = {"air", "lung", "soft_tissue", "contrast"};
  // The defaults: as many classes as the data give, grouped by role.
  const cvc::material_classes m = cvc::classify_materials(v);
  EXPECT_EQ(m.roles, "ct");
  ASSERT_EQ(m.role_ranges.size(), 4u) << describe(m);
  for (std::size_t r = 0; r < 4; ++r)
    EXPECT_EQ(m.role_ranges[r].role, roles[r]) << describe(m);
  ASSERT_TRUE(m.labels);
  EXPECT_EQ(m.labels->voxelType(), cvc::UChar);
  // Each voxel's class has its slab's role.
  std::size_t same = 0;
  const unsigned char *l = **m.labels;
  for (std::size_t i = 0; i < truth.size(); ++i)
    same += m.classes[l[i]].role == roles[truth[i]];
  EXPECT_GT(double(same) / double(truth.size()), 0.99) << describe(m);
  // The role labels: each voxel's role index, the same in any scan, so one palette colours any.
  ASSERT_TRUE(m.role_labels);
  EXPECT_EQ(m.role_labels->voxelType(), cvc::UChar);
  EXPECT_EQ(m.role_labels->XDim(), v.XDim());
  const unsigned char *rl = **m.role_labels;
  std::size_t consistent = 0;
  for (std::size_t i = 0; i < truth.size(); ++i)
    consistent += rl[i] == cvc::material_role_index(m.classes[l[i]].role);
  EXPECT_EQ(consistent, truth.size());
  EXPECT_STREQ(cvc::material_role_name(rl[0]), roles[truth[0]]);
  EXPECT_EQ(cvc::material_role_index("air"), 0);
  EXPECT_EQ(cvc::material_role_index("bone"), cvc::material_role_count - 1);
  EXPECT_EQ(cvc::material_role_index("unobtainium"), -1);
  EXPECT_STREQ(cvc::material_role_name(cvc::material_role_count), "");
  std::uint64_t total = 0;
  for (const auto &c : m.classes)
    total += c.voxels;
  EXPECT_EQ(total, truth.size());

  // Four classes asked for: the four materials' Gaussians.
  cvc::material_params p;
  p.classes = 4;
  const cvc::material_classes four = cvc::classify_materials(v, p);
  ASSERT_EQ(four.classes.size(), 4u) << describe(four);
  const double want[] = {-1000, -800, 40, 300};
  for (std::size_t k = 0; k < 4; ++k) {
    EXPECT_NEAR(four.classes[k].mean, want[k], 10.0) << describe(four);
    EXPECT_NEAR(four.classes[k].sigma, 20.0, 8.0) << describe(four);
    EXPECT_EQ(four.classes[k].role, roles[k]);
    EXPECT_LT(four.classes[k].member_lo, four.classes[k].mean);
    EXPECT_GT(four.classes[k].member_hi, four.classes[k].mean);
  }
  EXPECT_GT(agreement(*four.labels, truth), 0.99);
  EXPECT_EQ(four.class_at(300.0), 3);
  EXPECT_EQ(four.class_at(-1001.0), 0);
}

TEST(MaterialClasses, IntegerVolumesGetOneBinPerValueAndBothInitsAgree) {
  cvc::app app;
  std::vector<int> truth;
  const cvc::volume v = slabs(app, {20, 90, 180}, 6, 16, &truth, cvc::UChar);
  cvc::material_params p;
  p.roles = cvc::material_roles::none;
  for (auto init : {cvc::material_init::seeds, cvc::material_init::peaks}) {
    p.init = init;
    const cvc::material_classes m = cvc::classify_materials(v, p);
    ASSERT_EQ(m.classes.size(), 3u) << describe(m);
    EXPECT_NEAR(m.classes[0].mean, 20, 2);
    EXPECT_NEAR(m.classes[1].mean, 90, 2);
    EXPECT_NEAR(m.classes[2].mean, 180, 2);
    EXPECT_DOUBLE_EQ(m.bin_width(), 1.0); // one bin per value
    EXPECT_EQ(m.roles, "");
    EXPECT_TRUE(m.classes[0].role.empty());
    EXPECT_FALSE(m.role_labels); // no roles, no role labels
    EXPECT_GT(agreement(*m.labels, truth), 0.99);
  }
}

TEST(MaterialClasses, BothMixingsConvergeAndClassesCanBeForced) {
  cvc::app app;
  std::vector<int> truth;
  const cvc::volume v = slabs(app, {100, 400, 700}, 25, 14, &truth);
  cvc::material_params p;
  p.roles = cvc::material_roles::none;
  for (auto mixing : {cvc::material_mixing::per_value, cvc::material_mixing::global}) {
    p.mixing = mixing;
    const cvc::material_classes m = cvc::classify_materials(v, p);
    ASSERT_EQ(m.classes.size(), 3u);
    EXPECT_NEAR(m.classes[1].mean, 400, 15);
    EXPECT_GT(agreement(*m.labels, truth), 0.98);
  }
  p.classes = 2;
  const cvc::material_classes two = cvc::classify_materials(v, p);
  EXPECT_EQ(two.classes.size(), 2u);
}

TEST(MaterialClasses, SmallBudgetsGiveTheSameResultAsOneStep) {
  cvc::app app;
  const auto v = std::make_shared<const cvc::volume>(slabs(app, {-1000, 40, 300}, 15, 12, nullptr));
  const cvc::material_classes whole = cvc::classify_materials(*v);
  cvc::material_stepper s(v, {});
  std::vector<std::string> phases;
  double last = -1;
  std::size_t steps = 0;
  while (!s.step(997)) {
    ++steps;
    EXPECT_GE(s.progress(), last);
    last = s.progress();
    if (phases.empty() || phases.back() != s.phase())
      phases.push_back(s.phase());
  }
  EXPECT_GT(steps, 10u);
  EXPECT_EQ(phases.front(), "range");
  const cvc::material_classes stepped = s.take();
  ASSERT_EQ(stepped.classes.size(), whole.classes.size());
  for (std::size_t k = 0; k < whole.classes.size(); ++k) {
    EXPECT_DOUBLE_EQ(stepped.classes[k].mean, whole.classes[k].mean);
    EXPECT_EQ(stepped.classes[k].voxels, whole.classes[k].voxels);
  }
  EXPECT_EQ(std::memcmp(**stepped.labels, **whole.labels, v->XDim() * v->YDim() * v->ZDim()), 0);
}

TEST(MaterialClasses, AConstantVolumeIsOneClassAndBadInputsThrow) {
  cvc::app app;
  cvc::volume c(app, cvc::dimension(6, 6, 6), cvc::Float);
  for (std::uint64_t i = 0; i < 6; ++i)
    for (std::uint64_t j = 0; j < 6; ++j)
      for (std::uint64_t k = 0; k < 6; ++k)
        c(i, j, k, 5.0);
  const cvc::material_classes m = cvc::classify_materials(c);
  ASSERT_EQ(m.classes.size(), 1u);
  EXPECT_DOUBLE_EQ(m.classes[0].mean, 5.0);
  EXPECT_EQ(m.classes[0].voxels, 216u);
  EXPECT_THROW(cvc::material_stepper(nullptr, {}), std::invalid_argument);
  cvc::material_params bad;
  bad.bins = 4;
  EXPECT_THROW(cvc::material_stepper(std::make_shared<const cvc::volume>(c), bad),
               std::invalid_argument);
}

TEST(MaterialClasses, TwoAppsClassifyIndependently) {
  // Nothing is shared between steppers: two apps, two jobs stepped in turn, each its own result.
  cvc::app a, b;
  const auto va = std::make_shared<const cvc::volume>(slabs(a, {-1000, 40}, 15, 10, nullptr));
  const auto vb = std::make_shared<const cvc::volume>(slabs(b, {0, 200, 400}, 15, 10, nullptr));
  cvc::material_params p;
  p.roles = cvc::material_roles::none;
  auto ja = cvc::material_job(va, p), jb = cvc::material_job(vb, p);
  bool da = false, db = false;
  while (!da || !db) {
    if (!da)
      da = ja->step(500);
    if (!db)
      db = jb->step(500);
  }
  const cvc::material_classes ra = ja->take_result(), rb = jb->take_result();
  EXPECT_EQ(ra.classes.size(), 2u) << describe(ra);
  EXPECT_EQ(rb.classes.size(), 3u) << describe(rb);
  EXPECT_EQ(&ra.labels->ctx(), &a);
  EXPECT_EQ(&rb.labels->ctx(), &b);
}

// ---- volume.materials in the DSL ----------------------------------------------------------------

namespace {

class MaterialIntrinsics : public ::testing::TestWithParam<cvc::sliced_threading> {
protected:
  using steady = std::chrono::steady_clock;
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
    cvc::register_job_op(env, ictx, app, cvc::material_classes_op(GetParam()));
    cvc::register_job_intrinsics(env, app);
    vol = std::make_shared<const cvc::volume>(slabs(app, {-1000, -800, 40, 300}, 20, 10, nullptr));
    app.root()("data.ct.volume").data(boost::any(vol));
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
  std::string key(const std::string &k) { return app.root()(k).value(); }
  std::string exit_error(int pid) {
    const auto info = app.exec_scheduler().get_process_info(pid);
    return info ? info->exit_error.value_or(std::string()) : std::string("(reaped)");
  }
  std::shared_ptr<const cvc::volume> volume_at(const std::string &path) {
    const boost::any a = app.root()(path).data();
    const se::value_t *v = boost::any_cast<se::value_t>(&a);
    if (!v)
      return nullptr;
    const se::data_object_ptr *obj = std::get_if<se::data_object_ptr>(&v->v);
    if (!obj || !*obj)
      return nullptr;
    const auto *p = boost::any_cast<std::shared_ptr<const cvc::volume>>(&(*obj)->payload);
    return p ? *p : nullptr;
  }

  cvc::app app;
  se::memory_tracker tracker;
  se::intrinsics_context ictx;
  se::environment_ptr env;
  std::shared_ptr<const cvc::volume> vol;
};

TEST_P(MaterialIntrinsics, TheWaitingFormReturnsClassesAndLabels) {
  const int pid = run("(let ((r (volume.materials \"data.ct.volume\")))"
                      "  (state-set \"r.n\" (length (get-attr r \"classes\")))"
                      "  (state-set \"r.roles\" (get-attr r \"roles\"))"
                      "  (state-set \"r.top\" (get-attr (nth (get-attr r \"classes\") 3) \"role\"))"
                      "  (state-data-set \"r.labels\" (get-attr r \"labels\"))"
                      "  (state-data-set \"r.role_labels\" (get-attr r \"role_labels\")))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); })) << "the waiting call never resumed";
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.n"), "4");
  EXPECT_EQ(key("r.roles"), "ct");
  EXPECT_EQ(key("r.top"), "contrast");
  const auto labels = volume_at("r.labels");
  ASSERT_TRUE(labels);
  EXPECT_EQ(labels->voxelType(), cvc::UChar);
  EXPECT_EQ(labels->XDim(), vol->XDim());
  const auto role_labels = volume_at("r.role_labels");
  ASSERT_TRUE(role_labels);
  EXPECT_EQ(role_labels->voxelType(), cvc::UChar);
}

TEST_P(MaterialIntrinsics, TheAsyncAndStartFormsAndABadParameter) {
  const int pid = run("(let ((f (volume.materials-async \"data.ct.volume\" (dict \"classes\" 2))))"
                      "  (state-set \"r.between\" \"ran\")"
                      "  (state-set \"r.n\" (length (get-attr (await f) \"classes\"))))");
  ASSERT_TRUE(pump_until([&] { return finished(pid); }));
  EXPECT_EQ(exit_error(pid), "");
  EXPECT_EQ(key("r.between"), "ran");
  EXPECT_EQ(key("r.n"), "2");
  const int start =
      run("(state-set \"r.pid\" (volume.materials-start \"data.ct.volume\" nil \"classifying\"))");
  ASSERT_TRUE(pump_until([&] { return finished(start); }, 5.0)) << "-start returns at once";
  EXPECT_EQ(exit_error(start), "");
  ASSERT_TRUE(pump_until([&] { return !app.root()("classifying.result").data().empty(); }))
      << "status: " << key("classifying.status");
  const int bad = run("(volume.materials \"data.ct.volume\" (dict \"bins\" 4))");
  ASSERT_TRUE(pump_until([&] { return finished(bad); }));
  EXPECT_NE(exit_error(bad).find("bins"), std::string::npos) << exit_error(bad);
}

INSTANTIATE_TEST_SUITE_P(Modes, MaterialIntrinsics,
                         ::testing::Values(cvc::sliced_threading::cooperative,
                                           cvc::sliced_threading::threaded),
                         [](const auto &info) {
                           return info.param == cvc::sliced_threading::cooperative ? "cooperative"
                                                                                   : "threaded";
                         });

TEST(MaterialIntrinsicsApps, InstalledOnOneAppAlone) {
  cvc::app a, b;
  struct guard {
    cvc::app &app;
    ~guard() { cvc::ariadne::clear_action_intrinsics(app); }
  } ga{a}, gb{b};
  cvc::install_material_classes_intrinsics(a);
  const std::string script =
      "(state-set \"r.bins\" (get-attr (params.defaults \"volume.materials\") \"bins\"))";
  std::vector<std::string> errors_a, errors_b;
  EXPECT_TRUE(cvc::ariadne::run_init(a, "", script, &errors_a))
      << (errors_a.empty() ? "" : errors_a.front());
  EXPECT_EQ(a.root()("r.bins").value(), "256");
  EXPECT_FALSE(cvc::ariadne::run_init(b, "", script, &errors_b))
      << "an app that did not install it has no volume.materials";
}

} // namespace

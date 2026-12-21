/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The Go2 on its feet (mechanical.h's soft contact and attach_foot) and the push study
// (inc/cvc/ph/go2_push.h, C-PHAST's Fig. 6 natively). The soft contact and the standing Go2 need
// nothing but cvc::ph; the push study needs MuJoCo (the CI's MuJoCo lane runs it and fails on a
// skip).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cvc/core/exception.h>
#include <cvc/ph/compose.h>
#include <cvc/ph/go2_push.h>
#include <cvc/ph/mechanical.h>
#include <cvc/physics/mujoco_robot.h>
#include <gtest/gtest.h>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace cvc::ph;

std::string sci(double v) {
  char b[32];
  std::snprintf(b, sizeof b, "%.3e", v);
  return b;
}

// ── the soft contact ────────────────────────────────────────────────────────────────────────────

TEST(PhSoftContact, MujocosImpedanceAndItsEnergy) {
  // The impedance runs from dmin at no compression to dmax at the width (MuJoCo's solimp curve,
  // continuous at the midpoint); the force is the energy's derivative; the gate is d / (1 - d).
  const soft_contact_law c(go2_foot_contact().contact);
  const soft_contact_spec &p = c.spec();
  EXPECT_NEAR(c.impedance(0.0), p.dmin, 1e-15);
  EXPECT_NEAR(c.impedance(p.width), 0.9999, 1e-15); // dmax 1, held to 0.9999 as MuJoCo holds it
  const double m = p.midpoint * p.width;
  EXPECT_NEAR(c.impedance(m - 1e-12), c.impedance(m + 1e-12), 1e-9);
  double worst = 0;
  for (double s = 0.0; s < 0.03; s += 0.0007) {
    const double h = 1e-7;
    double xp = s + h, xm = s - h, x0 = s;
    const double dH = (c.energy(&xp) - c.energy(&xm)) / (2 * h);
    worst = std::max(worst, std::fabs(dH - c.force(s)) / (1 + c.force(s)));
    if (s > p.offset) {
      const double d = c.impedance(s - p.offset);
      EXPECT_NEAR(c.gate(&x0), d / (1 - d), 1e-12);
    } else {
      EXPECT_EQ(c.gate(&x0), 0.0);
      EXPECT_EQ(c.force(s), 0.0);
    }
  }
  std::cout << "soft contact: dH/ds against f(s) " << sci(worst) << " (relative)\n";
  EXPECT_LT(worst, 1e-5); // the central difference's own error, near the impedance's cap
  // MuJoCo's standing Go2 carries 33 to 41 N on a foot 12.6 to 13.0 mm into the floor; the law,
  // fitted over pushes, puts the same loads at about 12.5 to 13 mm.
  EXPECT_GT(c.force(0.0126), 30.0);
  EXPECT_LT(c.force(0.0126), 45.0);
  EXPECT_THROW(soft_contact_law(soft_contact_spec{}), std::invalid_argument);
}

TEST(PhSoftContact, TheGo2StandsOnItsFeet) {
  // The floating Go2 on four soft feet under its stance servos, from the home keyframe with each
  // foot 13 mm into the floor: it settles where its feet carry its weight, and its books close to
  // the split step's own error. Friction here is a damper (as MuJoCo's is, at a tenth of its
  // stiffness), so the feet creep apart under the stance's sideways loads (F / c, a few mm/s) and
  // the base sinks with them, slowly.
  const auto L = go2_body_law();
  composite s;
  const int go2 = s.add_block(L, "go2");
  int feet[4];
  for (int l = 0; l < 4; ++l)
    feet[l] = attach_foot(s, go2, 3 * l, go2_foot_contact(), to_string(static_cast<go2_leg>(l)));
  vecd qpos(19, 0.0), qvel(18, 0.0);
  qpos[3] = 1.0;
  const double home[3] = {0.0, 0.9, -1.8};
  for (int j = 0; j < 12; ++j)
    qpos[7 + j] = home[j % 3];
  vecd xb = floating_state(*L, qpos, qvel);
  xb[2] = -0.013 - L->point(xb.data(), 0)[2];
  vecd x(s.state_dim(), 0.0);
  std::copy(xb.begin(), xb.end(), x.begin());
  for (int l = 0; l < 4; ++l)
    x[s.state_offset(feet[l])] = -L->point(xb.data(), l)[2];
  transition_opts t;
  t.dt = 0.002;
  t.substeps = 4;
  t.coupling = coupling_scheme::cayley;
  t.order = split_order::inputs_with_coupling;
  t.solve.tol = 1e-10;
  t.solve.max_iter = 40;
  vecd u(s.input_dim(), 0.0), v(L->dofs());
  double residual = 0, gross = 0, z_mid = 0, splay_mid = 0;
  auto splay = [&]() { // the feet's mean distance from the base's centre line (y)
    double d = 0;
    for (int l = 0; l < 4; ++l)
      d += std::fabs(L->point(x.data(), l)[1]) / 4;
    return d;
  };
  const int steps = 300;
  for (int k = 0; k < steps; ++k) {
    L->velocity(x.data(), v.data());
    for (int a = 0; a < 12; ++a)
      u[a] = 60.0 * (home[a % 3] - x[floating_law::angles + a]) - 2.0 * v[6 + a];
    const vecd x0 = x;
    step(s, t, u.data(), x.data());
    const books b = step_books(s, t.dt, x0.data(), x.data(), u.data());
    residual += b.residual;
    gross += std::fabs(b.supplied) + std::fabs(b.dissipated);
    if (k == steps / 2) {
      z_mid = x[2];
      splay_mid = splay();
    }
  }
  double load = 0;
  for (int l = 0; l < 4; ++l)
    load +=
        dynamic_cast<const soft_contact_law &>(s.law(feet[l])).force(x[s.state_offset(feet[l])]);
  const double weight = L->total_mass() * 9.81;
  const double creep = (splay() - splay_mid) / (0.5 * steps * t.dt);
  std::cout << "Go2 standing on soft feet: the feet carry " << load << " N of " << weight
            << " N; over the last 0.3 s the base moves " << sci(x[2] - z_mid)
            << " m and the feet creep apart at " << sci(creep) << " m/s; books residual "
            << sci(residual) << " J of " << sci(gross) << " J moved\n";
  EXPECT_NEAR(load, weight, 0.01 * weight);
  EXPECT_GT(creep, 0.0);
  EXPECT_LT(creep, 5e-3);
  EXPECT_LT(std::fabs(x[2] - z_mid), 2e-3);
  EXPECT_LT(std::fabs(residual), 0.05);
}

// ── the push study ──────────────────────────────────────────────────────────────────────────────

using cvc::physics::mujoco_robot;

go2_push_options study(double push) {
  go2_push_options o;
  o.model = std::string(CVC_MUJOCO_MENAGERIE_DIR) + "/unitree_go2/scene.xml";
  o.push = push;
  return o;
}

void report(const go2_push_result &r) {
  std::cout << "Go2 push " << r.push << " m/s: MuJoCo "
            << (r.fell ? "falls at control step " + std::to_string(r.failure_step)
                       : std::string("recovers"))
            << "; forecast over " << r.compared << " control steps: joints " << sci(r.forecast_rmse)
            << " rad (replayed forces " << sci(r.replay_rmse) << "), base height "
            << sci(r.height_error) << " m; failure " << r.truth_failure << " / forecast "
            << r.forecast_failure << "; energy " << r.truth.energy << " / " << r.forecast.energy
            << " J (actuators " << r.truth.actuators << " / " << r.forecast.actuators
            << ", contacts " << r.truth.contacts << " / " << r.forecast.contacts << ", damping "
            << r.truth.damping << " / " << r.forecast.damping << "), model residual "
            << r.forecast.residual << " J\n";
}

TEST(PhGo2Push, NeedsMujoco) {
  // Without MuJoCo the study refuses; with it (no skip here, as the MuJoCo lane fails on one) the
  // tests below run it.
  if (!mujoco_robot::available())
    EXPECT_THROW(go2_push_study(study(1.0)), cvc::unsupported_exception);
}

TEST(PhGo2Push, ForecastsARecoverablePush) {
  // A 1 m/s lateral push, which the stance servos recover from: the forecast from the measured
  // state follows MuJoCo for 24 control steps and warns of nothing; with MuJoCo's own forces
  // replayed, the floating Go2 follows to the integrators' difference.
  if (!mujoco_robot::available())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  const go2_push_result r = go2_push_study(study(1.0));
  report(r);
  EXPECT_FALSE(r.fell);
  EXPECT_EQ(r.truth_failure, -1);
  EXPECT_EQ(r.forecast_failure, -1);
  EXPECT_EQ(r.compared, 24);
  ASSERT_EQ(r.joint_error.size(), 12u);
  EXPECT_LT(r.forecast_rmse, 0.012);
  EXPECT_LT(*std::max_element(r.joint_error.begin(), r.joint_error.end()), 0.03);
  EXPECT_LT(r.replay_rmse, 3e-4);
  EXPECT_LT(r.height_error, 3e-3);
  EXPECT_LT(std::fabs(r.forecast.energy - r.truth.energy), 0.1 * std::fabs(r.truth.energy));
  EXPECT_LT(std::fabs(r.forecast.residual), 0.1 * std::fabs(r.truth.energy));
  EXPECT_LT(std::fabs(r.truth.residual), 0.02 * std::fabs(r.truth.energy));
}

TEST(PhGo2Push, WarnsBeforeAFall) {
  // At 2.25 m/s (Fig. 6's boundary push) the stance servos lose the robot: the forecast reaches
  // the failure predicate no later than MuJoCo does, and at most two control steps earlier.
  if (!mujoco_robot::available())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  const go2_push_result r = go2_push_study(study(2.25));
  report(r);
  EXPECT_TRUE(r.fell);
  ASSERT_GT(r.truth_failure, 0);
  ASSERT_GT(r.forecast_failure, 0);
  EXPECT_LE(r.forecast_failure, r.truth_failure);
  EXPECT_GE(r.forecast_failure, r.truth_failure - 2);
  EXPECT_LT(r.forecast_rmse, 0.012);
  EXPECT_LT(r.replay_rmse, 5e-4);
}

} // namespace

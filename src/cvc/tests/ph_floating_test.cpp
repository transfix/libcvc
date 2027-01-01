/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph floating base (inc/cvc/ph/floating.h): the free body with its limbs as one exact
// port-Hamiltonian block, here the Go2 (mechanical.h's go2_body_law). Its effort is its energy's
// gradient, its structure is skew and its books balance, free flight keeps momentum and energy,
// and its accelerations are its field's. With CVC_WITH_MUJOCO, its joint-space inertia,
// accelerations and short rollouts are checked against MuJoCo's own free-joint Go2 (the CI's
// MuJoCo lane runs these and fails on a skip).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cvc/ph/compose.h>
#include <cvc/ph/floating.h>
#include <cvc/ph/mechanical.h>
#include <cvc/ph/rng.h>
#include <cvc/physics/mujoco_robot.h>
#include <gtest/gtest.h>
#include <iostream>
#include <string>
#include <vector>

namespace {

using namespace cvc::ph;

std::string sci(double v) {
  char b[32];
  std::snprintf(b, sizeof b, "%.3e", v);
  return b;
}

double uniform(rng &g, double lo, double hi) { return lo + (hi - lo) * g.uniform(); }

// A state of the Go2 near its stance: the base anywhere and turned anyhow (the quaternion at any
// scale), the joints about the home keyframe's, every velocity random.
vecd random_state(const floating_law &L, rng &g, double speed = 1.0) {
  const vecd home = {0.0, 0.9, -1.8};
  vecd qpos(7 + L.joints()), qvel(L.dofs());
  for (int k = 0; k < 3; ++k)
    qpos[k] = g.normal();
  for (int k = 0; k < 4; ++k)
    qpos[3 + k] = 0.7 * g.normal();
  for (int j = 0; j < L.joints(); ++j)
    qpos[7 + j] = home[j % 3] + 0.4 * (2 * g.uniform() - 1);
  for (double &v : qvel)
    v = speed * g.normal();
  return floating_state(L, qpos, qvel);
}

double rel(double a, double b) { return std::fabs(a - b) / (1.0 + std::fabs(b)); }

// ── the law ─────────────────────────────────────────────────────────────────────────────────────

TEST(PhFloating, TheGo2sBodyAndLegs) {
  // go2.xml's masses; the feet (their centres) and the legs' inertia where the fixed legs (Phase
  // 5) have them; the feet's ports 0.022 m below the centres.
  go2_body_options centres;
  centres.foot_radius = 0;
  const auto L = go2_body_law(centres);
  const auto F = go2_body_law();
  EXPECT_EQ(L->joints(), 12);
  EXPECT_EQ(L->dofs(), 18);
  EXPECT_EQ(L->state_dim(), 37);
  EXPECT_EQ(L->port_dim(), 12);
  EXPECT_EQ(L->input_dim(), 12 + 6 + 12);
  EXPECT_NEAR(L->total_mass(), 6.921 + 4 * (0.678 + 1.152 + 0.241352), 1e-12);
  rng g(3);
  double worst_foot = 0, worst_m = 0;
  for (int k = 0; k < 20; ++k) {
    vecd qpos(19, 0.0), qvel(18, 0.0);
    qpos[3] = 1.0; // the base at the origin, unturned: its frame is the legs' base frame
    for (int j = 0; j < 12; ++j)
      qpos[7 + j] = (j % 3 == 1 ? 0.9 : j % 3 == 2 ? -1.8 : 0.0) + 0.5 * g.normal();
    const vecd x = floating_state(*L, qpos, qvel);
    vecd M(18 * 18);
    L->mass_matrix(x.data(), M.data());
    for (int l = 0; l < 4; ++l) {
      const go2_leg leg = static_cast<go2_leg>(l);
      double r[3];
      go2_foot(leg).eval(&qpos[7 + 3 * l], r);
      const auto p = L->point(x.data(), l), b = F->point(x.data(), l);
      for (int c = 0; c < 3; ++c)
        worst_foot = std::max(worst_foot, std::fabs(p[c] - r[c]) +
                                              std::fabs(b[c] - (r[c] - (c == 2 ? 0.022 : 0.0))));
      const vecd d = go2_leg_inertia(leg, {qpos[7 + 3 * l], qpos[8 + 3 * l], qpos[9 + 3 * l]});
      for (int j = 0; j < 3; ++j)
        worst_m = std::max(worst_m, rel(M[(6 + 3 * l + j) * 18 + 6 + 3 * l + j], d[j]));
    }
  }
  std::cout << "Go2 body: feet against go2_foot " << sci(worst_foot)
            << " m, joint diagonal against go2_leg_inertia " << sci(worst_m) << "\n";
  EXPECT_LT(worst_foot, 1e-15);
  EXPECT_LT(worst_m, 1e-14);
}

TEST(PhFloating, EffortIsTheEnergysGradient) {
  const auto L = go2_body_law();
  rng g(5);
  double worst = 0;
  for (int k = 0; k < 10; ++k) {
    vecd x = random_state(*L, g, 2.0);
    vecd e(L->state_dim());
    L->effort(x.data(), e.data());
    for (int i = 0; i < L->state_dim(); ++i) {
      const double h = 1e-6 * (1 + std::fabs(x[i])), x0 = x[i];
      x[i] = x0 + h;
      const double hp = L->energy(x.data());
      x[i] = x0 - h;
      const double hm = L->energy(x.data());
      x[i] = x0;
      worst = std::max(worst, std::fabs(e[i] - (hp - hm) / (2 * h)) / (1 + std::fabs(e[i])));
    }
  }
  std::cout << "dH/dx against central differences: " << sci(worst) << " (relative)\n";
  EXPECT_LT(worst, 1e-6);
}

TEST(PhFloating, StructureIsSkewAndThePowerBalances) {
  const auto L = go2_body_law();
  const int N = L->state_dim();
  rng g(7);
  double skew = 0, asym = 0;
  for (int k = 0; k < 10; ++k) {
    const vecd x = random_state(*L, g);
    vecd J(size_t(N) * N), R(J.size());
    L->structure(x.data(), J.data(), R.data());
    for (int a = 0; a < N; ++a)
      for (int b = 0; b < N; ++b) {
        skew = std::max(skew, std::fabs(J[a * N + b] + J[b * N + a]));
        asym = std::max(asym, std::fabs(R[a * N + b] - R[b * N + a]));
      }
  }
  EXPECT_EQ(skew, 0.0);
  EXPECT_EQ(asym, 0.0);
  // Theorem 3.1's balance at random states and inputs (pushes, foot forces and torques), and with
  // the feet's ports paired to contacts.
  composite s;
  const int go2 = s.add_block(L, "go2");
  const balance_summary b = check_balance_random(s, 50, 11);
  for (int l = 0; l < 4; ++l)
    attach_contact(s, go2, 3 * l + 2, 2e4, 300.0);
  const balance_summary c = check_balance_random(s, 50, 13);
  std::cout << "power balance: " << sci(b.worst.rate_error) << " alone, " << sci(c.worst.rate_error)
            << " on four contacts\n";
  EXPECT_LT(b.worst.rate_error, 1e-12);
  EXPECT_LT(c.worst.rate_error, 1e-12);
  EXPECT_LT(c.worst.internal_error, 1e-12);
}

TEST(PhFloating, PortsAreTheFeetsVelocities) {
  // Eq. 49 on the floating base: a foot port's output is the velocity of the foot's point (which
  // moves with the body as well as the leg), and a force input at a foot uses the same columns.
  // With the foot's sphere, the point is the calf's material point now at its bottom: the same
  // velocity as a limb whose end point is that point, fixed in the calf.
  const auto F = go2_body_law();
  rng g(9);
  double worst = 0, same = 0;
  auto rot = [](int axis, double t) { // about x (0) or y (1), row-major
    const double c = std::cos(t), s = std::sin(t);
    return axis == 0 ? std::array<double, 9>{1, 0, 0, 0, c, -s, 0, s, c}
                     : std::array<double, 9>{c, 0, s, 0, 1, 0, -s, 0, c};
  };
  auto mul = [](const std::array<double, 9> &A, const std::array<double, 9> &B) {
    std::array<double, 9> C{};
    for (int i = 0; i < 3; ++i)
      for (int j = 0; j < 3; ++j)
        for (int k = 0; k < 3; ++k)
          C[i * 3 + j] += A[i * 3 + k] * B[k * 3 + j];
    return C;
  };
  for (int k = 0; k < 5; ++k) {
    const vecd x = random_state(*F, g);
    const int N = F->state_dim(), P = F->port_dim(), K = F->input_dim();
    vecd y(P), B(size_t(N) * P), G(size_t(N) * K);
    composite sf;
    sf.add_block(F, "go2");
    sf.outputs(x.data(), y.data());
    F->port_map(x.data(), B.data());
    F->input_map(x.data(), G.data());
    // The material points: each foot's bottom in its calf's frame, R_calf^T R^T (0, 0, -r).
    const double *q = x.data() + 3;
    const double w = q[0], a = q[1], b = q[2], c = q[3], n = w * w + a * a + b * b + c * c;
    const std::array<double, 3> down{-0.022 * 2 * (a * c - w * b) / n,
                                     -0.022 * 2 * (b * c + w * a) / n,
                                     -0.022 * (w * w - a * a - b * b + c * c) / n};
    floating_spec fixed = go2_body_spec();
    for (int l = 0; l < 4; ++l) {
      const double *ql = x.data() + floating_law::angles + 3 * l;
      const auto Rl = mul(mul(rot(0, ql[0]), rot(1, ql[1])), rot(1, ql[2]));
      limb_spec &lm = fixed.limbs[l];
      lm.radius = 0;
      for (int i = 0; i < 3; ++i)
        lm.chain.point[i] += Rl[0 + i] * down[0] + Rl[3 + i] * down[1] + Rl[6 + i] * down[2];
    }
    const floating_law M(fixed);
    vecd f(N);
    composite sm;
    sm.add_block(std::make_shared<floating_law>(fixed), "go2");
    sm.field(x.data(), vecd(K, 0.0).data(), f.data());
    const double h = 1e-6;
    vecd xp = x, xm = x;
    for (int i = 0; i < N; ++i) {
      xp[i] += h * f[i];
      xm[i] -= h * f[i];
    }
    for (int l = 0; l < 4; ++l) {
      const auto here = F->point(x.data(), l), there = M.point(x.data(), l);
      const auto pa = M.point(xp.data(), l), pb = M.point(xm.data(), l);
      for (int c = 0; c < 3; ++c) {
        EXPECT_NEAR(here[c], there[c], 1e-15);
        worst = std::max(worst, std::fabs(y[3 * l + c] - (pa[c] - pb[c]) / (2 * h)));
        for (int r = 0; r < N; ++r)
          same = std::max(same, std::fabs(B[size_t(r) * P + 3 * l + c] -
                                          G[size_t(r) * K + F->point_inputs() + 3 * l + c]));
      }
    }
  }
  std::cout << "foot ports against the feet's motion: " << sci(worst) << " m/s\n";
  EXPECT_LT(worst, 1e-7);
  EXPECT_EQ(same, 0.0);
}

TEST(PhFloating, BodyPointsMoveWithTheirLinks) {
  // A body point's port is its point's velocity, carried by the body or by its link: against the
  // positions' change along the field (radius 0: the point itself), and with a radius its port
  // sits that far below the point.
  go2_body_options o;
  o.body_contacts = true;
  floating_spec bare = go2_body_spec(o);
  for (body_point &b : bare.points)
    b.radius = 0;
  const auto R = std::make_shared<floating_law>(bare);
  const auto L = go2_body_law(o);
  ASSERT_EQ(L->points(), 42);
  EXPECT_EQ(L->port_dim(), 12 + 3 * 42);
  composite s;
  s.add_block(R, "go2");
  rng g(13);
  double worst = 0, offset = 0;
  for (int k = 0; k < 4; ++k) {
    const vecd x = random_state(*R, g);
    const int N = R->state_dim(), P = R->port_dim();
    vecd y(P), f(N);
    s.outputs(x.data(), y.data());
    s.field(x.data(), vecd(R->input_dim(), 0.0).data(), f.data());
    const double h = 1e-6;
    vecd xp = x, xm = x;
    for (int i = 0; i < N; ++i) {
      xp[i] += h * f[i];
      xm[i] -= h * f[i];
    }
    for (int b = 0; b < R->points(); ++b) {
      const auto pa = R->body_point_position(xp.data(), b),
                 pb = R->body_point_position(xm.data(), b);
      for (int c = 0; c < 3; ++c)
        worst = std::max(worst, std::fabs(y[R->point_port(b) + c] - (pa[c] - pb[c]) / (2 * h)));
      const auto centre = R->body_point_position(x.data(), b),
                 low = L->body_point_position(x.data(), b);
      offset = std::max({offset, std::fabs(low[0] - centre[0]), std::fabs(low[1] - centre[1]),
                         std::fabs(low[2] - (centre[2] - L->spec().points[b].radius))});
    }
  }
  std::cout << "body points' ports against their motion: " << sci(worst) << " m/s\n";
  EXPECT_LT(worst, 1e-7);
  EXPECT_LT(offset, 1e-15);
}

TEST(PhFloating, DryFrictionIsClampedAndBalances) {
  // go2.xml's frictionloss with MuJoCo's slope: the field's joint torque is -clamp(c qdot, -f, f)
  // (against the same law without it, through M), and the power balance holds with it (a
  // state-dependent R).
  go2_body_options o;
  o.dry_friction = true;
  const auto D = go2_body_law(o);
  const auto P = go2_body_law();
  const limb_spec &hip = D->spec().limbs[0];
  ASSERT_EQ(hip.frictionloss.size(), 3u);
  std::cout << "dry friction slopes (FL): " << hip.friction_damping[0] << ", "
            << hip.friction_damping[1] << ", " << hip.friction_damping[2] << " N m s / rad\n";
  EXPECT_NEAR(hip.friction_damping[0], 33.08, 0.05); // MuJoCo 4.0: 33.1, 33.2, 11.9
  EXPECT_NEAR(hip.friction_damping[2], 11.86, 0.05);
  rng g(17);
  double worst = 0;
  for (int k = 0; k < 10; ++k) {
    const vecd x = random_state(*D, g, k < 5 ? 0.002 : 1.0); // slow (inside) and fast (clamped)
    const int nv = D->dofs();
    vecd a(nv), b(nv), M(size_t(nv) * nv), v(nv);
    const vecd u(D->input_dim(), 0.0);
    D->acceleration(x.data(), u.data(), a.data());
    P->acceleration(x.data(), u.data(), b.data());
    D->mass_matrix(x.data(), M.data());
    D->velocity(x.data(), v.data());
    for (int i = 6; i < nv; ++i) {
      double t = 0;
      for (int j = 0; j < nv; ++j)
        t += M[size_t(i) * nv + j] * (a[j] - b[j]);
      const int l = (i - 6) / 3, q = (i - 6) % 3;
      const double c = D->spec().limbs[l].friction_damping[q],
                   f = D->spec().limbs[l].frictionloss[q];
      worst = std::max(worst, std::fabs(t + std::max(-f, std::min(f, c * v[i]))));
    }
  }
  EXPECT_LT(worst, 1e-9);
  composite s;
  s.add_block(D, "go2");
  EXPECT_LT(check_balance_random(s, 50, 19, 0.3).worst.rate_error, 1e-12);
}

// The residual of damp()'s implicit midpoint from its result (the public maps): for the rate w =
// (v + v+) / 2, (2 / tau) M (w - v) + D w + clamp(c w, -f, f), largest over the dofs (N m or N),
// and that against the largest term in it. Rebuilding w from M^-1 mu+ rounds it, and a stiff
// slope c multiplies that rounding: the floor is about c times the rate's rounding.
struct residual {
  double abs = 0, rel = 0;
};
residual damp_residual(const floating_law &L, const vecd &x0, const vecd &x1, double tau) {
  const int nv = L.dofs();
  vecd M(size_t(nv) * nv), v0(nv), v1(nv);
  L.mass_matrix(x0.data(), M.data());
  L.velocity(x0.data(), v0.data());
  L.velocity(x1.data(), v1.data());
  double worst = 0, size = 0;
  for (int i = 0; i < nv; ++i) {
    double t = 0;
    for (int j = 0; j < nv; ++j)
      t += M[size_t(i) * nv + j] * 0.5 * (v1[j] - v0[j]);
    double r = 2 / tau * t;
    size = std::max(size, std::fabs(r));
    if (i >= 6) {
      const int l = (i - 6) / 3, q = (i - 6) % 3;
      const limb_spec &limb = L.spec().limbs[l];
      const double w = 0.5 * (v0[i] + v1[i]);
      r += (limb.damping.empty() ? 0.0 : limb.damping[q] * w);
      if (!limb.frictionloss.empty())
        r += std::max(-limb.frictionloss[q],
                      std::min(limb.frictionloss[q], limb.friction_damping[q] * w));
    }
    worst = std::max(worst, std::fabs(r));
  }
  return {worst, worst / (1 + size)};
}

TEST(PhFloating, DampingWithDryFrictionNeverGainsEnergy) {
  // The damp map with dry friction (a convex minimization per step) at the push study's own tau
  // (2.5e-4: half its 0.5 ms step), at 0.005 and at 0.05, from slow states (the joints inside the
  // friction's slope) and fast ones: it solves its implicit midpoint, the kinetic energy never
  // rises, the configuration and the body's momenta do not change (to the solve's tolerance), and
  // a robot at rest stays at rest. Then with the slope 1e3 to 1e6 times stiffer (nearly Coulomb
  // friction), where a backtracking line search ran out of iterations.
  go2_body_options o;
  o.dry_friction = true;
  const auto D = go2_body_law(o);
  rng g(23);
  double worst = 0, worst_abs = 0;
  for (double tau : {2.5e-4, 0.005, 0.05})
    for (int k = 0; k < 20; ++k) {
      const vecd x0 = random_state(*D, g, k < 10 ? 0.002 : 3.0);
      vecd x = x0;
      D->damp(tau, x.data());
      for (double v : x)
        ASSERT_TRUE(std::isfinite(v));
      EXPECT_LE(D->kinetic(x.data()), D->kinetic(x0.data()) * (1 + 1e-12) + 1e-15)
          << "tau " << tau << ", state " << k;
      for (int i = 0; i < D->momenta(); ++i)
        EXPECT_EQ(x[i], x0[i]);
      for (int i = D->momenta(); i < D->momenta() + 6; ++i) // only the joints are damped
        EXPECT_NEAR(x[i], x0[i], 1e-9 * (1 + std::fabs(x0[i])));
      const residual r = damp_residual(*D, x0, x, tau);
      worst = std::max(worst, r.rel);
      worst_abs = std::max(worst_abs, r.abs);
    }
  std::cout << "dry-friction damp, go2.xml's slope: implicit-midpoint residual " << sci(worst_abs)
            << " N m (" << sci(worst) << " relative)\n";
  EXPECT_LT(worst, 1e-10);
  for (double stiffer : {1e3, 1e6}) {
    floating_spec sp = D->spec();
    for (limb_spec &l : sp.limbs)
      for (double &c : l.friction_damping)
        c *= stiffer;
    const floating_law S(sp);
    double hard = 0, hard_rel = 0;
    for (double tau : {1e-3, 0.05, 0.5})
      for (int k = 0; k < 50; ++k) {
        const vecd x0 = random_state(S, g, 1.0);
        vecd x = x0;
        S.damp(tau, x.data());
        EXPECT_LE(S.kinetic(x.data()), S.kinetic(x0.data()) * (1 + 1e-12) + 1e-15);
        const residual r = damp_residual(S, x0, x, tau);
        hard = std::max(hard, r.abs);
        hard_rel = std::max(hard_rel, r.rel);
      }
    std::cout << "dry-friction damp, slope x" << stiffer << ": residual " << sci(hard) << " N m ("
              << sci(hard_rel) << " relative; the bound is 0.2 N m)\n";
    // A backtracking search left 0.35 N m at x1e6 (more than the bound itself); what is left now
    // is the rebuilt rate's rounding times the slope.
    EXPECT_LT(hard, 1e-3 * 0.2);
  }
  // A slope so small (subnormal) that the band f / c overflows: the band has no kinks, and the
  // step is the plain damping's.
  floating_spec tiny = D->spec();
  for (limb_spec &l : tiny.limbs)
    for (double &c : l.friction_damping)
      c *= 1e-310;
  const floating_law T(tiny);
  for (int k = 0; k < 10; ++k) {
    const vecd x0 = random_state(T, g, 1.0);
    vecd x = x0;
    T.damp(0.005, x.data());
    for (double v : x)
      ASSERT_TRUE(std::isfinite(v));
    EXPECT_LE(T.kinetic(x.data()), T.kinetic(x0.data()) * (1 + 1e-12) + 1e-15);
  }
  vecd x = random_state(*D, g, 0.0);
  vecd v(D->dofs(), 0.0);
  D->set_velocity(x.data(), v.data());
  const vecd x0 = x;
  D->damp(0.005, x.data());
  EXPECT_EQ(x, x0);
}

TEST(PhFloating, AFloatingBaseRoundTripsThroughFiles) {
  // The Go2 with dry friction and its body points, and a spec with every flag the other way (a
  // turned body, odd gravity, no wrench or point inputs, generalized forces): law_json reads back
  // as the same law, field for field and at random states, and writes the same text again.
  go2_body_options o;
  o.dry_friction = true;
  o.body_contacts = true;
  floating_spec odd = go2_body_spec(o);
  odd.body.quat = {0.9, 0.1, -0.3, 0.2};
  odd.gravity = 3.72;
  odd.body_wrench = false;
  odd.point_forces = false;
  odd.generalized = true;
  odd.points[3].components = {2};
  for (const floating_spec &spec : {go2_body_spec(o), odd}) {
    const floating_law L(spec);
    const std::string text = law_json(L);
    const law_ptr back = parse_law(text);
    ASSERT_EQ(back->kind(), "floating");
    EXPECT_EQ(law_json(*back), text);
    const auto &F = dynamic_cast<const floating_law &>(*back);
    ASSERT_EQ(F.state_dim(), L.state_dim());
    ASSERT_EQ(F.port_dim(), L.port_dim());
    ASSERT_EQ(F.input_dim(), L.input_dim());
    rng g(31);
    const int n = L.state_dim(), m = L.port_dim(), k = L.input_dim();
    for (int t = 0; t < 5; ++t) {
      const vecd x = random_state(L, g, 1.0);
      vecd e1(n), e2(n), J1(size_t(n) * n), J2(J1.size()), R1(J1.size()), R2(J1.size());
      vecd B1(size_t(n) * m), B2(B1.size()), G1(size_t(n) * k), G2(G1.size());
      EXPECT_EQ(F.energy(x.data()), L.energy(x.data()));
      L.effort(x.data(), e1.data());
      F.effort(x.data(), e2.data());
      L.structure(x.data(), J1.data(), R1.data());
      F.structure(x.data(), J2.data(), R2.data());
      L.port_map(x.data(), B1.data());
      F.port_map(x.data(), B2.data());
      L.input_map(x.data(), G1.data());
      F.input_map(x.data(), G2.data());
      EXPECT_EQ(e1, e2);
      EXPECT_EQ(J1, J2);
      EXPECT_EQ(R1, R2);
      EXPECT_EQ(B1, B2);
      EXPECT_EQ(G1, G2);
    }
  }
  // What is wrong is said: no body, a flag that is not a boolean, a limb with no chain.
  EXPECT_THROW(parse_law(R"({"format": "cvc-ph-law/1", "kind": "floating"})"), std::runtime_error);
  std::string bad = law_json(floating_law(go2_body_spec()));
  bad.replace(bad.find("\"generalized\": false"), 20, "\"generalized\": \"no\"");
  EXPECT_THROW(parse_law(bad), std::runtime_error);
  std::string nochain = law_json(floating_law(go2_body_spec()));
  nochain.replace(nochain.find("\"chain\""), 7, "\"chains\"");
  EXPECT_THROW(parse_law(nochain), std::runtime_error);
  // A port component is a whole number (1.5 was read as 1).
  std::string half = law_json(floating_law(go2_body_spec()));
  half.replace(half.find("\"components\": [0, 1, 2]"), 24, "\"components\": [0, 1.5, 2]");
  EXPECT_THROW(parse_law(half), std::runtime_error);
}

TEST(PhFloating, TheFrozenViewIsTheLaw) {
  // freeze(): the momenta active, B and G the law's maps, the effort the law's on them and its
  // Jacobian M^-1.
  go2_body_options o;
  o.body_contacts = true;
  const auto L = go2_body_law(o);
  rng g(23);
  const vecd x = random_state(*L, g);
  const auto f = L->freeze(x.data());
  ASSERT_TRUE(f);
  const int N = L->state_dim(), nv = L->dofs();
  ASSERT_EQ(f->active.size(), size_t(nv));
  EXPECT_EQ(f->active.front(), L->momenta());
  vecd B(size_t(N) * L->port_dim()), G(size_t(N) * L->input_dim()), e(N), ef(N),
      de(size_t(nv) * nv);
  L->port_map(x.data(), B.data());
  L->input_map(x.data(), G.data());
  EXPECT_EQ(f->B, B);
  EXPECT_EQ(f->G, G);
  L->effort(x.data(), e.data());
  f->effort(x.data(), ef.data(), de.data());
  double worst = 0, worst_j = 0;
  for (int i = 0; i < nv; ++i)
    worst = std::max(worst, std::fabs(ef[L->momenta() + i] - e[L->momenta() + i]));
  vecd xp = x, ep(N), em(N);
  for (int b = 0; b < nv; ++b) {
    const int j = L->momenta() + b;
    const double h = 1e-6;
    xp[j] = x[j] + h;
    L->effort(xp.data(), ep.data());
    xp[j] = x[j] - h;
    L->effort(xp.data(), em.data());
    xp[j] = x[j];
    for (int a = 0; a < nv; ++a)
      worst_j =
          std::max(worst_j, std::fabs(de[size_t(a) * nv + b] -
                                      (ep[L->momenta() + a] - em[L->momenta() + a]) / (2 * h)));
  }
  EXPECT_LT(worst, 1e-12);
  EXPECT_LT(worst_j, 1e-6);
}

TEST(PhFloating, FreeFlightKeepsMomentumAndEnergy) {
  // Without gravity or damping, nothing outside acts: the world-frame momentum and angular
  // momentum stay, and so does the energy, to the step's own error (second order).
  go2_body_options o;
  o.gravity = 0;
  o.damping = 0;
  const auto L = go2_body_law(o);
  composite s;
  s.add_block(L, "go2");
  rng g(21);
  const vecd x0 = random_state(*L, g, 1.5);
  auto momentum = [&](const vecd &x) {
    // R P, and r x R P + R L about the world's origin.
    const double *q = x.data() + 3;
    const double w = q[0], a = q[1], b = q[2], c = q[3], n = w * w + a * a + b * b + c * c;
    const double R[9] = {(w * w + a * a - b * b - c * c) / n,
                         2 * (a * b - w * c) / n,
                         2 * (a * c + w * b) / n,
                         2 * (a * b + w * c) / n,
                         (w * w - a * a + b * b - c * c) / n,
                         2 * (b * c - w * a) / n,
                         2 * (a * c - w * b) / n,
                         2 * (b * c + w * a) / n,
                         (w * w - a * a - b * b + c * c) / n};
    const double *P = x.data() + L->momenta(), *Lb = P + 3;
    std::array<double, 6> h{};
    for (int i = 0; i < 3; ++i)
      for (int k = 0; k < 3; ++k) {
        h[i] += R[i * 3 + k] * P[k];
        h[3 + i] += R[i * 3 + k] * Lb[k];
      }
    const double *r = x.data();
    h[3] += r[1] * h[2] - r[2] * h[1];
    h[4] += r[2] * h[0] - r[0] * h[2];
    h[5] += r[0] * h[1] - r[1] * h[0];
    return h;
  };
  const auto h0 = momentum(x0);
  const double E0 = L->energy(x0.data());
  double drift[2] = {0, 0}, edrift[2] = {0, 0}, unit = 0;
  for (int pass = 0; pass < 2; ++pass) {
    transition_opts t;
    t.dt = pass == 0 ? 2e-3 : 1e-3;
    t.substeps = 1;
    t.solve.tol = 1e-13;
    t.solve.max_iter = 60;
    vecd x = x0;
    const vecd u(L->input_dim(), 0.0);
    for (int k = 0; k < static_cast<int>(std::lround(0.4 / t.dt)); ++k) {
      step(s, t, u.data(), x.data());
      const auto h = momentum(x);
      for (int i = 0; i < 6; ++i)
        drift[pass] = std::max(drift[pass], std::fabs(h[i] - h0[i]));
      edrift[pass] = std::max(edrift[pass], std::fabs(L->energy(x.data()) - E0));
      const double *q = x.data() + 3;
      unit = std::max(unit,
                      std::fabs(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3] -
                                (x0[3] * x0[3] + x0[4] * x0[4] + x0[5] * x0[5] + x0[6] * x0[6])));
    }
  }
  std::cout << "free flight over 0.4 s (E = " << E0 << " J): momentum drift " << sci(drift[0])
            << " / " << sci(drift[1]) << ", energy " << sci(edrift[0]) << " / " << sci(edrift[1])
            << " J at dt 2e-3 / 1e-3; |quat|^2 " << sci(unit) << "\n";
  EXPECT_LT(drift[1], 1e-6 * (1 + std::fabs(E0)));
  EXPECT_LT(edrift[1], 1e-4 * E0);
  EXPECT_GT(edrift[0] / edrift[1], 3.0); // second order
  EXPECT_LT(unit, 1e-12);
}

TEST(PhFloating, AccelerationsAreTheFields) {
  // acceleration() (M^-1 (dmu/dt - dM/dt v), dM/dt by forward-mode) against the velocities of a
  // fine RK4 rollout of the field, central in time, under torques, a push and foot forces.
  const auto L = go2_body_law();
  composite s;
  s.add_block(L, "go2");
  rng g(17);
  double worst = 0;
  for (int k = 0; k < 5; ++k) {
    const vecd x = random_state(*L, g);
    vecd u(L->input_dim());
    for (double &v : u)
      v = 5 * g.normal();
    vecd a(L->dofs()), vp(L->dofs()), vm(L->dofs());
    L->acceleration(x.data(), u.data(), a.data());
    const double h = 2e-6;
    vecd xp = x, xm = x;
    step_rk4(s, h, u.data(), xp.data());
    step_rk4(s, -h, u.data(), xm.data());
    L->velocity(xp.data(), vp.data());
    L->velocity(xm.data(), vm.data());
    for (int i = 0; i < L->dofs(); ++i)
      worst = std::max(worst, rel(a[i], (vp[i] - vm[i]) / (2 * h)));
  }
  std::cout << "accelerations against the field's rollout: " << sci(worst) << "\n";
  EXPECT_LT(worst, 1e-6);
}

TEST(PhFloating, RefusesABadSpec) {
  floating_spec s = go2_body_spec();
  s.body.mass = 0;
  EXPECT_THROW(floating_law{s}, std::invalid_argument);
  s = go2_body_spec();
  s.limbs[0].links.pop_back();
  EXPECT_THROW(floating_law{s}, std::invalid_argument);
  s = go2_body_spec();
  s.limbs[1].chain.axis[0] = {1.0, 1.0, 0.0};
  EXPECT_THROW(floating_law{s}, std::invalid_argument);
  s = go2_body_spec();
  s.limbs[2].damping = {1.0};
  EXPECT_THROW(floating_law{s}, std::invalid_argument);
}

// ── against MuJoCo ──────────────────────────────────────────────────────────────────────────────

using cvc::physics::mujoco_robot;
using cvc::physics::mujoco_robot_options;

std::string go2_scene() { return std::string(CVC_MUJOCO_MENAGERIE_DIR) + "/unitree_go2/scene.xml"; }

// The Go2 in torque mode, with its joints' dry friction off (a constraint MuJoCo solves, which
// the floating base does not model) and the free dynamics alone: high above the floor, no joint
// at a limit.
mujoco_robot free_go2(const std::string &integrator = {}, double timestep = 0.0) {
  mujoco_robot_options o;
  o.model = go2_scene();
  o.mode = cvc::physics::actuator_mode::torque;
  o.integrator = integrator;
  o.timestep = timestep;
  for (const char *leg : {"FL", "FR", "RL", "RR"})
    for (const char *j : {"_hip_joint", "_thigh_joint", "_calf_joint"}) {
      cvc::physics::mujoco_joint_setting s;
      s.joint = std::string(leg) + j;
      s.frictionloss = 0.0;
      o.joints.push_back(s);
    }
  return mujoco_robot(o);
}

// A MuJoCo state well inside the joints' ranges, above the floor: anywhere in them, or (near)
// within 0.3 rad of the home keyframe's.
void random_mujoco_state(const mujoco_robot &go2, rng &g, vecd &qpos, vecd &qvel, double speed,
                         bool near = false) {
  qpos.assign(go2.nq(), 0.0);
  qvel.assign(go2.nv(), 0.0);
  qpos[0] = g.normal();
  qpos[1] = g.normal();
  qpos[2] = 3.0 + g.uniform();
  double n = 0;
  for (int k = 0; k < 4; ++k) {
    qpos[3 + k] = g.normal();
    n += qpos[3 + k] * qpos[3 + k];
  }
  for (int k = 0; k < 4; ++k)
    qpos[3 + k] /= std::sqrt(n);
  for (int a = 0; a < go2.actuators(); ++a) {
    const double lo = go2.joint_min(a), hi = go2.joint_max(a), pad = 0.05 * (hi - lo);
    const double home = a % 3 == 0 ? 0.0 : a % 3 == 1 ? 0.9 : -1.8;
    qpos[go2.actuator_qpos(a)] =
        near ? home + uniform(g, -0.3, 0.3) : uniform(g, lo + pad, hi - pad);
  }
  for (int i = 0; i < go2.nv(); ++i)
    qvel[i] = (i < 6 ? 1.0 : 3.0) * speed * g.normal();
}

TEST(PhFloating, Go2MatchesMujocoAtRandomPoses) {
  // MuJoCo's joint-space inertia (mj_fullM) and free-flight accelerations (mj_forward's
  // qacc_smooth: no contacts, limits or dry friction, as poses anywhere in the joints' ranges fold
  // legs into the body) at random poses, velocities and torques, against the floating base's M(q)
  // and acceleration() in MuJoCo's coordinates (qvel's linear part in world axes:
  // M_mujoco = T^T M T, T = diag(R^T, I)).
  if (!mujoco_robot::available())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  mujoco_robot go2 = free_go2();
  const auto L = go2_body_law();
  ASSERT_EQ(go2.nq(), 7 + L->joints());
  ASSERT_EQ(go2.nv(), L->dofs());
  for (int a = 0; a < go2.actuators(); ++a)
    ASSERT_EQ(go2.actuator_qvel(a), 6 + a); // the legs in floating.h's order
  EXPECT_NEAR(go2.mass(), L->total_mass(), 1e-12);
  const int nv = L->dofs();
  rng g(41);
  double worst_m = 0, worst_a = 0, largest_a = 0, worst_e = 0;
  for (int k = 0; k < 100; ++k) {
    vecd qpos, qvel;
    random_mujoco_state(go2, g, qpos, qvel, 1.0);
    go2.set_state(qpos, qvel);
    vecd u(L->input_dim(), 0.0);
    for (int a = 0; a < go2.actuators(); ++a) {
      u[a] = uniform(g, -20, 20);
      go2.command(a, u[a]);
    }
    const vecd x = floating_state(*L, qpos, qvel);
    vecd M(size_t(nv) * nv);
    L->mass_matrix(x.data(), M.data());
    const std::vector<double> Mj = go2.mass_matrix();
    const cvc::physics::quat q = go2.base_rotation();
    const double w = q.w, a = q.x, b = q.y, c = q.z;
    const double R[9] = {1 - 2 * (b * b + c * c), 2 * (a * b - w * c),     2 * (a * c + w * b),
                         2 * (a * b + w * c),     1 - 2 * (a * a + c * c), 2 * (b * c - w * a),
                         2 * (a * c - w * b),     2 * (b * c + w * a),     1 - 2 * (a * a + b * b)};
    auto T = [&](int r, int col) { // v_ours = T v_mujoco
      if (r < 3 && col < 3)
        return R[col * 3 + r];
      return r == col && r >= 3 ? 1.0 : 0.0;
    };
    for (int i = 0; i < nv; ++i)
      for (int j = 0; j < nv; ++j) {
        double m = 0;
        for (int r = 0; r < nv; ++r)
          for (int s = 0; s < nv; ++s) {
            const double tr = T(r, i), ts = T(s, j);
            if (tr != 0.0 && ts != 0.0)
              m += tr * M[size_t(r) * nv + s] * ts;
          }
        worst_m = std::max(worst_m, rel(m, Mj[size_t(i) * nv + j]));
      }
    const vecd mine = floating_qacc(*L, x.data(), u.data());
    const std::vector<double> theirs = go2.accelerations(false);
    for (int i = 0; i < nv; ++i) {
      worst_a = std::max(worst_a, std::fabs(mine[i] - theirs[i]));
      largest_a = std::max(largest_a, std::fabs(theirs[i]));
    }
    worst_e = std::max(worst_e, std::fabs(go2.energy().total() - L->energy(x.data())));
  }
  std::cout << "Go2 against MuJoCo " << mujoco_robot::version() << " at 100 random poses: M "
            << sci(worst_m) << " (relative), qacc " << sci(worst_a) << " (largest "
            << sci(largest_a) << "), energy " << sci(worst_e) << " J\n";
  EXPECT_LT(worst_m, 1e-12);
  EXPECT_LT(worst_a, 1e-10 * largest_a);
  EXPECT_LT(worst_e, 1e-10);
}

TEST(PhFloating, Go2RolloutsMatchMujoco) {
  // 0.2 s from random states near the stance under held torques, against MuJoCo's RK4 at 50 us
  // (its own error below 1e-13 rad here): RK4 on the floating base's field agrees to its
  // fourth-order error, and Algorithm 2's split step to its second-order one. No joint may reach
  // its limit (a constraint MuJoCo would add), which the rollouts check.
  if (!mujoco_robot::available())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  mujoco_robot go2 = free_go2("rk4", 5e-5);
  const auto L = go2_body_law();
  composite s;
  s.add_block(L, "go2");
  rng g(43);
  double rk4_err = 0, split_err[2] = {0, 0};
  for (int k = 0; k < 3; ++k) {
    vecd qpos, qvel;
    random_mujoco_state(go2, g, qpos, qvel, 0.4, true);
    go2.set_state(qpos, qvel);
    vecd u(L->input_dim(), 0.0);
    for (int a = 0; a < go2.actuators(); ++a) {
      u[a] = uniform(g, -3, 3);
      go2.command(a, u[a]);
    }
    go2.step(4000);
    const std::vector<double> truth = go2.qpos();
    auto run = [&](step_scheme scheme, double dt) {
      transition_opts o;
      o.dt = dt;
      o.substeps = 1;
      o.scheme = scheme;
      o.solve.tol = 1e-13;
      o.solve.max_iter = 60;
      vecd x = floating_state(*L, qpos, qvel);
      for (int i = 0; i < static_cast<int>(std::lround(0.2 / dt)); ++i) {
        step(s, o, u.data(), x.data());
        for (int a = 0; a < go2.actuators(); ++a) {
          const double qa = x[floating_law::angles + a];
          EXPECT_TRUE(qa > go2.joint_min(a) && qa < go2.joint_max(a)) << "joint " << a;
        }
      }
      double e = 0;
      for (int j = 0; j < 7 + L->joints(); ++j)
        if (j < 3 || j >= 7)
          e = std::max(e, std::fabs(x[j] - truth[j]));
      return e;
    };
    rk4_err = std::max(rk4_err, run(step_scheme::rk4, 1e-3));
    split_err[0] = std::max(split_err[0], run(step_scheme::split, 2e-3));
    split_err[1] = std::max(split_err[1], run(step_scheme::split, 1e-3));
  }
  std::cout << "Go2 rollouts against MuJoCo RK4: RK4 at 1 ms " << sci(rk4_err)
            << ", the split step at 2 / 1 ms " << sci(split_err[0]) << " / " << sci(split_err[1])
            << " (rad and m)\n";
  EXPECT_LT(rk4_err, 1e-8);
  EXPECT_LT(split_err[1], 1e-3);
  EXPECT_GT(split_err[0] / split_err[1], 3.5);
  EXPECT_LT(split_err[0] / split_err[1], 4.5);
}

} // namespace

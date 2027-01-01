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
#include <chrono>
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
#include <stdexcept>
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

// The Go2 on four soft feet (and, with body, its 42 body points), each contact's compression its
// point's depth below the floor at z = 0; from the home keyframe, the base `drop` above where each
// foot is 13 mm into the floor.
struct standing_go2 {
  std::shared_ptr<const floating_law> L;
  composite s;
  std::vector<int> contacts;
  vecd x;
};

standing_go2 make_standing(bool body, double drop = 0.0) {
  standing_go2 g;
  go2_body_options o;
  o.dry_friction = true;
  o.body_contacts = body;
  g.L = go2_body_law(o);
  const int go2 = g.s.add_block(g.L, "go2");
  for (int l = 0; l < 4; ++l) {
    const go2_leg leg = static_cast<go2_leg>(l);
    g.contacts.push_back(attach_foot(g.s, go2, 3 * l, go2_foot_contact(leg), to_string(leg)));
  }
  for (int k = 0; k < g.L->points(); ++k)
    g.contacts.push_back(attach_foot(g.s, go2, g.L->point_port(k), go2_body_contact(*g.L, k),
                                     g.L->spec().points[k].name));
  vecd qpos(19, 0.0), qvel(18, 0.0);
  qpos[3] = 1.0;
  const double home[3] = {0.0, 0.9, -1.8};
  for (int j = 0; j < 12; ++j)
    qpos[7 + j] = home[j % 3];
  vecd xb = floating_state(*g.L, qpos, qvel);
  xb[2] = drop - 0.013 - g.L->point(xb.data(), 0)[2];
  g.x.assign(g.s.state_dim(), 0.0);
  std::copy(xb.begin(), xb.end(), g.x.begin());
  for (int l = 0; l < 4; ++l)
    g.x[g.s.state_offset(g.contacts[l])] = -g.L->point(xb.data(), l)[2];
  for (int k = 0; k < g.L->points(); ++k)
    g.x[g.s.state_offset(g.contacts[4 + k])] = -g.L->body_point_position(xb.data(), k)[2];
  return g;
}

transition_opts forecast_step(bool frozen = true) {
  transition_opts t;
  t.dt = 0.0005;
  t.substeps = 1;
  t.coupling = coupling_scheme::cayley;
  t.order = split_order::inputs_with_coupling;
  t.solve.tol = 1e-10;
  t.solve.max_iter = 40;
  t.frozen_coupling = frozen;
  return t;
}

// The stance servo (kp 60, kd 2) on the home keyframe's angles.
void servo(const floating_law &L, const vecd &x, vecd &u) {
  const double home[3] = {0.0, 0.9, -1.8};
  vecd v(L.dofs());
  L.velocity(x.data(), v.data());
  for (int a = 0; a < 12; ++a)
    u[a] = 60.0 * (home[a % 3] - x[floating_law::angles + a]) - 2.0 * v[6 + a];
}

go2_body_options with_body_points() {
  go2_body_options o;
  o.body_contacts = true;
  return o;
}

TEST(PhSoftContact, MujocosLawAndItsEnergy) {
  // The impedance runs from dmin at no compression to dmax at the width (MuJoCo's solimp curve,
  // continuous at the midpoint); the force is the energy's derivative and derivatives() its own,
  // for a foot (its dmax 1, clipped to 0.9999) and a body point.
  const soft_contact_law foot(go2_foot_contact(go2_leg::front_left).contact);
  const auto L = go2_body_law(with_body_points());
  const soft_contact_law box(go2_body_contact(*L, 0).contact);
  for (const soft_contact_law *c : {&foot, &box}) {
    const soft_contact_spec &p = c->spec();
    EXPECT_NEAR(c->impedance(0.0), p.dmin, 1e-15);
    EXPECT_NEAR(c->impedance(p.width), std::min(p.dmax, 0.9999), 1e-15);
    const double m = p.midpoint * p.width;
    EXPECT_NEAR(c->impedance(m - 1e-12), c->impedance(m + 1e-12), 1e-9);
    double worst = 0, worst_d = 0;
    const double reach = 1.4 * p.width - p.offset;
    for (int k = 0; k <= 60; ++k) {
      const double s = p.offset + 1e-7 + reach * k / 60.0;
      const double h = 1e-9;
      double xp = s + h, xm = s - h, x0 = s;
      const double dH = (c->energy(&xp) - c->energy(&xm)) / (2 * h);
      worst = std::max(worst, std::fabs(dH - c->force(s)) / (1 + c->force(s)));
      double df = 0, g = 0, dg = 0;
      c->derivatives(s, df, g, dg);
      EXPECT_NEAR(g, c->gate(&x0), 1e-12 * (1 + g));
      const double fd = (c->force(s + h) - c->force(s - h)) / (2 * h);
      worst_d = std::max(worst_d, std::fabs(df - fd) / (1 + std::fabs(fd)));
    }
    std::cout << "soft contact (dmax " << p.dmax << "): dH/ds against f " << sci(worst)
              << ", f' against differences " << sci(worst_d) << " (relative)\n";
    EXPECT_LT(worst, 1e-5); // the central difference's own error, near the cap
    EXPECT_LT(worst_d, 1e-4);
  }
  // MuJoCo 4.0's standing Go2: its front-left foot carries 33.40 N 12.56 mm into the floor.
  const double f = foot.force(0.01256);
  std::cout << "foot law at 12.56 mm: " << f << " N (MuJoCo: 33.40 N)\n";
  EXPECT_NEAR(f, 33.40, 0.4);
  EXPECT_THROW(soft_contact_law(soft_contact_spec{}), std::invalid_argument);
}

TEST(PhSoftContact, TheEnergyHoldsOnEveryCurve) {
  // Curves at solimp's edges: flat once clipped (dmin = dmax past 0.9999, or both at 1), linear
  // (power 1: 1 / (1 - d) rises to 1e4 over the last 1e-4 of the width), a midpoint near either
  // end, a power below 2. The energy is the force's integral (against the trapezoid on a fine
  // grid) and rises with the compression.
  struct curve {
    double dmin, dmax, midpoint, power;
  };
  for (const curve &v :
       {curve{0.99995, 1.0, 0.5, 2.0}, curve{1.0, 1.0, 0.5, 2.0}, curve{0.5, 1.0, 0.5, 1.0},
        curve{0.015, 1.0, 0.02, 2.0}, curve{0.015, 1.0, 0.98, 3.0}, curve{0.2, 0.9999, 0.3, 1.5},
        curve{0.9, 0.95, 0.5, 6.0}}) {
    soft_contact_spec p;
    p.stiffness = 4000;
    p.offset = -0.001;
    p.width = 0.02;
    p.dmin = v.dmin;
    p.dmax = v.dmax;
    p.midpoint = v.midpoint;
    p.power = v.power;
    const soft_contact_law c(p);
    EXPECT_LE(c.impedance(p.width), 0.9999);
    EXPECT_GE(c.impedance(0.0), 1e-4);
    const int n = 400000;
    const double top = 1.5 * p.width + p.offset; // past the width
    double trap = 0, prev = 0, worst = 0, last = 0;
    for (int i = 1; i <= n; ++i) {
      const double s = p.offset + (top - p.offset) * i / n;
      const double f = c.force(s);
      trap += 0.5 * (prev + f) * (top - p.offset) / n;
      prev = f;
      if (i % 4000 == 0) {
        const double H = c.energy(&s);
        ASSERT_TRUE(std::isfinite(H));
        EXPECT_GE(H, last);
        last = H;
        worst = std::max(worst, std::fabs(H - trap) / trap);
      }
    }
    std::cout << "soft contact (" << v.dmin << ", " << v.dmax << ", midpoint " << v.midpoint
              << ", power " << v.power << "): energy against the trapezoid " << sci(worst) << "\n";
    EXPECT_LT(worst, 1e-6);
  }
}

TEST(PhSoftContact, TheCurveIsClippedAsMujocosIs) {
  // MuJoCo clips the midpoint to [1e-4, 0.9999] as it clips dmin and dmax, and draws a width
  // below 1e-15 flat at the mean of dmin and dmax.
  soft_contact_spec p;
  p.stiffness = 1e4;
  p.width = 0.001;
  for (double m : {1e-6, 1 - 1e-6}) {
    soft_contact_spec q = p, c = p;
    q.midpoint = m;
    c.midpoint = m < 0.5 ? 1e-4 : 0.9999;
    const soft_contact_law a(q), b(c);
    for (double r : {1e-9, 1e-7, 1e-5, 5e-4, 0.999e-3}) {
      EXPECT_EQ(a.impedance(r), b.impedance(r));
      const double s = r;
      EXPECT_EQ(a.energy(&s), b.energy(&s));
    }
  }
  soft_contact_spec f = p;
  f.width = 1e-16;
  const soft_contact_law flat(f);
  EXPECT_EQ(flat.impedance(0.0), 0.5 * (0.9 + 0.95));
  EXPECT_EQ(flat.impedance(1e-3), 0.5 * (0.9 + 0.95));
  const double s = 2e-3, d = 0.925;
  EXPECT_NEAR(flat.energy(&s), 0.5 * 1e4 * d * d / (1 - d) * s * s, 1e-12);
}

TEST(PhSoftContact, TheEnergyIsFiniteAndQuickOnEveryCurve) {
  // Curves where the old integrand was 0 / 0 (a midpoint of 1e-4 at power 100: m^(p - 1)
  // underflows), or where rounding kept the parts from ever agreeing (a width far below the
  // offset; a power-50 curve's last 1e-4 of width at the 0.9999 cap; 1 - (1 - x)^p cancelling
  // just past a small midpoint), sampled across the width and densely past the midpoint: each
  // energy() is finite, rises with the compression, and the calls take well under a second
  // (they took an hour, or milliseconds to seconds each).
  struct curve {
    double dmin, dmax, width, midpoint, power, offset;
  };
  const auto t0 = std::chrono::steady_clock::now();
  int calls = 0;
  for (const curve &v :
       {curve{0.9, 0.95, 0.001, 1e-4, 100, 0.0}, curve{0.9, 0.95, 1e-7, 0.5, 2, -0.01},
        curve{0.015, 1.0, 1e-6, 0.5, 2, -0.01}, curve{0.233, 0.79, 1.77e-9, 2.15e-5, 1, -1.44e-4},
        curve{0.015, 1.0, 0.022, 0.9999, 50, 0.0}, curve{0.015, 1.0, 0.022, 0.99998, 52, 0.0},
        curve{1e-4, 1.0, 1e-3, 1e-4, 100, -0.01}}) {
    soft_contact_spec p;
    p.stiffness = 1e4;
    p.dmin = v.dmin;
    p.dmax = v.dmax;
    p.width = v.width;
    p.midpoint = v.midpoint;
    p.power = v.power;
    p.offset = v.offset;
    const soft_contact_law c(p);
    std::vector<double> at;
    for (int i = 1; i <= 200; ++i)
      at.push_back(3 * p.width * i / 200);
    for (int i = 1; i <= 100; ++i) // past the midpoint, by up to its own size
      at.push_back(p.width * v.midpoint * (1 + i / 100.0));
    std::sort(at.begin(), at.end());
    double last = 0;
    for (double r : at) {
      const double s = p.offset + r;
      const double H = c.energy(&s);
      ++calls;
      ASSERT_TRUE(std::isfinite(H)) << "curve " << v.width << " / " << v.power << " at " << s;
      EXPECT_GE(H, last * (1 - 1e-12));
      last = H;
    }
  }
  const double seconds =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  std::cout << calls << " energies on hard curves in " << seconds << " s\n";
  EXPECT_LT(seconds, 5.0); // generous for sanitizer builds; ~0.1 s optimized
}

TEST(PhSoftContact, TheCurveDoesNotCancelPastASmallMidpoint) {
  // Just past a midpoint of 1e-4 the upper piece is m + (1 - m) (1 - (1 - u)^p): written as
  // 1 - (1 - m) ((1 - x) / (1 - m))^p it loses 1e-11 of itself to cancellation. Against the
  // same curve's binomial series.
  soft_contact_spec p;
  p.stiffness = 1e4;
  p.dmin = 1e-4;
  p.dmax = 1.0;
  p.width = 1e-3;
  p.midpoint = 1e-4;
  p.power = 100;
  const soft_contact_law c(p);
  // The reference: 1 - (1 - u)^p by its binomial series, p u <= 2e-3 here (no cancellation, and
  // no long double, which is double on MSVC and Apple's arm64).
  const double lo = 1e-4, hi = 0.9999, m = 1e-4, P = 100;
  double worst = 0;
  for (int i = 1; i <= 200; ++i) {
    const double x = 1e-4 * (1 + 1e-3 * i); // past the midpoint, by up to 20% of it
    const double u = (x - m) / (1 - m);
    double term = 1, rise = 0; // term: binom(P, k) (-u)^k
    for (int k = 1; k <= 12; ++k) {
      term *= -(P - k + 1) / k * u;
      rise -= term;
    }
    const double d = lo + (m + (1 - m) * rise) * (hi - lo);
    worst = std::max(worst, std::fabs((c.impedance(x * p.width) - d) / d));
  }
  std::cout << "impedance past a small midpoint against its series: " << sci(worst) << "\n";
  EXPECT_LT(worst, 1e-13); // the cancelling form is off by about 1e-11
}

TEST(PhSoftContact, TheEnergyFollowsASteepCurve) {
  // At power 4000 or 10000 the curve rises within W / p of the midpoint, between a part's nodes,
  // and with the midpoint at 0.9999, 1 / (1 - d) peaks within about 1e-8 of it: the energy must
  // still be the force's integral (against a long-double trapezoid, 2e6 points across the
  // layer's 100 / p) and its derivative the force there.
  for (double power : {4000.0, 10000.0})
    for (double mid : {0.5, 0.9999}) {
      soft_contact_spec p;
      p.stiffness = 1e4;
      p.dmin = 1e-4;
      p.dmax = 1.0;
      p.width = 1e-3;
      p.midpoint = mid;
      p.power = power;
      const soft_contact_law c(p);
      auto trapezoid = [&](double a, double b, int n) {
        long double sum = 0, prev = c.force(a);
        for (int i = 1; i <= n; ++i) {
          const long double f = c.force(a + (b - a) * i / n);
          sum += 0.5L * (prev + f) * ((b - a) / n);
          prev = f;
        }
        return sum;
      };
      const double W = p.width, m = mid * W, a = m * (1 - 50 / power), b = m + (W - m) * 50 / power;
      const double trap =
          double(trapezoid(0, a, 200000) + trapezoid(a, b, 2000000) + trapezoid(b, W, 200000));
      const double H = c.energy(&W);
      EXPECT_NEAR(H, trap, 1e-6 * trap) << "power " << power << ", midpoint " << mid;
      double worst = 0;
      for (double t : {-2.0, -1.0, -0.5, 0.5, 1.0, 2.0}) {      // across the layer
        const double off = t * (t < 0 ? mid : 1 - mid) / power; // from the midpoint, of W
        const double s = p.width * (mid + off), h = 1e-3 * std::fabs(off) * p.width;
        double sp = s + h, sm = s - h;
        const double dH = (c.energy(&sp) - c.energy(&sm)) / (2 * h), f = c.force(s);
        worst = std::max(worst, std::fabs(dH - f) / (1e-12 + std::fabs(f)));
      }
      EXPECT_LT(worst, 1e-3) << "power " << power << ", midpoint " << mid;
    }
}

TEST(PhSoftContact, TheGo2OnTheGroundRoundTripsThroughFiles) {
  // go2_on_ground (the study's model) writes to cvc-ph-system/1 and reads back as the same system:
  // the same text, the same state for MuJoCo's qpos and qvel, and the same steps bit for bit. A
  // soft contact's every parameter crosses.
  go2_body_options o;
  o.dry_friction = true;
  o.body_contacts = true;
  const composite s = go2_on_ground(go2_body_law(o));
  ASSERT_EQ(s.blocks(), 1 + 4 + 42);
  EXPECT_EQ(s.name(1), "FL");
  const std::string text = system_json(s);
  const composite back = parse_system(text);
  EXPECT_EQ(system_json(back), text);
  vecd qpos = {0.02, -0.01, 0.27, 1.0, 0.0, 0.0, 0.0};
  for (int l = 0; l < 4; ++l)
    qpos.insert(qpos.end(), {0.0, 0.9, -1.8});
  vecd qvel(18, 0.0);
  qvel[1] = 0.6; // pushed sideways
  vecd a = go2_on_ground_state(s, qpos, qvel), b = go2_on_ground_state(back, qpos, qvel);
  ASSERT_EQ(a, b);
  for (int l = 0; l < 4; ++l)
    EXPECT_GT(a[s.state_offset(1 + l)], 0.0) << "foot " << l << " touches";
  const vecd u(s.input_dim(), 0.0);
  for (int k = 0; k < 40; ++k) {
    step(s, forecast_step(true), u.data(), a.data());
    step(back, forecast_step(true), u.data(), b.data());
  }
  EXPECT_EQ(a, b);
  soft_contact_spec p;
  p.stiffness = 1234.5;
  p.offset = -0.003;
  p.dmin = 0.2;
  p.dmax = 0.97;
  p.width = 0.004;
  p.midpoint = 0.3;
  p.power = 3.5;
  const law_ptr c = parse_law(law_json(soft_contact_law(p)));
  const soft_contact_spec &q = dynamic_cast<const soft_contact_law &>(*c).spec();
  EXPECT_EQ(q.stiffness, p.stiffness);
  EXPECT_EQ(q.offset, p.offset);
  EXPECT_EQ(q.dmin, p.dmin);
  EXPECT_EQ(q.dmax, p.dmax);
  EXPECT_EQ(q.width, p.width);
  EXPECT_EQ(q.midpoint, p.midpoint);
  EXPECT_EQ(q.power, p.power);
  // The state follows each contact's pairing, not its block's place: the same system with its
  // blocks in another order (a file's) gets every contact the same compression, by name.
  std::string swapped = text;
  const size_t blocks = swapped.find("\"blocks\": ["); // (the limbs carry these names too)
  const size_t fl = swapped.find("{\"name\": \"FL\"", blocks),
               rr = swapped.find("{\"name\": \"RR\"", blocks);
  ASSERT_TRUE(fl != std::string::npos && rr != std::string::npos);
  const size_t fl_end = swapped.find('}', fl), rr_end = swapped.find('}', rr);
  const std::string fl_block = swapped.substr(fl, fl_end - fl + 1),
                    rr_block = swapped.substr(rr, rr_end - rr + 1);
  swapped.replace(rr, rr_block.size(), fl_block);
  swapped.replace(fl, fl_block.size(), rr_block);
  const composite other = parse_system(swapped);
  ASSERT_EQ(other.name(1), "RR");
  qpos[3] = 0.98; // pitched, so the feet's heights differ
  qpos[5] = 0.2;
  const vecd mine = go2_on_ground_state(s, qpos, qvel),
             theirs = go2_on_ground_state(other, qpos, qvel);
  for (int i = 1; i < s.blocks(); ++i) {
    const int j = other.find(s.name(i));
    EXPECT_EQ(mine[s.state_offset(i)], theirs[other.state_offset(j)]) << s.name(i);
  }
  EXPECT_NE(mine[s.state_offset(1)], mine[s.state_offset(4)]);
  // It refuses what is not a floating base on soft contacts at its z ports: a leg, contacts paired
  // with nothing, a contact on an x port.
  composite leg;
  leg.add_block(go2_leg_law(go2_leg::front_left), "FL");
  EXPECT_THROW(go2_on_ground_state(leg, qpos, qvel), std::invalid_argument);
  composite loose;
  const auto go2 = go2_body_law();
  loose.add_block(go2, "go2");
  for (int l = 0; l < 4; ++l)
    loose.add_block(std::make_shared<soft_contact_law>(go2_foot_contact(*go2, go2_leg(l)).contact));
  EXPECT_THROW(go2_on_ground_state(loose, qpos, qvel), std::invalid_argument);
  composite sideways;
  sideways.add_block(go2, "go2");
  attach_foot(sideways, 0, 0, go2_foot_contact(*go2, go2_leg::front_left), "FL");
  sideways.connect(0, 2, 1, 0, 1.0);  // cancel the z pairing attach_foot made
  sideways.connect(0, 0, 1, 0, -1.0); // and pair the contact with the foot's x port
  EXPECT_THROW(go2_on_ground_state(sideways, qpos, qvel), std::invalid_argument);
  // The feet's contacts are the given Go2's: its armature changes its calves' invweight0.
  go2_body_options heavy;
  heavy.armature = 0.05;
  const auto H = go2_body_law(heavy);
  const composite on = go2_on_ground(H);
  const double k = dynamic_cast<const soft_contact_law &>(on.law(1)).spec().stiffness;
  EXPECT_EQ(k, go2_foot_contact(*H, go2_leg::front_left).contact.stiffness);
  EXPECT_GT(k, 1.2 * go2_foot_contact(go2_leg::front_left).contact.stiffness);
}

TEST(PhSoftContact, APuckOnMujocosContactSteps) {
  // A 2 kg point on a MuJoCo contact (impratio 100, friction 0.8) under gravity and a sideways
  // push, from a state where plain Newton on the coupling stalled, sliding into the cone's stick
  // region (a kink the frozen path's one-sided Jacobian cannot cross; the reference solves those
  // stages): every step converges, the two paths agree, and the books close to the midpoint
  // rule's error on the contact's non-quadratic energy (an unsolved stage left 1e-3 J).
  const double m = 2.0;
  linear_spec l;
  l.n = 3;
  l.ports = 3;
  l.inputs = 3;
  l.Q = {1 / m, 0, 0, 0, 1 / m, 0, 0, 0, 1 / m};
  l.B = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  l.G = l.B;
  mujoco_contact_params mp;
  mp.impratio = 100;
  mp.friction = 0.8;
  composite s;
  const int body = s.add_block(std::make_shared<linear_law>(l), "puck");
  attach_foot(s, body, 0, mujoco_contact(mp, 1.0 / m), "floor");
  const vecd x = {-0.00178779418, 0.000142648616, 0.222708654, 0.00440271843};
  const vecd u = {1.0, 0.5, -9.81 * m};
  transition_opts t;
  t.dt = 2e-3;
  t.substeps = 1;
  t.coupling = coupling_scheme::cayley;
  t.order = split_order::coupling_outside;
  vecd a = x, b = x;
  for (int k = 0; k < 50; ++k) {
    step_ledger la, lb;
    t.frozen_coupling = true;
    EXPECT_TRUE(step(s, t, u.data(), a.data(), &la).converged) << "step " << k;
    t.frozen_coupling = false;
    EXPECT_TRUE(step(s, t, u.data(), b.data(), &lb).converged) << "step " << k;
    EXPECT_LT(std::fabs(la.residual()), 1e-6) << "step " << k;
  }
  double worst = 0;
  for (size_t i = 0; i < a.size(); ++i)
    worst = std::max(worst, std::fabs(a[i] - b[i]));
  std::cout << "puck on MuJoCo's contact: frozen against the reference " << sci(worst) << "\n";
  EXPECT_LT(worst, 1e-12);
}

TEST(PhSoftContact, MujocosInverseWeightsFromTheModel) {
  // MuJoCo's contact and dry-friction constants come from invweight0, which MuJoCo 4.0 compiles
  // for go2.xml as below; the floating Go2 gives the same at qpos0 (mobility at each body's centre
  // of mass, M^-1's diagonal).
  const auto L = go2_body_law();
  const vecd x0 = go2_qpos0(*L);
  const vecd inv = L->inverse_inertia(x0.data());
  const double dof[12] = {28.6367482775, 28.5577374655, 79.8865664181, 28.6322202973,
                          28.5576205705, 79.8865272942, 28.8344543207, 28.6916580676,
                          79.8232064702, 28.8397551673, 28.6915309160, 79.8231784752};
  const double body[13] = {0.0708133730, 0.1311024653, 0.1677906975, 1.7666946451, 0.1310612781,
                           0.1677469270, 1.7666669780, 0.1424113029, 0.1796008483, 1.7731506858,
                           0.1424572276, 0.1796462085, 1.7731735454};
  double worst = 0;
  for (int j = 0; j < 12; ++j)
    worst = std::max(worst, std::fabs(inv[6 + j] - dof[j]) / dof[j]);
  worst = std::max(worst,
                   std::fabs(L->mobility(x0.data(), -1, L->spec().body.com) - body[0]) / body[0]);
  for (int j = 0; j < 12; ++j) {
    const auto &com = L->spec().limbs[j / 3].links[j % 3].com;
    worst = std::max(worst, std::fabs(L->mobility(x0.data(), j, com) - body[1 + j]) / body[1 + j]);
  }
  std::cout << "invweight0 from the model against MuJoCo's: " << sci(worst) << " (relative)\n";
  EXPECT_LT(worst, 1e-9);
}

TEST(PhSoftContact, TheGo2StandsOnItsFeet) {
  // The floating Go2 with dry friction on four soft feet under its stance servos: it settles where
  // its feet carry its weight, and its books (the step's own) close. Friction here is MuJoCo's: a
  // stiff damper (impratio 100 times the normal's) in the cone, so a foot under a sustained
  // sideways load creeps, as MuJoCo's do (0.37 and 0.47 mm/s front and rear for MuJoCo 4.0's
  // standing Go2).
  standing_go2 g = make_standing(false);
  const transition_opts t = forecast_step();
  vecd u(g.s.input_dim(), 0.0);
  double residual = 0, gross = 0, splay_mid = 0;
  auto splay = [&]() { // the feet's mean distance from the base's centre line (y)
    double d = 0;
    for (int l = 0; l < 4; ++l)
      d += std::fabs(g.L->point(g.x.data(), l)[1]) / 4;
    return d;
  };
  const int steps = 1200;
  for (int k = 0; k < steps; ++k) {
    if (k % 4 == 0)
      servo(*g.L, g.x, u);
    step_ledger l;
    step(g.s, t, u.data(), g.x.data(), &l);
    residual += l.residual();
    gross += std::fabs(l.supplied) + l.block_loss + l.port_loss;
    if (k == steps / 2)
      splay_mid = splay();
  }
  double load = 0;
  for (int c : g.contacts)
    load += dynamic_cast<const soft_contact_law &>(g.s.law(c)).force(g.x[g.s.state_offset(c)]);
  const double weight = g.L->total_mass() * 9.81;
  const double creep = (splay() - splay_mid) / (0.5 * steps * t.dt);
  std::cout << "Go2 standing on soft feet: the feet carry " << load << " N of " << weight
            << " N; over the last 0.3 s they creep apart at " << sci(creep)
            << " m/s; books residual " << sci(residual) << " J of " << sci(gross) << " J moved\n";
  EXPECT_NEAR(load, weight, 0.01 * weight);
  EXPECT_GT(creep, 0.0);
  EXPECT_LT(creep, 1.5e-3);
  EXPECT_LT(std::fabs(residual), 1e-6 * gross);
}

TEST(PhSoftContact, FrozenCouplingIsTheReference) {
  // The coupling step on frozen blocks (the analytic Jacobian on the active coordinates) against
  // the finite-difference reference on the whole state: the Go2 dropped 5 mm onto its feet, with
  // its body points, under the servos.
  standing_go2 a = make_standing(true, 0.005), b = make_standing(true, 0.005);
  vecd u(a.s.input_dim(), 0.0);
  double worst = 0, scale = 0;
  for (int k = 0; k < 8; ++k) {
    servo(*a.L, a.x, u);
    step(a.s, forecast_step(true), u.data(), a.x.data());
    step(b.s, forecast_step(false), u.data(), b.x.data());
    for (size_t i = 0; i < a.x.size(); ++i) {
      worst = std::max(worst, std::fabs(a.x[i] - b.x[i]));
      scale = std::max(scale, std::fabs(b.x[i]));
    }
  }
  std::cout << "frozen coupling against the reference: " << sci(worst) << " (state up to "
            << sci(scale) << ")\n";
  EXPECT_LT(worst, 1e-9 * (1 + scale));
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
            << "; forecast over 24 control steps: joints " << sci(r.forecast_rmse) << " rad ("
            << sci(r.forecast_rmse_to_failure) << " to MuJoCo's failure; replayed forces "
            << sci(r.replay_rmse) << "), base height " << sci(r.height_error) << " m; failure "
            << r.truth_failure << " / forecast " << r.forecast_failure << "; energy "
            << r.truth.energy << " / " << r.forecast.energy << " J (actuators " << r.truth.actuators
            << " / " << r.forecast.actuators << ", contacts " << r.truth.contacts << " / "
            << r.forecast.contacts << ", damping " << r.truth.damping << " / " << r.forecast.damping
            << ", dry friction " << r.truth.friction << " / " << r.forecast.friction
            << "), model residual " << r.forecast.residual << " J (" << r.seconds << " s)\n";
}

TEST(PhGo2Push, NeedsMujoco) {
  // Without MuJoCo the study refuses; with it (no skip here, as the MuJoCo lane fails on one) the
  // tests below run it, and it refuses a horizon or delay that is not a whole number of control
  // steps, and a control step that is not a whole number of MuJoCo steps.
  if (!mujoco_robot::available()) {
    EXPECT_THROW(go2_push_study(study(1.0)), cvc::unsupported_exception);
    return;
  }
  go2_push_options o = study(1.0);
  for (double horizon : {1e-4, 0.05}) { // shorter than a control step; 2.5 of them
    o.horizon = horizon;
    EXPECT_THROW(go2_push_study(o), std::invalid_argument) << horizon;
  }
  o = study(1.0);
  o.control_dt = 0.021; // 10.5 MuJoCo steps (the horizon, 231 of them, is 21 of 11)
  o.horizon = 0.462;
  o.delay = 0;
  o.evaluate = 0.462;
  EXPECT_THROW(go2_push_study(o), std::invalid_argument);
  o = study(1.0);
  o.horizon = 0.4809; // 24.045 control steps, within half a MuJoCo step of 24
  EXPECT_THROW(go2_push_study(o), std::invalid_argument);
  o = study(1.0);
  o.delay = 0.03; // 1.5 control steps
  EXPECT_THROW(go2_push_study(o), std::invalid_argument);
}

TEST(PhGo2Push, ForecastsARecoverablePush) {
  // A 1 m/s lateral push, which the stance servos recover from: the forecast from the measured
  // state follows MuJoCo for 24 control steps and warns of nothing; its books close and its
  // energy change and dry friction are MuJoCo's; with MuJoCo's own forces replayed, the floating
  // Go2 follows to the integrators' difference.
  if (!mujoco_robot::available())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  const go2_push_result r = go2_push_study(study(1.0));
  report(r);
  EXPECT_FALSE(r.fell);
  EXPECT_EQ(r.unsolved, 0);
  EXPECT_EQ(r.truth_failure, -1);
  EXPECT_EQ(r.forecast_failure, -1);
  EXPECT_EQ(r.compared, 24);
  ASSERT_EQ(r.joint_error.size(), 12u);
  EXPECT_LT(r.forecast_rmse, 0.008);
  EXPECT_LT(*std::max_element(r.joint_error.begin(), r.joint_error.end()), 0.02);
  EXPECT_LT(r.replay_rmse, 3e-4);
  EXPECT_LT(r.height_error, 3e-3);
  EXPECT_LT(std::fabs(r.forecast.energy - r.truth.energy), 0.05 * std::fabs(r.truth.energy));
  EXPECT_LT(std::fabs(r.forecast.friction - r.truth.friction), 0.3 * std::fabs(r.truth.friction));
  EXPECT_LT(std::fabs(r.forecast.residual), 1e-6 * std::fabs(r.truth.energy));
  EXPECT_LT(std::fabs(r.truth.residual), 0.02 * std::fabs(r.truth.energy));
}

TEST(PhGo2Push, RetakesAStepItCannotSolve) {
  // At 3 m/s a hard impact leaves a coupling stage unsolved at the full step: the study takes it
  // again at half the length, so no step is left unconverged and the books close (they left
  // 0.23 J without the retake).
  if (!mujoco_robot::available())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  const go2_push_result r = go2_push_study(study(3.0));
  report(r);
  std::cout << "retaken " << r.retaken << ", unsolved " << r.unsolved << "\n";
  EXPECT_TRUE(r.fell);
  EXPECT_GT(r.retaken, 0);
  EXPECT_EQ(r.unsolved, 0);
  EXPECT_LT(std::fabs(r.forecast.residual), 0.01);
}

TEST(PhGo2Push, ForecastsAFall) {
  // At 2.25 m/s (Fig. 6's boundary push) the stance servos lose the robot: the forecast reaches
  // the failure predicate no later than MuJoCo does and at most two control steps earlier,
  // follows the joints to the fall, and lands the body on the floor beside MuJoCo's.
  if (!mujoco_robot::available())
    GTEST_SKIP() << "built without MuJoCo (CVC_WITH_MUJOCO)";
  const go2_push_result r = go2_push_study(study(2.25));
  report(r);
  EXPECT_TRUE(r.fell);
  EXPECT_EQ(r.unsolved, 0);
  ASSERT_GT(r.truth_failure, 0);
  ASSERT_GT(r.forecast_failure, 0);
  EXPECT_LE(r.forecast_failure, r.truth_failure);
  EXPECT_GE(r.forecast_failure, r.truth_failure - 2);
  EXPECT_LT(r.forecast_rmse_to_failure, 0.006);
  EXPECT_LT(r.forecast_rmse, 0.015);
  EXPECT_LT(r.height_error, 0.03); // the body lands; it does not go through the floor
  EXPECT_LT(r.replay_rmse, 5e-4);
}

} // namespace

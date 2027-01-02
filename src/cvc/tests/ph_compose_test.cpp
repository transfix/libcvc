/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph composition (inc/cvc/ph/compose.h): the structure a composed port-Hamiltonian system
// must have whatever its laws are, and the accuracy of its transitions. Nothing here needs a
// golden file:
//
//   - the power balance at random states of random heterogeneous systems (the pairing does no
//     work; dH/dt = -loss + supplied);
//   - the split step's energy residual falling as dt^2 with Euler coupling and dt^3 with midpoint
//     coupling, and its global first and second order against RK4;
//   - the whole-field implicit midpoint balancing a linear system exactly;
//   - a DC microgrid (linear DGUs, RL lines on a chain, and a fifth DGU added at one of two
//     buses), written as a cvc-ph-system/1 file, against a fine-step RK4 reference;
//   - the incidence pairing's signs, rewiring, malformed specs and files.

#include "temp_path.h"

#include <algorithm>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <clocale>
#include <cmath>
#include <cstdio>
#include <cvc/ph/compose.h>
#include <cvc/ph/rng.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace pt = boost::property_tree;
using namespace cvc::ph;

vecd numbers(const pt::ptree &t) {
  vecd out;
  if (t.empty()) {
    out.push_back(std::stod(t.data()));
    return out;
  }
  for (const auto &kv : t) {
    vecd v = numbers(kv.second);
    out.insert(out.end(), v.begin(), v.end());
  }
  return out;
}

std::string to_json(const pt::ptree &t) {
  std::ostringstream o;
  pt::write_json(o, t, false);
  return o.str();
}

std::string sci(double v) {
  char b[32];
  std::snprintf(b, sizeof b, "%.3e", v);
  return b;
}

// ── a random heterogeneous system ──────────────────────────────────────────────────────────────

mlp random_net(rng &g, int in, int hidden, int out, activation act) {
  mlp net;
  const int dims[3] = {in, hidden, out};
  for (int l = 0; l < 2; ++l) {
    dense_layer L;
    L.in = dims[l];
    L.out = dims[l + 1];
    for (int i = 0; i < L.in * L.out; ++i)
      L.W.push_back(g.normal() / std::sqrt(double(L.in)));
    for (int i = 0; i < L.out; ++i)
      L.b.push_back(0.3 * g.normal());
    L.act = l == 0 ? act : activation::identity;
    net.layers.push_back(L);
  }
  return net;
}

law_ptr random_canonical(rng &g, int n, int ports, int inputs, bool nets) {
  canonical_spec s;
  s.n = n;
  s.K.assign(size_t(n) * n, 0.0);
  for (int i = 0; i < n; ++i)
    for (int j = 0; j <= i; ++j)
      s.K[i * n + j] = s.K[j * n + i] = (i == j ? 1.5 : 0.2 * g.normal());
  s.center.assign(n, 0.1);
  if (nets) {
    s.v_net = random_net(g, n, 6, 1, activation::silu);
    s.v_scale = 0.3;
    s.m_net = random_net(g, n, 5, n, activation::tanh);
    s.m_min = 0.2;
    s.d_net = random_net(g, n, 4, n, activation::sigmoid);
    s.d_min = 0.05;
  } else {
    s.mass.assign(n, 1.3);
    s.damping.assign(n, 0.4);
  }
  s.ports = ports;
  s.inputs = inputs;
  for (int i = 0; i < 2 * n * ports; ++i)
    s.B.push_back(g.normal());
  for (int i = 0; i < 2 * n * inputs; ++i)
    s.G.push_back(g.normal());
  return std::make_shared<canonical_law>(s);
}

law_ptr random_linear(rng &g, int n, int ports, int inputs) {
  linear_spec s;
  s.n = n;
  s.ports = ports;
  s.inputs = inputs;
  vecd A(size_t(n) * n), S(size_t(n) * n);
  for (auto &v : A)
    v = g.normal();
  for (auto &v : S)
    v = g.normal();
  s.Q.assign(size_t(n) * n, 0.0);
  s.R.assign(size_t(n) * n, 0.0);
  s.J.assign(size_t(n) * n, 0.0);
  for (int i = 0; i < n; ++i)
    for (int j = 0; j < n; ++j) {
      for (int k = 0; k < n; ++k) {
        s.Q[i * n + j] += A[i * n + k] * A[j * n + k] / n; // A A^T / n, PSD
        s.R[i * n + j] += 0.3 * S[i * n + k] * S[j * n + k] / n;
      }
      s.J[i * n + j] = g.normal();
    }
  for (int i = 0; i < n; ++i) {
    s.Q[i * n + i] += 0.5;
    for (int j = 0; j < i; ++j) {
      s.J[i * n + j] = -s.J[j * n + i];
      s.R[i * n + j] = s.R[j * n + i];
      s.Q[i * n + j] = s.Q[j * n + i];
    }
    s.J[i * n + i] = 0;
  }
  for (int i = 0; i < n * ports; ++i)
    s.B.push_back(g.normal());
  for (int i = 0; i < n * inputs; ++i)
    s.G.push_back(g.normal());
  return std::make_shared<linear_law>(s);
}

composite random_system(unsigned seed) {
  rng g(seed);
  composite s;
  s.add_block(random_canonical(g, 2, 2, 1, true), "a");
  s.add_block(random_canonical(g, 1, 1, 2, true), "b");
  s.add_block(random_linear(g, 3, 2, 1), "c");
  s.add_block(random_canonical(g, 2, 1, 0, false), "d");
  s.add_block(random_linear(g, 1, 1, 0), "e");
  // Rectangular pairings between heterogeneous ports, and a dense skew rule over three blocks.
  s.connect(0, 0, 2, 1, g.normal());
  s.connect(0, 1, 1, 0, g.normal());
  s.connect(2, 0, 3, 0, g.normal());
  s.connect(1, 0, 4, 0, g.normal());
  vecd C(9);
  for (auto &v : C)
    v = g.normal();
  s.connect_skew({0, 2, 3}, 0, C);
  return s;
}

vecd random_vec(rng &g, int n, double scale) {
  vecd v(n);
  for (auto &x : v)
    x = scale * g.normal();
  return v;
}

TEST(PhCompose, InterconnectionDoesNoWorkAndPowerBalances) {
  // The pairing's power u_hat . y_hat = -y_hat . C y_hat = 0, and dH/dt = -e.R e + e.G u.
  for (unsigned seed = 1; seed <= 20; ++seed) {
    const composite s = random_system(seed);
    rng g(1000 + seed);
    for (int k = 0; k < 10; ++k) {
      const vecd x = random_vec(g, s.state_dim(), 1.0), u = random_vec(g, s.input_dim(), 1.0);
      const balance_check c = check_balance(s, x.data(), u.data());
      EXPECT_LT(c.rate_error, 1e-13) << "seed " << seed;
      EXPECT_LT(c.internal_error, 1e-15) << "seed " << seed;
      EXPECT_EQ(c.skew_error, 0.0);
      // And the dissipation term is a loss: never negative.
      EXPECT_GE(s.powers(x.data(), u.data()).loss, 0.0);
    }
  }
}

TEST(PhCompose, EffortsAreTheEnergyGradient) {
  const composite s = random_system(3);
  rng g(7);
  for (int k = 0; k < 5; ++k) {
    vecd x = random_vec(g, s.state_dim(), 0.8), e(s.state_dim());
    s.effort(x.data(), e.data());
    for (int i = 0; i < s.state_dim(); ++i) {
      const double h = 1e-6, x0 = x[i];
      x[i] = x0 + h;
      const double Hp = s.energy(x.data());
      x[i] = x0 - h;
      const double Hm = s.energy(x.data());
      x[i] = x0;
      EXPECT_NEAR(e[i], (Hp - Hm) / (2 * h), 1e-7 * (1 + std::fabs(e[i]))) << "coordinate " << i;
    }
  }
}

TEST(PhCompose, NetworkJacobiansMatchFiniteDifferences) {
  rng g(11);
  for (activation a : {activation::identity, activation::silu, activation::tanh,
                       activation::softplus, activation::sigmoid}) {
    const mlp net = random_net(g, 3, 7, 2, a);
    vecd x = random_vec(g, 3, 1.0), y(2), J(6), yp(2), ym(2);
    net.eval(x.data(), y.data(), J.data());
    for (int i = 0; i < 3; ++i) {
      const double h = 1e-6, x0 = x[i];
      x[i] = x0 + h;
      net.eval(x.data(), yp.data());
      x[i] = x0 - h;
      net.eval(x.data(), ym.data());
      x[i] = x0;
      for (int o = 0; o < 2; ++o)
        EXPECT_NEAR(J[o * 3 + i], (yp[o] - ym[o]) / (2 * h), 1e-8);
    }
  }
}

// ── the transition ─────────────────────────────────────────────────────────────────────────────

double one_step_residual(const composite &s, coupling_scheme c, double dt, const vecd &x0,
                         const vecd &u) {
  transition_opts o;
  o.dt = dt;
  o.coupling = c;
  o.solve.tol = 1e-14;
  o.solve.max_iter = 100;
  vecd x = x0;
  step(s, o, u.data(), x.data());
  return std::fabs(step_books(s, dt, x0.data(), x.data(), u.data()).residual);
}

TEST(PhCompose, SplitStepResidualFallsAsDtSquaredOrCubed) {
  // Euler coupling is first order (its energy defect per step is O(dt^2)); midpoint coupling makes
  // the transition second order (O(dt^3) per step).
  const composite s = random_system(5);
  rng g(5);
  const vecd x0 = random_vec(g, s.state_dim(), 0.7), u = random_vec(g, s.input_dim(), 0.5);
  for (coupling_scheme c : {coupling_scheme::euler, coupling_scheme::midpoint}) {
    const double r1 = one_step_residual(s, c, 0.02, x0, u),
                 r2 = one_step_residual(s, c, 0.01, x0, u),
                 r3 = one_step_residual(s, c, 0.005, x0, u);
    const double order = 0.5 * (std::log2(r1 / r2) + std::log2(r2 / r3));
    const double want = c == coupling_scheme::euler ? 2.0 : 3.0;
    EXPECT_NEAR(order, want, 0.35) << to_string(c) << " residuals " << r1 << " " << r2 << " " << r3;
  }
}

double error_at_one_second(const composite &s, coupling_scheme c, double dt, const vecd &x0,
                           const vecd &u, const vecd &ref) {
  transition_opts o;
  o.dt = dt;
  o.coupling = c;
  o.solve.tol = 1e-14;
  o.solve.max_iter = 100;
  const rollout_result r = rollout(s, o, x0, u, static_cast<int>(std::lround(1.0 / dt)));
  double e = 0;
  for (size_t i = 0; i < ref.size(); ++i)
    e = std::max(e, std::fabs(r.x.back()[i] - ref[i]));
  return e;
}

TEST(PhCompose, EulerCouplingIsFirstOrderMidpointSecond) {
  const composite s = random_system(9);
  rng g(9);
  const vecd x0 = random_vec(g, s.state_dim(), 0.5), u = random_vec(g, s.input_dim(), 0.5);
  transition_opts ref_o;
  ref_o.scheme = step_scheme::rk4;
  ref_o.dt = 1.0 / 4096;
  const vecd ref = rollout(s, ref_o, x0, u, 4096).x.back();
  for (coupling_scheme c : {coupling_scheme::euler, coupling_scheme::midpoint}) {
    const double e1 = error_at_one_second(s, c, 0.02, x0, u, ref),
                 e2 = error_at_one_second(s, c, 0.01, x0, u, ref);
    const double order = std::log2(e1 / e2);
    EXPECT_NEAR(order, c == coupling_scheme::euler ? 1.0 : 2.0, 0.3)
        << to_string(c) << " " << e1 << " " << e2;
  }
}

TEST(PhCompose, ImplicitMidpointBalancesALinearSystemExactly) {
  // For a quadratic H the implicit midpoint's books (midpoint rule) close to the solver tolerance.
  rng g(21);
  composite s;
  s.add_block(random_linear(g, 3, 1, 1), "a");
  s.add_block(random_linear(g, 2, 2, 1), "b");
  s.add_block(random_linear(g, 1, 1, 0), "c");
  s.connect(0, 0, 1, 1, 0.7);
  s.connect(1, 0, 2, 0, -1.3);
  vecd x = random_vec(g, s.state_dim(), 1.0);
  const vecd u = random_vec(g, s.input_dim(), 1.0);
  solve_opts so;
  so.tol = 1e-15;
  so.max_iter = 200;
  double worst = 0, total = 0;
  for (int k = 0; k < 200; ++k) {
    const vecd x0 = x;
    const step_stats st = step_implicit_midpoint(s, 0.01, u.data(), x.data(), so);
    EXPECT_TRUE(st.converged);
    const books b = step_books_midpoint(s, 0.01, x0.data(), x.data(), u.data());
    worst = std::max(worst, std::fabs(b.residual));
    total += std::fabs(b.dH);
  }
  EXPECT_LT(worst, 1e-12 * std::max(1.0, total));
}

TEST(PhCompose, LosslessSplitStepKeepsEnergyClose) {
  // No dissipation, no inputs: the split step's books are its residual alone, O(dt^3) per step.
  rng g(4);
  composite s;
  linear_spec a;
  a.n = 2;
  a.Q = {2.0, 0.0, 0.0, 0.5};
  a.J = {0.0, 1.0, -1.0, 0.0};
  a.ports = 1;
  a.B = {0.0, 1.0};
  linear_spec b = a;
  b.Q = {1.0, 0.0, 0.0, 1.5};
  s.add_block(std::make_shared<linear_law>(a));
  s.add_block(std::make_shared<linear_law>(b));
  s.connect(0, 0, 1, 0, 0.8);
  vecd x = {1.0, 0.2, -0.3, 0.5};
  const double H0 = s.energy(x.data());
  transition_opts o;
  o.dt = 0.01;
  const rollout_result r = rollout(s, o, x, {}, 1000);
  double drift = 0;
  for (const vecd &xk : r.x)
    drift = std::max(drift, std::fabs(s.energy(xk.data()) - H0));
  EXPECT_LT(drift, 1e-4 * H0);
  for (const books &k : r.ledger) {
    EXPECT_EQ(k.supplied, 0.0);
    EXPECT_EQ(k.dissipated, 0.0);
    EXPECT_DOUBLE_EQ(k.residual, k.dH);
  }
}

// ── a DC microgrid ─────────────────────────────────────────────────────────────────────────────
// Linear DGUs (capacitor C = 2.2 F, filter L = 1.8 H, R = 1.2 ohm; state: charge, flux; inputs:
// the current into the bus and the source voltage) and RL lines (0.8 H), as a cvc-ph-system/1 file.

std::string grid_json(int n, const std::vector<std::pair<int, int>> &edges, const vecd &R) {
  std::ostringstream o;
  o.precision(17);
  o << R"({"format": "cvc-ph-system/1", "laws": {"dgu": {"format": "cvc-ph-law/1",)"
    << R"( "kind": "canonical", "n": 1, "potential": {"K": [[)" << 1.0 / 2.2 << R"(]]},)"
    << R"( "mass": {"diag": [1.8]}, "damping": {"diag": [1.2]}, "ports": 1, "B": [[1], [0]],)"
    << R"( "inputs": 2, "G": [[1, 0], [0, 1]], "scheme": "leapfrog"})";
  for (size_t k = 0; k < edges.size(); ++k)
    o << R"(, "line)" << k << R"(": {"format": "cvc-ph-law/1", "kind": "linear", "n": 1, "Q": [)"
      << 1.0 / 0.8 << R"(], "R": [)" << R[k] << R"(], "ports": 1, "B": [1]})";
  o << R"(}, "blocks": [)";
  for (int i = 0; i < n; ++i)
    o << (i ? ", " : "") << R"({"name": "dgu)" << i << R"(", "law": "dgu"})";
  for (size_t k = 0; k < edges.size(); ++k)
    o << R"(, {"name": "line)" << k << R"(", "law": "line)" << k << R"("})";
  o << R"(], "couplings": [{"type": "incidence", "buses": [)";
  for (int i = 0; i < n; ++i)
    o << (i ? ", " : "") << "\"dgu" << i << "\"";
  o << R"(], "lines": [)";
  for (size_t k = 0; k < edges.size(); ++k)
    o << (k ? ", " : "") << "\"line" << k << "\"";
  o << R"(], "A": [)";
  for (int i = 0; i < n; ++i) {
    o << (i ? ", [" : "[");
    for (size_t k = 0; k < edges.size(); ++k)
      o << (k ? ", " : "") << (edges[k].first == i ? -1 : edges[k].second == i ? 1 : 0);
    o << "]";
  }
  o << "]}]}";
  return o.str();
}

// Bus voltages 0.5-1.3 V, DGU currents -0.25-0.35 A, line currents -0.1-0.1 A, as charge and flux.
vecd grid_start(int n, int m) {
  rng g(42);
  vecd x;
  for (int i = 0; i < n; ++i) {
    x.push_back(2.2 * (0.5 + 0.8 * g.uniform()));
    x.push_back(1.8 * (-0.25 + 0.6 * g.uniform()));
  }
  for (int k = 0; k < m; ++k)
    x.push_back(0.8 * (-0.1 + 0.2 * g.uniform()));
  return x;
}

// Per DGU: the current into the bus (minus a 0.05-0.2 A load) and the source voltage (0.9-1.2 V).
vecd grid_inputs(int n) {
  rng g(7);
  vecd u;
  for (int i = 0; i < n; ++i) {
    u.push_back(-(0.05 + 0.15 * g.uniform()));
    u.push_back(0.9 + 0.3 * g.uniform());
  }
  return u;
}

double max_diff(const vecd &a, const vecd &b) {
  double d = 0;
  for (size_t i = 0; i < a.size(); ++i)
    d = std::max(d, std::fabs(a[i] - b[i]));
  return d;
}

// Two seconds of the split step against RK4 at dt / 64: the largest state error over the rollout.
double grid_error(const composite &s, const vecd &x0, const vecd &u, coupling_scheme c) {
  transition_opts o;
  o.coupling = c;
  transition_opts ref;
  ref.scheme = step_scheme::rk4;
  ref.dt = o.dt / 64;
  const rollout_result a = rollout(s, o, x0, u, 200), b = rollout(s, ref, x0, u, 200 * 64);
  double e = 0;
  for (int k = 0; k <= 200; ++k)
    e = std::max(e, max_diff(a.x[k], b.x[64 * k]));
  return e;
}

TEST(PhCompose, AMicrogridFollowsAFineReference) {
  const composite s = parse_system(grid_json(4, {{0, 1}, {1, 2}, {2, 3}}, {0.3, 0.4, 0.5}));
  ASSERT_EQ(s.state_dim(), 11);
  ASSERT_EQ(s.input_dim(), 8);
  const vecd x0 = grid_start(4, 3), u = grid_inputs(4);
  const double euler = grid_error(s, x0, u, coupling_scheme::euler),
               mid = grid_error(s, x0, u, coupling_scheme::midpoint);
  RecordProperty("euler_error", sci(euler));
  RecordProperty("midpoint_error", sci(mid));
  EXPECT_LT(euler, 2e-3); // 8.0e-4 measured (Linux, GCC 13)
  EXPECT_LT(mid, 2e-5);   // 3.4e-6
  EXPECT_LT(50 * mid, euler);
  // And its books close: per step, the residual is small next to what moved.
  transition_opts o;
  const rollout_result r = rollout(s, o, x0, u, 200);
  for (const books &b : r.ledger)
    EXPECT_LT(std::fabs(b.residual), 1e-6);
}

TEST(PhCompose, AnAddedDguHasADifferentFutureAtEachBus) {
  // The four-unit chain one second in, plus a fifth DGU (1.0 V, 0.1 A) and its line (0.4 ohm, no
  // current yet) to bus 0 or to bus 2: the existing storage states are kept, the added ones
  // supplied, and the same laws give two different futures, each following its fine reference.
  const composite now = parse_system(grid_json(4, {{0, 1}, {1, 2}, {2, 3}}, {0.3, 0.4, 0.5}));
  transition_opts o;
  const vecd x1 = rollout(now, o, grid_start(4, 3), grid_inputs(4), 100).x.back();
  vecd x0(x1.begin(), x1.begin() + 8);
  x0.push_back(2.2 * 1.0);
  x0.push_back(1.8 * 0.1);
  x0.insert(x0.end(), x1.begin() + 8, x1.end());
  x0.push_back(0.0);
  vecd u = grid_inputs(4);
  u.push_back(-0.1);
  u.push_back(1.05);
  vecd ends[2];
  for (int k = 0; k < 2; ++k) {
    const int bus = k == 0 ? 0 : 2;
    const composite s =
        parse_system(grid_json(5, {{0, 1}, {1, 2}, {2, 3}, {bus, 4}}, {0.3, 0.4, 0.5, 0.4}));
    EXPECT_LT(grid_error(s, x0, u, coupling_scheme::midpoint), 1e-4) << "bus " << bus;
    ends[k] = rollout(s, o, x0, u, 200).x.back();
  }
  EXPECT_GT(max_diff(ends[0], ends[1]), 1e-3);
}

// ── wiring ─────────────────────────────────────────────────────────────────────────────────────

law_ptr capacitor_bus(double C) {
  canonical_spec s; // q = C v, a negligible-flux inductor in series
  s.n = 1;
  s.K = {1.0 / C};
  s.mass = {1.0};
  s.ports = 1;
  s.B = {1.0, 0.0};
  return std::make_shared<canonical_law>(s);
}

law_ptr line(double L, double R) {
  linear_spec s;
  s.n = 1;
  s.Q = {1.0 / L};
  s.R = {R};
  s.ports = 1;
  s.B = {1.0};
  return std::make_shared<linear_law>(s);
}

TEST(PhCompose, IncidencePairsVoltagesWithLineCurrents) {
  // A line from bus 0 (sending, -1) to bus 1 (receiving, +1): its positive current leaves bus 0
  // and enters bus 1, and v_0 - v_1 drives its flux.
  composite s;
  const int b0 = s.add_block(capacitor_bus(2.0), "bus0"),
            b1 = s.add_block(capacitor_bus(4.0), "bus1");
  const int l = s.add_block(line(0.5, 0.1), "line");
  s.connect_incidence({b0, b1}, 0, {l}, 0, {-1.0, 1.0});
  const vecd x = {2.0 * 1.5, 0.0, 4.0 * 1.0, 0.0, 0.5 * 0.3}; // v = 1.5, 1.0 V; i_line = 0.3 A
  vecd f(5);
  s.coupling_field(x.data(), f.data());
  EXPECT_NEAR(f[0], -0.3, 1e-15); // dq_0 = -i_line
  EXPECT_NEAR(f[2], 0.3, 1e-15);  // dq_1 = +i_line
  EXPECT_NEAR(f[4], 0.5, 1e-15);  // dphi = v_0 - v_1
  EXPECT_EQ(f[1], 0.0);
  EXPECT_EQ(f[3], 0.0);
  // u_hat . y_hat: the bus side gains v^T A i, the line side loses it.
  EXPECT_NEAR(s.powers(x.data(), nullptr).internal, 0.0, 1e-15);
}

TEST(PhCompose, RewiringKeepsEveryLaw) {
  const law_ptr dgu = capacitor_bus(2.2), l = line(0.8, 0.4);
  auto build = [&](int bus) {
    composite s;
    for (int i = 0; i < 3; ++i)
      s.add_block(dgu, "dgu" + std::to_string(i));
    s.add_block(l, "line01");
    s.add_block(l, "new");
    vecd A(6, 0.0); // buses x lines
    A[0 * 2 + 0] = -1;
    A[1 * 2 + 0] = 1;
    A[bus * 2 + 1] = -1;
    A[2 * 2 + 1] = 1;
    s.connect_incidence({0, 1, 2}, 0, {3, 4}, 0, A);
    return s;
  };
  const composite a = build(0), b = build(1);
  for (int i = 0; i < a.blocks(); ++i)
    EXPECT_EQ(a.law_ptr_at(i).get(), b.law_ptr_at(i).get());
  const vecd x0 = {2.2, 0.0, 2.0, 0.0, 3.0, 0.0, 0.0, 0.0};
  transition_opts o;
  const vecd xa = rollout(a, o, x0, {}, 100).x.back(), xb = rollout(b, o, x0, {}, 100).x.back();
  EXPECT_GT(std::fabs(xa[0] - xb[0]), 1e-3);
  EXPECT_NE(a.pairing(), b.pairing());
}

TEST(PhCompose, PairingRefusesSelfAndBadPorts) {
  composite s;
  const int a = s.add_block(line(1, 0));
  const int b = s.add_block(line(1, 0));
  EXPECT_THROW(s.connect(a, 0, a, 0), std::invalid_argument);
  EXPECT_THROW(s.connect(a, 1, b, 0), std::invalid_argument);
  EXPECT_THROW(s.connect(a, 0, 7, 0), std::invalid_argument);
  EXPECT_THROW(s.add_block(nullptr), std::invalid_argument);
  s.add_block(line(1, 0), "x");
  EXPECT_THROW(s.add_block(line(1, 0), "x"), std::invalid_argument);
}

// ── laws and files ─────────────────────────────────────────────────────────────────────────────

TEST(PhCompose, LawsRefuseMalformedSpecs) {
  linear_spec s;
  s.n = 2;
  s.Q = {1, 0, 0, 1};
  s.J = {0, 1, 1, 0}; // symmetric, not skew
  EXPECT_THROW(linear_law{s}, std::invalid_argument);
  s.J = {0, 1, -1, 0};
  s.R = {1, 0.5, 0, 1}; // not symmetric
  EXPECT_THROW(linear_law{s}, std::invalid_argument);
  canonical_spec c;
  c.n = 1;
  c.mass = {0.0};
  EXPECT_THROW(canonical_law{c}, std::invalid_argument);
  rng g(1);
  c.mass = {};
  c.m_net = random_net(g, 1, 3, 1, activation::tanh);
  c.m_min = 0.1;
  c.scheme = conservative_scheme::leapfrog; // needs constant mass
  EXPECT_THROW(canonical_law{c}, std::invalid_argument);
}

TEST(PhCompose, FilesReportWhatIsWrong) {
  EXPECT_THROW(parse_law(R"({"format": "cvc-ph-law/9", "kind": "linear"})"), std::runtime_error);
  EXPECT_THROW(parse_law(R"({"format": "cvc-ph-law/1", "kind": "spring"})"), std::runtime_error);
  EXPECT_THROW(parse_law(R"({"format": "cvc-ph-law/1", "kind": "linear", "n": 2, "Q": [1, 0, 0, 1],
                             "J": [[0, 1], [1, 0]]})"),
               std::runtime_error);
  EXPECT_THROW(
      parse_system(
          R"({"format": "cvc-ph-system/1", "laws": {}, "blocks": [{"name": "a", "law": "x"}]})"),
      std::runtime_error);
  EXPECT_THROW(load_system("/nonexistent/system.json"), std::runtime_error);
  const law_ptr l =
      parse_law(R"({"format": "cvc-ph-law/1", "kind": "linear", "n": 1, "Q": [2], "R": [0.5],
                                  "ports": 1, "B": [1]})");
  EXPECT_EQ(l->kind(), "linear");
  EXPECT_EQ(l->state_dim(), 1);
  const double x = 3.0;
  EXPECT_DOUBLE_EQ(l->energy(&x), 9.0);
}

// Each malformed array below used to read as a valid law or system: the "" dropped, an object's
// values taken in order, ragged rows run together, a component truncated. Now each is an error,
// and the forms the writers make (law_json, system_json, and Boost's write_json, which writes []
// as "" and every number as a string) still read.
TEST(PhCompose, FilesRefuseMalformedArrays) {
  const auto linear = [](int n, const std::string &rest) {
    return R"({"format": "cvc-ph-law/1", "kind": "linear", "n": )" + std::to_string(n) + ", " +
           rest + "}";
  };
  for (const char *bad : {R"("Q": [2, ""])", R"("Q": [[2], []])", R"("Q": [[2, ""]])",
                          R"("Q": {"a": 2})", R"("Q": [{"a": 2}])"})
    EXPECT_THROW(parse_law(linear(1, bad)), std::runtime_error) << bad;
  for (const char *bad : {R"("Q": [[1, 0, 0], [1]])", R"("Q": [1, [0, 0], 1])",
                          R"("Q": [1, 0, 0, 1], "J": [[0, 1], {"x": -1, "y": 0}])"})
    EXPECT_THROW(parse_law(linear(2, bad)), std::runtime_error) << bad;
  // A number is a one-entry array, a string may hold one, and n x 0 is flat or rows of nothing.
  const double x = 3.0;
  EXPECT_DOUBLE_EQ(parse_law(linear(1, R"("Q": 2)"))->energy(&x), 9.0);
  EXPECT_DOUBLE_EQ(parse_law(linear(1, R"("Q": [" 2 "])"))->energy(&x), 9.0);
  for (const char *G : {R"([])", R"("")", R"([[], []])", R"(["", ""])"})
    EXPECT_EQ(parse_law(linear(2, std::string(R"("Q": [[1, 0], [0, 1]], "inputs": 0, "G": )") + G))
                  ->state_dim(),
              2)
        << G;
  // The doc's linear law.
  EXPECT_EQ(parse_law(linear(1, R"("Q": [1.25], "J": [0], "R": [0.3], "ports": 1, "B": [1],
                                   "inputs": 0, "G": [])"))
                ->port_dim(),
            1);

  // A canonical law with a potential net and a port point (components x, y).
  const std::string point =
      R"({"offset": [[0, 0, 0]], "axis": [[0, 0, 1]], "point": [1, 0, 0], "components": [0, 1]})";
  const std::string net = R"([{"W": [[0.5]], "b": [0], "act": "tanh"}])";
  const auto canonical = [](const std::string &points, const std::string &v_net) {
    return R"({"format": "cvc-ph-law/1", "kind": "canonical", "n": 1, "mass": {"diag": [1.5]},
               "potential": {"K": [[2]], "net": )" +
           v_net + R"(}, "port_points": )" + points + "}";
  };
  const law_ptr ok = parse_law(canonical("[" + point + "]", net));
  EXPECT_EQ(ok->port_dim(), 2);
  const auto with = [&](const std::string &from, const std::string &to) {
    std::string p = point;
    p.replace(p.find(from), from.size(), to);
    return "[" + p + "]";
  };
  for (const std::string &bad :
       {with("[0, 1]", "[0.5]"), with("[0, 1]", "[\"1x\"]"), with("[0, 1]", "[1e10]"),
        with("[0, 1]", "[[0, 1]]"), with("[1, 0, 0]", "[[1, 0, 0]]"),
        with("[[0, 0, 0]]", R"({"j0": [0, 0, 0]})"), "{\"p\": " + point + "}"})
    EXPECT_THROW(parse_law(canonical(bad, net)), std::runtime_error) << bad;
  for (const char *bad :
       {R"({"l0": {"W": [[0.5]], "b": [0]}})", R"([{"W": {"r0": [0.5]}, "b": [0]}])",
        R"([{"W": [[0.5, ""]], "b": [0]}])", R"([{"W": [[[0.5]]], "b": [0]}])"})
    EXPECT_THROW(parse_law(canonical("[" + point + "]", bad)), std::runtime_error) << bad;

  // A system's lists are arrays too.
  const auto system = [](const std::string &blocks, const std::string &couplings) {
    return R"({"format": "cvc-ph-system/1", "laws": {"c": {"format": "cvc-ph-law/1",
               "kind": "linear", "n": 1, "Q": [1], "ports": 1, "B": [1]}}, "blocks": )" +
           blocks + R"(, "couplings": )" + couplings + "}";
  };
  const std::string blocks = R"([{"name": "a", "law": "c"}, {"name": "b", "law": "c"}])";
  EXPECT_EQ(parse_system(system(blocks, R"([{"type": "pair", "a": "a", "b": "b", "c": 0.5}])"))
                .pairing()[1],
            0.5);
  EXPECT_EQ(parse_system(system(blocks, R"([{"type": "skew", "blocks": ["a", "b"], "port": 0,
                                             "C": [[0, 1], [-1, 0]]}])"))
                .pairing()[1],
            1.0);
  EXPECT_EQ(parse_system(system(blocks, R"("")")).blocks(), 2);
  for (const auto &bad : std::vector<std::pair<std::string, std::string>>{
           {R"({"x": {"name": "a", "law": "c"}, "y": {"name": "b", "law": "c"}})", "[]"},
           {blocks, R"({"p": {"type": "pair", "a": "a", "b": "b"}})"},
           {blocks,
            R"([{"type": "skew", "blocks": {"x": "a", "y": "b"}, "C": [[0, 1], [-1, 0]]}])"},
           {blocks, R"([{"type": "skew", "blocks": ["a", "b"], "C": [[0, 1], [-1]]}])"}})
    EXPECT_THROW(parse_system(system(bad.first, bad.second)), std::runtime_error)
        << bad.first << " " << bad.second;

  // What system_json writes reads back, and so does Boost's rewrite of it (strings for numbers
  // and components).
  composite s;
  s.add_block(ok, "a");
  s.add_block(ok, "b");
  s.connect(0, 0, 1, 0, 0.5);
  s.connect(0, 1, 1, 1, -2.0);
  const std::string written = system_json(s);
  EXPECT_EQ(system_json(parse_system(written)), written);
  pt::ptree tree;
  std::istringstream in(written);
  pt::read_json(in, tree);
  const std::string boosted = to_json(tree);
  EXPECT_NE(boosted.find(R"("components":["0","1"])"), std::string::npos) << boosted;
  EXPECT_EQ(system_json(parse_system(boosted)), written);
}

TEST(PhCompose, ASystemRoundTripsThroughFiles) {
  const cvc_test::TempPath dir("ph_compose_test");
  fs::create_directories(dir);
  pt::ptree sys;
  {
    std::istringstream in(grid_json(4, {{0, 1}, {1, 2}, {2, 3}}, {0.3, 0.4, 0.5}));
    pt::read_json(in, sys);
  }
  // The laws given as paths, relative to the system file.
  pt::ptree laws;
  for (const auto &kv : sys.get_child("laws")) {
    pt::write_json((dir / (kv.first + ".json")).string(), kv.second);
    laws.put(kv.first, kv.first + ".json");
  }
  pt::ptree linked = sys;
  linked.put_child("laws", laws);
  pt::write_json((dir / "system.json").string(), linked);
  const composite a = load_system((dir / "system.json").string());
  const composite b = parse_system(to_json(sys));
  EXPECT_EQ(a.state_dim(), b.state_dim());
  EXPECT_EQ(a.pairing(), b.pairing());
  const vecd x = grid_start(4, 3);
  EXPECT_EQ(a.energy(x.data()), b.energy(x.data()));
  fs::remove_all(dir);
}

// ── friction, the step's own books, the frozen coupling step ────────────────────────────────────

// A puck of mass m on the floor: a linear block (H = |p|^2 / 2m, its velocities its ports, a force
// its inputs), a contact held at compression s0 (normal force k s0) gating a friction c [s]_+ on
// it in the cone mu k s0.
struct puck {
  composite s;
  int body = 0, contact = 0;
};
puck make_puck(double m, double k, double c, double mu) {
  linear_spec l;
  l.n = 2;
  l.ports = 2;
  l.inputs = 2;
  l.Q = {1 / m, 0, 0, 1 / m};
  l.J = {0, 0, 0, 0};
  l.R = {0, 0, 0, 0};
  l.B = {1, 0, 0, 1};
  l.G = {1, 0, 0, 1};
  puck p;
  p.body = p.s.add_block(std::make_shared<linear_law>(l), "puck");
  p.contact = p.s.add_block(std::make_shared<contact_law>(k), "floor");
  p.s.connect_friction(p.body, 0, 1, c, mu, p.contact);
  return p;
}

transition_opts puck_step(double dt) {
  transition_opts t;
  t.dt = dt;
  t.substeps = 1;
  t.coupling = coupling_scheme::cayley;
  t.order = split_order::inputs_with_coupling;
  return t;
}

TEST(PhCompose, FrictionCreepsInItsConeAndSlidesPastIt) {
  // m = 2 kg, f_n = k s0 = 20 N, mu 0.5: a 4 N push creeps at F / (c s0); a 15 N one slides,
  // accelerating at (F - mu f_n) / m. The friction does only negative work, and the step's own
  // books close for a damper 10^4 times stiffer than the puck's step can follow.
  const double m = 2.0, k = 2e4, s0 = 1e-3, c = 4e5, mu = 0.5;
  for (double F : {4.0, 15.0}) {
    puck p = make_puck(m, k, c, mu);
    vecd x(p.s.state_dim(), 0.0), u = {F, 0.0};
    x[p.s.state_offset(p.contact)] = s0;
    const transition_opts t = puck_step(1e-3);
    double residual = 0, loss = 0;
    for (int i = 0; i < 1000; ++i) {
      step_ledger l;
      step(p.s, t, u.data(), x.data(), &l);
      residual += l.residual();
      loss += l.port_loss;
    }
    const double v = x[0] / m;
    if (F < mu * k * s0) {
      std::cout << "puck under " << F << " N: creeps at " << v << " m/s (F / (c s0) "
                << F / (c * s0) << ")\n";
      EXPECT_NEAR(v, F / (c * s0), 1e-9);
    } else {
      std::cout << "puck under " << F << " N: " << v << " m/s after 1 s ((F - mu f_n) / m "
                << (F - mu * k * s0) / m << ")\n";
      // less what it gained while its speed crossed the stick region, |v| < mu f_n / (c s0)
      EXPECT_NEAR(v, (F - mu * k * s0) / m, mu * k * s0 / (c * s0));
    }
    EXPECT_GT(loss, 0.0);
    EXPECT_LT(std::fabs(residual), 1e-9);
  }
  // Theorem 3.1's balance holds with the friction in every regime.
  puck p = make_puck(m, k, c, mu);
  EXPECT_LT(check_balance_random(p.s, 50, 3).worst.rate_error, 1e-12);
}

TEST(PhCompose, TheLedgerIsTheStagesBooks) {
  // On a lossless system with quadratic storage the ledger's residual is the conservative stages'
  // error alone; on random systems with dampers it closes as tightly as step_books does or more.
  for (unsigned seed : {1u, 2u, 3u}) {
    const composite s = random_system(seed);
    rng g(seed);
    vecd x = random_vec(g, s.state_dim(), 0.5), u = random_vec(g, s.input_dim(), 0.5);
    for (coupling_scheme c :
         {coupling_scheme::euler, coupling_scheme::midpoint, coupling_scheme::cayley}) {
      transition_opts t;
      t.dt = 0.01;
      t.coupling = c;
      vecd y = x;
      double led = 0, trap = 0;
      for (int i = 0; i < 50; ++i) {
        const vecd y0 = y;
        step_ledger l;
        step(s, t, u.data(), y.data(), &l);
        led += std::fabs(l.residual());
        trap += std::fabs(step_books(s, t.dt, y0.data(), y.data(), u.data()).residual);
        EXPECT_NEAR(l.dH, s.energy(y.data()) - s.energy(y0.data()), 1e-12);
      }
      EXPECT_TRUE(std::isfinite(led));
      EXPECT_LT(led, 10 * trap + 1e-9) << "seed " << seed << ", " << to_string(c);
    }
  }
}

TEST(PhCompose, FrozenCouplingIsTheReferenceOnRandomSystems) {
  // Every law here gives a frozen view; the Cayley coupling on frozen blocks (analytic Jacobian on
  // the active coordinates) against the reference (finite differences on the whole state).
  for (unsigned seed : {4u, 5u, 6u}) {
    const composite s = random_system(seed);
    rng g(seed);
    const vecd x0 = random_vec(g, s.state_dim(), 0.5), u = random_vec(g, s.input_dim(), 0.5);
    for (split_order o : {split_order::coupling_outside, split_order::inputs_outside,
                          split_order::inputs_with_coupling}) {
      transition_opts t;
      t.dt = 0.01;
      t.coupling = coupling_scheme::cayley;
      t.order = o;
      vecd a = x0, b = x0;
      for (int i = 0; i < 20; ++i) {
        t.frozen_coupling = true;
        step(s, t, u.data(), a.data());
        t.frozen_coupling = false;
        step(s, t, u.data(), b.data());
      }
      double worst = 0;
      for (size_t i = 0; i < a.size(); ++i)
        worst = std::max(worst, std::fabs(a[i] - b[i]) / (1 + std::fabs(b[i])));
      EXPECT_LT(worst, 1e-9) << "seed " << seed << ", " << to_string(o);
    }
  }
}

TEST(PhCompose, AnUnboundedConeOnAnOpenContactCarriesNoForce) {
  // mu = inf is a friction with no cone; with the contact open its normal force is 0 and so is
  // the friction (inf x 0 is not), on the frozen path and the reference alike.
  const double m = 2.0, F = 4.0;
  vecd a, b;
  for (bool frozen : {true, false}) {
    puck p = make_puck(m, 2e4, 4e5, std::numeric_limits<double>::infinity());
    vecd x(p.s.state_dim(), 0.0), u = {F, 0.0};
    x[p.s.state_offset(p.contact)] = -1e-3;
    transition_opts t = puck_step(1e-3);
    t.frozen_coupling = frozen;
    for (int i = 0; i < 1000; ++i)
      EXPECT_TRUE(step(p.s, t, u.data(), x.data()).converged);
    (frozen ? a : b) = x;
  }
  for (double v : a)
    EXPECT_TRUE(std::isfinite(v));
  EXPECT_NEAR(a[0] / m, F / m, 1e-12); // 1 s of a free push
  EXPECT_LT(max_diff(a, b), 1e-12);
}

TEST(PhCompose, AGateWithoutItsNormalCoordinateFallsBack) {
  // A friction reads its gate's first effort; a gate whose frozen view does not carry that
  // coordinate (here a linear block with no ports or inputs, so nothing active) sends the
  // coupling step to the reference, which steps it the same.
  const double m = 2.0, k = 2e4, s0 = 1e-3, c = 4e5, mu = 0.5, F = 4.0;
  linear_spec l;
  l.n = 2;
  l.ports = 2;
  l.inputs = 2;
  l.Q = {1 / m, 0, 0, 1 / m};
  l.B = {1, 0, 0, 1};
  l.G = {1, 0, 0, 1};
  linear_spec g;
  g.n = 1;
  g.Q = {k};
  vecd a, b;
  for (bool frozen : {true, false}) {
    composite s;
    const int body = s.add_block(std::make_shared<linear_law>(l), "puck");
    const int gate = s.add_block(std::make_shared<linear_law>(g), "load");
    s.connect_friction(body, 0, 1, c, mu, gate);
    vecd x(s.state_dim(), 0.0), u = {F, 0.0};
    x[s.state_offset(gate)] = s0;
    transition_opts t = puck_step(1e-3);
    t.frozen_coupling = frozen;
    for (int i = 0; i < 1000; ++i)
      step(s, t, u.data(), x.data());
    (frozen ? a : b) = x;
  }
  EXPECT_EQ(a, b);
  EXPECT_NEAR(a[0] / m, F / (c * s0), 1e-9); // it creeps, as on a contact
}

// A mass m on a contact of stiffness k with a damper c [s]_+ on its port, the damper unilateral
// or not; the mass's momentum is x[0], its compression x[1]. The contact pushes the mass along
// `sign` (+1: the port pairs as attach_contact pairs it; -1: the other way round).
composite bounce(double m, double k, double c, bool unilateral, double sign = 1.0) {
  linear_spec l;
  l.n = 1;
  l.ports = 1;
  l.inputs = 0;
  l.Q = {1 / m};
  l.B = {1};
  composite s;
  const int body = s.add_block(std::make_shared<linear_law>(l), "mass");
  const int floor = s.add_block(std::make_shared<contact_law>(k), "floor");
  s.connect(body, 0, floor, 0, -sign);
  s.connect_damper(body, 0, c, floor, unilateral);
  return s;
}

transition_opts bounce_step(bool frozen) {
  transition_opts t;
  t.dt = 1e-4;
  t.coupling = coupling_scheme::cayley;
  t.frozen_coupling = frozen;
  return t;
}

TEST(PhCompose, AUnilateralDamperNeverPulls) {
  // Leaving the floor at 1 m/s, 10 mm in: the plain damper (c s y = 1000 N against the spring's
  // 100 N) pulls the mass back, slowing it to about k / c = 0.1 m/s before it leaves; the
  // unilateral one pulls no harder than the spring pushes, so the momentum along the push never
  // falls while they touch, and the balance holds. Either way round the port pairs.
  const double m = 1.0, k = 1e4, c = 1e5;
  for (double sign : {1.0, -1.0}) {
    for (bool unilateral : {false, true}) {
      for (bool frozen : {true, false}) {
        const composite s = bounce(m, k, c, unilateral, sign);
        vecd x = {sign * m * 1.0, 1e-2};
        double fall = 0; // the momentum's largest drop along the push over a step
        for (int i = 0; i < 2000; ++i) {
          const double p = x[0];
          EXPECT_TRUE(step(s, bounce_step(frozen), nullptr, x.data()).converged);
          fall = std::max(fall, sign * (p - x[0]));
        }
        if (frozen)
          std::cout << (unilateral ? "unilateral" : "plain") << " damper (sign " << sign
                    << "): the momentum falls by up to " << sci(fall)
                    << " N s in a step, leaves at " << sign * x[0] / m << " m/s\n";
        if (unilateral)
          EXPECT_LT(fall, 1e-12);
        else
          EXPECT_GT(fall, 1e-3);
      }
      EXPECT_LT(check_balance_random(bounce(m, k, c, unilateral, sign), 50, 7).worst.rate_error,
                1e-12);
    }
    // Dropping onto the floor at 1 m/s, the two dampers resist the compression alike: the same
    // deepest compression (the clamp acts only while the port separates).
    double deepest[2] = {0, 0};
    for (bool unilateral : {false, true}) {
      const composite s = bounce(m, k, c, unilateral, sign);
      vecd x = {-sign * m * 1.0, 0.0};
      for (int i = 0; i < 2000; ++i) {
        step(s, bounce_step(true), nullptr, x.data());
        deepest[unilateral] = std::max(deepest[unilateral], x[1]);
      }
    }
    EXPECT_GT(deepest[0], 1e-3);
    EXPECT_NEAR(deepest[1], deepest[0], 1e-12) << "sign " << sign;
  }
  const composite back = parse_system(system_json(bounce(m, k, c, true)));
  ASSERT_EQ(back.dampers().size(), 1u);
  EXPECT_TRUE(back.dampers()[0].unilateral);
  EXPECT_NE(describe(back).find("unilateral"), std::string::npos);
}

TEST(PhCompose, AUnilateralDamperNeedsItsContact) {
  // Its port must already pair with its gate's first port: in code, and in a file, where a bad
  // flag is an error rather than a bilateral damper.
  linear_spec l;
  l.n = 1;
  l.ports = 1;
  l.inputs = 0;
  l.Q = {1.0};
  l.B = {1};
  composite s;
  const int body = s.add_block(std::make_shared<linear_law>(l), "mass");
  const int floor = s.add_block(std::make_shared<contact_law>(1e4), "floor");
  EXPECT_THROW(s.connect_damper(body, 0, 10.0, floor, true), std::invalid_argument);
  EXPECT_NO_THROW(s.connect_damper(body, 0, 10.0, floor, false));
  // A gate that is not a contact (its port the negative of its coordinate's effort) is refused.
  linear_spec g;
  g.n = 1;
  g.ports = 1;
  g.inputs = 0;
  g.Q = {1e4};
  g.B = {-1};
  const int bad_gate = s.add_block(std::make_shared<linear_law>(g), "not a contact");
  s.connect(body, 0, bad_gate, 0, -1.0);
  EXPECT_THROW(s.connect_damper(body, 0, 10.0, bad_gate, true), std::invalid_argument);
  // A pairing cancelled after the damper attaches makes it a plain damper for good: it steps,
  // reads and is written as one, and pairing again does not bring the clamp back.
  composite later = bounce(1.0, 1e4, 1e5, true), plain = bounce(1.0, 1e4, 1e5, false);
  later.connect(0, 0, 1, 0, 1.0); // C(port, floor) back to 0
  plain.connect(0, 0, 1, 0, 1.0);
  EXPECT_FALSE(later.dampers()[0].unilateral);
  for (bool frozen : {true, false}) {
    vecd a = {-1.0, 1e-2}, b = a;
    for (int i = 0; i < 100; ++i) {
      step(later, bounce_step(frozen), nullptr, a.data());
      step(plain, bounce_step(frozen), nullptr, b.data());
    }
    EXPECT_EQ(a, b) << (frozen ? "frozen" : "reference");
  }
  EXPECT_EQ(system_json(later).find("unilateral"), std::string::npos);
  EXPECT_EQ(describe(later).find("unilateral"), std::string::npos);
  later.connect(0, 0, 1, 0, -1.0);
  EXPECT_FALSE(later.dampers()[0].unilateral);
  std::string json = system_json(bounce(1.0, 1e4, 1e5, true));
  ASSERT_NE(json.find("\"unilateral\": true"), std::string::npos);
  for (const char *bad : {"\"yes\"", "\"True\"", "2"}) {
    std::string b = json;
    b.replace(b.find("true", b.find("\"unilateral\"")), 4, bad);
    EXPECT_THROW(parse_system(b), std::runtime_error) << bad;
  }
}

TEST(PhCompose, FilesRefuseNumbersThatAreNot) {
  // A key that is there must be a finite number; only a missing one takes its default (a pair's
  // c of 1, a potential's scale of 1, a mass's or damping's floor of 0).
  std::string json = system_json(bounce(1.0, 1e4, 1e5, false));
  const size_t at = json.find("\"c\": ", json.find("\"type\": \"pair\""));
  ASSERT_NE(at, std::string::npos);
  const size_t end = json.find_first_of(",}", at);
  for (const char *bad : {"\"minus one\"", "\"-1x\"", "true", "null", "[-1]", "\"inf\""}) {
    std::string b = json;
    b.replace(at + 5, end - at - 5, bad);
    EXPECT_THROW(parse_system(b), std::runtime_error) << bad;
  }
  std::string ok = json;
  ok.replace(at + 5, end - at - 5, "\" -2.5 \"");
  EXPECT_EQ(parse_system(ok).pairing()[1], -2.5);
  // What the writer writes reads back, a subnormal coefficient too (stod refused it).
  composite tiny = bounce(1.0, 1e4, 1e5, false);
  tiny.connect(0, 0, 1, 0, -tiny.pairing()[1]); // cancel the pair, then pair by 1e-310
  tiny.connect(0, 0, 1, 0, 1e-310);
  ASSERT_EQ(tiny.pairing()[1], 1e-310);
  EXPECT_EQ(parse_system(system_json(tiny)).pairing()[1], 1e-310);
  // And under a comma-decimal C locale, written and read alike (where one is installed).
  const char *saved = std::setlocale(LC_NUMERIC, nullptr);
  const std::string before = saved ? saved : "C";
  bool comma = false;
  for (const char *l : {"de_DE.UTF-8", "de_DE.utf8", "en_DK.UTF-8", "en_DK.utf8", "fr_FR.UTF-8",
                        "fr_FR.utf8", "German_Germany.1252"})
    if (std::setlocale(LC_NUMERIC, l)) {
      comma = true;
      break;
    }
  if (comma) {
    const std::string where = std::setlocale(LC_NUMERIC, nullptr);
    const composite half = bounce(0.5, 1.5e4, 2.5e5, true);
    const composite back = parse_system(system_json(half)); // written in the locale
    EXPECT_EQ(back.pairing(), half.pairing()) << where;
    EXPECT_EQ(back.dampers()[0].c, 2.5e5) << where;
    EXPECT_EQ(parse_system(ok).pairing()[1], -2.5) << where;
    std::setlocale(LC_NUMERIC, before.c_str());
  } else {
    std::cout << "(no comma-decimal locale installed: the locale check is not run)\n";
  }
  // Arrays are as strict, and a damper's gate is a block or left out.
  for (const char *bad : {R"("Q": [["2x"]])", R"("Q": [["nan"]])", R"("Q": [[1e400]])"}) {
    std::string law = std::string(R"({"format": "cvc-ph-law/1", "kind": "linear", "n": 1, )") +
                      bad + R"(, "ports": 1, "B": [1], "inputs": 0, "G": []})";
    EXPECT_THROW(parse_law(law), std::runtime_error) << bad;
  }
  std::string gated = system_json(bounce(1.0, 1e4, 1e5, false));
  gated.replace(gated.find("\"gate\": \"floor\""), 15, "\"gate\": \"\"");
  EXPECT_THROW(parse_system(gated), std::runtime_error);
  for (const char *law : {R"({"format": "cvc-ph-law/1", "kind": "canonical", "n": 1,
                              "potential": {"K": [[1]], "scale": "two"}, "mass": {"diag": [1]}})",
                          R"({"format": "cvc-ph-law/1", "kind": "canonical", "n": 1,
                              "potential": {"K": [[1]]}, "mass": {"diag": [1], "min": "x"}})",
                          R"({"format": "cvc-ph-law/1", "kind": "canonical", "n": 1,
                              "potential": {"K": [[1]]}, "mass": {"diag": [1]},
                              "damping": {"diag": [1], "min": "x"}})"})
    EXPECT_THROW(parse_law(law), std::runtime_error) << law;
}

// A block that cannot be stepped: its effort is NaN. Its frozen view is the generic one, so the
// frozen coupling solve runs (and fails) before the reference does.
class broken_law final : public block_law {
public:
  std::string kind() const override { return "broken"; }
  int state_dim() const override { return 1; }
  int port_dim() const override { return 1; }
  int input_dim() const override { return 0; }
  double energy(const double *) const override { return 0.0; }
  void effort(const double *, double *e) const override {
    e[0] = std::numeric_limits<double>::quiet_NaN();
  }
  void structure(const double *, double *J, double *R) const override { J[0] = R[0] = 0.0; }
  void port_map(const double *, double *B) const override { B[0] = 1.0; }
  void input_map(const double *, double *) const override {}
  void damp(double, double *) const override {}
  int conserve(double, double *, const solve_opts &) const override { return 0; }
  std::unique_ptr<frozen_block> freeze(const double *x) const override {
    return freeze_generic(*this, x);
  }
};

TEST(PhCompose, AStepSaysWhenItsCouplingIsUnsolved) {
  // On both paths, in every order, with substeps and the ledger: the step reports its unsolved
  // coupling stages (not a Picard cap), and a rollout's description says so.
  linear_spec l;
  l.n = 1;
  l.ports = 1;
  l.inputs = 0;
  l.Q = {1.0};
  l.B = {1};
  composite s;
  const int a = s.add_block(std::make_shared<linear_law>(l), "a");
  const int b = s.add_block(std::make_shared<broken_law>(), "b");
  s.connect(a, 0, b, 0, 1.0);
  for (bool frozen : {true, false})
    for (split_order o : {split_order::coupling_outside, split_order::inputs_outside,
                          split_order::inputs_with_coupling})
      for (int substeps : {1, 3}) {
        vecd x = {0.1, 0.2};
        transition_opts t;
        t.dt = 1e-3;
        t.substeps = substeps;
        t.order = o;
        t.coupling = coupling_scheme::cayley;
        t.frozen_coupling = frozen;
        step_ledger g;
        const step_stats st = step(s, t, nullptr, x.data(), &g);
        EXPECT_FALSE(st.converged) << (frozen ? "frozen " : "reference ") << to_string(o);
        EXPECT_FALSE(st.capped);
        EXPECT_EQ(st.unsolved_stages, 2 * substeps);
      }
  transition_opts t;
  t.dt = 1e-3;
  t.coupling = coupling_scheme::cayley;
  const std::string d = describe(s, t, rollout(s, t, {0.1, 0.2}, {}, 3));
  EXPECT_NE(d.find("3 steps with an unsolved coupling stage"), std::string::npos) << d;
  EXPECT_EQ(d.find("stopped at the cap"), std::string::npos) << d;
}

TEST(PhCompose, AFrictionRoundTripsThroughFiles) {
  puck p = make_puck(2.0, 2e4, 4e5, 0.5);
  const composite back = parse_system(system_json(p.s));
  ASSERT_EQ(back.frictions().size(), 1u);
  EXPECT_EQ(back.frictions()[0].c, 4e5);
  EXPECT_EQ(back.frictions()[0].mu, 0.5);
  EXPECT_EQ(back.frictions()[0].gate, p.contact);
  EXPECT_NE(describe(back).find("friction"), std::string::npos);
}

} // namespace

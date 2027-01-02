/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Analytic query bounds (query_bounds.h) on the electrical studies' four-DGU chain with linear DGU
// laws: the enclosures hold for every start drawn in the box, the paired score differences
// (Proposition F.8) order at least what the separate intervals do, the blockwise envelope
// (Proposition F.7) contains the same draws, and a nonlinear law or score is refused.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cvc/ph/compose.h>
#include <cvc/ph/microgrid.h>
#include <cvc/ph/query.h>
#include <cvc/ph/query_bounds.h>
#include <cvc/ph/rng.h>
#include <gtest/gtest.h>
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

const std::vector<line_spec> kChain = {{0, 1, 0.3, 0.8}, {1, 2, 0.4, 0.8}, {2, 3, 0.5, 0.8}};
constexpr int kSteps = 100;

law_ptr chain_dgu() { return linear_dgu(2.2, 1.8, 1.2); }

vecd chain_start(const microgrid &m) {
  // Bus voltages near 1, DGU currents near 0.1, line currents near 0 (physical efforts).
  const vecd e = {1.00, 0.10, 0.95, 0.12, 1.05, 0.08, 0.98, 0.11, 0.02, -0.01, 0.03};
  return storage_from_efforts(m.system, e).x;
}

vecd chain_inputs(double shift, double tilt) {
  vecd u;
  for (int i = 0; i < 4; ++i) {
    u.push_back(-0.1);                                  // the load current
    u.push_back(1.05 + shift + tilt * (i - 1.5) / 1.5); // the source voltage
  }
  return u;
}

std::vector<card_entry> chain_card(const microgrid &m) {
  std::vector<int> lines, volts;
  for (int b : m.lines)
    lines.push_back(m.system.state_offset(b));
  for (int b : m.buses)
    volts.push_back(m.system.state_offset(b));
  return {{"peak_line", summary::max_abs, lines}, {"v_min", summary::min, volts},
          {"v_max", summary::max, volts},         {"v_final", summary::final_value, volts},
          {"loss", summary::total_loss, {}},      {"work", summary::total_work, {}},
          {"residual", summary::max_residual, {}}};
}

vecd draw(rng &g, int m, int t) {
  vecd v(m);
  for (int j = 0; j < m; ++j)
    v[j] = t < 8 ? (g.uniform() < 0.5 ? -1.0 : 1.0) : uniform(g, -1, 1); // vertices first
  return v;
}

vecd at(const start_box &b, const vecd &v) {
  vecd x = b.center;
  for (size_t i = 0; i < x.size(); ++i)
    for (int j = 0; j < b.dims; ++j)
      x[i] += b.D[i * b.dims + j] * v[j];
  return x;
}

action_card card_from(const composite &s, const transition_opts &o, const vecd &x, const vecd &u,
                      const std::vector<card_entry> &spec) {
  return make_card("", consequences(s, rollout(s, o, x, u, kSteps), u), spec);
}

bool inside(double y, range r) {
  const double tol = 1e-9 * (1 + std::fabs(y));
  return y >= r.lo - tol && y <= r.hi + tol;
}

TEST(PhBounds, TheEnclosureHoldsForEveryStartInTheBox) {
  const microgrid m = make_microgrid(chain_dgu(), 4, kChain);
  const transition_opts o;
  const vecd x0 = chain_start(m), u = chain_inputs(0, 0);
  const std::vector<card_entry> spec = chain_card(m);
  const start_box box = box_from_radii(x0, vecd(x0.size(), 0.02));
  std::vector<range> ranges;
  const card_bounds ab = analytic_bounds(m.system, o, box, u, kSteps, spec, {}, &ranges);
  ASSERT_EQ(ab.delta.size(), spec.size());
  const action_card nominal = card_from(m.system, o, x0, u, spec);
  rng g(11);
  std::vector<vecd> starts;
  int violations = 0, outside_delta = 0;
  const int draws = 400;
  for (int t = 0; t < draws; ++t) {
    const vecd x = at(box, draw(g, box.dims, t));
    starts.push_back(x);
    const action_card c = card_from(m.system, o, x, u, spec);
    for (size_t i = 0; i < spec.size(); ++i) {
      violations += !inside(c.values[i], ranges[i]);
      outside_delta += std::fabs(c.values[i] - nominal.values[i]) >
                       ab.delta[i] + 1e-9 * (1 + std::fabs(c.values[i]));
    }
  }
  EXPECT_EQ(violations, 0);
  EXPECT_EQ(outside_delta, 0);
  // The sampled bounds from the same draws can only be narrower: they see the draws, the
  // enclosure covers the box.
  const card_bounds sb = sampled_bounds(m.system, o, x0, u, kSteps, spec, starts, {}, 0);
  for (size_t i = 0; i < spec.size(); ++i) {
    EXPECT_LE(sb.delta[i], ab.delta[i] + 1e-9 * (1 + ab.delta[i])) << spec[i].name;
    RecordProperty("width_ratio_" + spec[i].name,
                   sci(sb.delta[i] > 0 ? ab.delta[i] / sb.delta[i] : 0.0));
    std::printf("%-10s analytic %s sampled %s\n", spec[i].name.c_str(), sci(ab.delta[i]).c_str(),
                sci(sb.delta[i]).c_str());
  }
  // A readout entry's enclosure is attained at a vertex, so the vertex-heavy sample comes close.
  EXPECT_GT(sb.delta[0], 0.5 * ab.delta[0]);
}

// Candidates share the start's uncertainty: the paired differences (Eq. 199) are never wider than
// the separate intervals' difference, hold for every draw, and order at least as many pairs.
TEST(PhBounds, PairedDifferencesOrderAtLeastTheSeparateIntervals) {
  const microgrid m = make_microgrid(chain_dgu(), 4, kChain);
  std::vector<line_spec> ring = kChain;
  ring.push_back({0, 3, 0.4, 0.8}); // a rewiring: the added line starts at a known zero current
  const microgrid rewired = make_microgrid(chain_dgu(), 4, ring);
  const transition_opts o;
  const vecd x0 = chain_start(m);
  const std::vector<card_entry> spec = chain_card(m);
  const start_box box = box_from_radii(x0, vecd(x0.size(), 0.02));
  start_box rbox = box;
  rbox.center.push_back(0.0);
  rbox.D.resize(rbox.D.size() + box.dims, 0.0);
  ASSERT_EQ(rbox.center.size(), size_t(rewired.system.state_dim()));
  std::vector<candidate_model> cands;
  for (double c : {-0.05, 0.0, 0.05})
    for (double s : {-0.03, 0.03})
      cands.push_back({&m.system, box, chain_inputs(c, s)});
  cands.push_back({&rewired.system, rbox, chain_inputs(0, 0)});
  const card_objective obj{{"loss"}, {1.0}, {}};
  const score_differences d = analytic_score_differences(cands, o, kSteps, spec, obj);
  // The separate ranking, with each candidate's own analytic bounds.
  std::vector<action_card> cards;
  std::vector<card_bounds> bounds;
  const std::vector<card_entry> rspec = chain_card(rewired);
  for (const candidate_model &c : cands) {
    const std::vector<card_entry> &sp = c.system == &m.system ? spec : rspec;
    std::vector<card_entry> named = sp; // one card layout for every candidate
    for (size_t i = 0; i < named.size(); ++i)
      named[i].name = spec[i].name;
    cards.push_back(card_from(*c.system, o, c.start.center, c.u, named));
    bounds.push_back(analytic_bounds(*c.system, o, c.start, c.u, kSteps, named));
  }
  ranking r = rank_candidates(cards, bounds, {{"peak_line", 1.0, true}}, obj);
  int separate = 0;
  const size_t n = cands.size();
  for (size_t a = 0; a < n; ++a)
    for (size_t b = a + 1; b < n; ++b) {
      separate += r.order[a][b] != 0;
      // Eq. (199): E(J_a - J_b) within E(J_a) - E(J_b).
      EXPECT_GE(d.diff[a][b].lo, d.score[a].lo - d.score[b].hi - 1e-12);
      EXPECT_LE(d.diff[a][b].hi, d.score[a].hi - d.score[b].lo + 1e-12);
    }
  // A model error that swamps every difference leaves only the separate orders (Eq. 200 then
  // intersects with an interval that covers the same quantity as r's).
  {
    ranking wide = r;
    EXPECT_EQ(certify_differences(wide, d, vecd(n, 1e6)), 0);
    EXPECT_EQ(wide.suboptimality, r.suboptimality);
    EXPECT_THROW(certify_differences(wide, d, vecd(n - 1, 0.0)), std::invalid_argument);
  }
  const double before = r.suboptimality;
  const int added = certify_differences(r, d);
  ASSERT_GE(r.best, 0);
  // Eq. (201): the regret bound is the smaller of the old one and the paired one.
  double paired_regret = 0;
  bool all = true;
  for (size_t b = 0; b < n; ++b) {
    if (b == size_t(r.best) || r.feasible[b] == feasibility::rejected)
      continue;
    all = all && r.order[r.best][b] == 1;
    if (r.feasible[b] == feasibility::admitted)
      paired_regret = std::max(paired_regret, d.diff[r.best][b].hi);
  }
  EXPECT_LE(r.suboptimality, before);
  EXPECT_DOUBLE_EQ(r.suboptimality, std::min(before, paired_regret));
  EXPECT_EQ(r.outcome, all ? verdict::certified : verdict::inconclusive);
  int paired = 0;
  for (size_t a = 0; a < n; ++a)
    for (size_t b = a + 1; b < n; ++b)
      paired += r.order[a][b] != 0;
  EXPECT_EQ(paired, separate + added);
  EXPECT_GE(paired, separate);
  EXPECT_GT(added, 0); // the shared start cancels in the differences
  RecordProperty("separate_orders", std::to_string(separate));
  RecordProperty("paired_orders", std::to_string(paired));
  std::printf("ordered pairs of %zu: separate %d, paired %d\n", n * (n - 1) / 2, separate, paired);
  // Every draw's true differences lie in the enclosures, and every certified order holds.
  rng g(23);
  int violations = 0, wrong = 0, bad_regret = 0;
  for (int t = 0; t < 120; ++t) {
    const vecd v = draw(g, box.dims, t);
    vecd J(n);
    for (size_t a = 0; a < n; ++a) {
      const composite &s = *cands[a].system;
      J[a] = card_from(s, o, at(cands[a].start, v), cands[a].u, {{"loss", summary::total_loss, {}}})
                 .values[0];
      violations += !inside(J[a], d.score[a]);
    }
    for (size_t a = 0; a < n; ++a)
      for (size_t b = 0; b < n; ++b) {
        if (a == b)
          continue;
        violations += !inside(J[a] - J[b], d.diff[a][b]);
        wrong += r.order[a][b] == 1 && !(J[a] < J[b]);
      }
    // The best's true regret against the admitted candidates is within the bound.
    double regret = 0;
    for (size_t b = 0; b < n; ++b)
      if (r.feasible[b] == feasibility::admitted)
        regret = std::max(regret, J[r.best] - J[b]);
    bad_regret += regret > r.suboptimality + 1e-12;
  }
  EXPECT_EQ(violations, 0);
  EXPECT_EQ(wrong, 0);
  EXPECT_EQ(bad_regret, 0);
}

TEST(PhBounds, TheBlockwiseEnvelopeContainsTheDraws) {
  const microgrid m = make_microgrid(chain_dgu(), 4, kChain);
  const transition_opts o;
  const vecd x0 = chain_start(m), u = chain_inputs(0, 0);
  std::vector<card_entry> spec = chain_card(m);
  spec.resize(4); // the readout entries
  const double r0 = 0.02;
  const start_box box = box_from_radii(x0, vecd(x0.size(), r0));
  const blockwise_result bw =
      blockwise_bounds(m.system, o, x0, u, kSteps, spec, vecd(m.system.blocks(), r0));
  ASSERT_EQ(bw.block_error.size(), size_t(kSteps + 1));
  EXPECT_GT(bw.gamma, 0.0);
  // The same row given once per step gives the same envelope; a short or empty u throws.
  {
    vecd rows;
    for (int k = 0; k < kSteps; ++k)
      rows.insert(rows.end(), u.begin(), u.end());
    const blockwise_result ps =
        blockwise_bounds(m.system, o, x0, rows, kSteps, spec, vecd(m.system.blocks(), r0));
    ASSERT_EQ(ps.card.delta.size(), bw.card.delta.size());
    for (size_t i = 0; i < ps.card.delta.size(); ++i)
      EXPECT_DOUBLE_EQ(ps.card.delta[i], bw.card.delta[i]);
    EXPECT_THROW(
        blockwise_bounds(m.system, o, x0, vecd{}, kSteps, spec, vecd(m.system.blocks(), r0)),
        std::invalid_argument);
    EXPECT_THROW(blockwise_bounds(m.system, o, x0, vecd(u.begin(), u.end() - 1), kSteps, spec,
                                  vecd(m.system.blocks(), r0)),
                 std::invalid_argument);
  }
  const card_bounds ab = analytic_bounds(m.system, o, box, u, kSteps, spec);
  const action_card nominal = card_from(m.system, o, x0, u, spec);
  rng g(31);
  int violations = 0;
  for (int t = 0; t < 200; ++t) {
    const action_card c = card_from(m.system, o, at(box, draw(g, box.dims, t)), u, spec);
    for (size_t i = 0; i < spec.size(); ++i)
      violations += std::fabs(c.values[i] - nominal.values[i]) > bw.card.delta[i] + 1e-9;
  }
  EXPECT_EQ(violations, 0);
  for (size_t i = 0; i < spec.size(); ++i) {
    // The direct enclosure keeps the signs that the block norms drop: never wider.
    EXPECT_LE(ab.delta[i], bw.card.delta[i] + 1e-9) << spec[i].name;
    std::printf("%-10s blockwise %s direct %s\n", spec[i].name.c_str(),
                sci(bw.card.delta[i]).c_str(), sci(ab.delta[i]).c_str());
  }
  // A model defect widens every block's envelope.
  const blockwise_result wide =
      blockwise_bounds(m.system, o, x0, u, kSteps, spec, vecd(m.system.blocks(), r0),
                       vecd(m.system.blocks(), 1e-4), 1e-3);
  for (size_t i = 0; i < spec.size(); ++i)
    EXPECT_GT(wide.card.delta[i], bw.card.delta[i]);
  EXPECT_THROW(
      blockwise_bounds(m.system, o, x0, u, kSteps, chain_card(m), vecd(m.system.blocks(), r0)),
      std::invalid_argument); // energy lines are not covered
}

TEST(PhBounds, ANonlinearLawOrScoreIsRefused) {
  const microgrid nl = make_microgrid(reference_dgu(), 4, kChain);
  const transition_opts o;
  const vecd x0 = chain_start(nl), u = chain_inputs(0, 0);
  const std::vector<card_entry> spec = chain_card(nl);
  const start_box box = box_from_radii(x0, vecd(x0.size(), 0.02));
  EXPECT_THROW(analytic_bounds(nl.system, o, box, u, kSteps, spec), std::invalid_argument);
  EXPECT_THROW(
      blockwise_bounds(nl.system, o, x0, u, kSteps, {spec[0]}, vecd(nl.system.blocks(), 0.02)),
      std::invalid_argument);
  // A linear system with a score that is not quadratic in the start (a peak).
  const microgrid m = make_microgrid(chain_dgu(), 4, kChain);
  const start_box lbox = box_from_radii(chain_start(m), vecd(x0.size(), 0.02));
  const std::vector<candidate_model> cands = {{&m.system, lbox, u}};
  EXPECT_THROW(
      analytic_score_differences(cands, o, kSteps, chain_card(m), {{"peak_line"}, {1.0}, {}}),
      std::invalid_argument);
  // A box of the wrong shape.
  start_box bad = lbox;
  bad.D.pop_back();
  EXPECT_THROW(analytic_bounds(m.system, o, bad, u, kSteps, spec), std::invalid_argument);
}

// The fit's box: in state space with no history, D is prior_scale times the covariance's factor.
TEST(PhBounds, TheFitsBoxIsItsWhitenedPosterior) {
  const microgrid m = make_microgrid(chain_dgu(), 4, kChain);
  const int n = m.system.state_dim();
  history h;
  history_fit_options o;
  o.space = fit_space::state;
  o.prior_mean = chain_start(m);
  o.prior_scale.assign(n, 0.5);
  history_fit_result fit;
  fit.xi.assign(n, 0.0);
  fit.xi_covariance.assign(size_t(n) * n, 0.0);
  for (int i = 0; i < n; ++i)
    fit.xi_covariance[size_t(i) * n + i] = 0.04;
  const start_box b = box_from_fit(m.system, h, o, fit, 2.0);
  ASSERT_EQ(b.dims, n);
  for (int i = 0; i < n; ++i)
    for (int j = 0; j < n; ++j)
      EXPECT_NEAR(b.D[size_t(i) * n + j], i == j ? 0.5 * 0.2 * 2.0 : 0.0, 1e-12);
  // Through a history the box moves with the linear dynamics and stays usable.
  h.inputs.assign(20, chain_inputs(0, 0));
  const start_box moved = box_from_fit(m.system, h, o, fit, 2.0);
  EXPECT_NO_THROW(analytic_bounds(m.system, transition_opts{}, moved, chain_inputs(0, 0), 10,
                                  {chain_card(m)[0]}));
  fit.xi_covariance.clear();
  EXPECT_THROW(box_from_fit(m.system, h, o, fit), std::invalid_argument);
}

} // namespace

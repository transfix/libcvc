/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cmath>
#include <cvc/ph/query_bounds.h>
#include <cvc/ph/rng.h>
#include <limits>
#include <stdexcept>
#include <string>

namespace cvc {
namespace ph {

namespace {

[[noreturn]] void bad(const std::string &what) {
  throw std::invalid_argument("cvc::ph::analytic bounds: " + what);
}

// A quadratic c + l.v + v.Q v in the box coordinates (Q symmetric, m x m row-major).
struct quadratic {
  double c = 0;
  vecd l, Q;
  void zero(int m) {
    c = 0;
    l.assign(m, 0.0);
    Q.assign(size_t(m) * m, 0.0);
  }
  void add(const quadratic &o, double w) {
    c += w * o.c;
    for (size_t i = 0; i < l.size(); ++i)
      l[i] += w * o.l[i];
    for (size_t i = 0; i < Q.size(); ++i)
      Q[i] += w * o.Q[i];
  }
  double at(const vecd &v) const {
    const size_t m = l.size();
    double s = c;
    for (size_t i = 0; i < m; ++i) {
      s += l[i] * v[i];
      for (size_t j = 0; j < m; ++j)
        s += v[i] * Q[i * m + j] * v[j];
    }
    return s;
  }
};

// Eq. (198): the monomial enclosure of a quadratic over [-1, 1]^m.
range enclose(const quadratic &p) {
  const size_t m = p.l.size();
  double t = 0, dlo = 0, dhi = 0;
  for (size_t i = 0; i < m; ++i) {
    t += std::fabs(p.l[i]);
    for (size_t j = i + 1; j < m; ++j)
      t += 2 * std::fabs(p.Q[i * m + j]);
    dlo += std::min(0.0, p.Q[i * m + i]);
    dhi += std::max(0.0, p.Q[i * m + i]);
  }
  return {p.c + dlo - t, p.c + dhi + t};
}

range abs_range(range r) {
  const double a = std::fabs(r.lo), b = std::fabs(r.hi);
  return {r.lo <= 0 && r.hi >= 0 ? 0.0 : std::min(a, b), std::max(a, b)};
}

void check_box(const composite &s, const start_box &b) {
  const size_t n = s.state_dim();
  if (b.center.size() != n)
    bad("the box's center has " + std::to_string(b.center.size()) + " entries, the state " +
        std::to_string(n));
  if (b.dims < 0 || b.D.size() != n * size_t(b.dims))
    bad("the box's D must be state_dim x dims");
}

vecd start_at(const start_box &b, const vecd &v) {
  vecd x = b.center;
  for (size_t i = 0; i < x.size(); ++i)
    for (int j = 0; j < b.dims; ++j)
      x[i] += b.D[i * b.dims + j] * v[j];
  return x;
}

// Every step's readout, loss, work and residual from one start.
std::vector<consequence> run(const composite &s, const transition_opts &o, const vecd &x,
                             const vecd &u, int steps) {
  return consequences(s, rollout(s, o, x, u, steps), u);
}

bool close(double a, double b, double tol, double scale) {
  return std::fabs(a - b) <= tol * (1.0 + scale);
}

// The affine readouts and quadratic energy lines of one candidate over its box.
struct response {
  int m = 0, steps = 0, ny = 0;
  std::vector<consequence> nominal;
  std::vector<vecd> T;                      // per step: ny x m, readout = nominal + T v
  std::vector<quadratic> loss, work, resid; // per step
  bool energy = false;
};

response identify(const composite &s, const transition_opts &o, const start_box &b, const vecd &u,
                  int steps, bool energy, const analytic_opts &opt) {
  check_box(s, b);
  response r;
  r.m = b.dims;
  r.steps = steps;
  r.ny = s.readout_dim();
  r.energy = energy;
  const int m = r.m, ny = r.ny;
  r.nominal = run(s, o, b.center, u, steps);
  std::vector<std::vector<consequence>> plus(m), minus(m);
  vecd v(m, 0.0);
  for (int j = 0; j < m; ++j) {
    v.assign(m, 0.0);
    v[j] = 1;
    plus[j] = run(s, o, start_at(b, v), u, steps);
    v[j] = -1;
    minus[j] = run(s, o, start_at(b, v), u, steps);
  }
  r.T.assign(steps, vecd(size_t(ny) * m, 0.0));
  for (int k = 0; k < steps; ++k)
    for (int j = 0; j < m; ++j)
      for (int c = 0; c < ny; ++c)
        r.T[k][size_t(c) * m + j] = 0.5 * (plus[j][k].readout[c] - minus[j][k].readout[c]);
  if (energy) {
    r.loss.resize(steps);
    r.work.resize(steps);
    r.resid.resize(steps);
    auto field = [](const consequence &c, int which) {
      return which == 0 ? c.loss : which == 1 ? c.work : c.residual;
    };
    for (int k = 0; k < steps; ++k)
      for (int which = 0; which < 3; ++which) {
        quadratic &q = which == 0 ? r.loss[k] : which == 1 ? r.work[k] : r.resid[k];
        q.zero(m);
        q.c = field(r.nominal[k], which);
        for (int i = 0; i < m; ++i) {
          const double fp = field(plus[i][k], which), fm = field(minus[i][k], which);
          q.l[i] = 0.5 * (fp - fm);
          q.Q[size_t(i) * m + i] = 0.5 * (fp + fm) - q.c;
        }
      }
    for (int i = 0; i < m; ++i)
      for (int j = i + 1; j < m; ++j) {
        v.assign(m, 0.0);
        v[i] = v[j] = 1;
        const std::vector<consequence> both = run(s, o, start_at(b, v), u, steps);
        for (int k = 0; k < steps; ++k)
          for (int which = 0; which < 3; ++which) {
            quadratic &q = which == 0 ? r.loss[k] : which == 1 ? r.work[k] : r.resid[k];
            const double qij = 0.5 * (field(both[k], which) - field(plus[i][k], which) -
                                      field(plus[j][k], which) + q.c);
            q.Q[size_t(i) * m + j] = q.Q[size_t(j) * m + i] = qij;
          }
      }
  }
  // Check the forms at random vertices: a nonlinear law shows here.
  rng g(opt.seed);
  for (int t = 0; t < opt.checks && m > 0; ++t) {
    for (int j = 0; j < m; ++j)
      v[j] = g.uniform() < 0.5 ? -1.0 : 1.0;
    if (t == 0)
      for (int j = 0; j < m; ++j)
        v[j] = 0.5 * v[j]; // one interior point too
    const std::vector<consequence> c = run(s, o, start_at(b, v), u, steps);
    for (int k = 0; k < steps; ++k) {
      for (int ch = 0; ch < ny; ++ch) {
        double y = r.nominal[k].readout[ch];
        for (int j = 0; j < m; ++j)
          y += r.T[k][size_t(ch) * m + j] * v[j];
        if (!close(y, c[k].readout[ch], opt.tol, std::fabs(c[k].readout[ch])))
          bad("the readout is not affine in the start (a nonlinear law?): channel " +
              std::to_string(ch) + " at step " + std::to_string(k + 1) + " is " +
              std::to_string(c[k].readout[ch]) + ", the affine form gives " + std::to_string(y));
      }
      if (energy) {
        const double scale = std::fabs(c[k].stored) + std::fabs(c[k].work) + std::fabs(c[k].loss);
        if (!close(r.loss[k].at(v), c[k].loss, opt.tol, scale) ||
            !close(r.work[k].at(v), c[k].work, opt.tol, scale) ||
            !close(r.resid[k].at(v), c[k].residual, opt.tol, scale))
          bad("the step's energy lines are not quadratic in the start (a nonlinear law?) at step " +
              std::to_string(k + 1));
      }
    }
  }
  return r;
}

bool is_energy(summary k) {
  return k == summary::total_loss || k == summary::total_work || k == summary::max_residual;
}

range channel_range(const response &r, int k, int ch) {
  double rad = 0;
  for (int j = 0; j < r.m; ++j)
    rad += std::fabs(r.T[k][size_t(ch) * r.m + j]);
  const double y = r.nominal[k].readout[ch];
  return {y - rad, y + rad};
}

// Each card entry's enclosure over the box.
std::vector<range> entry_ranges(const response &r, const std::vector<card_entry> &spec) {
  std::vector<range> out;
  for (const card_entry &e : spec) {
    range v;
    switch (e.kind) {
    case summary::max_abs:
    case summary::final_value:
    case summary::min:
    case summary::max: {
      if (e.channels.empty())
        bad("card entry '" + e.name + "' needs channels");
      const double inf = std::numeric_limits<double>::infinity();
      range lo{inf, inf}, hi{-inf, -inf}, big{0, 0};
      const int first = e.kind == summary::final_value && r.steps > 0 ? r.steps - 1 : 0;
      for (int k = first; k < r.steps; ++k)
        for (int ch : e.channels) {
          if (ch < 0 || ch >= r.ny)
            bad("card entry '" + e.name + "': channel " + std::to_string(ch) +
                " is not a readout index");
          const range c = channel_range(r, k, ch), a = abs_range(c);
          lo = {std::min(lo.lo, c.lo), std::min(lo.hi, c.hi)};
          hi = {std::max(hi.lo, c.lo), std::max(hi.hi, c.hi)};
          big = {std::max(big.lo, a.lo), std::max(big.hi, a.hi)};
        }
      v = e.kind == summary::min ? lo : e.kind == summary::max ? hi : big;
      if (r.steps == 0)
        v = {0, 0};
      break;
    }
    case summary::total_loss:
    case summary::total_work: {
      quadratic q;
      q.zero(r.m);
      for (int k = 0; k < r.steps; ++k)
        q.add(e.kind == summary::total_loss ? r.loss[k] : r.work[k], 1.0);
      v = enclose(q);
      break;
    }
    case summary::max_residual:
      for (int k = 0; k < r.steps; ++k) {
        const range a = abs_range(enclose(r.resid[k]));
        v = {std::max(v.lo, a.lo), std::max(v.hi, a.hi)};
      }
      break;
    }
    out.push_back(v);
  }
  return out;
}

bool needs_energy(const std::vector<card_entry> &spec) {
  for (const card_entry &e : spec)
    if (is_energy(e.kind))
      return true;
  return false;
}

} // namespace

start_box box_from_radii(const vecd &center, const vecd &radius) {
  if (radius.size() != center.size())
    bad("box_from_radii needs one radius per state entry");
  start_box b;
  b.center = center;
  b.dims = static_cast<int>(center.size());
  b.D.assign(center.size() * center.size(), 0.0);
  for (size_t i = 0; i < center.size(); ++i) {
    if (!(radius[i] >= 0))
      bad("a radius must be >= 0");
    b.D[i * center.size() + i] = radius[i];
  }
  return b;
}

start_box box_from_fit(const composite &s, const history &h, const history_fit_options &o,
                       const history_fit_result &fit, double sigmas) {
  const int n = s.state_dim();
  if (fit.xi_covariance.size() != size_t(n) * n || fit.xi.size() != size_t(n))
    bad("box_from_fit needs the fit's xi and xi_covariance");
  // L L^T = covariance.
  vecd L(size_t(n) * n, 0.0);
  for (int i = 0; i < n; ++i)
    for (int j = 0; j <= i; ++j) {
      double a = fit.xi_covariance[size_t(i) * n + j];
      for (int k = 0; k < j; ++k)
        a -= L[size_t(i) * n + k] * L[size_t(j) * n + k];
      if (i == j) {
        if (!(a > 0))
          bad("box_from_fit: xi_covariance is not positive definite");
        L[size_t(i) * n + i] = std::sqrt(a);
      } else {
        L[size_t(i) * n + j] = a / L[size_t(j) * n + j];
      }
    }
  auto now = [&](const vecd &xi) {
    vecd x;
    if (o.space == fit_space::state) {
      x.resize(n);
      for (int i = 0; i < n; ++i)
        x[i] = o.prior_mean[i] + o.prior_scale[i] * xi[i];
    } else {
      vecd e(n);
      for (int i = 0; i < n; ++i)
        e[i] = o.prior_mean[i] + o.prior_scale[i] * xi[i];
      const auto st = storage_from_efforts(s, e);
      x = st.x;
    }
    for (const vecd &u : h.inputs)
      x = rollout(s, o.step, x, u, 1).x.back();
    return x;
  };
  start_box b;
  b.center = now(fit.xi);
  b.dims = n;
  b.D.assign(size_t(n) * n, 0.0);
  for (int j = 0; j < n; ++j) {
    vecd xp = fit.xi, xm = fit.xi;
    for (int i = 0; i < n; ++i) {
      xp[i] += sigmas * L[size_t(i) * n + j];
      xm[i] -= sigmas * L[size_t(i) * n + j];
    }
    const vecd a = now(xp), c = now(xm);
    for (int i = 0; i < n; ++i) {
      b.D[size_t(i) * n + j] = 0.5 * (a[i] - c[i]);
      if (!close(0.5 * (a[i] + c[i]), b.center[i], 1e-8, std::fabs(b.center[i])))
        bad("box_from_fit: the state at the query time is not affine in the fit's coordinates");
    }
  }
  return b;
}

card_bounds analytic_bounds(const composite &s, const transition_opts &o, const start_box &b,
                            const vecd &u, int steps, const std::vector<card_entry> &spec,
                            const analytic_opts &opt, std::vector<range> *range_out) {
  const response r = identify(s, o, b, u, steps, needs_energy(spec), opt);
  const std::vector<range> ranges = entry_ranges(r, spec);
  const action_card nominal = make_card("", r.nominal, spec);
  card_bounds out;
  for (size_t i = 0; i < spec.size(); ++i)
    out.delta.push_back(
        std::max({0.0, nominal.values[i] - ranges[i].lo, ranges[i].hi - nominal.values[i]}));
  if (range_out)
    *range_out = ranges;
  return out;
}

score_differences analytic_score_differences(const std::vector<candidate_model> &cands,
                                             const transition_opts &o, int steps,
                                             const std::vector<card_entry> &spec,
                                             const card_objective &objective,
                                             const analytic_opts &opt) {
  if (objective.weights.size() != objective.entries.size())
    bad("the objective needs one weight per entry");
  // Each objective entry must be quadratic in the start: an energy total.
  std::vector<int> at;
  for (const std::string &name : objective.entries) {
    int idx = -1;
    for (size_t i = 0; i < spec.size(); ++i)
      if (spec[i].name == name)
        idx = static_cast<int>(i);
    if (idx < 0)
      bad("objective entry '" + name + "' is not on the card");
    if (spec[idx].kind != summary::total_loss && spec[idx].kind != summary::total_work)
      bad("objective entry '" + name +
          "' is not quadratic in the start (only total_loss and total_work are): Proposition F.8 "
          "needs a quadratic score");
    at.push_back(idx);
  }
  const int m = cands.empty() ? 0 : cands[0].start.dims;
  std::vector<quadratic> J(cands.size());
  for (size_t a = 0; a < cands.size(); ++a) {
    if (!cands[a].system)
      bad("a candidate has no system");
    if (cands[a].start.dims != m)
      bad("every candidate's box must share the same coordinates (dims)");
    const response r = identify(*cands[a].system, o, cands[a].start, cands[a].u, steps, true, opt);
    J[a].zero(m);
    for (size_t e = 0; e < at.size(); ++e) {
      const double sc =
          objective.scales.size() > e && objective.scales[e] != 0 ? objective.scales[e] : 1.0;
      const double w = objective.weights[e] / sc;
      for (int k = 0; k < steps; ++k)
        J[a].add(spec[at[e]].kind == summary::total_loss ? r.loss[k] : r.work[k], w);
    }
  }
  score_differences d;
  d.diff.assign(cands.size(), std::vector<range>(cands.size()));
  for (size_t a = 0; a < cands.size(); ++a) {
    d.score.push_back(enclose(J[a]));
    for (size_t b = 0; b < cands.size(); ++b) {
      quadratic q = J[a];
      q.add(J[b], -1.0);
      d.diff[a][b] = a == b ? range{0, 0} : enclose(q);
    }
  }
  return d;
}

int certify_differences(ranking &r, const score_differences &d, const vecd &model_error) {
  const size_t n = r.score.size();
  if (d.diff.size() != n || d.score.size() != n)
    bad("the differences and the ranking cover different candidates");
  if (!model_error.empty() && model_error.size() != n)
    bad("certify_differences needs one model_error per candidate (or none)");
  // diff[a][b] encloses the model's J_a - J_b; widen it by both candidates' model error so it
  // encloses the same quantity as the ranking's intervals before intersecting.
  auto err = [&](size_t a) {
    if (model_error.empty())
      return 0.0;
    if (!(model_error[a] >= 0))
      bad("a model_error must be >= 0");
    return model_error[a];
  };
  int added = 0;
  for (size_t a = 0; a < n; ++a)
    for (size_t b = 0; b < n; ++b) {
      if (a == b)
        continue;
      // Eq. (200): both enclosures hold for the same quantity, so their intersection does.
      const double sep_hi = (r.score[a] + r.score_bound[a]) - (r.score[b] - r.score_bound[b]);
      const double hi = std::min(d.diff[a][b].hi + err(a) + err(b), sep_hi);
      if (hi < 0 && r.order[a][b] != 1) {
        r.order[a][b] = 1;
        r.order[b][a] = -1;
        ++added;
      }
    }
  if (r.best < 0)
    return added;
  bool all = true;
  double regret = 0;
  for (size_t b = 0; b < n; ++b) {
    if (b == size_t(r.best) || r.feasible[b] == feasibility::rejected)
      continue;
    if (r.order[r.best][b] != 1)
      all = false;
    if (r.feasible[b] == feasibility::admitted)
      regret = std::max(regret, d.diff[r.best][b].hi + err(size_t(r.best)) + err(b));
  }
  r.outcome = all ? verdict::certified : verdict::inconclusive;
  r.suboptimality = std::min(r.suboptimality, regret); // Eq. (201)
  return added;
}

blockwise_result blockwise_bounds(const composite &s, const transition_opts &o, const vecd &x0,
                                  const vecd &u, int steps, const std::vector<card_entry> &spec,
                                  const vecd &b0, const vecd &defect, double readout_defect,
                                  const analytic_opts &opt) {
  const int n = s.state_dim(), nb = s.blocks(), ny = s.readout_dim();
  if (x0.size() != size_t(n))
    bad("x0 must have state_dim entries");
  if (b0.size() != size_t(nb) || (!defect.empty() && defect.size() != size_t(nb)))
    bad("b0 and defect need one entry per block");
  for (const card_entry &e : spec)
    if (is_energy(e.kind))
      bad("card entry '" + e.name + "': the blockwise envelope covers readout entries only");
  const size_t K = size_t(s.input_dim());
  if (u.size() != K && (steps <= 0 || u.size() != K * size_t(steps)))
    bad("u needs input_dim entries (one row held) or input_dim per step");
  const bool per_step = u.size() != K;
  auto row = [&](int k) {
    return per_step ? vecd(u.begin() + size_t(k) * s.input_dim(),
                           u.begin() + size_t(k + 1) * s.input_dim())
                    : u;
  };
  std::vector<int> block_of(n);
  for (int i = 0; i < nb; ++i) {
    const int end = i + 1 < nb ? s.state_offset(i + 1) : n;
    for (int c = s.state_offset(i); c < end; ++c)
      block_of[c] = i;
  }
  // The step's and the readout's Jacobians (exact for affine maps), checked for affinity.
  const double h = 1.0;
  vecd F(size_t(n) * n), G(size_t(ny) * n);
  const vecd u0 = row(0);
  const vecd x1 = rollout(s, o, x0, u0, 1).x.back();
  vecd y0(ny), yp(ny), ym(ny);
  s.readout(x0.data(), y0.data());
  for (int j = 0; j < n; ++j) {
    vecd xp = x0, xm = x0;
    xp[j] += h;
    xm[j] -= h;
    const vecd fp = rollout(s, o, xp, u0, 1).x.back(), fm = rollout(s, o, xm, u0, 1).x.back();
    s.readout(xp.data(), yp.data());
    s.readout(xm.data(), ym.data());
    for (int i = 0; i < n; ++i) {
      F[size_t(i) * n + j] = 0.5 * (fp[i] - fm[i]) / h;
      if (!close(0.5 * (fp[i] + fm[i]), x1[i], opt.tol, std::fabs(x1[i])))
        bad("the step is not affine in the state (a nonlinear law?)");
    }
    for (int c = 0; c < ny; ++c) {
      G[size_t(c) * n + j] = 0.5 * (yp[c] - ym[c]) / h;
      if (!close(0.5 * (yp[c] + ym[c]), y0[c], opt.tol, std::fabs(y0[c])))
        bad("the readout is not affine in the state (a nonlinear law?)");
    }
  }
  { // a random displacement too: a symmetric pair misses odd-order terms
    rng g(opt.seed);
    vecd d(n), xd = x0;
    for (int j = 0; j < n; ++j) {
      d[j] = h * (2 * g.uniform() - 1);
      xd[j] += d[j];
    }
    const vecd fd = rollout(s, o, xd, u0, 1).x.back();
    for (int i = 0; i < n; ++i) {
      double lin = x1[i];
      for (int j = 0; j < n; ++j)
        lin += F[size_t(i) * n + j] * d[j];
      if (!close(lin, fd[i], opt.tol, std::fabs(fd[i])))
        bad("the step is not affine in the state (a nonlinear law?)");
    }
    // One P serves every step only if F does not depend on the input: check each later row.
    for (int k = 1; per_step && k < steps; ++k) {
      const vecd uk = row(k);
      if (uk == u0)
        continue;
      const vecd a = rollout(s, o, x0, uk, 1).x.back(), c = rollout(s, o, xd, uk, 1).x.back();
      for (int i = 0; i < n; ++i) {
        double lin = 0;
        for (int j = 0; j < n; ++j)
          lin += F[size_t(i) * n + j] * d[j];
        if (!close(lin, c[i] - a[i], opt.tol, std::fabs(c[i]) + std::fabs(a[i])))
          bad("the step's state sensitivity changes with the input at step " +
              std::to_string(k + 1) + ": the blockwise envelope needs one F for every step");
      }
    }
  }
  blockwise_result out;
  vecd P(size_t(nb) * nb, 0.0), Lr(size_t(ny) * nb, 0.0);
  for (int i = 0; i < n; ++i) {
    vecd rowsum(nb, 0.0);
    for (int j = 0; j < n; ++j)
      rowsum[block_of[j]] += std::fabs(F[size_t(i) * n + j]);
    for (int bj = 0; bj < nb; ++bj)
      P[size_t(block_of[i]) * nb + bj] = std::max(P[size_t(block_of[i]) * nb + bj], rowsum[bj]);
  }
  for (int c = 0; c < ny; ++c)
    for (int j = 0; j < n; ++j)
      Lr[size_t(c) * nb + block_of[j]] += std::fabs(G[size_t(c) * n + j]);
  for (int i = 0; i < nb; ++i) {
    double rs = 0;
    for (int j = 0; j < nb; ++j)
      rs += P[size_t(i) * nb + j];
    out.gamma = std::max(out.gamma, rs);
  }
  out.block_error.push_back(b0);
  for (int k = 0; k < steps; ++k) {
    vecd next(nb, 0.0);
    for (int i = 0; i < nb; ++i) {
      for (int j = 0; j < nb; ++j)
        next[i] += P[size_t(i) * nb + j] * out.block_error.back()[j];
      if (!defect.empty())
        next[i] += defect[i];
    }
    out.block_error.push_back(next);
  }
  for (const card_entry &e : spec) {
    if (e.channels.empty())
      bad("card entry '" + e.name + "' needs channels");
    double worst = 0;
    const int first = e.kind == summary::final_value && steps > 0 ? steps : 1;
    for (int k = first; k <= steps; ++k)
      for (int ch : e.channels) {
        if (ch < 0 || ch >= ny)
          bad("card entry '" + e.name + "': channel " + std::to_string(ch) +
              " is not a readout index");
        double err = readout_defect;
        for (int j = 0; j < nb; ++j)
          err += Lr[size_t(ch) * nb + j] * out.block_error[k][j];
        worst = std::max(worst, err);
      }
    out.card.delta.push_back(worst);
  }
  return out;
}

} // namespace ph
} // namespace cvc

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::ph analytic query bounds, after C-PHAST Appendix F (Propositions F.7 and F.8; the
// direct enclosure of Appendix F.3). They replace sampled_bounds (query.h) where the system is
// affine: the same card_bounds come out, so rank_candidates takes either.
//
// What is implemented:
//
//   - analytic_bounds: the start is uncertain within a joint box, x0(v) = center + D v with
//     v in [-1, 1]^m (an affine state assignment). Under affine sampled dynamics x+ = F x + f
//     (the frozen transition on linear laws) every readout is affine in v, r_k(v) = r_k + T_k v
//     (F.8's proof, t_{k+1} = F t_k + f, T_{k+1} = F T_k), so each channel lies in
//     r_k +- sum_j |T_k,ij| exactly (the F.3 enclosure x_k in c_k + [-r, r] sum_j |E_k,ij|). The
//     step's loss, work and residual are quadratic in v (H quadratic, R and G constant); their
//     coefficients (Eq. 197) are read off exactly and enclosed by the monomial enclosure E(p) of
//     Eq. (198). Each card entry's interval gives its bound: the largest distance from the
//     nominal card (the rollout from the center).
//   - analytic_score_differences: Proposition F.8 itself. With a quadratic score (every
//     objective entry a total_loss or total_work line) J_a(v) = c_a + l_a.v + v.Q_a v exactly,
//     and the range of J_a - J_b over the shared box lies in E(J_a - J_b), computed from the
//     subtracted coefficients (Eq. 199), keeping v.(Q_a - Q_b) v (rewiring changes T_a).
//     certify_differences then intersects those with the separate intervals (Eq. 200) to order
//     the candidates, and bounds the best's regret by Eq. (201).
//   - blockwise_bounds: Proposition F.7. Block norms are the infinity norm of each block's
//     coordinates; P is the step's block-induced sensitivity (P_ij = |F_ij|_inf, exact for an
//     affine step), d the caller's per-step model defect per block, and b_{k+1} = P b_k + d
//     (Eq. 194) bounds every block's error at once. A readout channel's error is at most
//     l_m . b_k + its readout defect; gamma = |P|_inf gives Eq. (195).
//
// What is not covered: the transition's own error against the continuous flow and any law
// mismatch are not in analytic_bounds (they are the d of blockwise_bounds, or the alternatives
// and refine terms of sampled_bounds, added entry by entry). Arithmetic is plain floating point,
// not outward-rounded interval arithmetic as in the paper. A certificate covers the sampled steps
// only, not intersample values. The assumptions are checked at run time: a nonlinear law (the
// readout or step not affine in the start), a non-quadratic score (an objective entry other than
// an energy line), or a box of the wrong shape throws std::invalid_argument rather than giving a
// wrong bound. The affinity check is sampled, not a proof: it compares the identified affine and
// quadratic forms with fresh rollouts at one interior point and checks - 1 random box vertices,
// to a relative tolerance, so a law that bends only in an unchecked part of the box (a clamp or
// saturation, say) can pass it.

#ifndef __CVC_PH_QUERY_BOUNDS_H__
#define __CVC_PH_QUERY_BOUNDS_H__

#include <cstdint>
#include <cvc/ph/compose.h>
#include <cvc/ph/query.h>
#include <vector>

namespace cvc {
namespace ph {

// The uncertain start, x0(v) = center + D v over v in [-1, 1]^dims (D: state_dim x dims,
// row-major). Coordinates are shared across candidates only where they are the same quantity.
struct start_box {
  vecd center;
  vecd D;
  int dims = 0;
};

// A box of radius[i] around center[i], one coordinate per state entry (D diagonal).
start_box box_from_radii(const vecd &center, const vecd &radius);

// The box of the fit's whitened posterior: v = L^-1 (xi - xi_hat) / sigmas, with L the Cholesky
// factor of xi_covariance, mapped through the start map and the history to the query time, where
// that map is affine. It encloses the sigmas-ellipsoid of the Laplace posterior (a box contains
// the ball). Throws when xi_covariance is empty or the map is not affine.
start_box box_from_fit(const composite &s, const history &h, const history_fit_options &o,
                       const history_fit_result &fit, double sigmas = 1.0);

struct analytic_opts {
  double tol = 1e-8; // the relative tolerance of the affinity and quadratic checks
  int checks = 4;    // check points: one interior point, then checks - 1 random box vertices
  std::uint64_t seed = 1;
};

// An interval [lo, hi].
struct range {
  double lo = 0, hi = 0;
};

// The card's analytic bounds from the start's uncertainty (see above). range_out, when given,
// receives each entry's enclosure.
card_bounds analytic_bounds(const composite &s, const transition_opts &o, const start_box &b,
                            const vecd &u, int steps, const std::vector<card_entry> &spec,
                            const analytic_opts &opt = {}, std::vector<range> *range_out = nullptr);

// One candidate of a query: its system, its assigned start over the shared box (every candidate's
// box has the same dims), and its inputs (one row held, or one per step).
struct candidate_model {
  const composite *system = nullptr;
  start_box start;
  vecd u;
};

// diff[a][b] encloses J_a - J_b over the shared box (Eq. 199); score[a] encloses J_a (Eq. 198).
struct score_differences {
  std::vector<range> score;
  std::vector<std::vector<range>> diff;
};

score_differences analytic_score_differences(const std::vector<candidate_model> &cands,
                                             const transition_opts &o, int steps,
                                             const std::vector<card_entry> &spec,
                                             const card_objective &objective,
                                             const analytic_opts &opt = {});

// Refines a ranking with the paired enclosures: a is ordered before b also when the upper end of
// diff[a][b] ∩ [L_a - U_b, U_a - L_b] is negative (Eq. 200); the outcome is recomputed, and the
// suboptimality becomes the smaller of the ranking's and max over the admitted b of
// diff[best][b].hi (Eq. 201). Returns the number of pairs newly ordered.
//
// The intersection is sound only when both intervals enclose the same quantity. d covers the
// model alone (no flow error or law mismatch). When r was ranked from bounds that include such
// terms (sampled_bounds' alternatives and refine terms), pass model_error: each candidate's score
// error from those terms (the weighted sum of its extra deltas), which widens diff[a][b] by
// model_error[a] + model_error[b]. Left empty, the certificate holds for the model only.
int certify_differences(ranking &r, const score_differences &d, const vecd &model_error = {});

// Proposition F.7's blockwise envelope for one candidate.
struct blockwise_result {
  std::vector<vecd> block_error; // steps + 1 rows of one bound per block (b_0 first)
  double gamma = 0;              // |P|_inf
  card_bounds card;              // each readout entry's bound: max over its steps and channels
};

// b0: each block's starting error (infinity norm over its coordinates); defect: each block's
// per-step model defect d (empty: zero); readout_defect: added to every channel's error. The card
// may hold readout entries only (max_abs, min, max, final_value); energy lines throw.
blockwise_result blockwise_bounds(const composite &s, const transition_opts &o, const vecd &x0,
                                  const vecd &u, int steps, const std::vector<card_entry> &spec,
                                  const vecd &b0, const vecd &defect = {},
                                  double readout_defect = 0.0, const analytic_opts &opt = {});

} // namespace ph
} // namespace cvc

#endif

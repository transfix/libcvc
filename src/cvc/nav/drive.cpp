/*
  Copyright 2007-2011 The University of Texas at Austin

        Authors: Joe Rivera <transfix@ices.utexas.edu>
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

  This file is part of VolMagick.

  VolMagick is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  VolMagick is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

// drive.cpp — see drive.h. Float-equivalent (not bit-identical) transcription of
// the torch drive numerics (sdf_nav.py: SDFField.sample, coef_feats,
// bicycle_rollout). This TU must be built without -ffast-math /
// -ffp-contract=fast so the float32 op order tracks torch's as closely as
// possible: a fused-multiply-add or a fast reciprocal widens the residual past
// the ~1-ULP target, and the carrot FSM (a later phase) makes threshold
// decisions on these values.

#include <algorithm>
#include <cmath>
#include <cvc/nav/coef_mlp.h>
#include <cvc/nav/detail/parallel.h>
#include <cvc/nav/drive.h>
#include <cvc/nav/material.h>
#include <stdexcept>
#include <utility>
#include <vector>

namespace cvc {
namespace nav {

namespace {

// normalized (centered) position -> [-1,1] grid coord, in float32 (SDFField.sample).
inline void grid_coords(const field_stack &f, float onx, float ony, float &gx, float &gy) {
  const float S = static_cast<float>(f.S);
  const float wx = onx / S + static_cast<float>(f.cx);
  const float wy = ony / S + static_cast<float>(f.cy);
  gx = 2.0f * (wx - static_cast<float>(f.mnx)) / static_cast<float>(f.mxx - f.mnx) - 1.0f;
  gy = 2.0f * (wy - static_cast<float>(f.mny)) / static_cast<float>(f.mxy - f.mny) - 1.0f;
}

// Bilinear sample of one field plane at grid (gx,gy) in [-1,1] — torch
// grid_sampler bilinear, align_corners=True, border padding, float32. Writes the
// three channels raw (phi, normal_x, normal_y before renorm).
inline void sample_plane(const field_stack &f, int plane, float gx, float gy, float &phi, float &nx,
                         float &ny) {
  const float Wf1 = static_cast<float>(f.W - 1);
  const float Hf1 = static_cast<float>(f.H - 1);
  float ix = (gx + 1.0f) * 0.5f * Wf1;
  float iy = (gy + 1.0f) * 0.5f * Hf1;
  ix = std::min(std::max(ix, 0.0f), Wf1);
  iy = std::min(std::max(iy, 0.0f), Hf1);
  const int ix0 = static_cast<int>(std::floor(ix));
  const int iy0 = static_cast<int>(std::floor(iy));
  const float wx1 = ix - static_cast<float>(ix0);
  const float wx0 = 1.0f - wx1;
  const float wy1 = iy - static_cast<float>(iy0);
  const float wy0 = 1.0f - wy1;
  const float nw = wx0 * wy0, ne = wx1 * wy0, sw = wx0 * wy1, se = wx1 * wy1;
  const int cx0 = std::min(std::max(ix0, 0), f.W - 1);
  const int cx1 = std::min(std::max(ix0 + 1, 0), f.W - 1);
  const int cy0 = std::min(std::max(iy0, 0), f.H - 1);
  const int cy1 = std::min(std::max(iy0 + 1, 0), f.H - 1);
  const long HW = static_cast<long>(f.H) * f.W;
  const float *pl = f.data + static_cast<long>(plane) * 3 * HW;
  const long nwi = static_cast<long>(cy0) * f.W + cx0;
  const long nei = static_cast<long>(cy0) * f.W + cx1;
  const long swi = static_cast<long>(cy1) * f.W + cx0;
  const long sei = static_cast<long>(cy1) * f.W + cx1;
  const float *ph = pl;
  const float *px = pl + HW;
  const float *py = pl + 2 * HW;
  phi = ph[nwi] * nw + ph[nei] * ne + ph[swi] * sw + ph[sei] * se;
  nx = px[nwi] * nw + px[nei] * ne + px[swi] * sw + px[sei] * se;
  ny = py[nwi] * nw + py[nei] * ne + py[swi] * sw + py[sei] * se;
}

// Sample phi + the UNIT outward normal at a normalized position (SDFField.sample).
inline void sample_unit(const field_stack &f, int plane, float onx, float ony, float &phi,
                        float &nx, float &ny) {
  float gx, gy, rnx, rny;
  grid_coords(f, onx, ony, gx, gy);
  sample_plane(f, plane, gx, gy, phi, rnx, rny);
  const float mag = std::sqrt(rnx * rnx + rny * rny) + 1e-6f;
  nx = rnx / mag;
  ny = rny / mag;
}

// Bilinear sample of a single-plane grip raster (grl_snam.material.FrictionField
// .sample) — the same coordinate chain and weight order as sample_plane, one
// channel, no normalization. Returns mu; 1 is the reference dry surface.
inline float sample_grip(const friction_field &g, int plane, float onx, float ony) {
  const float S = static_cast<float>(g.S);
  const float wx = onx / S + static_cast<float>(g.cx);
  const float wy = ony / S + static_cast<float>(g.cy);
  const float gx =
      2.0f * (wx - static_cast<float>(g.mnx)) / static_cast<float>(g.mxx - g.mnx) - 1.0f;
  const float gy =
      2.0f * (wy - static_cast<float>(g.mny)) / static_cast<float>(g.mxy - g.mny) - 1.0f;
  const float Wf1 = static_cast<float>(g.W - 1);
  const float Hf1 = static_cast<float>(g.H - 1);
  float ix = (gx + 1.0f) * 0.5f * Wf1;
  float iy = (gy + 1.0f) * 0.5f * Hf1;
  ix = std::min(std::max(ix, 0.0f), Wf1);
  iy = std::min(std::max(iy, 0.0f), Hf1);
  const int ix0 = static_cast<int>(std::floor(ix));
  const int iy0 = static_cast<int>(std::floor(iy));
  const float wx1 = ix - static_cast<float>(ix0);
  const float wx0 = 1.0f - wx1;
  const float wy1 = iy - static_cast<float>(iy0);
  const float wy0 = 1.0f - wy1;
  const int cx0 = std::min(std::max(ix0, 0), g.W - 1);
  const int cx1 = std::min(std::max(ix0 + 1, 0), g.W - 1);
  const int cy0 = std::min(std::max(iy0, 0), g.H - 1);
  const int cy1 = std::min(std::max(iy0 + 1, 0), g.H - 1);
  const long HW = static_cast<long>(g.H) * g.W;
  const float *pl = g.data + static_cast<long>(plane) * HW;
  return pl[static_cast<long>(cy0) * g.W + cx0] * (wx0 * wy0) +
         pl[static_cast<long>(cy0) * g.W + cx1] * (wx1 * wy0) +
         pl[static_cast<long>(cy1) * g.W + cx0] * (wx0 * wy1) +
         pl[static_cast<long>(cy1) * g.W + cx1] * (wx1 * wy1);
}

// Bilinear sample of a material_stack's terrain-risk plane (channel 0), same
// align_corners/border chain as sample_grip and the Python MaterialField.sample, so a
// risk-lookahead feature built here matches grl_snam coef_feats(material=) bit-for-bit.
inline float sample_risk(const material_stack &ms, int plane, float onx, float ony) {
  const float S = static_cast<float>(ms.S);
  const float wx = onx / S + static_cast<float>(ms.cx);
  const float wy = ony / S + static_cast<float>(ms.cy);
  const float gx =
      2.0f * (wx - static_cast<float>(ms.mnx)) / static_cast<float>(ms.mxx - ms.mnx) - 1.0f;
  const float gy =
      2.0f * (wy - static_cast<float>(ms.mny)) / static_cast<float>(ms.mxy - ms.mny) - 1.0f;
  const float Wf1 = static_cast<float>(ms.W - 1);
  const float Hf1 = static_cast<float>(ms.H - 1);
  float ix = (gx + 1.0f) * 0.5f * Wf1;
  float iy = (gy + 1.0f) * 0.5f * Hf1;
  ix = std::min(std::max(ix, 0.0f), Wf1);
  iy = std::min(std::max(iy, 0.0f), Hf1);
  const int ix0 = static_cast<int>(std::floor(ix));
  const int iy0 = static_cast<int>(std::floor(iy));
  const float wx1 = ix - static_cast<float>(ix0);
  const float wx0 = 1.0f - wx1;
  const float wy1 = iy - static_cast<float>(iy0);
  const float wy0 = 1.0f - wy1;
  const int cx0 = std::min(std::max(ix0, 0), ms.W - 1);
  const int cx1 = std::min(std::max(ix0 + 1, 0), ms.W - 1);
  const int cy0 = std::min(std::max(iy0, 0), ms.H - 1);
  const int cy1 = std::min(std::max(iy0 + 1, 0), ms.H - 1);
  const long HW = static_cast<long>(ms.H) * ms.W;
  const float *pl = ms.data + static_cast<long>(plane) * 6 * HW; // channel 0 = risk r~
  return pl[static_cast<long>(cy0) * ms.W + cx0] * (wx0 * wy0) +
         pl[static_cast<long>(cy0) * ms.W + cx1] * (wx1 * wy0) +
         pl[static_cast<long>(cy1) * ms.W + cx0] * (wx0 * wy1) +
         pl[static_cast<long>(cy1) * ms.W + cx1] * (wx1 * wy1);
}

// The virtual steer limit once the INNER wheel's mechanical lock binds
// (sdf_nav.ackermann_delta_max). `t <= 0` leaves delta_max exactly as passed.
inline float locked_delta_max(float L, float delta_max, float t) {
  if (!(t > 0.0f))
    return delta_max;
  return std::atan(L / (L / std::tan(delta_max) + 0.5f * t));
}

// IPC barrier derivative _ipc_dbdd (sdf_nav.py:292): d clamped to [1e-6,inf);
// zero at/above d_hat.
inline float ipc_dbdd(float d, float d_hat) {
  const float dc = d < 1e-6f ? 1e-6f : d; // clamp_min(1e-6)
  if (!(dc < d_hat))
    return 0.0f; // where(d < d_hat, val, 0)
  // M10: analytic b' (was +（d-dh)+1, an attraction band).
  return -(2.0f * (dc - d_hat) * std::log(dc / d_hat) + (dc - d_hat) * (dc - d_hat) / dc);
}

// The risk governor's cap (risk_speed_cap), the heading given as (cos, sin): v_risk underfoot,
// and for each probe ahead the speed from which braking at a_gov after tau is down to that
// probe's v_risk by the probe before it, since its risk may start just past that one. The risk is
// the worse of `mat`'s (plane `plane`) and the terrain's, read with or without its weights.
inline float risk_cap(const veh_params &v, const material_stack *mat, int plane, float x, float y,
                      float ch, float sh, float motion_sign, float vmax, float a_gov, float tau) {
  const material_stack *ter = (v.terrain && v.terrain->stack) ? v.terrain->stack : nullptr;
  const auto risk_at = [&](float px, float py) {
    float r = mat ? sample_risk(*mat, plane, px, py) : 0.0f;
    if (ter) {
      const float tr = sample_risk(*ter, 0, px, py);
      r = tr > r ? tr : r;
    }
    return r;
  };
  const float vmin = std::min(std::max(v.risk_vmin, 0.0f), vmax);
  const float span = v.risk_onset < 1.0f ? 1.0f - v.risk_onset : 1.0f;
  const auto v_risk_at = [&](float r) {
    const float s = std::min(std::max((r - v.risk_onset) / span, 0.0f), 1.0f);
    return vmax - (vmax - vmin) * s;
  };
  float cap = v_risk_at(risk_at(x, y));
  const float reach = v.risk_lookahead > 0.0f ? v.risk_lookahead : 0.0f;
  const int P = reach > 0.0f ? (v.risk_probes < 1 ? 1 : v.risk_probes) : 0;
  for (int k = 1; k <= P; ++k) {
    const float dk = (static_cast<float>(k) / static_cast<float>(P)) * reach;
    const float db = (static_cast<float>(k - 1) / static_cast<float>(P)) * reach;
    const float vr = v_risk_at(risk_at(x + motion_sign * dk * ch, y + motion_sign * dk * sh));
    const float vk =
        std::sqrt(a_gov * a_gov * tau * tau + vr * vr + 2.0f * a_gov * db) - a_gov * tau;
    cap = std::min(cap, vk);
  }
  return cap;
}

// The terrain rollout_impl drives with: only with a stack and a nonzero weight.
inline const terrain_drive *active_terrain(const veh_params &v) {
  return v.terrain && v.terrain->stack &&
                 (v.terrain->lam_soft != 0.0f || v.terrain->lam_hard != 0.0f)
             ? v.terrain
             : nullptr;
}

// U_nav at agent i's pose for rollout_impl's conservative force (drive_potential, drive.h), the
// heading given as (cos, sin). ls / lh are the material weights the drive applied; the terrain's
// are read as the drive reads them. Write-only for the drive: nothing it steers by reads this.
potential_terms potential_at(const field_stack &f, const int *map_id, int i, float ox, float oy,
                             float ch, float sh, float gx, float gy, float al, float be,
                             const veh_params &v, const material_drive *mat, float ls, float lh) {
  potential_terms u;
  const int plane = map_id ? map_id[i] : 0;
  const float dx = ox - gx, dy = oy - gy;
  u.goal = 0.5f * be * (dx * dx + dy * dy);
  const bool has_fp = v.n_body > 0 && (v.body_offsets != nullptr || v.body_offsets_col != nullptr);
  if (!has_fp) {
    float phi, nx, ny;
    sample_unit(f, plane, ox, oy, phi, nx, ny);
    const float rr_i = v.rr_col ? v.rr_col[i] : v.rr;
    u.barrier = al * detail::ipc_b(phi - rr_i, v.d_hat);
  } else {
    // The footprint's discs along the heading, each with its own barrier (the force sums them).
    const float body_rr_i = v.body_rr_col ? v.body_rr_col[i] : v.body_rr;
    const float alg = v.body_gain == 1.0f ? al : al * v.body_gain;
    for (int b = 0; b < v.n_body; ++b) {
      const float off =
          v.body_offsets_col ? v.body_offsets_col[i * v.n_body + b] : v.body_offsets[b];
      float bphi, bnx, bny;
      sample_unit(f, plane, ox + off * ch, oy + off * sh, bphi, bnx, bny);
      u.barrier += alg * detail::ipc_b(bphi - body_rr_i, v.d_hat);
    }
  }
  const plant_drive *pd = v.plant;
  if (mat && mat->stack) {
    const int mplane = (map_id && mat->stack->M > 1) ? map_id[i] : 0;
    float risk, phi, grx, gry, gpx, gpy;
    detail::material_sample_point(*mat->stack, mplane, ox, oy, risk, phi, grx, gry, gpx, gpy);
    u.soft = ls * risk;
    u.hard = lh * static_cast<float>(mat->stack->S) *
             detail::sdf_barrier_b(phi, mat->k_sharp, mat->d_hat_m);
  }
  if (const terrain_drive *ter = active_terrain(v)) {
    float risk, phi, grx, gry, gpx, gpy;
    detail::material_sample_point(*ter->stack, 0, ox, oy, risk, phi, grx, gry, gpx, gpy);
    float lh_t = ter->lam_hard;
    if (pd && pd->hard_scale)
      lh_t = lh_t * pd->hard_scale[i];
    u.terrain = ter->lam_soft * risk + lh_t * static_cast<float>(ter->stack->S) *
                                           detail::sdf_barrier_b(phi, ter->k_sharp, ter->d_hat_m);
  }
  return u;
}

} // namespace

potential_terms drive_potential(const field_stack &f, float ox, float oy, float th, float gx,
                                float gy, int i, const int *map_id, const veh_params &v, float al,
                                float be, const material_drive *mat, float lam_soft,
                                float lam_hard) {
  return potential_at(f, map_id, i, ox, oy, std::cos(th), std::sin(th), gx, gy, al, be, v, mat,
                      lam_soft, lam_hard);
}

// CVC_USING_CUDA, not CVC_ENABLE_CUDA: the latter is a CMake variable, and the
// PUBLIC compile define the cvc target actually gets is CVC_USING_CUDA
// (src/cvc/CMakeLists.txt). Guarding on the wrong name meant BOTH this TU and
// drive.cu defined the symbol, which links fine on macOS (no CUDA, so drive.cu
// is never compiled) and fails on every platform that has it.
#ifndef CVC_USING_CUDA
// Without a CUDA build there is no device path at all; drive.cu supplies the
// real probe when there is.
bool drive_cuda_available() { return false; }
#endif

// Every per-agent kernel in this file costs a few MICROSECONDS an item: one
// bilinear sample, a 5-64-64-3 MLP, one integrator step. detail::parallel_for
// spawns and joins its pool on every call (~3.5ms on a 20-core box), so at demo
// fan-outs it charged an order of magnitude more to parallelise than to run --
// measured on nav_drive_step, 5 agents: 3.86ms threaded against 0.41ms inline.
// The crossover is around 4k agents, so that is the price of admission here.
constexpr int kDriveMinItemsPerThread = 4096;

// With an injected pool the per-call cost is a wake + barrier (microseconds, no
// std::thread spawn), so parallelising pays off immediately — pass grain 1 and let
// the pool split the fan-out. Without a pool we're back to spawn-per-call, where
// inline wins until ~kDriveMinItemsPerThread items (the table above).
template <class F>
inline void drive_parallel_for(thread_pool *pool, int n, int num_threads, F &&fn) {
  detail::parallel_for(pool, n, num_threads, std::forward<F>(fn),
                       pool ? 1 : kDriveMinItemsPerThread);
}

void sdf_sample(const field_stack &f, const float *on, int n, const int *map_id, float *phi_out,
                float *normal_out, int num_threads, thread_pool *pool) {
  drive_parallel_for(pool, n, num_threads, [&](int i) {
    const int plane = map_id ? map_id[i] : 0;
    float phi, nx, ny;
    sample_unit(f, plane, on[2 * i], on[2 * i + 1], phi, nx, ny);
    phi_out[i] = phi;
    normal_out[2 * i] = nx;
    normal_out[2 * i + 1] = ny;
  });
}

void coef_feats(const field_stack &f, const float *on, const float *goal, int n, const int *map_id,
                float *feat_out, int num_threads, const friction_field *grip, float mu_lookahead,
                int mu_probes, const material_stack *risk, float risk_lookahead, int risk_probes,
                thread_pool *pool, const material_stack *slope, float slope_lookahead,
                int slope_probes, const material_stack *terrain_risk) {
  const bool has_grip = grip != nullptr && grip->data != nullptr;
  const bool has_mat_risk = risk != nullptr && risk->data != nullptr;
  const bool has_ter_risk = terrain_risk != nullptr && terrain_risk->data != nullptr;
  const bool has_risk = has_mat_risk || has_ter_risk;
  const bool has_slope = slope != nullptr && slope->data != nullptr;
  const std::size_t stride =
      5u + (has_grip ? 1u : 0u) + (has_risk ? 1u : 0u) + (has_slope ? 1u : 0u);
  drive_parallel_for(pool, n, num_threads, [&](int i) {
    const int plane = map_id ? map_id[i] : 0;
    float phi, nx, ny;
    sample_unit(f, plane, on[2 * i], on[2 * i + 1], phi, nx, ny);
    const float dx = goal[2 * i] - on[2 * i];
    const float dy = goal[2 * i + 1] - on[2 * i + 1];
    const float gd = std::sqrt(dx * dx + dy * dy);
    const float inv = 1.0f / (gd + 1e-6f);
    const float gdx = dx * inv, gdy = dy * inv;
    float *fo = feat_out + static_cast<std::size_t>(i) * stride;
    fo[0] = phi;
    fo[1] = gd;
    fo[2] = gdx;
    fo[3] = gdy;
    fo[4] = gdx * nx + gdy * ny; // gdir . unit_normal
    if (has_grip) {
      // Worst grip from here to the carrot: min over the probe, inclusive of
      // `on`, clamped so it never reaches past the carrot. An unbounded probe
      // would make every agent in the world permanently believe it is on ice.
      const int gplane = (map_id && grip->M > 1) ? map_id[i] : 0;
      const float reach = gd < mu_lookahead ? gd : mu_lookahead;
      float worst = sample_grip(*grip, gplane, on[2 * i], on[2 * i + 1]);
      const int P = mu_probes < 1 ? 1 : mu_probes;
      for (int k = 1; k <= P; ++k) {
        const float t = (static_cast<float>(k) / static_cast<float>(P)) * reach;
        const float m = sample_grip(*grip, gplane, on[2 * i] + t * gdx, on[2 * i + 1] + t * gdy);
        worst = m < worst ? m : worst;
      }
      fo[5] = worst;
    }
    if (has_risk) {
      // WORST terrain risk from here to the carrot — the mirror of the grip probe but MAX
      // (a risk patch ahead should read as risky, not averaged away); inclusive of `on`,
      // clamped to the carrot. Appended AFTER grip, so its slot is 5 (+1 when grip present).
      // Terrain risk is material risk: each probe point reads the worse of the two.
      const int rplane = (has_mat_risk && map_id && risk->M > 1) ? map_id[i] : 0;
      const auto risk_at = [&](float x, float y) {
        float r = has_mat_risk ? sample_risk(*risk, rplane, x, y) : 0.0f;
        if (has_ter_risk) {
          const float tr = sample_risk(*terrain_risk, 0, x, y);
          r = tr > r ? tr : r;
        }
        return r;
      };
      const float reach = gd < risk_lookahead ? gd : risk_lookahead;
      float worst = risk_at(on[2 * i], on[2 * i + 1]);
      const int P = risk_probes < 1 ? 1 : risk_probes;
      for (int k = 1; k <= P; ++k) {
        const float t = (static_cast<float>(k) / static_cast<float>(P)) * reach;
        const float m = risk_at(on[2 * i] + t * gdx, on[2 * i + 1] + t * gdy);
        worst = m > worst ? m : worst;
      }
      fo[has_grip ? 6 : 5] = worst;
    }
    if (has_slope) {
      // The WORST grade cost from here to the carrot (P5 H3), the risk probe on the terrain's
      // plane. Appended after grip and risk.
      const float reach = gd < slope_lookahead ? gd : slope_lookahead;
      float worst = sample_risk(*slope, 0, on[2 * i], on[2 * i + 1]);
      const int P = slope_probes < 1 ? 1 : slope_probes;
      for (int k = 1; k <= P; ++k) {
        const float t = (static_cast<float>(k) / static_cast<float>(P)) * reach;
        const float m = sample_risk(*slope, 0, on[2 * i] + t * gdx, on[2 * i + 1] + t * gdy);
        worst = m > worst ? m : worst;
      }
      fo[5 + (has_grip ? 1 : 0) + (has_risk ? 1 : 0)] = worst;
    }
  });
}

namespace {

// The part of the segment (a0, c0)-(a1, c1), along and across a lane, within |c| <= w: its range
// of a, [lo, hi]. False: none of it.
inline bool clip_to_lane(float a0, float c0, float a1, float c1, float w, float &lo, float &hi) {
  float t0 = 0.0f, t1 = 1.0f;
  const float dc = c1 - c0;
  if (std::fabs(dc) < 1e-12f) {
    if (std::fabs(c0) > w)
      return false;
  } else {
    float ta = (-w - c0) / dc, tb = (w - c0) / dc;
    if (ta > tb)
      std::swap(ta, tb);
    t0 = std::max(t0, ta);
    t1 = std::min(t1, tb);
    if (t0 > t1)
      return false;
  }
  const float e0 = a0 + t0 * (a1 - a0), e1 = a0 + t1 * (a1 - a0);
  lo = std::min(e0, e1);
  hi = std::max(e0, e1);
  return true;
}

// The fleet's other vehicles in agent i's lane (plant_drive::peers), the vehicle at (x, y) facing
// (ch, sh): the nearest outline ahead of its nose and behind its tail, how far from its own, and
// that one's speed along its heading. Within `reach` of its outline; -1: none.
struct lane_view {
  float gap_ahead = 3.0e38f, gap_astern = 3.0e38f;
  int ahead = -1, astern = -1;
  float ahead_along = 0.0f, astern_along = 0.0f;
};

lane_view lane_of(const plant_drive &pd, int i, float x, float y, float ch, float sh, float reach) {
  lane_view out;
  const float front = pd.outline[3 * i], rear = pd.outline[3 * i + 1], hw = pd.outline[3 * i + 2];
  // Its lane: as wide as it is and a quarter of its half width more each side, for an outline
  // wholly ahead of (behind) it. One alongside counts only where it overlaps the middle 0.8 of its
  // width ahead of its nose (behind its tail): two scraping past each other do not hold each other.
  const float w_lane = 1.25f * hw, w_core = 0.8f * hw;
  const float nose_from = front - 0.25f * hw, tail_from = -rear + 0.25f * hw;
  for (int j = 0; j < pd.n_peers; ++j) {
    if (j == i)
      continue;
    const float *pj = pd.peers + 4 * j, *oj = pd.outline + 3 * j;
    const float dx = pj[0] - x, dy = pj[1] - y;
    const float far = reach + front + rear + oj[0] + oj[1] + oj[2];
    if (dx * dx + dy * dy > far * far)
      continue;
    const float cj = std::cos(pj[2]), sj = std::sin(pj[2]);
    // Its corners (front left, front right, rear right, rear left), along and across this lane.
    const float us[4] = {oj[0], oj[0], -oj[1], -oj[1]}, ws[4] = {oj[2], -oj[2], -oj[2], oj[2]};
    float ca[4], cc[4];
    for (int k = 0; k < 4; ++k) {
      const float px = dx + us[k] * cj - ws[k] * sj, py = dy + us[k] * sj + ws[k] * cj;
      ca[k] = px * ch + py * sh;
      cc[k] = -px * sh + py * ch;
    }
    float lo_l = 3.0e38f, hi_l = -3.0e38f, lo_c = 3.0e38f, hi_c = -3.0e38f;
    bool in_l = false, in_c = false;
    for (int k = 0; k < 4; ++k) {
      const int k1 = (k + 1) % 4;
      float lo, hi;
      if (clip_to_lane(ca[k], cc[k], ca[k1], cc[k1], w_lane, lo, hi)) {
        lo_l = std::min(lo_l, lo);
        hi_l = std::max(hi_l, hi);
        in_l = true;
      }
      if (clip_to_lane(ca[k], cc[k], ca[k1], cc[k1], w_core, lo, hi)) {
        lo_c = std::min(lo_c, lo);
        hi_c = std::max(hi_c, hi);
        in_c = true;
      }
    }
    if (!in_l)
      continue;
    float ahead = 3.0e38f, astern = 3.0e38f;
    if (lo_l > nose_from)
      ahead = lo_l - front;
    if (in_c && hi_c > nose_from)
      ahead = std::min(ahead, std::max(lo_c, nose_from) - front);
    if (hi_l < tail_from)
      astern = -rear - hi_l;
    if (in_c && lo_c < tail_from)
      astern = std::min(astern, -rear - std::min(hi_c, tail_from));
    const float along = pj[3] * (cj * ch + sj * sh);
    if (ahead < out.gap_ahead) {
      out.gap_ahead = std::max(ahead, 0.0f);
      out.ahead = j;
      out.ahead_along = along;
    }
    if (astern < out.gap_astern) {
      out.gap_astern = std::max(astern, 0.0f);
      out.astern = j;
      out.astern_along = along;
    }
  }
  return out;
}

// The rollout body, shared by the plain and material entry points. `mat` is
// nullptr for the plain path — the guarded material blocks then never execute
// and the float op sequence is EXACTLY the pre-material code (byte-identical;
// asserted by NavMaterial.NullMaterialIsByteIdentical). With material, the
// force joins the F-sum AND the steering bias — see material.h for why both.
void rollout_impl(const field_stack &f, float *o, float *th, float *sp, const float *goal,
                  const float *al, const float *be, const float *ga, int n, const int *map_id,
                  const veh_params &v, const material_drive *mat, const ext_force *ext,
                  float *minclr_out, int num_threads, thread_pool *pool = nullptr,
                  drive_telemetry *tel = nullptr) {
  // The plant arm (veh_params::plant) evaluates the controller once and holds its command
  // through the tick; the kinematic arm takes nsub substeps of dt / nsub, as it always has.
  const plant_drive *pd = v.plant;
  const int nsub = pd ? 1 : v.nsub;
  const float hdt = pd ? v.dt : v.dt / static_cast<float>(v.nsub);
  const float rr = v.rr, d_hat = v.d_hat;
  // vmax / a_max / L (and the L-derived dmax / tan_dmax / v_creep_cap and the vmax-derived
  // sp_min) are computed PER AGENT inside the lambda below so a heterogeneous fleet can
  // carry different kinematics; a null column reproduces v.vmax / v.a_max / v.L, so the
  // homogeneous path stays bit-identical (t == 0 => delta_max unchanged, same as before).
  const float a_lat_max = v.a_lat_max, k_steer = v.k_steer;
  const bool has_fp = v.n_body > 0 && (v.body_offsets != nullptr || v.body_offsets_col != nullptr);
  const bool has_grip = v.grip != nullptr && v.grip->data != nullptr;

  drive_parallel_for(pool, n, num_threads, [&](int i) {
    const int plane = map_id ? map_id[i] : 0;
    float ox = o[2 * i], oy = o[2 * i + 1];
    float thi = th[i], spi = sp[i];
    const float gx = goal[2 * i], gy = goal[2 * i + 1];
    const float ali = al[i], bei = be[i];
    float gai = ga[i];
    if (pd && pd->gamma_scale)
      gai = gai * pd->gamma_scale[i]; // H4: slower near tire saturation
    // Per-agent footprint override (heterogeneous fleet); null column => the scalar,
    // so the homogeneous path is byte-identical.
    const float rr_i = v.rr_col ? v.rr_col[i] : rr;
    const float body_rr_i = v.body_rr_col ? v.body_rr_col[i] : v.body_rr;
    // Per-agent kinematics: these SHADOW the vmax/a_max/L names the loop body uses, so a
    // null column gives the scalar with byte-identical float ops (incl. the L-derived
    // dmax/tan_dmax/v_creep_cap and the vmax-derived sp_min).
    const float vmax = v.vmax_col ? v.vmax_col[i] : v.vmax;
    const float a_max = v.a_max_col ? v.a_max_col[i] : v.a_max;
    const float L = v.L_col ? v.L_col[i] : v.L;
    // A plant's own cornering limit; without one, the shared a_lat_max (the same float).
    const float a_lat_i = (pd && pd->a_lat && pd->a_lat[i] > 0.0f) ? pd->a_lat[i] : a_lat_max;
    float dmax = locked_delta_max(L, v.delta_max, v.track_width);
    if (pd && pd->max_steer > 0.0f && pd->max_steer < dmax)
      dmax = pd->max_steer; // the plant's steering lock
    const float tan_dmax = std::tan(dmax);
    // The plant arm's steering command stays within the actuator's reach this tick.
    const bool rate_limited = pd && pd->steer_rate && pd->steer_now && pd->steer_rate[i] > 0.0f;
    const auto within_reach = [&](float d) {
      const float reach = pd->steer_rate[i] * v.dt, now = pd->steer_now[i];
      return std::min(std::max(d, now - reach), now + reach);
    };
    const float sp_min = v.allow_reverse ? -0.25f * vmax : 0.0f;
    const float v_creep_cap = 0.5f * std::sqrt(a_lat_i * L / tan_dmax);
    float minclr = 9.9f;
    // Telemetry temporaries — write-only, never read by the drive math, so a null `tel` path is
    // byte-identical. They hold the LAST substep's value at loop exit (mu/mrisk/ext default to the
    // no-field case; steer/curv/clear are overwritten every substep).
    float tel_mu = 1.0f, tel_mrisk = 0.0f, tel_lam = 0.0f, tel_lam_hard = 0.0f, tel_ext_x = 0.0f,
          tel_ext_y = 0.0f;
    float tel_steer = 0.0f, tel_curv = 0.0f, tel_vrisk = 0.0f;
    potential_terms tel_u;
    // The risk governor (risk_cap): the material stack's risk on the agent's plane.
    const material_stack *mat_risk = mat ? mat->stack : nullptr;
    const bool risk_on = v.risk_governor && (mat_risk || (v.terrain && v.terrain->stack));
    const int rplane = (mat_risk && map_id && mat_risk->M > 1) ? map_id[i] : 0;
    // Its stop point (veh_params::stop_at), when it has one.
    const bool stops =
        v.stop_at && std::isfinite(v.stop_at[2 * i]) && std::isfinite(v.stop_at[2 * i + 1]);
    float tel_fx = 0.0f, tel_fy = 0.0f;

    for (int s = 0; s < nsub; ++s) {
      // Hoisted above the sample because the footprint places its discs along
      // the heading. A value-identical move: cos/sin of the same thi.
      const float ch = std::cos(thi), sh = std::sin(thi);
      float nx, ny, d, gov_rr;
      float Fbar_x, Fbar_y, Frep_x = 0.0f, Frep_y = 0.0f;
      // The tail's disc's clearance and its wall's normal (the plant arm's room to back up).
      float d_tail = 3.0e38f, nx_tail = 0.0f, ny_tail = 0.0f;
      if (!has_fp) {
        float phi;
        sample_unit(f, plane, ox, oy, phi, nx, ny);
        d = phi - rr_i;
        d_tail = d;
        nx_tail = nx;
        ny_tail = ny;
        const float ipc = ipc_dbdd(d, d_hat);
        Fbar_x = -(ali * ipc) * nx;
        Fbar_y = -(ali * ipc) * ny;
        const float ipc_rep = ipc < 0.0f ? ipc : 0.0f; // clamp(max=0)
        Frep_x = -(ali * ipc_rep) * nx;
        Frep_y = -(ali * ipc_rep) * ny;
        gov_rr = rr_i;
      } else {
        // Multi-disc footprint. Clearance is the MIN over discs (and the
        // governor then steers by THAT disc's normal — "am I driving into the
        // nearest wall" is a question about the binding disc); the barrier
        // force is their SUM, so the nose is pushed off a wall the rear axle
        // cannot see. Ties take the first disc, matching torch's argmin.
        d = 3.0e38f;
        nx = 0.0f;
        ny = 0.0f;
        Fbar_x = 0.0f;
        Fbar_y = 0.0f;
        for (int b = 0; b < v.n_body; ++b) {
          const float off =
              v.body_offsets_col ? v.body_offsets_col[i * v.n_body + b] : v.body_offsets[b];
          float bphi, bnx, bny;
          sample_unit(f, plane, ox + off * ch, oy + off * sh, bphi, bnx, bny);
          const float bd = bphi - body_rr_i;
          if (b == 0) { // a plant's discs run from its tail to its nose
            d_tail = bd;
            nx_tail = bnx;
            ny_tail = bny;
          }
          const float bipc = ipc_dbdd(bd, d_hat);
          const float alg = v.body_gain == 1.0f ? ali : ali * v.body_gain;
          Fbar_x += -(alg * bipc) * bnx;
          Fbar_y += -(alg * bipc) * bny;
          const float brep = bipc < 0.0f ? bipc : 0.0f;
          Frep_x += -(alg * brep) * bnx;
          Frep_y += -(alg * brep) * bny;
          if (bd < d) {
            d = bd;
            nx = bnx;
            ny = bny;
          }
        }
        gov_rr = body_rr_i;
      }
      minclr = std::min(minclr, d);

      // Friction-limited actuator envelope. BOTH limits are grip-limited, so
      // both scale with mu together — that coupling is what makes ice read as
      // ice. No grip => the constants pass through untouched, not `* 1.0f`.
      float a_max_e = a_max, a_lat_e = a_lat_i, creep_cap = v_creep_cap;
      if (has_grip) {
        const int gplane = (map_id && v.grip->M > 1) ? map_id[i] : 0;
        const float mu = sample_grip(*v.grip, gplane, ox, oy);
        a_max_e = a_max * mu;
        a_lat_e = a_lat_i * mu;
        creep_cap = 0.5f * std::sqrt(a_lat_e * (L / tan_dmax));
        tel_mu = mu;
      }
      // Gravity along the path (P5 H2). `a_stop_g` is the deceleration the governor plans with.
      // Moving downhill, gravity takes some of it away; moving uphill it would add some, but the
      // command never brakes harder than a_max (and the kinematic bicycle has no gravity at
      // all), so the plan does not count on it. The corner cap loses gravity's pull across the
      // slope. Without a slope field nothing here runs.
      float a_stop_g = a_max_e;
      float g_along = 0.0f; // gravity along the direction of travel (+ helps braking)
      if (v.slope) {
        const float gxs = sample_grip(*v.slope, 0, ox, oy), gys = sample_grip(*v.slope, 1, ox, oy);
        const float inv = 1.0f / std::sqrt(1.0f + gxs * gxs + gys * gys);
        const float along = (gxs * ch + gys * sh) * inv;   // sin of the grade along the heading
        const float across = (-gxs * sh + gys * ch) * inv; // sin of the cross slope
        const float dir = spi >= 0.0f ? 1.0f : -1.0f;
        g_along = dir * v.gravity * along;
        a_stop_g = std::max(std::min(a_max_e, a_max_e + g_along), 0.1f * a_max_e);
        a_lat_e = std::max(a_lat_e - v.gravity * std::fabs(across), 0.1f * a_lat_e);
        creep_cap = 0.5f * std::sqrt(a_lat_e * (L / tan_dmax));
      }
      const float Fgoal_x = -bei * (ox - gx);
      const float Fgoal_y = -bei * (oy - gy);
      float Fx = Fbar_x + Fgoal_x;
      float Fy = Fbar_y + Fgoal_y;

      // Material forces (torch reference: sdf_nav._material_force). Sampled at
      // the current pose AFTER the geometry sample, matching the Python order.
      float Fmat_x = 0.0f, Fmat_y = 0.0f;
      if (mat) {
        const int mplane = (map_id && mat->stack->M > 1) ? map_id[i] : 0;
        float mrisk, mphi, mgrx, mgry, mgpx, mgpy;
        detail::material_sample_point(*mat->stack, mplane, ox, oy, mrisk, mphi, mgrx, mgry, mgpx,
                                      mgpy);
        tel_mrisk = mrisk;
        // db = -sigmoid(k * (d_hat_m - phi_m)); F_hard = ((-lam)*db)*grad.
        const float db = -(1.0f / (1.0f + std::exp(-(mat->k_sharp * (mat->d_hat_m - mphi)))));
        const float ls = mat->lam_soft[i];
        float lh = mat->lam_hard[i];
        if (pd && pd->hard_scale)
          lh = lh * pd->hard_scale[i]; // H4: further from hazards near tipping
        tel_lam = ls;
        tel_lam_hard = lh;
        const float fsx = -ls * mgrx;
        const float fsy = -ls * mgry;
        const float fhx = (-lh * db) * mgpx;
        const float fhy = (-lh * db) * mgpy;
        Fmat_x = fsx + fhx;
        Fmat_y = fsy + fhy;
        Fx = Fx + Fmat_x;
        Fy = Fy + Fmat_y;
      }

      // Terrain (P5 H1): the grade cost's soft force and the infeasible slope's barrier, the
      // material force's form on the terrain's own plane.
      float Fter_x = 0.0f, Fter_y = 0.0f;
      const terrain_drive *ter = active_terrain(v);
      if (ter) {
        float trisk, tphi, tgrx, tgry, tgpx, tgpy;
        detail::material_sample_point(*ter->stack, 0, ox, oy, trisk, tphi, tgrx, tgry, tgpx, tgpy);
        const float db = -(1.0f / (1.0f + std::exp(-(ter->k_sharp * (ter->d_hat_m - tphi)))));
        float lh = ter->lam_hard;
        if (pd && pd->hard_scale)
          lh = lh * pd->hard_scale[i];
        Fter_x = -ter->lam_soft * tgrx + (-lh * db) * tgpx;
        Fter_y = -ter->lam_soft * tgry + (-lh * db) * tgpy;
        // Terrain risk is material risk: the telemetry reports the worse of the two, and with no
        // material stack the terrain's risk and the weights the drive applied to it.
        if (mat) {
          tel_mrisk = trisk > tel_mrisk ? trisk : tel_mrisk;
        } else {
          tel_mrisk = trisk;
          tel_lam = ter->lam_soft;
          tel_lam_hard = lh;
        }
        Fx = Fx + Fter_x;
        Fy = Fy + Fter_y;
      }
      // U_nav and the conservative force at the tick's start pose (telemetry only).
      if (tel && s == 0) {
        tel_u = potential_at(f, map_id, i, ox, oy, ch, sh, gx, gy, ali, bei, v, mat, tel_lam,
                             tel_lam_hard);
        tel_fx = Fx;
        tel_fy = Fy;
      }

      // Generic external force (e.g. a downstream layer's own force). Sampled at the
      // current pose AFTER geometry + material, and summed into the same F — the
      // physics-agnostic port; see ext_force in drive.h. A null ext leaves Fx/Fy
      // untouched, so the plain and _material paths stay byte-identical.
      float Fext_x = 0.0f, Fext_y = 0.0f;
      if (ext && ext->sample) {
        const int eplane = map_id ? map_id[i] : 0;
        ext->sample(ext->user, i, eplane, ox, oy, &Fext_x, &Fext_y);
        Fx = Fx + Fext_x;
        Fy = Fy + Fext_y;
        tel_ext_x = Fext_x;
        tel_ext_y = Fext_y;
      }

      // head = (ch, sh); left = (-sh, ch)   [ch/sh hoisted above the sample]
      float a_long = (Fx * ch + Fy * sh) - gai * spi;
      a_long = std::min(std::max(a_long, -a_max_e), a_max_e);

      const float tgx = gx - ox, tgy = gy - oy;
      float L_d = std::sqrt(tgx * tgx + tgy * tgy);
      if (L_d < 1e-6f)
        L_d = 1e-6f;
      const float ang = std::atan2(tgy, tgx) - thi;
      const float sin_a = std::sin(ang);
      const float cos_a = std::cos(ang);
      const bool behind = cos_a < 0.0f;
      const float turn_sign = sin_a >= 0.0f ? 1.0f : -1.0f;
      float L_d_eff = 1.2f * spi + 4.0f * L;
      if (L_d_eff < 4.0f * L)
        L_d_eff = 4.0f * L;
      L_d_eff = std::min(L_d, L_d_eff);
      float delta = behind ? turn_sign * dmax : std::atan2(2.0f * L * sin_a, L_d_eff);

      // steering barrier bias: repulsive-only part of the IPC derivative,
      // computed with the sample above (summed per disc in the footprint path).
      // The external force also enters the steer bias (like material) when
      // ext->steer; with ext null the sx/sy below are EXACTLY the pre-ext values
      // (no `+ 0.0f` is introduced), so the plain and _material steer terms are
      // byte-identical.
      if (mat || (ext && ext->sample) || ter) {
        // ((F_rep + F_mat [+ F_ext] [+ F_terrain]) . left) — these forces steer, not only brake.
        float sx = Frep_x + Fmat_x; // Fmat_* == 0 when !mat
        float sy = Frep_y + Fmat_y;
        if (ext && ext->sample && ext->steer) {
          sx += Fext_x;
          sy += Fext_y;
        }
        if (ter) {
          sx += Fter_x;
          sy += Fter_y;
        }
        delta = delta + k_steer * std::tanh(sx * (-sh) + sy * ch);
      } else {
        delta = delta + k_steer * std::tanh(Frep_x * (-sh) + Frep_y * ch); // F_rep . left
      }
      delta = std::min(std::max(delta, -dmax), dmax);
      const float delta_want = delta; // before the actuator's reach (a tight turn's)
      if (rate_limited)
        delta = within_reach(delta);

      float kappa = std::fabs(std::tan(delta)) / L;
      const float kfloor = tan_dmax / (L * 400.0f);
      if (kappa < kfloor)
        kappa = kfloor;
      const float v_corner = std::sqrt(a_lat_e / kappa);

      float ds = d - 0.5f * gov_rr;
      if (ds < 0.0f)
        ds = 0.0f;
      // The +1e-24f mirrors the torch reference, which needs it because
      // sqrt'(0) x clamp'(0) = 0 x inf = NaN poisons its backward pass. There is
      // no autograd here, but matching keeps the residual at zero rather than
      // ~1e-12 at the stop margin; the legacy branch keeps its exact form.
      float v_stop = (has_fp || has_grip) ? std::sqrt(2.0f * a_max_e * ds + 1e-24f)
                                          : std::sqrt(2.0f * a_max * ds);
      if (v.slope)
        v_stop = std::sqrt(2.0f * a_stop_g * ds + 1e-24f); // H2: gravity's help or hindrance
      // The plant arm's stopping: the latency and the braking it plans with (below).
      float tau_p = 0.0f, ab_p = 0.0f;
      if (pd) {
        // The plant arm: the speed from which the vehicle, covering |v| latency before it
        // responds and then braking at a_brake, stops within ds: v tau + v^2 / 2a = ds.
        tau_p = pd->latency ? pd->latency[i] : 0.0f;
        ab_p = (pd->a_brake && pd->a_brake[i] > 0.0f) ? std::min(pd->a_brake[i], a_max_e) : a_max_e;
        if (v.slope) // H2, as above
          ab_p = std::max(
              std::min(ab_p,
                       (pd->a_brake && pd->a_brake[i] > 0.0f ? pd->a_brake[i] : a_max_e) + g_along),
              0.1f * ab_p);
        v_stop = std::sqrt(ab_p * ab_p * tau_p * tau_p + 2.0f * ab_p * ds + 1e-24f) - ab_p * tau_p;
      }
      // With tight turns the plant arm takes the wall ahead whatever way its measured speed points:
      // v_lim caps only the forward speed, and a vehicle at rest reads a few mm/s either way on its
      // springs, so by the sign a stop at a wall read as backing away from it, and the next tick's
      // command was full ahead into it.
      const bool turns = pd && pd->backing;
      const float motion_sign = (turns || spi >= 0.0f) ? 1.0f : -1.0f;
      float approach = -(nx * ch + ny * sh) * motion_sign;
      approach = std::min(std::max(approach, 0.0f), 1.0f);
      const float v_stop_dir = approach > 0.05f ? v_stop / std::max(approach, 0.05f) : vmax;
      float v_lim = std::min(vmax, std::min(v_corner, v_stop_dir));
      if (risk_on) {
        // The risk governor (veh_params::risk_governor): v_risk underfoot, and for each probe
        // ahead the speed from which the governor's braking (with the plant's latency) is down to
        // that probe's v_risk by the probe before it, since its risk may start just past that one.
        float a_gov = v.slope ? a_stop_g : a_max_e, tau = 0.0f;
        if (pd) {
          tau = pd->latency ? pd->latency[i] : 0.0f;
          a_gov = (pd->a_brake && pd->a_brake[i] > 0.0f) ? std::min(pd->a_brake[i], a_gov) : a_gov;
        }
        const float cap =
            risk_cap(v, mat_risk, rplane, ox, oy, ch, sh, motion_sign, vmax, a_gov, tau);
        tel_vrisk = cap;
        v_lim = std::min(v_lim, cap);
      }
      // The stop point (veh_params::stop_at): the speed toward it from which the vehicle stops
      // there, braking as v_stop plans to (on the plant arm with the latency and a_brake), over
      // the component of the motion that closes on it.
      float v_arrive_dir = vmax;
      if (stops) {
        const float sx = v.stop_at[2 * i] - ox, sy = v.stop_at[2 * i + 1] - oy;
        const float dsg = std::sqrt(sx * sx + sy * sy);
        const float v_arrive =
            pd ? std::sqrt(ab_p * ab_p * tau_p * tau_p + 2.0f * ab_p * dsg + 1e-24f) - ab_p * tau_p
               : std::sqrt(2.0f * a_stop_g * dsg + 1e-24f);
        float closing = dsg > 1e-6f ? (sx * ch + sy * sh) / dsg * motion_sign : 1.0f;
        closing = std::min(std::max(closing, 0.0f), 1.0f);
        v_arrive_dir = closing > 0.05f ? v_arrive / std::max(closing, 0.05f) : vmax;
        v_lim = std::min(v_lim, v_arrive_dir);
      }
      // The fleet's other vehicles (plant_drive::peers): the speed from which it stops a third of
      // its wheelbase short of the one in its lane ahead (v_veh) and behind (v_veh_back), braking
      // as v_stop plans to.
      const bool traffic = pd && pd->peers && pd->outline && i < pd->n_peers;
      const float v_lim_free = v_lim; // the walls', its corner's, its stop point's
      float v_veh = vmax, v_veh_back = vmax;
      lane_view lane;
      const float veh_gap = L / 3.0f;
      const auto stop_within = [&](float g) {
        g = std::max(g, 0.0f);
        return std::sqrt(ab_p * ab_p * tau_p * tau_p + 2.0f * ab_p * g + 1e-24f) - ab_p * tau_p;
      };
      if (traffic) {
        const float ab_t = std::max(ab_p, 1e-6f);
        const float reach = vmax * tau_p + vmax * vmax / (2.0f * ab_t) + 4.0f * veh_gap;
        lane = lane_of(*pd, i, ox, oy, ch, sh, reach);
        // One driving on ahead of it stops further on (as it would); one coming at it stops too,
        // so each has half the gap.
        const auto room = [&](float gap, float away) {
          float g = gap - veh_gap;
          if (away > 0.0f)
            g += away * away / (2.0f * ab_t);
          else if (away < -0.01f)
            g *= 0.5f;
          return g;
        };
        if (lane.ahead >= 0)
          v_veh = std::min(vmax, stop_within(room(lane.gap_ahead, lane.ahead_along)));
        if (lane.astern >= 0) // behind it, driving its way is coming at it
          v_veh_back = std::min(vmax, stop_within(room(lane.gap_astern, -lane.astern_along)));
        v_lim = std::min(v_lim, v_veh);
      }

      const bool hard_steer = std::fabs(delta) >= 0.7f * dmax;
      const bool can_move = d > 0.25f * gov_rr;
      float v_floor = (hard_steer && can_move) ? 0.08f : 0.0f;
      if (pd)
        v_floor = std::min(v_floor, v_stop_dir); // the plant arm creeps only as fast as it can stop
      if (stops)
        v_floor = std::min(v_floor, v_arrive_dir); // nor past its stop point
      if (traffic)
        v_floor = std::min(v_floor, v_veh); // nor into another vehicle
      v_lim = std::max(v_lim, v_floor);

      const float v_creep = std::min(0.5f * v_corner, creep_cap);
      if (behind) {
        float fbh = Fbar_x * ch + Fbar_y * sh; // (F_bar . head), clamp(max=0)
        if (fbh > 0.0f)
          fbh = 0.0f;
        a_long = (v_creep - spi) / hdt + fbh;
      }
      const bool stuck_turning = hard_steer && can_move && std::fabs(spi) < 0.06f;
      if (stuck_turning)
        a_long = std::max(a_long, (0.08f - spi) / hdt);
      if (v.allow_reverse) {
        const float head_on = std::min(std::max(-(nx * ch + ny * sh), 0.0f), 1.0f);
        const bool nose_blocked = behind && (head_on > 0.6f) && (d < 0.5f * gov_rr + 0.02f);
        if (nose_blocked) {
          a_long = (-0.10f - spi) / hdt;
          delta = -delta;
          if (turns)
            pd->backing[i] = 0;
        } else if (turns) {
          // The plant arm's tight turn (plant_drive::backing), a three-point turn. The kinematic
          // arm creeps into the wall's margin to turn (v_floor), which a vehicle with mass and a
          // turning circle cannot: it stood at the wall. Held as state, not decided afresh each
          // tick, so the jitter of a vehicle at rest, and the steer slewing over, do not flip it
          // between ahead and astern (each flip an automatic gearbox's shift, with no drive).
          // How fast it may back up: as fast as it stops short of the wall nearest its tail,
          // over the part of backing that closes on it (none when that wall is ahead of it).
          const float ds_tail = std::max(d_tail - 0.5f * gov_rr, 0.0f);
          const float closing_tail =
              std::min(std::max(nx_tail * ch + ny_tail * sh, 0.0f), 1.0f); // backing: -heading
          const float v_tail =
              std::sqrt(ab_p * ab_p * tau_p * tau_p + 2.0f * ab_p * ds_tail + 1e-24f) -
              ab_p * tau_p;
          float back = std::min(0.10f, closing_tail > 0.05f ? v_tail / closing_tail : 0.10f);
          if (traffic)
            back = std::min(back, v_veh_back); // nor into a vehicle behind it
          std::uint8_t &bk = pd->backing[i];
          if (bk) {
            if (ds >= L || std::fabs(delta_want) < 0.5f * dmax || back <= 0.01f || head_on <= 0.0f)
              bk = 0; // room enough ahead, turned enough, no room behind, or no wall ahead
          } else if (std::fabs(delta_want) >= 0.7f * dmax && head_on > 0.05f &&
                     v_stop_dir < 0.08f && spi < 0.02f && back > 0.01f) {
            bk = 1;
          }
          if (bk) {
            a_long = (-back - spi) / hdt;
            delta = -delta_want;
          }
        }
      }
      if (traffic && pd->give_way && v.allow_reverse) {
        // Giving way (plant_drive::give_way): backing off from the vehicle it is stuck at, and
        // passing it. Held as state, as the tight turn is: a vehicle at rest reads a few mm/s
        // either way on its springs, and each flip between ahead and astern costs a shift.
        give_way_state &gw = pd->give_way[i];
        if (gw.other >= pd->n_peers || gw.other == i)
          gw = give_way_state{}; // the agents changed under it
        const float *pk = gw.other >= 0 ? pd->peers + 4 * gw.other : nullptr;
        const float *ok = gw.other >= 0 ? pd->outline + 3 * gw.other : nullptr;
        // The middle of vehicle k (its outline's), from its rear axle along its heading.
        const auto middle = [&](const float *p, const float *o, float &mx, float &my) {
          const float off = 0.5f * (o[0] - o[1]);
          mx = p[0] + off * std::cos(p[2]);
          my = p[1] + off * std::sin(p[2]);
        };
        // How fast it may back up: as the tight turn may, short of the wall nearest its tail, and
        // short of the vehicle behind it.
        const float ds_tail = std::max(d_tail - 0.5f * gov_rr, 0.0f);
        const float closing_tail = std::min(std::max(nx_tail * ch + ny_tail * sh, 0.0f), 1.0f);
        const float v_tail = stop_within(ds_tail);
        const float back = std::min(
            std::min(0.10f, closing_tail > 0.05f ? v_tail / closing_tail : 0.10f), v_veh_back);
        const bool slow = std::fabs(spi) < 0.02f;
        const float hw = pd->outline[3 * i + 2];
        if (gw.phase == 0) {
          // Held at rest by one at rest in its lane, close, with nothing else holding it.
          const int j = lane.ahead;
          bool held = j >= 0 && slow && lane.gap_ahead < 2.0f * veh_gap && v_veh < 0.02f &&
                      v_lim_free > 0.04f && std::fabs(pd->peers[4 * j + 3]) < 0.03f;
          if (held && stops) { // not one at rest on its goal: a crowd at a rally point waits
            float mx, my;
            middle(pd->peers + 4 * j, pd->outline + 3 * j, mx, my);
            const float len_j = pd->outline[3 * j] + pd->outline[3 * j + 1];
            const float to_goal = std::hypot(v.stop_at[2 * i] - mx, v.stop_at[2 * i + 1] - my);
            held = to_goal >= len_j + 2.0f * veh_gap;
          }
          if (!held) {
            gw.other = -1;
            gw.t = 0.0f;
          } else {
            if (gw.other != j) {
              gw.other = j;
              gw.t = 0.0f;
            }
            gw.t += hdt;
            if (gw.t >= 1.0f) {
              // Its side: its right, as two meeting head on both swing right; else away from the
              // side the other is on, or the way it is turning. The other side where the point it
              // passes by is in a wall; neither, it waits on.
              const float *pj = pd->peers + 4 * j, *oj = pd->outline + 3 * j;
              float mx, my;
              middle(pj, oj, mx, my);
              const float rel = pj[2] - thi, cr = std::cos(rel);
              const float across = -(mx - ox) * sh + (my - oy) * ch;
              int side = -1;
              if (cr > -0.5f) {
                if (across < -0.1f * hw)
                  side = 1;
                else if (across <= 0.1f * hw && delta_want > 0.0f)
                  side = 1;
              }
              // Beside it: its half extent across this lane and this one's lane.
              const float ext = 0.5f * (oj[0] + oj[1]) * std::fabs(std::sin(rel)) +
                                oj[2] * std::fabs(cr) + 1.25f * hw;
              const auto clear = [&](int sd) {
                const float sf = static_cast<float>(sd);
                float phi, gnx, gny;
                sample_unit(f, plane, mx - sf * ext * sh, my + sf * ext * ch, phi, gnx, gny);
                return phi > 1.25f * hw;
              };
              if (!clear(side))
                side = clear(-side) ? -side : 0;
              gw.t = 0.0f;
              if (side != 0) {
                gw.side = static_cast<std::int8_t>(side);
                gw.phase = back > 0.01f ? 1 : 2; // no room behind: straight to passing
                if (turns)
                  pd->backing[i] = 0;
              }
            }
          }
        } else if (gw.phase == 1) {
          // Backing off, wheels the other way, until that one is a wheelbase and the gap ahead
          // or out of its lane, there is no room behind, or for 4 s.
          gw.t += hdt;
          const bool clear_ahead = lane.ahead != gw.other || lane.gap_ahead >= L + veh_gap;
          if (!pk) {
            gw = give_way_state{};
          } else if (clear_ahead || back <= 0.01f || gw.t >= 4.0f) {
            gw.phase = 2;
            gw.t = 0.0f;
          }
        } else {
          // Passing it, until its middle is behind its rear axle, for 8 s, until that one drives
          // away, or until it is held at rest again (past the shift into gear).
          gw.t += hdt;
          bool done = !pk || gw.t >= 8.0f;
          if (!done) {
            float mx, my;
            middle(pk, ok, mx, my);
            const float along_k = pk[3] * (std::cos(pk[2]) * ch + std::sin(pk[2]) * sh);
            done = (mx - ox) * ch + (my - oy) * sh < 0.0f || along_k > 0.05f ||
                   (gw.t > 2.0f && slow && std::min(v_lim_free, v_veh) < 0.02f);
          }
          if (done)
            gw = give_way_state{};
        }
        if (gw.phase == 1) {
          a_long = (-back - spi) / hdt;
          delta = -static_cast<float>(gw.side) * dmax;
          if (turns)
            pd->backing[i] = 0;
        } else if (gw.phase == 2) {
          // Pure pursuit of the point beside it on its side.
          const float *pp = pd->peers + 4 * gw.other, *op = pd->outline + 3 * gw.other;
          float mx, my;
          middle(pp, op, mx, my);
          const float rel = pp[2] - thi;
          const float ext = 0.5f * (op[0] + op[1]) * std::fabs(std::sin(rel)) +
                            op[2] * std::fabs(std::cos(rel)) + 1.25f * hw;
          const float sd = static_cast<float>(gw.side);
          const float px = mx - sd * ext * sh - ox, py = my + sd * ext * ch - oy;
          const float dist = std::max(std::sqrt(px * px + py * py), L);
          const float a = std::atan2(py, px) - thi;
          const float sa = std::sin(a), ca = std::cos(a);
          delta = ca < 0.0f ? (sa >= 0.0f ? dmax : -dmax) : std::atan2(2.0f * L * sa, dist);
          delta = std::min(std::max(delta, -dmax), dmax);
          a_long = (0.15f - spi) / hdt;
          if (turns)
            pd->backing[i] = 0;
        }
        const bool waits = slow && lane.ahead >= 0 && v_veh < 0.04f && v_veh < v_lim_free;
        gw.held = (gw.phase != 0 || waits) ? 1 : 0;
      }
      if (traffic) // backing up, it stops short of the vehicle behind it
        a_long = std::max(a_long, (-v_veh_back - spi) / hdt);
      a_long = std::min(std::max(a_long, -a_max_e), a_max_e);
      a_long = std::min(a_long, (v_lim - spi) / hdt);
      // The plant arm may brake as hard as the vehicle can to keep under v_lim (its stopping
      // speed plans with the gentler of the two, so this is the margin).
      const float a_stop =
          (pd && pd->a_brake && pd->a_brake[i] > a_max_e) ? pd->a_brake[i] : a_max_e;
      a_long = std::min(std::max(a_long, -a_stop), a_max_e);

      if (pd) {
        // The plant arm: the command as the integration below would apply it, with the
        // corner cap at the speed it asks for, but not integrated: the plant moves the agent.
        const float sp_next = std::min(std::max(spi + hdt * a_long, sp_min), vmax);
        const float sp2n = std::max(sp_next * sp_next, 1e-9f);
        const float d_capn = std::atan(a_lat_e * L / sp2n);
        delta = std::min(std::max(delta, -d_capn), d_capn);
        if (rate_limited)
          delta = within_reach(delta);
        tel_steer = delta;
        tel_curv = std::fabs(std::tan(delta)) / L;
        pd->steer_cmd[i] = delta;
        // The acceleration the integration would apply: within [sp_min, vmax] at the tick's end,
        // so a vehicle never backs up where nav would not (allow_reverse) or speeds past vmax.
        pd->accel_cmd[i] = (sp_next - spi) / hdt;
        // The stopping speed the command respects (with the fleet's other vehicles, theirs too).
        pd->v_stop[i] = std::min(vmax, traffic ? std::min(v_stop_dir, v_veh) : v_stop_dir);
        break;
      }

      spi = spi + hdt * a_long;
      spi = std::min(std::max(spi, sp_min), vmax);
      float sp2 = spi * spi;
      if (sp2 < 1e-9f)
        sp2 = 1e-9f;
      const float d_cap = std::atan(a_lat_e * L / sp2);
      delta = std::min(std::max(delta, -d_cap), d_cap);
      // telemetry: the FINAL driven steering + curvature this substep (write-only). Clearance and
      // binding come from `minclr` (the per-tick MIN over substeps) after the loop, not from this
      // substep, so a barrier that engages mid-tick is counted even if the last substep recovered.
      tel_steer = delta;
      tel_curv = std::fabs(std::tan(delta)) / L;
      thi = thi + hdt * (spi / L) * std::tan(delta);
      const float ch2 = std::cos(thi), sh2 = std::sin(thi);
      ox = ox + hdt * spi * ch2;
      oy = oy + hdt * spi * sh2;
    }

    o[2 * i] = ox;
    o[2 * i + 1] = oy;
    th[i] = thi;
    sp[i] = spi;
    minclr_out[i] = minclr;
    if (tel) {
      drive_telemetry &t = tel[i];
      t.alpha = ali;
      t.beta = bei;
      t.gamma = gai;
      t.lam_soft = tel_lam;
      t.lam_hard = tel_lam_hard;
      t.mu = tel_mu;
      t.mrisk = tel_mrisk;
      t.v_risk = tel_vrisk;
      t.ext_fx = tel_ext_x;
      t.ext_fy = tel_ext_y;
      t.steer = tel_steer;
      t.curvature = tel_curv;
      t.clearance = minclr;               // worst (min) clearance over the tick's substeps
      t.binding = minclr < d_hat ? 1 : 0; // IPC barrier active at any point this tick
      t.potential = tel_u.total();
      t.terms = tel_u;
      t.force_x = tel_fx;
      t.force_y = tel_fy;
      t.potential_end = t.projection_work = t.context_work = 0.0f; // sim_world's books
    }
  });
}

} // namespace

float risk_speed_cap(const veh_params &v, const material_stack *mat, int plane, float x, float y,
                     float th, float motion_sign, float vmax, float a_brake, float tau) {
  if (!v.risk_governor || !(mat || (v.terrain && v.terrain->stack)))
    return vmax;
  return risk_cap(v, mat, plane, x, y, std::cos(th), std::sin(th), motion_sign, vmax, a_brake, tau);
}

void bicycle_rollout(const field_stack &f, float *o, float *th, float *sp, const float *goal,
                     const float *al, const float *be, const float *ga, int n, const int *map_id,
                     const veh_params &v, float *minclr_out, int num_threads, thread_pool *pool) {
  rollout_impl(f, o, th, sp, goal, al, be, ga, n, map_id, v, nullptr, nullptr, minclr_out,
               num_threads, pool);
}

void bicycle_rollout_material(const field_stack &f, float *o, float *th, float *sp,
                              const float *goal, const float *al, const float *be, const float *ga,
                              int n, const int *map_id, const veh_params &v,
                              const material_drive &mat, float *minclr_out, int num_threads) {
  rollout_impl(f, o, th, sp, goal, al, be, ga, n, map_id, v, mat.stack ? &mat : nullptr, nullptr,
               minclr_out, num_threads);
}

void bicycle_rollout_ext(const field_stack &f, float *o, float *th, float *sp, const float *goal,
                         const float *al, const float *be, const float *ga, int n,
                         const int *map_id, const veh_params &v, const ext_force &ext,
                         float *minclr_out, int num_threads) {
  rollout_impl(f, o, th, sp, goal, al, be, ga, n, map_id, v, nullptr, ext.sample ? &ext : nullptr,
               minclr_out, num_threads);
}

void carrot_step(const float *o, const float *goal, const float *th, float *sp, const float *phi,
                 const float *nrm, const fsm_state &s, int n, const carrot_params &p,
                 float *carrot_out, int num_threads, thread_pool *pool) {
  (void)phi; // phi is sampled with nrm by the caller; the FSM uses only nrm
  constexpr int SEEK = 0, WALL = 1;
  drive_parallel_for(pool, n, num_threads, [&](int i) {
    const float ox = o[2 * i], oy = o[2 * i + 1];
    const float gx = goal[2 * i], gy = goal[2 * i + 1];
    const float nx = nrm[2 * i], ny = nrm[2 * i + 1];
    const float dgx = gx - ox, dgy = gy - oy;
    const float dg = std::sqrt(dgx * dgx + dgy * dgy);
    const float inv = 1.0f / (dg + 1e-6f);
    const float gdx = dgx * inv, gdy = dgy * inv;
    const float tangx = -ny, tangy = nx; // wall tangent
    const bool tracked = s.tracking[i] && s.active[i];
    const float k = p.progress_scale; // progress thresholds in the default frame's units

    // Branch 1 — stall accounting (non-tracking closing test vs tracking ring).
    const bool closing = dg < s.best[i] - 1e-3f * k;
    const int stall_nt = closing ? 0 : s.stall[i] + 1;
    const float best_nt = closing ? dg : s.best[i];
    const int slot = s.hist_count[i] % 40;
    if (tracked) {
      s.pos_hist[i * 80 + slot * 2] = ox;
      s.pos_hist[i * 80 + slot * 2 + 1] = oy;
    }
    const int oldest = (s.hist_count[i] + 1) % 40;
    const float phx = s.pos_hist[i * 80 + oldest * 2];
    const float phy = s.pos_hist[i * 80 + oldest * 2 + 1];
    const float moved = std::sqrt((ox - phx) * (ox - phx) + (oy - phy) * (oy - phy));
    const bool have = s.hist_count[i] >= 40;
    const bool frozen = have && (moved < 0.15f * k) && (dg > p.reach_tol);
    const int stall_tk = have ? (frozen ? s.stall[i] + 1 : 0) : s.stall[i];
    const float best_tk = std::min(s.best[i], dg);
    if (tracked)
      s.hist_count[i] += 1;
    s.stall[i] = s.tracking[i] ? stall_tk : stall_nt;
    s.best[i] = s.tracking[i] ? best_tk : best_nt;

    // Branch 2 — seek -> wall entry.
    if (s.mode[i] == SEEK && s.stall[i] > 70) {
      s.dhit[i] = dg;
      s.wall_entry[2 * i] = ox;
      s.wall_entry[2 * i + 1] = oy;
      s.we_valid[i] = 1;
      s.turn[i] = (tangx * gdx + tangy * gdy) >= 0.0f ? 1.0f : -1.0f;
      s.mode[i] = WALL;
      s.stall[i] = 0;
    }

    // Branch 3 — carrot placement (uses the just-updated mode).
    float cx, cy;
    if (s.mode[i] == WALL) {
      const float twx = s.turn[i] * tangx, twy = s.turn[i] * tangy;
      cx = ox + (0.6f * twx + 0.4f * nx) * 1.6f;
      cy = oy + (0.6f * twy + 0.4f * ny) * 1.6f;
    } else {
      const float m = std::min(1.8f, dg);
      cx = ox + gdx * m;
      cy = oy + gdy * m;
    }

    // Branch 4 — wall exit (affects the next tick's mode).
    const float wex = ox - s.wall_entry[2 * i], wey = oy - s.wall_entry[2 * i + 1];
    const bool esc_tk = s.we_valid[i] && (std::sqrt(wex * wex + wey * wey) > 2.0f * k);
    const bool exit_tk = esc_tk || (s.stall[i] > 240);
    const bool exit_nt = (dg < s.dhit[i] - 1.2f * k) || (s.stall[i] > 240);
    if (s.mode[i] == WALL && (s.tracking[i] ? exit_tk : exit_nt)) {
      s.mode[i] = SEEK;
      s.best[i] = dg;
      s.stall[i] = 0;
    }

    // Branch 5 — parked (brake; carrot straight ahead so steering error is 0).
    if (s.parked[i]) {
      float spv = sp[i] - p.a_max * p.dt;
      if (spv < 0.0f)
        spv = 0.0f;
      sp[i] = spv;
      const float ax = std::cos(th[i]), ay = std::sin(th[i]);
      const float m = std::max(1e-3f, spv * 2.0f);
      cx = ox + ax * m;
      cy = oy + ay * m;
    }

    carrot_out[2 * i] = cx;
    carrot_out[2 * i + 1] = cy;
  });
}

void drive_step(const field_stack &f, float *o, float *th, float *sp, const float *carrot,
                const coef_mlp &model, int n, const int *map_id, const veh_params &v,
                float *minclr_out, int num_threads, thread_pool *pool, drive_telemetry *tel) {
  // sample + features -> coefficients -> rollout. The intermediate buffers are
  // O(n); a CUDA drive keeps them in registers and fuses this into one launch.
  // The feature stride is the MODEL's, never an assumption: a net widened for
  // grip (sdf_nav.widen_coef_mlp) takes 6. A mismatch is a hard error rather
  // than a short buffer quietly feeding garbage into the first layer.
  const int in_w = model.in_features();
  const bool want_grip = model.has_mu();
  const bool want_slope = model.has_slope();
  // A risk model reads the terrain's risk here (no material stack): terrain risk is material
  // risk.
  const bool want_risk = model.has_risk();
  if (want_risk && !(v.terrain && v.terrain->stack))
    throw std::runtime_error("cvc::nav::drive_step: a risk model needs a material stack "
                             "(drive_step_material) or a terrain (sim_world::set_terrain)");
  if (in_w != 5 + (want_grip ? 1 : 0) + (want_risk ? 1 : 0) + (want_slope ? 1 : 0))
    throw std::runtime_error("cvc::nav::drive_step: coef_mlp in_features does not match its flags");
  if (want_grip && !(v.grip && v.grip->data))
    throw std::runtime_error(
        "cvc::nav::drive_step: model takes the grip feature but veh_params.grip is null");
  if (want_slope && !(v.terrain && v.terrain->stack))
    throw std::runtime_error("cvc::nav: the model takes the slope feature but veh_params.terrain "
                             "is null (sim_world::set_terrain)");
  std::vector<float> feat(static_cast<std::size_t>(n) * in_w);
  coef_feats(f, o, carrot, n, map_id, feat.data(), num_threads, want_grip ? v.grip : nullptr,
             v.mu_lookahead, v.mu_probes, nullptr, 0.3f, 3, pool,
             want_slope ? v.terrain->stack : nullptr, 0.3f, 3,
             want_risk ? v.terrain->stack : nullptr);
  const int out_w = model.out_features();
  std::vector<float> coef(static_cast<std::size_t>(n) * out_w);
  model.forward(feat.data(), n, coef.data(), num_threads, pool);
  std::vector<float> al(n), be(n), ga(n);
  for (int i = 0; i < n; ++i) {
    al[i] = coef[static_cast<std::size_t>(out_w) * i + 0];
    be[i] = coef[static_cast<std::size_t>(out_w) * i + 1];
    ga[i] = coef[static_cast<std::size_t>(out_w) * i + 2];
  }
  // Route straight to rollout_impl (bicycle_rollout is a pure pass-through with mat=ext=null) so
  // the optional telemetry threads through without widening the public bicycle_rollout API.
  rollout_impl(f, o, th, sp, carrot, al.data(), be.data(), ga.data(), n, map_id, v, nullptr,
               nullptr, minclr_out, num_threads, pool, tel);
}

void drive_step_material(const field_stack &f, float *o, float *th, float *sp, const float *carrot,
                         const coef_mlp &model, int n, const int *map_id, const veh_params &v,
                         const material_drive &mat, float *minclr_out, int num_threads,
                         drive_telemetry *tel) {
  // The feature layout is the MODEL's, from its flags (grip and/or terrain-risk), never an
  // in_features() guess. A mismatch is a hard error rather than a short buffer quietly feeding
  // garbage into the first layer.
  const bool want_grip = model.has_mu();
  const bool want_slope = model.has_slope();
  const bool want_risk = model.has_risk();
  const int in_w = model.in_features();
  const int expect = 5 + (want_grip ? 1 : 0) + (want_risk ? 1 : 0) + (want_slope ? 1 : 0);
  if (in_w != expect)
    throw std::runtime_error(
        "cvc::nav::drive_step_material: coef_mlp in_features does not match its feature flags");
  if (want_grip && !(v.grip && v.grip->data))
    throw std::runtime_error(
        "cvc::nav::drive_step_material: model takes the grip feature but veh_params.grip is null");
  // Terrain risk is material risk: with a terrain the probe reads the worse of the two.
  const material_stack *ter_risk = want_risk && v.terrain ? v.terrain->stack : nullptr;
  if (want_risk && !(mat.stack && mat.stack->data) && !ter_risk)
    throw std::runtime_error(
        "cvc::nav::drive_step_material: model takes the risk feature but has neither "
        "a material stack nor a terrain");
  // The risk feature reads the SAME material planes the drive force uses (mat.stack), so the
  // net sees and reroutes around one terrain. Lookahead/probes match the grl_snam training
  // default (coef_feats risk_lookahead=0.3, risk_probes=3).
  const material_stack *risk_src = want_risk && mat.stack && mat.stack->data ? mat.stack : nullptr;
  if (want_slope && !(v.terrain && v.terrain->stack))
    throw std::runtime_error("cvc::nav: the model takes the slope feature but veh_params.terrain "
                             "is null (sim_world::set_terrain)");
  std::vector<float> feat(static_cast<std::size_t>(n) * in_w);
  coef_feats(f, o, carrot, n, map_id, feat.data(), num_threads, want_grip ? v.grip : nullptr,
             v.mu_lookahead, v.mu_probes, risk_src, 0.3f, 3, nullptr,
             want_slope ? v.terrain->stack : nullptr, 0.3f, 3, ter_risk);
  const int out_w = model.out_features();
  std::vector<float> coef(static_cast<std::size_t>(n) * out_w);
  model.forward(feat.data(), n, coef.data(), num_threads);
  std::vector<float> al(n), be(n), ga(n);
  for (int i = 0; i < n; ++i) {
    al[i] = coef[static_cast<std::size_t>(out_w) * i + 0];
    be[i] = coef[static_cast<std::size_t>(out_w) * i + 1];
    ga[i] = coef[static_cast<std::size_t>(out_w) * i + 2];
  }
  // Learned reroute: a lam-head net's 4th output is the per-agent lam_soft, overriding the
  // material_drive's fixed/gated column (the deployable twin of grl_snam coeffs_and_lam). A
  // two-head sigmoid net (has_lam_hard) also learns lam_hard from its 5th output; lam_hard is
  // never gated (material.h:37,161), so it mirrors lam_soft's extraction with no witness gate.
  // Each learned lam is MULTIPLIED by md.lam_soft_scale / md.lam_hard_scale (default 1.0): a live
  // authority lever (sim_world::set_material_lam_scale) then SCALES a trained policy's reroute
  // strength here, instead of being clobbered when the net overrides the caller's fixed column.
  material_drive md = mat;
  std::vector<float> lam_learned, lam_hard_learned;
  if (model.has_lam()) {
    lam_learned.resize(n);
    for (int i = 0; i < n; ++i)
      lam_learned[i] = coef[static_cast<std::size_t>(out_w) * i + 3] * md.lam_soft_scale;
    md.lam_soft = lam_learned.data();
  }
  if (model.has_lam_hard()) {
    lam_hard_learned.resize(n);
    for (int i = 0; i < n; ++i)
      lam_hard_learned[i] = coef[static_cast<std::size_t>(out_w) * i + 4] * md.lam_hard_scale;
    md.lam_hard = lam_hard_learned.data();
  }
  rollout_impl(f, o, th, sp, carrot, al.data(), be.data(), ga.data(), n, map_id, v,
               md.stack ? &md : nullptr, nullptr, minclr_out, num_threads, nullptr, tel);
}

void drive_step_ext(const field_stack &f, float *o, float *th, float *sp, const float *carrot,
                    const coef_mlp &model, int n, const int *map_id, const veh_params &v,
                    const ext_force &ext, float *minclr_out, int num_threads,
                    drive_telemetry *tel) {
  // Same fused sample -> coef_feats -> forward -> rollout as drive_step, with the
  // external force channel applied inside the rollout. A null ext.sample makes
  // this byte-identical to drive_step.
  const int in_w = model.in_features();
  const bool want_grip = model.has_mu();
  const bool want_slope = model.has_slope();
  // A risk model reads the terrain's risk here (no material stack): terrain risk is material
  // risk.
  const bool want_risk = model.has_risk();
  if (want_risk && !(v.terrain && v.terrain->stack))
    throw std::runtime_error("cvc::nav::drive_step_ext: a risk model needs a material stack "
                             "(drive_step_material) or a terrain (sim_world::set_terrain)");
  if (in_w != 5 + (want_grip ? 1 : 0) + (want_risk ? 1 : 0) + (want_slope ? 1 : 0))
    throw std::runtime_error(
        "cvc::nav::drive_step_ext: coef_mlp in_features does not match its flags");
  if (want_grip && !(v.grip && v.grip->data))
    throw std::runtime_error(
        "cvc::nav::drive_step_ext: model takes the grip feature but veh_params.grip is null");
  if (want_slope && !(v.terrain && v.terrain->stack))
    throw std::runtime_error("cvc::nav: the model takes the slope feature but veh_params.terrain "
                             "is null (sim_world::set_terrain)");
  std::vector<float> feat(static_cast<std::size_t>(n) * in_w);
  coef_feats(f, o, carrot, n, map_id, feat.data(), num_threads, want_grip ? v.grip : nullptr,
             v.mu_lookahead, v.mu_probes, nullptr, 0.3f, 3, nullptr,
             want_slope ? v.terrain->stack : nullptr, 0.3f, 3,
             want_risk ? v.terrain->stack : nullptr);
  const int out_w = model.out_features();
  std::vector<float> coef(static_cast<std::size_t>(n) * out_w);
  model.forward(feat.data(), n, coef.data(), num_threads);
  std::vector<float> al(n), be(n), ga(n);
  for (int i = 0; i < n; ++i) {
    al[i] = coef[static_cast<std::size_t>(out_w) * i + 0];
    be[i] = coef[static_cast<std::size_t>(out_w) * i + 1];
    ga[i] = coef[static_cast<std::size_t>(out_w) * i + 2];
  }
  rollout_impl(f, o, th, sp, carrot, al.data(), be.data(), ga.data(), n, map_id, v, nullptr,
               ext.sample ? &ext : nullptr, minclr_out, num_threads, nullptr, tel);
}

void bicycle_rollout_material_ext(const field_stack &f, float *o, float *th, float *sp,
                                  const float *goal, const float *al, const float *be,
                                  const float *ga, int n, const int *map_id, const veh_params &v,
                                  const material_drive &mat, const ext_force &ext,
                                  float *minclr_out, int num_threads) {
  // Given-coefficients twin of drive_step_material_ext (mat AND ext both live). A null mat.stack or
  // null ext.sample degrades to the one-sided rollout, so the byte-identity guards hold.
  rollout_impl(f, o, th, sp, goal, al, be, ga, n, map_id, v, mat.stack ? &mat : nullptr,
               ext.sample ? &ext : nullptr, minclr_out, num_threads, nullptr, nullptr);
}

void drive_step_material_ext(const field_stack &f, float *o, float *th, float *sp,
                             const float *carrot, const coef_mlp &model, int n, const int *map_id,
                             const veh_params &v, const material_drive &mat, const ext_force &ext,
                             float *minclr_out, int num_threads, drive_telemetry *tel) {
  // drive_step_material (feature-flag validation + lam-head extraction, IDENTICAL) but the ext
  // force is also passed to rollout_impl, so the learned grip/risk policy and the ext
  // force drive the SAME tick — summed into one force accumulator and one steering bias. A null
  // ext.sample reproduces drive_step_material exactly.
  const bool want_grip = model.has_mu();
  const bool want_slope = model.has_slope();
  const bool want_risk = model.has_risk();
  const int in_w = model.in_features();
  const int expect = 5 + (want_grip ? 1 : 0) + (want_risk ? 1 : 0) + (want_slope ? 1 : 0);
  if (in_w != expect)
    throw std::runtime_error(
        "cvc::nav::drive_step_material_ext: coef_mlp in_features does not match its feature flags");
  if (want_grip && !(v.grip && v.grip->data))
    throw std::runtime_error("cvc::nav::drive_step_material_ext: model takes the grip feature but "
                             "veh_params.grip is null");
  // Terrain risk is material risk: with a terrain the probe reads the worse of the two.
  const material_stack *ter_risk = want_risk && v.terrain ? v.terrain->stack : nullptr;
  if (want_risk && !(mat.stack && mat.stack->data) && !ter_risk)
    throw std::runtime_error(
        "cvc::nav::drive_step_material_ext: model takes the risk feature but has neither "
        "a material stack nor a terrain");
  const material_stack *risk_src = want_risk && mat.stack && mat.stack->data ? mat.stack : nullptr;
  if (want_slope && !(v.terrain && v.terrain->stack))
    throw std::runtime_error("cvc::nav: the model takes the slope feature but veh_params.terrain "
                             "is null (sim_world::set_terrain)");
  std::vector<float> feat(static_cast<std::size_t>(n) * in_w);
  coef_feats(f, o, carrot, n, map_id, feat.data(), num_threads, want_grip ? v.grip : nullptr,
             v.mu_lookahead, v.mu_probes, risk_src, 0.3f, 3, nullptr,
             want_slope ? v.terrain->stack : nullptr, 0.3f, 3, ter_risk);
  const int out_w = model.out_features();
  std::vector<float> coef(static_cast<std::size_t>(n) * out_w);
  model.forward(feat.data(), n, coef.data(), num_threads);
  std::vector<float> al(n), be(n), ga(n);
  for (int i = 0; i < n; ++i) {
    al[i] = coef[static_cast<std::size_t>(out_w) * i + 0];
    be[i] = coef[static_cast<std::size_t>(out_w) * i + 1];
    ga[i] = coef[static_cast<std::size_t>(out_w) * i + 2];
  }
  // Same learned lam_soft (+ optional two-head lam_hard) extraction as drive_step_material; see
  // there for the gate note. lam_hard is never gated.
  material_drive md = mat;
  std::vector<float> lam_learned, lam_hard_learned;
  if (model.has_lam()) {
    lam_learned.resize(n);
    for (int i = 0; i < n; ++i)
      lam_learned[i] = coef[static_cast<std::size_t>(out_w) * i + 3] * md.lam_soft_scale;
    md.lam_soft = lam_learned.data();
  }
  if (model.has_lam_hard()) {
    lam_hard_learned.resize(n);
    for (int i = 0; i < n; ++i)
      lam_hard_learned[i] = coef[static_cast<std::size_t>(out_w) * i + 4] * md.lam_hard_scale;
    md.lam_hard = lam_hard_learned.data();
  }
  rollout_impl(f, o, th, sp, carrot, al.data(), be.data(), ga.data(), n, map_id, v,
               md.stack ? &md : nullptr, ext.sample ? &ext : nullptr, minclr_out, num_threads,
               nullptr, tel);
}

void drive_step_policies(const field_stack &f, float *o, float *th, float *sp, const float *carrot,
                         const coef_policies &policies, int n, const int *map_id,
                         const veh_params &v, const material_drive *mat, const ext_force *ext,
                         float *minclr_out, int num_threads, thread_pool *pool,
                         drive_telemetry *tel) {
  const char *who = "cvc::nav::drive_step_policies: ";
  if (policies.count < 1 || !policies.models)
    throw std::invalid_argument(std::string(who) + "no policies");
  for (int p = 0; p < policies.count; ++p)
    if (!policies.models[p])
      throw std::invalid_argument(std::string(who) + "a null policy");
  const int *pol = policies.policy_of;
  // The one policy every agent has, or -1.
  int single = 0;
  if (pol) {
    single = n > 0 ? pol[0] : 0;
    for (int i = 0; i < n; ++i) {
      if (pol[i] < 0 || pol[i] >= policies.count)
        throw std::invalid_argument(std::string(who) + "agent " + std::to_string(i) +
                                    "'s policy is out of range");
      if (pol[i] != single)
        single = -1;
    }
  }
  const ext_force *xf = ext && ext->sample ? ext : nullptr;
  if (single >= 0) {
    const coef_mlp &m = *policies.models[single];
    if (mat && xf)
      drive_step_material_ext(f, o, th, sp, carrot, m, n, map_id, v, *mat, *xf, minclr_out,
                              num_threads, tel);
    else if (mat)
      drive_step_material(f, o, th, sp, carrot, m, n, map_id, v, *mat, minclr_out, num_threads,
                          tel);
    else if (xf)
      drive_step_ext(f, o, th, sp, carrot, m, n, map_id, v, *xf, minclr_out, num_threads, tel);
    else
      drive_step(f, o, th, sp, carrot, m, n, map_id, v, minclr_out, num_threads, pool, tel);
    return;
  }

  // Several: each policy's agents are gathered, featurized as its flags ask and forwarded; their
  // coefficients (and learned lams) are scattered back, and one rollout runs them all.
  const bool mat_on = mat && mat->stack && mat->stack->data;
  std::vector<float> al(n), be(n), ga(n);
  std::vector<float> lam_s, lam_h;
  bool any_lam = false, any_lam_hard = false;
  for (int i = 0; i < n; ++i) {
    any_lam = any_lam || policies.models[pol[i]]->has_lam();
    any_lam_hard = any_lam_hard || policies.models[pol[i]]->has_lam_hard();
  }
  if (mat && any_lam)
    lam_s.assign(mat->lam_soft, mat->lam_soft + n);
  if (mat && any_lam_hard)
    lam_h.assign(mat->lam_hard, mat->lam_hard + n);
  std::vector<int> idx, gmap;
  std::vector<float> go, gc, feat, coef;
  for (int p = 0; p < policies.count; ++p) {
    idx.clear();
    for (int i = 0; i < n; ++i)
      if (pol[i] == p)
        idx.push_back(i);
    if (idx.empty())
      continue;
    const coef_mlp &m = *policies.models[p];
    const bool want_grip = m.has_mu();
    const bool want_slope = m.has_slope();
    const bool want_risk = m.has_risk();
    const int in_w = m.in_features();
    if (in_w != 5 + (want_grip ? 1 : 0) + (want_risk ? 1 : 0) + (want_slope ? 1 : 0))
      throw std::runtime_error(std::string(who) +
                               "a coef_mlp's in_features does not match its feature flags");
    if (want_grip && !(v.grip && v.grip->data))
      throw std::runtime_error(std::string(who) +
                               "a policy takes the grip feature but veh_params.grip is null");
    // Terrain risk is material risk: with a terrain the probe reads the worse of the two.
    const material_stack *ter_risk = want_risk && v.terrain ? v.terrain->stack : nullptr;
    const material_stack *risk_src = want_risk && mat_on ? mat->stack : nullptr;
    if (want_risk && !risk_src && !ter_risk)
      throw std::runtime_error(std::string(who) + "a policy takes the risk feature but there is "
                                                  "neither a material stack nor a terrain");
    if (want_slope && !(v.terrain && v.terrain->stack))
      throw std::runtime_error("cvc::nav: the model takes the slope feature but veh_params.terrain "
                               "is null (sim_world::set_terrain)");
    const int k = static_cast<int>(idx.size());
    go.resize(static_cast<std::size_t>(2) * k);
    gc.resize(static_cast<std::size_t>(2) * k);
    gmap.resize(map_id ? k : 0);
    for (int j = 0; j < k; ++j) {
      const int i = idx[j];
      go[2 * j] = o[2 * i];
      go[2 * j + 1] = o[2 * i + 1];
      gc[2 * j] = carrot[2 * i];
      gc[2 * j + 1] = carrot[2 * i + 1];
      if (map_id)
        gmap[j] = map_id[i];
    }
    feat.resize(static_cast<std::size_t>(k) * in_w);
    coef_feats(f, go.data(), gc.data(), k, map_id ? gmap.data() : nullptr, feat.data(), num_threads,
               want_grip ? v.grip : nullptr, v.mu_lookahead, v.mu_probes, risk_src, 0.3f, 3, pool,
               want_slope ? v.terrain->stack : nullptr, 0.3f, 3, ter_risk);
    const int out_w = m.out_features();
    coef.resize(static_cast<std::size_t>(k) * out_w);
    m.forward(feat.data(), k, coef.data(), num_threads, pool);
    for (int j = 0; j < k; ++j) {
      const int i = idx[j];
      const float *c = coef.data() + static_cast<std::size_t>(out_w) * j;
      al[i] = c[0];
      be[i] = c[1];
      ga[i] = c[2];
      if (mat && m.has_lam())
        lam_s[i] = c[3] * mat->lam_soft_scale;
      if (mat && m.has_lam_hard())
        lam_h[i] = c[4] * mat->lam_hard_scale;
    }
  }
  material_drive md = mat ? *mat : material_drive{};
  if (!lam_s.empty())
    md.lam_soft = lam_s.data();
  if (!lam_h.empty())
    md.lam_hard = lam_h.data();
  rollout_impl(f, o, th, sp, carrot, al.data(), be.data(), ga.data(), n, map_id, v,
               mat && md.stack ? &md : nullptr, xf, minclr_out, num_threads, pool, tel);
}

} // namespace nav
} // namespace cvc
